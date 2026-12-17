/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ServiceBroker.h"
#include "application/Application.h"
#include "messaging/ApplicationMessenger.h"

namespace XBMCAddon
{
class LanguageHook;
}

/*!
 \brief Hades: the frame move guard of the application, held for as long as the object lives by a
 thread that is not the main thread; on the main thread it takes nothing.

 The main thread holds that guard all the time but while it lets the calls of other threads in
 (CApplication::FrameMove()), and it reads and changes the data of the interface with it held: the
 items of the two playlists among them, which the playlist windows show and keep. Another thread
 that holds the guard reads and changes that data while the main thread does not, as the Python API
 does for the controls (XBMCAddonUtils::GuiLock). It waits up to a frame for it, so it is taken for
 short work, and not by a thread that holds the graphics context or anything else the main thread
 waits for.

 A Python thread lets go of its interpreter lock while it waits for the guard and holds it, as
 XBMCAddonUtils::GuiLock does: the main thread takes that lock with the guard held (to stop a
 script, CPythonInvoker::stop() through XBPython::RunWithGil()), so a thread that held the two in
 the other order would stop both threads for good. It is let go here rather than left to the entry
 points of the Python API: the guard is taken deep in what an add-on asks for (the label of a
 window, an entry of a playlist), and not every entry point lets go of the interpreter lock first
 (xbmcaddon.Settings does not).
 */
class CFrameMoveGuardLock
{
public:
  CFrameMoveGuardLock() : CFrameMoveGuardLock(!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
  }

  //! Holds the guard if \p take, on a thread that is not the main thread
  explicit CFrameMoveGuardLock(bool take)
  {
    if (take)
      Lock();
  }

  ~CFrameMoveGuardLock()
  {
    if (m_held)
      Unlock();
  }

  CFrameMoveGuardLock(const CFrameMoveGuardLock&) = delete;
  CFrameMoveGuardLock& operator=(const CFrameMoveGuardLock&) = delete;

  //! Whether this object holds the guard: on a thread that is not the main thread
  bool Held() const { return m_held; }

private:
  void Lock();
  void Unlock();

  bool m_held{false};
  //! the hook of the Python thread that let go of its interpreter lock, if any
  XBMCAddon::LanguageHook* m_languageHook{nullptr};
};

/*!
 \brief Hades: on the main thread, the frame move guard and the graphics context let go for as long
 as the object lives, as CApplication::FrameMove() lets them go once a frame. It is for a wait of
 the main thread for another thread that may itself be waiting for the guard (CFrameMoveGuardLock,
 XBMCAddonUtils::GuiLock): a script that is told to stop (CPythonInvoker::stop()), or a change of a
 setting under way on another thread (the wait of CSettingsBase for a setting's writer). Without it
 that thread got in only once the wait was over: a script that was waiting for the interface when
 it was told to stop got in after the 5 s of its stop, which then raised SystemExit in it, and a
 change of a setting whose callbacks waited for the guard would have waited for the main thread
 while the main thread waited for it.

 Only around the wait itself: the main thread does not change the interface while the object lives,
 as other threads may hold the guard then. On another thread it lets go of nothing, and on the main
 thread only what that thread holds (not the guard after Stop() or StopServiceAddons() let it go).
 */
class CFrameMoveGuardExit
{
public:
  CFrameMoveGuardExit();
  ~CFrameMoveGuardExit();

  CFrameMoveGuardExit(const CFrameMoveGuardExit&) = delete;
  CFrameMoveGuardExit& operator=(const CFrameMoveGuardExit&) = delete;

private:
  bool m_active{false}; //!< made on the main thread
  unsigned int m_gfx{0}; //!< the levels of the graphics context let go
  unsigned int m_guard{0}; //!< the levels of the guard let go
  bool m_wasReleased{false}; //!< CApplication::m_frameMoveGuardReleased before
};
