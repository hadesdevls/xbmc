/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScriptInvocationManager.h"

#include "ServiceBroker.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonInfo.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/generic/LanguageInvokerThread.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <typeinfo>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// how long Uninitialize() waits for scripts it asked to stop
constexpr auto SCRIPT_STOP_TIMEOUT = 5s;
// and for those that stop() already gave 5 s and SystemExit
constexpr auto SCRIPT_STOP_GRACE = 1s;

//! \brief Whether \p addon needs \p addonId, directly or through the add-ons it needs.
bool DependsOn(const ADDON::IAddon& addon, const std::string& addonId, std::set<std::string>& seen)
{
  return std::ranges::any_of(addon.GetDependencies(),
                             [&addonId, &seen](const ADDON::DependencyInfo& dependency)
                             {
                               if (dependency.id == addonId)
                                 return true;
                               ADDON::AddonPtr next;
                               return seen.insert(dependency.id).second &&
                                      CServiceBroker::GetAddonMgr().GetAddon(
                                          dependency.id, next, ADDON::OnlyEnabled::CHOICE_NO) &&
                                      DependsOn(*next, addonId, seen);
                             });
}
} // namespace

CScriptInvocationManager::~CScriptInvocationManager()
{
  Uninitialize();
}

CScriptInvocationManager& CScriptInvocationManager::GetInstance()
{
  static CScriptInvocationManager s_instance;
  return s_instance;
}

void CScriptInvocationManager::Process()
{
  // destroyed without the lock, as that waits for the thread to end
  std::vector<std::shared_ptr<CLanguageInvokerThread>> done;

  std::unique_lock lock(m_critSection);

  // go through all active threads and find and remove all which are done
  std::erase_if(m_scripts,
                [&done](auto& it)
                {
                  if (it.second.done)
                    done.emplace_back(std::move(it.second.thread));
                  return it.second.done;
                });

  // we can leave the lock now
  lock.unlock();

  // let the invocation handlers do their processing
  std::ranges::for_each(m_invocationHandlers, [](auto& handler) { handler.second->Process(); });
}

void CScriptInvocationManager::Uninitialize()
{
  std::unique_lock lock(m_critSection);

  // execute Process() once more to handle the remaining scripts
  Process();

  // it is safe to release early, thread must be in m_scripts too
  m_lastInvokerThread = nullptr;
  m_lastPluginHandle = -1;
  m_reserved.clear();

  // make sure all scripts are done
  std::vector<LanguageInvokerThread> tempList;
  std::ranges::transform(m_scripts, std::back_inserter(tempList),
                         [](const auto& script) { return script.second; });

  m_scripts.clear();

  // we can leave the lock now
  lock.unlock();

  // finally stop and remove the finished threads but we do it outside of any
  // locks in case of any callbacks from the stop or destruction logic of
  // CLanguageInvokerThread or the ILanguageInvoker implementation
  std::ranges::for_each(tempList,
                        [](auto& val)
                        {
                          if (!val.done)
                            val.thread->Stop(false);
                        });

  // a script that catches SystemExit or blocks in a call that never returns would keep
  // Kodi from exiting, so don't wait for it forever
  XbmcThreads::EndTime<> timeout(SCRIPT_STOP_TIMEOUT);
  XbmcThreads::EndTime<> grace(SCRIPT_STOP_GRACE);
  std::ranges::for_each(tempList,
                        [&timeout, &grace](auto& val)
                        {
                          const auto& end =
                              val.thread->GetState() == InvokerStateFailed ? grace : timeout;
                          if (val.done || val.thread->WaitForExit(end.GetTimeLeft()))
                            return;
                          CLog::Log(LOGERROR,
                                    "CScriptInvocationManager: script {} did not stop, not "
                                    "waiting for it",
                                    val.script);
                          // never released: destroying the thread would join it
                          new std::shared_ptr<CLanguageInvokerThread>(val.thread);
                        });

  lock.lock();

  tempList.clear();

  // uninitialize all invocation handlers and then remove them
  std::ranges::for_each(m_invocationHandlers,
                        [](auto& handler) { handler.second->Uninitialize(); });

  m_invocationHandlers.clear();
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::string& extension)
{
  if (invocationHandler == nullptr || extension.empty())
    return;

  std::string ext = extension;
  StringUtils::ToLower(ext);
  if (!StringUtils::StartsWithNoCase(ext, "."))
    ext = "." + ext;

  std::unique_lock lock(m_critSection);

  const bool known =
      std::ranges::any_of(m_invocationHandlers, [invocationHandler](const auto& handler)
                          { return handler.second == invocationHandler; });

  bool inserted;
  std::tie(std::ignore, inserted) = m_invocationHandlers.emplace(ext, invocationHandler);

  // automatically initialize the invocation handler if it's a new one
  if (inserted && !known)
    invocationHandler->Initialize();
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::set<std::string>& extensions)
{
  if (invocationHandler == nullptr || extensions.empty())
    return;

  std::ranges::for_each(extensions, [&invocationHandler, this](const auto& extension)
                        { RegisterLanguageInvocationHandler(invocationHandler, extension); });
}

