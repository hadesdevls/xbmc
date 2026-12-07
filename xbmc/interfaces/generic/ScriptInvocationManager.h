/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/IAddon.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/CriticalSection.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class CLanguageInvokerThread;

namespace ADDON
{
struct AddonEvent;
} // namespace ADDON

class CScriptInvocationManager
{
public:
  static CScriptInvocationManager& GetInstance();

  void Process();
  void Uninitialize();

  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::string &extension);
  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::set<std::string> &extensions);
  void UnregisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler);
  bool HasLanguageInvoker(const std::string &script) const;
  /*!
  * \brief Returns addon_handle if last reusable invoker is ready to use.
  *
  * The invoker is then kept for the next ExecuteAsync() of the script with that handle, which the
  * caller must make, and nobody else can take it.
  */
  int GetReusablePluginHandle(const std::string& script);

  /*!
   * \brief Lets the threads kept for an add-on's runs go when it, or an add-on it needs, is
   * enabled, disabled, updated or uninstalled, so that its next run starts on the current code.
   */
  void OnAddonEvent(const ADDON::AddonEvent& event);

  /*!
   * \brief Executes the given script asynchronously in a separate thread.
   *
   * \param script Path to the script to be executed
   * \param addon (Optional) Addon to which the script belongs
   * \param arguments (Optional) List of arguments passed to the script
   * \return -1 if an error occurred, otherwise the ID of the script
   */
  int ExecuteAsync(const std::string& script,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1);
  /*!
  * \brief Executes the given script asynchronously in a separate thread.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \return -1 if an error occurred, otherwise the ID of the script
  */
  int ExecuteAsync(const std::string& script,
                   const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1);

  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  * (Hades) In a thread of a server (KODI::MESSAGING::CApplicationMessenger::CStopScope), the wait
  * also ends once the server stops: -1 if it had stopped before, ECANCELED if the script is stopped
  * for it (as at the timeout, but by a job: this thread does not wait for the script to end).
  */
  int ExecuteSync(const std::string& script,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  * (Hades) In a thread of a server (KODI::MESSAGING::CApplicationMessenger::CStopScope), the wait
  * also ends once the server stops: -1 if it had stopped before, ECANCELED if the script is stopped
  * for it (as at the timeout, but by a job: this thread does not wait for the script to end).
  */
  int ExecuteSync(const std::string& script,
                  const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  bool Stop(int scriptId, bool wait = false);
  bool Stop(const std::string &scriptPath, bool wait = false);

  /*!
   *\brief Stop all running scripts
   *\param wait if kodi should wait for each script to finish (default false)
  */
  void StopRunningScripts(bool wait = false);

  /*!
   *\brief Tell all running scripts that they are about to be stopped
   *\note Stopping a script waits until it has finished. Notifying all
   *      scripts beforehand lets them shut down in parallel.
   */
  void NotifyAllScriptsAborting();

  bool IsRunning(int scriptId) const;
  bool IsRunning(const std::string& scriptPath) const;

protected:
  friend class CLanguageInvokerThread;

  void OnExecutionDone(int scriptId);

private:
  CScriptInvocationManager() = default;
  CScriptInvocationManager(const CScriptInvocationManager&) = delete;
  CScriptInvocationManager const& operator=(CScriptInvocationManager const&) = delete;
  virtual ~CScriptInvocationManager();

  struct LanguageInvokerThread
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    std::string script;
    bool done;
  };
  using LanguageInvokerThreadMap = std::map<int, LanguageInvokerThread>;
  using LanguageInvocationHandlerMap = std::map<std::string, ILanguageInvocationHandler*>;

  LanguageInvokerThread getInvokerThread(int scriptId) const;

  //! Let the threads of an add-on, and of those that need it, go (OnAddonEvent())
  void RetireAddon(const std::string& addonId);

  /*! \brief The invoker for a script: the last one if it waits to run it again and the script
   reuses it, or a new one. The one that is reused is kept for ExecuteAsync() until it's run.
   */
  std::shared_ptr<ILanguageInvoker> GetLanguageInvoker(const std::string& script,
                                                       int pluginHandle,
                                                       bool reuseable);

  //! Make a thread the last one, that the next script may reuse. Call with m_critSection held.
  void SetLastInvokerThread(const std::shared_ptr<CLanguageInvokerThread>& thread,
                            int pluginHandle);

  //! End the last thread unless it runs its script, or waits for this one. Call with
  //! m_critSection held.
  void ReleaseLastInvokerThread(const std::string& script);

  //! Give back a reused invoker that wasn't run
  void Unreserve(const std::shared_ptr<ILanguageInvoker>& languageInvoker);

  //! Give back the invoker that GetReusablePluginHandle() kept for a plugin handle, when the
  //! script of the call isn't run
  void UnreserveHandle(int pluginHandle);

  //! A reused invoker between GetLanguageInvoker() and ExecuteAsync()
  struct ReservedInvoker
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    int pluginHandle;
  };
  std::vector<ReservedInvoker> m_reserved;

  //! The ID of a script that isn't done, the first one if it was executed several times, or -1
  int getScriptId(const std::string& scriptPath) const;

  LanguageInvocationHandlerMap m_invocationHandlers;
  LanguageInvokerThreadMap m_scripts;
  std::shared_ptr<CLanguageInvokerThread> m_lastInvokerThread;
  int m_lastPluginHandle = -1;

  int m_nextId = 0;
  mutable CCriticalSection m_critSection;
};
