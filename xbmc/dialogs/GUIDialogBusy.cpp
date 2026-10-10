/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogBusy.h"

#include "ServiceBroker.h"
#include "application/FrameMoveGuardLock.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "threads/IRunnable.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

class CBusyWaiter : public CThread
{
  std::shared_ptr<CEvent> m_done;
  IRunnable *m_runnable;
public:
  explicit CBusyWaiter(IRunnable *runnable) :
  CThread(runnable, "waiting"), m_done(new CEvent()),  m_runnable(runnable) { }

  ~CBusyWaiter() override { StopThread(); }

  bool Wait(unsigned int displaytime, bool allowCancel)
  {
    std::shared_ptr<CEvent> e_done(m_done);

    Create();
    auto start = std::chrono::steady_clock::now();
    if (!CGUIDialogBusy::WaitOnEvent(*e_done, displaytime, allowCancel))
    {
      m_runnable->Cancel();

      auto end = std::chrono::steady_clock::now();
      auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

      unsigned int remaining =
          (duration.count() >= displaytime) ? 0 : displaytime - duration.count();
      CGUIDialogBusy::WaitOnEvent(*e_done, remaining, false);
      return false;
    }
    return true;
  }

  // 'this' is actually deleted from the thread where it's on the stack
  void Process() override
  {
    std::shared_ptr<CEvent> e_done(m_done);

    CThread::Process();
    (*e_done).Set();
  }

};

bool CGUIDialogBusy::Wait(IRunnable *runnable, unsigned int displaytime, bool allowCancel)
{
  if (!runnable)
    return false;
  CBusyWaiter waiter(runnable);
  if (!waiter.Wait(displaytime, allowCancel))
  {
    return false;
  }
  return true;
}

bool CGUIDialogBusy::WaitOnEvent(CEvent& event,
                                 unsigned int displaytime /* = 100 */,
                                 bool allowCancel /* = true */)
{
  return DoWaitOnEvent(event, displaytime, allowCancel, {}) == WaitResult::COMPLETED;
}

CGUIDialogBusy::WaitResult CGUIDialogBusy::WaitOnEventFor(CEvent& event,
                                                          std::chrono::milliseconds timeout,
                                                          unsigned int displaytime /* = 100 */,
                                                          bool allowCancel /* = true */)
{
  return DoWaitOnEvent(event, displaytime, allowCancel, timeout);
}

CGUIDialogBusy::WaitResult CGUIDialogBusy::DoWaitOnEvent(
    CEvent& event,
    unsigned int displaytime,
    bool allowCancel,
    std::optional<std::chrono::milliseconds> timeout)
{
  XbmcThreads::EndTime<> deadline;
  if (timeout)
    deadline.Set(*timeout);

  const auto initialWait{timeout ? std::min(std::chrono::milliseconds(displaytime), *timeout)
                                 : std::chrono::milliseconds(displaytime)};

  bool cancelled = false;
  bool timedout = false;
  bool done;
  {
    // Until the dialog shows, the application's thread lets the other threads into the interface
    // while it waits, as its frames do once it shows (ProcessRenderLoop()): the event may be set
    // by a thread that needs the interface first, such as a script that reads a window's label.
    const CFrameMoveGuardExit letOthersIn;
    done = event.Wait(initialWait);
  }
  if (!done)
  {
    // Nothing below can change the answer once the deadline has passed, and the dialog is not
    // worth looking up to abandon it.
    if (timeout && deadline.IsTimePast())
      return WaitResult::TIMED_OUT;

    auto* dialog = static_cast<CGUIDialogBusy*>(
        CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_DIALOG_BUSY));
    if (dialog)
    {
      const uint32_t level = ++dialog->m_waiters;
      if (level == 1)
      {
        dialog->Open();
      }

      while (!event.Wait(1ms))
      {
        if (level == dialog->m_waiters)
          dialog->ProcessRenderLoop(false);
        if (allowCancel && dialog->m_cancelled)
        {
          cancelled = true;
          break;
        }
        if (timeout && deadline.IsTimePast())
        {
          timedout = true;
          break;
        }
      }

      if (--dialog->m_waiters == 0)
      {
        dialog->Close(true); // Force close.
        dialog->ProcessRenderLoop(false); // Force repaint.
      }
    }
    else if (timeout)
    {
      const CFrameMoveGuardExit letOthersIn;
      timedout = !event.Wait(deadline.GetTimeLeft());
    }
  }
  if (cancelled)
    return WaitResult::CANCELLED;
  return timedout ? WaitResult::TIMED_OUT : WaitResult::COMPLETED;
}