void CScriptInvocationManager::UnregisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler)
{
  if (invocationHandler == nullptr)
    return;

  std::unique_lock lock(m_critSection);
  //  get all extensions of the given language invoker
  std::erase_if(m_invocationHandlers, [&invocationHandler](const auto& handler)
                { return handler.second == invocationHandler; });

  // automatically uninitialize the invocation handler
  invocationHandler->Uninitialize();
}

bool CScriptInvocationManager::HasLanguageInvoker(const std::string &script) const
{
  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);

  std::unique_lock lock(m_critSection);
  const auto it = m_invocationHandlers.find(extension);
  return it != m_invocationHandlers.end() && it->second != nullptr;
}

int CScriptInvocationManager::GetReusablePluginHandle(const std::string& script)
{
  std::unique_lock lock(m_critSection);

  if (m_lastInvokerThread)
  {
    // one that was made without a handle gets the one of the script that reuses it
    if (m_lastPluginHandle < 0 && m_lastInvokerThread->IsIdle())
      return -1;

    if (m_lastInvokerThread->Reserve(script))
    {
      const int handle{m_lastPluginHandle};
      m_reserved.push_back({std::exchange(m_lastInvokerThread, nullptr), handle});
      return handle;
    }
    ReleaseLastInvokerThread(script);
  }
  return -1;
}

void CScriptInvocationManager::OnAddonEvent(const ADDON::AddonEvent& event)
{
  if (typeid(event) == typeid(ADDON::AddonEvents::Enabled) ||
      typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
      typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
      typeid(event) == typeid(ADDON::AddonEvents::UnInstalled))
    RetireAddon(event.addonId);
}

void CScriptInvocationManager::RetireAddon(const std::string& addonId)
{
  struct Run
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    ADDON::AddonPtr addon;
  };
  std::vector<Run> runs;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& [id, script] : m_scripts)
    {
      if (const ADDON::AddonPtr& addon = script.thread->GetAddon(); addon != nullptr && !script.done)
        runs.emplace_back(script.thread, addon);
    }
  }

  // without the lock, as the add-on manager has one of its own
  for (const Run& run : runs)
  {
    if (std::set<std::string> seen;
        run.addon->ID() == addonId || DependsOn(*run.addon, addonId, seen))
      run.thread->Retire();
  }
}

std::shared_ptr<ILanguageInvoker> CScriptInvocationManager::GetLanguageInvoker(
    const std::string& script, int pluginHandle, bool reuseable)
{
  std::unique_lock lock(m_critSection);

  // kept for this call by GetReusablePluginHandle()
  const auto reserved =
      std::ranges::find_if(m_reserved, [pluginHandle](const ReservedInvoker& r)
                           { return pluginHandle >= 0 && r.pluginHandle == pluginHandle; });
  if (reserved != m_reserved.end())
  {
    if (reuseable)
    {
      reserved->thread->GetInvoker()->Reset();
      return reserved->thread->GetInvoker();
    }
    // the add-on no longer asks for its interpreter to be reused
    Unreserve(reserved->thread->GetInvoker());
  }

  if (m_lastInvokerThread)
  {
    // a script that isn't to reuse an interpreter doesn't take it from one that is
    if (reuseable && m_lastInvokerThread->Reserve(script))
    {
      CLog::Log(LOGDEBUG, "{} - Reusing LanguageInvokerThread {} for script {}", __FUNCTION__,
                m_lastInvokerThread->GetId(), script);
      m_lastInvokerThread->GetInvoker()->Reset();
      auto invoker{m_lastInvokerThread->GetInvoker()};
      m_reserved.push_back({std::exchange(m_lastInvokerThread, nullptr), pluginHandle});
      return invoker;
    }
    ReleaseLastInvokerThread(script);
  }

  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);

  const auto it = m_invocationHandlers.find(extension);
  if (it != m_invocationHandlers.end() && it->second != nullptr)
    return it->second->CreateInvoker();

  return {};
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */)
{
  if (script.empty())
  {
    UnreserveHandle(pluginHandle);
    return -1;
  }

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    UnreserveHandle(pluginHandle);
    return -1;
  }

  auto invoker = GetLanguageInvoker(script, pluginHandle, reuseable);
  return ExecuteAsync(script, invoker, addon, arguments, reuseable, pluginHandle);
}

