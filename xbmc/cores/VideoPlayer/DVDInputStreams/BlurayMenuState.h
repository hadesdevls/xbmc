/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: whether the keys of the remote go to the disc (a menu of it is on screen) or to the player
// (seeking, the arrows, the player information).

namespace KODI::BLURAYMENU
{

/*!
 * \param bdjTitle the title that plays is a BD-J (Java) title
 * \param menuEvent the disc said that its menu is open (BD_EVENT_MENU 1, or the HDMV top menu title)
 * \param planeShows the graphics plane (IG: the menus of HDMV, the graphics of a BD-J title) shows
 *        something (CDVDInputStreamBluray::OverlayFlush())
 *
 * libbluray raises BD_EVENT_MENU 1 for a BD-J title when the title opens its graphics plane, and 0
 * only when it closes it (bluray.c, _bdj_osd_cb()); many discs open it at their start and keep it
 * open, fully transparent, through the film, which then took every key. For a BD-J title the event
 * says that the plane is open, not that a menu shows: what the plane shows does (its menu, a pop-up
 * menu). An HDMV disc tells its menus itself, as before.
 */
constexpr bool DiscTakesKeys(bool bdjTitle, bool menuEvent, bool planeShows)
{
  return bdjTitle ? planeShows : (menuEvent || planeShows);
}

} // namespace KODI::BLURAYMENU