namespace
{
//! Hades: the work of one WaitDetached(), shared by its thread and the waiting thread, and freed by
//! the last of them
struct DetachedWork
{
  std::function<void(const std::atomic<bool>&)> work;
  std::atomic<bool> stop{false};
  CEvent done{true}; // manual reset
};

//! Hades: how many threads of WaitDetached() have not ended. Never freed, so that a thread that
//! outlives FinishDetached() does not touch a freed object when it ends.
struct DetachedThreads
{
  std::mutex lock;
  std::condition_variable ended;
  int running = 0;
};

DetachedThreads& Detached()
{
  static auto* threads = new DetachedThreads;
  return *threads;
}
} // namespace

bool CGUIDialogBusy::WaitDetached(std::function<void(const std::atomic<bool>& stop)> work,
                                  unsigned int displaytime,
                                  bool allowCancel)
{
  auto state = std::make_shared<DetachedWork>();
  state->work = std::move(work);
  DetachedThreads& threads = Detached();
  {
    std::lock_guard lock(threads.lock);
    threads.running++;
  }
  try
  {
    std::thread(
        [state]
        {
          state->work(state->stop);
          // what the work holds is freed before it counts as ended: on this thread, for a work
          // that the waiting thread left
          state->work = nullptr;
          state->done.Set();
          DetachedThreads& ending = Detached();
          {
            std::lock_guard lock(ending.lock);
            ending.running--;
          }
          ending.ended.notify_all();
        })
        .detach();
  }
  catch (const std::system_error& error)
  {
    {
      std::lock_guard lock(threads.lock);
      threads.running--;
    }
    CLog::Log(LOGWARNING, "CGUIDialogBusy::{} - no thread for the work ({}): it runs here",
              __FUNCTION__, error.what());
    state->work(state->stop);
    return true;
  }

  if (!WaitOnEvent(state->done, displaytime, allowCancel))
  {
    state->stop = true;
    return false;
  }
  // without the busy dialog (no interface), WaitOnEvent() returns after displaytime
  state->done.Wait();
  return true;
}

void CGUIDialogBusy::FinishDetached()
{
  DetachedThreads& threads = Detached();
  std::unique_lock lock(threads.lock);
  if (threads.running == 0)
    return;

  // a call to a server that does not answer returns at the timeout of its client (SMB, NFS)
  int64_t timeout = 30;
  if (const auto component = CServiceBroker::GetSettingsComponent(); component)
  {
    const auto advanced = component->GetAdvancedSettings();
    if (advanced)
      timeout = std::max<int64_t>(advanced->m_sambaclienttimeout,
                                  static_cast<int64_t>(advanced->m_nfsTimeout));
  }
  const std::chrono::seconds limit(timeout + 2);
  CLog::Log(LOGINFO,
            "CGUIDialogBusy::{} - {} work(s) of a cancelled wait still running: waited for (at "
            "most {} s)",
            __FUNCTION__, threads.running, limit.count());
  const auto start = std::chrono::steady_clock::now();
  if (threads.ended.wait_for(lock, limit, [&threads] { return threads.running == 0; }))
    CLog::Log(LOGINFO, "CGUIDialogBusy::{} - ended in {} ms", __FUNCTION__,
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count());
  else
    CLog::Log(LOGWARNING, "CGUIDialogBusy::{} - {} work(s) did not end within {} s: left",
              __FUNCTION__, threads.running, limit.count());
}

CGUIDialogBusy::CGUIDialogBusy(void)
  : CGUIDialog(WINDOW_DIALOG_BUSY, "DialogBusy.xml", DialogModalityType::MODAL)
{
  m_loadType = LOAD_ON_GUI_INIT;
}

CGUIDialogBusy::~CGUIDialogBusy(void) = default;

void CGUIDialogBusy::Open_Internal(bool bProcessRenderLoop,
                                   const std::string& param,
                                   const std::atomic<bool>* abandoned)
{
  m_bLastVisible = true;
  m_cancelled = false;

  CGUIDialog::Open_Internal(false, param, abandoned);
}

void CGUIDialogBusy::DoProcess(unsigned int currentTime, CDirtyRegionList &dirtyregions)
{
  bool visible = CServiceBroker::GetGUI()->GetWindowManager().IsModalDialogTopmost(WINDOW_DIALOG_BUSY);
  if(!visible && m_bLastVisible)
    dirtyregions.emplace_back(m_renderRegion);
  m_bLastVisible = visible;

  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogBusy::Render()
{
  if(!m_bLastVisible)
    return;
  CGUIDialog::Render();
}

bool CGUIDialogBusy::OnBack(int actionID)
{
  m_cancelled = true;
  return true;
}