void CScriptInvocationManager::SetLastInvokerThread(
    const std::shared_ptr<CLanguageInvokerThread>& thread, int pluginHandle)
{
  // not one that is done, or that Uninitialize() has seen
  if (!m_scripts.contains(thread->GetId()) || m_scripts[thread->GetId()].done)
  {
    thread->Release();
    return;
  }

  if (m_lastInvokerThread && m_lastInvokerThread != thread)
    m_lastInvokerThread->Release();
  m_lastInvokerThread = thread;
  m_lastPluginHandle = pluginHandle;
}

void CScriptInvocationManager::ReleaseLastInvokerThread(const std::string& script)
{
  // One that runs its script is kept, as that may be asked for again once it's done, and one that
  // waits for a script that is run without it
  if (m_lastInvokerThread->IsBusy() || m_lastInvokerThread->WaitsFor(script))
    return;

  m_lastInvokerThread->Release();
  m_lastInvokerThread = nullptr;
}

void CScriptInvocationManager::Unreserve(const std::shared_ptr<ILanguageInvoker>& languageInvoker)
{
  std::unique_lock lock(m_critSection);
  const auto it = std::ranges::find_if(m_reserved, [&languageInvoker](const ReservedInvoker& r)
                                       { return r.thread->GetInvoker() == languageInvoker; });
  if (it == m_reserved.end())
    return;

  const ReservedInvoker reserved{*it};
  m_reserved.erase(it);
  reserved.thread->Unreserve();
  if (m_lastInvokerThread)
    reserved.thread->Release();
  else
    SetLastInvokerThread(reserved.thread, reserved.pluginHandle);
}

void CScriptInvocationManager::UnreserveHandle(int pluginHandle)
{
  if (pluginHandle < 0)
    return;

  std::unique_lock lock(m_critSection);
  const auto it = std::ranges::find_if(m_reserved, [pluginHandle](const ReservedInvoker& r)
                                       { return r.pluginHandle == pluginHandle; });
  if (it == m_reserved.end())
    return;

  const auto invoker{it->thread->GetInvoker()};
  Unreserve(invoker);
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */)
{
  if (script.empty() || languageInvoker == nullptr)
  {
    Unreserve(languageInvoker);
    return -1;
  }

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    Unreserve(languageInvoker);
    return -1;
  }

  std::unique_lock lock(m_critSection);

  // The thread is made the last one once it runs the script, which ends one that was given up
  // in between, as other scripts may have come meanwhile. One that runs a script once isn't: it
  // would end the one that waits to run its script again.
  std::shared_ptr<CLanguageInvokerThread> invokerThread;
  int handle{pluginHandle};
  const auto reserved =
      std::ranges::find_if(m_reserved, [&languageInvoker](const ReservedInvoker& r)
                           { return r.thread->GetInvoker() == languageInvoker; });
  const bool reused{reserved != m_reserved.end()};
  if (reused)
  {
    invokerThread = reserved->thread;
    if (reserved->pluginHandle >= 0)
      handle = reserved->pluginHandle;
    m_reserved.erase(reserved);
    if (addon != nullptr)
      invokerThread->SetAddon(addon);
  }
  else
  {
    invokerThread = std::make_shared<CLanguageInvokerThread>(languageInvoker, this, reuseable);
    if (addon != nullptr)
      invokerThread->SetAddon(addon);
    invokerThread->SetId(m_nextId++);
    m_scripts.insert(std::make_pair(invokerThread->GetId(),
                                    LanguageInvokerThread{invokerThread, script, false}));
  }
  lock.unlock();

  if (!invokerThread->Execute(script, arguments))
    return -1; // stopped in between

  lock.lock();
  if (reused || reuseable)
    SetLastInvokerThread(invokerThread, handle);
  return invokerThread->GetId();
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  if (script.empty())
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  auto invoker = GetLanguageInvoker(script, -1, false);
  return ExecuteSync(script, invoker, addon, arguments, timeoutMs, waitShutdown);
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  // Hades: a thread of a server that stops (CStopScope) does not wait for the script either: the
  // script may wait for the app thread, which may be the one that waits for the server
  CEvent* const stop = KODI::MESSAGING::CApplicationMessenger::CStopScope::Current();
  if (stop && stop->Signaled())
    return -1;

  int scriptId = ExecuteAsync(script, languageInvoker, addon, arguments);
  if (scriptId < 0)
    return -1;

  bool timeout = timeoutMs > 0;
  bool stopped = false;
  while ((!timeout || timeoutMs > 0) && IsRunning(scriptId))
  {
    unsigned int sleepMs = 100U;
    if (timeout && timeoutMs < sleepMs)
      sleepMs = timeoutMs;

    if (stop)
    {
      if (stop->Wait(std::chrono::milliseconds(sleepMs)))
      {
        stopped = true;
        break;
      }
    }
    else
      KODI::TIME::Sleep(std::chrono::milliseconds(sleepMs));

    if (timeout)
      timeoutMs -= sleepMs;
  }

  if (stopped && IsRunning(scriptId))
  {
    // Hades: and not stopped here either, as stopping a script waits for it to end (a Python
    // script, up to 5 s), and it may wait for the app thread, which waits for this one
    CServiceBroker::GetJobManager()->Submit([this, scriptId] { Stop(scriptId, false); },
                                            CJob::PRIORITY_NORMAL);
    return ECANCELED;
  }

  if (IsRunning(scriptId))
  {
    Stop(scriptId, waitShutdown);
    return ETIMEDOUT;
  }

  return 0;
}

