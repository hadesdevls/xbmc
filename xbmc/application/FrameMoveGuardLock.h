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
 */
class CFrameMoveGuardLock
{
public:
  CFrameMoveGuardLock() : m_held(!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    if (m_held)
      g_application.LockFrameMoveGuard();
  }

  ~CFrameMoveGuardLock()
  {
    if (m_held)
      g_application.UnlockFrameMoveGuard();
  }

  CFrameMoveGuardLock(const CFrameMoveGuardLock&) = delete;
  CFrameMoveGuardLock& operator=(const CFrameMoveGuardLock&) = delete;

  //! Whether this object holds the guard: on a thread that is not the main thread
  bool Held() const { return m_held; }

private:
  const bool m_held;
};
