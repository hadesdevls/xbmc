/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LanguageInvokerThread.h"

#include "ScriptInvocationManager.h"

#include <utility>

CLanguageInvokerThread::CLanguageInvokerThread(std::shared_ptr<ILanguageInvoker> invoker,
                                               CScriptInvocationManager* invocationManager,
                                               bool reuseable)
  : ILanguageInvoker(NULL),
    CThread("LanguageInvoker"),
    m_invoker(std::move(invoker)),
    m_invocationManager(invocationManager),
    m_reusable(reuseable)
{ }

CLanguageInvokerThread::~CLanguageInvokerThread()
{
  Stop(true);
}

InvokerState CLanguageInvokerThread::GetState() const
{
  if (m_invoker == NULL)
    return InvokerStateFailed;

  return m_invoker->GetState();
}

void CLanguageInvokerThread::Release()
{
  {
    // with the lock, so that the thread can't miss it between its check and its wait
    std::unique_lock lock(m_mutex);
    m_bStop = true;
  }
  m_condition.notify_one();
}

void CLanguageInvokerThread::Retire()
{
  {
    std::unique_lock lock(m_mutex);
    m_reusable = false;
    if (!m_idle || m_reserved)
      return;
    m_bStop = true;
  }
  m_condition.notify_one();
}

bool CLanguageInvokerThread::Reserve(const std::string& script)
{
  std::unique_lock lock(m_mutex);
  if (!waitsFor(script))
    return false;

  m_reserved = true;
  return true;
}

bool CLanguageInvokerThread::WaitsFor(const std::string& script) const
{
  std::unique_lock lock(m_mutex);
  return waitsFor(script);
}

bool CLanguageInvokerThread::waitsFor(const std::string& script) const
{
  return !m_bStop && m_reusable && m_idle && !m_reserved && m_script == script;
}

bool CLanguageInvokerThread::IsBusy() const
{
  std::unique_lock lock(m_mutex);
  return m_started && !m_idle && !m_reserved && !m_bStop && m_reusable;
}

void CLanguageInvokerThread::Unreserve()
{
  std::unique_lock lock(m_mutex);
  m_reserved = false;
}

bool CLanguageInvokerThread::IsIdle() const
{
  std::unique_lock lock(m_mutex);
  return m_idle && !m_reserved;
}

bool CLanguageInvokerThread::execute(const std::string &script, const std::vector<std::string> &arguments)
{
  if (m_invoker == NULL || script.empty())
    return false;

  std::unique_lock lock(m_mutex);
  if (m_started)
  {
    // only a thread that waits, and was taken for it, runs a script again
    if (!m_reserved || m_bStop)
      return false;

    m_reserved = false;
    m_idle = false;
    m_script = script;
    m_args = arguments;
    m_restart = true;
    lock.unlock();
    m_condition.notify_one();
    return true;
  }

  m_started = true;
  m_script = script;
  m_args = arguments;
  lock.unlock();
  Create();

  return true;
}

bool CLanguageInvokerThread::stop(bool wait)
{
  if (m_invoker == NULL)
    return false;

  // One at a time, as the invoker tells only one of them that the script has ended, and the one
  // that waits for the thread ends with it. The thread that is stopped doesn't need this lock.
  std::unique_lock lock(m_stopSection);

  if (!CThread::IsRunning())
    return false;

  Release();

  bool result = true;
  if (m_invoker->GetState() < InvokerStateExecutionDone)
  {
    // stop the language-specific invoker
    result = m_invoker->Stop(wait);
  }
  // stop the thread
  CThread::StopThread(wait);

  return result;
}

void CLanguageInvokerThread::OnStartup()
{
  if (m_invoker == NULL)
    return;

  m_invoker->SetId(GetId());
  if (m_addon != NULL)
    m_invoker->SetAddon(m_addon);
}

void CLanguageInvokerThread::Process()
{
  if (m_invoker == NULL)
    return;

  std::unique_lock lock(m_mutex);
  while (true)
  {
    m_restart = false;
    const std::string script{m_script};
    const std::vector<std::string> arguments{m_args};

    // without the lock, so that what it guards can be asked while the script runs
    lock.unlock();
    m_invoker->Execute(script, arguments);
    lock.lock();

    if (m_invoker->GetState() != InvokerStateScriptDone)
      m_reusable = false;

    if (!m_reusable || m_bStop)
      break;

    m_idle = true;
    m_condition.wait(lock, [this] { return m_bStop || m_restart; });
    if (!m_restart)
      break;
  }
  m_idle = false;
}

void CLanguageInvokerThread::OnExit()
{
  if (m_invoker == NULL)
    return;

  m_invoker->onExecutionDone();
  m_invocationManager->OnExecutionDone(GetId());
}

void CLanguageInvokerThread::OnException()
{
  if (m_invoker == NULL)
    return;

  m_invoker->onExecutionFailed();
  m_invocationManager->OnExecutionDone(GetId());
}