bool CScriptInvocationManager::Stop(int scriptId, bool wait /* = false */)
{
  if (scriptId < 0)
    return false;

  std::shared_ptr<CLanguageInvokerThread> invokerThread;
  {
    std::unique_lock lock(m_critSection);
    invokerThread = getInvokerThread(scriptId).thread;
  }
  if (invokerThread == nullptr)
    return false;

  return invokerThread->Stop(wait);
}

void CScriptInvocationManager::StopRunningScripts(bool wait /* = false */)
{
  std::vector<int> runningScripts;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& script : m_scripts)
    {
      if (!script.second.done)
        runningScripts.push_back(script.first);
    }
  }

  for (const int scriptId : runningScripts)
    Stop(scriptId, wait);
}

void CScriptInvocationManager::NotifyAllScriptsAborting()
{
  std::unique_lock lock(m_critSection);
  for (const auto& handler : m_invocationHandlers)
    handler.second->NotifyScriptAborting(nullptr);
}

bool CScriptInvocationManager::Stop(const std::string &scriptPath, bool wait /* = false */)
{
  if (scriptPath.empty())
    return false;

  int scriptId = -1;
  {
    std::unique_lock lock(m_critSection);
    scriptId = getScriptId(scriptPath);
  }

  return Stop(scriptId, wait);
}

bool CScriptInvocationManager::IsRunning(int scriptId) const
{
  std::unique_lock lock(m_critSection);
  LanguageInvokerThread invokerThread = getInvokerThread(scriptId);
  if (invokerThread.thread == nullptr)
    return false;

  // one that waits to run its script again isn't running it
  return !invokerThread.done && !invokerThread.thread->IsIdle();
}

bool CScriptInvocationManager::IsRunning(const std::string& scriptPath) const
{
  std::unique_lock lock(m_critSection);
  return IsRunning(getScriptId(scriptPath));
}

void CScriptInvocationManager::OnExecutionDone(int scriptId)
{
  if (scriptId < 0)
    return;

  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script != m_scripts.end())
    script->second.done = true;
}

int CScriptInvocationManager::getScriptId(const std::string& scriptPath) const
{
  // one that runs it, or one that waits to run it again
  for (const bool idle : {false, true})
  {
    const auto it = std::ranges::find_if(m_scripts,
                                         [&scriptPath, idle](const auto& script)
                                         {
                                           return !script.second.done &&
                                                  script.second.script == scriptPath &&
                                                  script.second.thread->IsIdle() == idle;
                                         });
    if (it != m_scripts.end())
      return it->first;
  }
  return -1;
}

CScriptInvocationManager::LanguageInvokerThread CScriptInvocationManager::getInvokerThread(int scriptId) const
{
  if (scriptId < 0)
    return LanguageInvokerThread();

  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end())
    return LanguageInvokerThread();

  return script->second;
}
