/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/XBMC_events.h"

#include <deque>

/*!
 * \brief Whether a motion of the mouse in the queue of the events of the interface can be left
 * for the one that follows it
 *
 * A mouse reports its motion up to 1000 times a second and more, and every report was an event
 * that the thread of the interface handled on its own: a mouse move action through the window
 * manager (the controls under the pointer looked up), and, over a window of an add-on, a call
 * into the add-on's Python (WindowXML::OnAction() posts one for every action). A frame of the
 * interface took 8 to 16 of them at 120 or 60 Hz, more after a frame that took long. A motion
 * says where the pointer is, not how far it went, so of motions that follow one another in the
 * queue only the last one is handled; nothing else is left out (a button, the wheel or a key
 * between two motions keeps both, in their order), and how far the pointer went from the motion
 * handled before (a drag) is the same.
 */
inline bool IsMotionFollowedByMotion(const XBMC_Event& event, const std::deque<XBMC_Event>& queue)
{
  return event.type == XBMC_MOUSEMOTION && !queue.empty() &&
         queue.front().type == XBMC_MOUSEMOTION;
}
