/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/FrameMoveGuardLock.h"
#include "guilib/guiinfo/GUIInfoValue.h"

namespace KODI::GUILIB::GUIINFO
{
/*!
 * \brief What an info holds while it reads the windows, the dialogs and the controls of the
 * interface (also the focused item of a container, for an info of a list item that is not given its
 * item), or the display (the graphics context, the window system): on a thread other than the
 * application's (CGUIInfoThread), the application's frame move guard (CFrameMoveGuardLock), which
 * the application's thread holds while it changes them, with the interpreter lock of a Python
 * thread let go meanwhile. On the application's thread it takes nothing and costs a test of the
 * thread.
 *
 * Without it, another thread (an add-on's xbmc.getInfoLabel(), JSON-RPC, the condition of a setting
 * or of a library node) read them while the application's thread changed them: the lists of a
 * window manager, a control's state, and a window that the application deletes (a skin loaded
 * again). It waits up to a frame for the guard (CApplication::FrameMove() lets other threads in once
 * a frame), as xbmc.getCondVisibility() always has, and it is never taken by a thread that holds the
 * graphics context or anything else the application's thread waits for with the guard held.
 */
class CGUIInfoWindowsLock
{
public:
  //! Whether the calling thread takes the guard: one other than the application's, once marked
  static bool Needed() { return !CGUIInfoThread::MayChange(); }

  CGUIInfoWindowsLock() : m_guard(Needed()) {}

  //! Holds the guard only if \p windows: whether the info reads the windows this time (an info of a
  //! list item reads them to find the focused item when it is not given one)
  explicit CGUIInfoWindowsLock(bool windows) : m_guard(windows && Needed()) {}

  CGUIInfoWindowsLock(const CGUIInfoWindowsLock&) = delete;
  CGUIInfoWindowsLock& operator=(const CGUIInfoWindowsLock&) = delete;

private:
  const CFrameMoveGuardLock m_guard;
};
} // namespace KODI::GUILIB::GUIINFO
