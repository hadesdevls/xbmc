/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

class CScriptInvocationManager;

class CLanguageInvokerThread : public ILanguageInvoker, protected CThread
{
public:
  CLanguageInvokerThread(std::shared_ptr<ILanguageInvoker> invoker,
                         CScriptInvocationManager* invocationManager,
                         bool reuseable);
  ~CLanguageInvokerThread() override;

  InvokerState GetState() const override;

  std::shared_ptr<ILanguageInvoker> GetInvoker() const { return m_invoker; }

  /*!
   * \brief Take the thread to run the script again, if it waits for that.
   * Nothing else may take it until Execute() or Unreserve() is called.
   * \return true if it was taken.
   */
  bool Reserve(const std::string& script);

  /*! \brief Give back a thread that was taken and not run. */
  void Unreserve();

  /*! \brief Whether the thread waits to run its script again, rather than running it. */
  bool IsIdle() const;

  /*! \brief Whether the thread waits to run the script again, and Reserve() would take it. */
  bool WaitsFor(const std::string& script) const;

  /*! \brief Whether the thread runs its script, and will then wait to run it again. */
  bool IsBusy() const;

  /*! \brief End the thread once it has run its script. */
  virtual void Release();

  /*!
   * \brief Let the thread go instead of keeping it to run its script again: at once if it waits
   * for that, or once it has made the run it makes or was taken for.
   */
  void Retire();

  /*!
   * \brief Wait for the thread to end.
   * \param timeout How long to wait at most.
   * \return True if the thread is not running.
   */
  bool WaitForExit(std::chrono::milliseconds timeout)
  {
    return CThread::Join(timeout) || !CThread::IsRunning();
  }

protected:
  bool execute(const std::string &script, const std::vector<std::string> &arguments) override;
  bool stop(bool wait) override;

  void OnStartup() override;
  void Process() override;
  void OnExit() override;
  void OnException() override;

private:
  bool waitsFor(const std::string& script) const; // with m_mutex held

  std::shared_ptr<ILanguageInvoker> m_invoker;
  CScriptInvocationManager *m_invocationManager;
  std::string m_script;
  std::vector<std::string> m_args;

  CCriticalSection m_stopSection;

  // What follows is changed with m_mutex held, which is never held while the script runs
  mutable std::mutex m_mutex;
  std::condition_variable m_condition;
  bool m_started = false; //!< Create() was called
  bool m_restart = false;
  bool m_reusable = false;
  bool m_idle = false; //!< waits to run the script again
  bool m_reserved = false; //!< taken by Reserve()
};
