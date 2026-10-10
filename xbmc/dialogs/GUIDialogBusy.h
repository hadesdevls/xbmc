/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

class IRunnable;
class CEvent;

class CGUIDialogBusy : private CGUIDialog
{
  friend class CGUIWindowManager;

public:
  /*! \brief Wait for a runnable to execute off-thread.
   Creates a thread to run the given runnable, and while waiting
   it displays the busy dialog.
   \param runnable the IRunnable to run.
   \param displaytime the time in ms to wait prior to showing the busy dialog (defaults to 100ms)
   \param allowCancel whether the user can cancel the wait, defaults to true.
   \return true if the runnable completes, false if the user cancels early.
   */
  static bool Wait(IRunnable *runnable, unsigned int displaytime, bool allowCancel);

  /*! \brief Wait on an event while displaying the busy dialog.
   Throws up the busy dialog after the given time.
   \param event the CEvent to wait on.
   \param displaytime the time in ms to wait prior to showing the busy dialog (defaults to 100ms)
   \param allowCancel whether the user can cancel the wait, defaults to true.
   \return true if the event completed, false if cancelled.
   */
  static bool WaitOnEvent(CEvent& event, unsigned int displaytime = 100, bool allowCancel = true);

  //! \brief How a wait on an event ended.
  enum class WaitResult
  {
    COMPLETED, //!< the event was set
    CANCELLED, //!< the user cancelled the wait
    TIMED_OUT, //!< the timeout passed first
  };

  /*! \brief Wait on an event for at most \p timeout, displaying the busy dialog as WaitOnEvent
   does.
   \param event the CEvent to wait on.
   \param timeout how long to wait for the event.
   \param displaytime the time in ms to wait prior to showing the busy dialog (defaults to 100ms)
   \param allowCancel whether the user can cancel the wait, defaults to true.
   \return how the wait ended.
   */
  static WaitResult WaitOnEventFor(CEvent& event,
                                   std::chrono::milliseconds timeout,
                                   unsigned int displaytime = 100,
                                   bool allowCancel = true);

  /*! \brief Hades: run work on a thread of its own while the calling thread waits as
   WaitOnEvent() does (the interface drawn and taking input, the busy dialog after displaytime ms).
   Unlike Wait(), whose thread is waited for after a cancel too (with the interface stopped until
   the work returns), a cancelled wait does not wait for the work: it is left to end on its
   thread, stop is set for work that can end early, and what it makes is not used. So the work
   owns all it uses (captured by value or by a shared_ptr), never the caller's stack. Without a
   thread for it, the work runs on the calling thread.
   \param work what is run; stop becomes true when the wait is cancelled
   \param displaytime the time in ms to wait prior to showing the busy dialog
   \param allowCancel whether the user can cancel the wait
   \return true if the work ended, false if the user cancelled the wait
   */
  static bool WaitDetached(std::function<void(const std::atomic<bool>& stop)> work,
                           unsigned int displaytime,
                           bool allowCancel);

  /*! \brief Hades: Kodi is closing: wait for the work that WaitDetached() left running (a cancelled
   wait), at most the timeout of the SMB and NFS clients and 2 s, before those clients go away
   (CApplication::Stop()).
   */
  static void FinishDetached();

private:
  static WaitResult DoWaitOnEvent(CEvent& event,
                                  unsigned int displaytime,
                                  bool allowCancel,
                                  std::optional<std::chrono::milliseconds> timeout);

  CGUIDialogBusy();
  ~CGUIDialogBusy() override;

  void Open_Internal(bool bProcessRenderLoop,
                     const std::string& param = "",
                     const std::atomic<bool>* abandoned = nullptr) override;
  bool OnBack(int actionID) override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void Render() override;

  bool m_bLastVisible{false};
  bool m_cancelled{false};
  uint32_t m_waiters{0};
};
