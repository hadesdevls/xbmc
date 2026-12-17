/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStream.h"

#include <cstdint>

#if defined(HAVE_LIBBLURAY)
#include <libbluray/bluray.h>
#endif

/*!
 * \brief Hades (1.3, point 32): a BD-J title that changes while a still holds the playlist before it
 *
 * The Java program of a disc (The X-Files, German retail; CB1 #26, ketchup67) starts another title
 * while the playlist of its intro is held at its last picture, an infinite still. The player closes
 * its demuxer for the new title (NEXTSTREAM_OPEN) and probes a new one; every read gives nothing but
 * the still again, and its ten probes failed within a millisecond: playback ended, back to the
 * menu. And nothing ended the still but a read: the events taken by NextStream() (the new playlist
 * among them) left the input held at the still for good.
 * - A change of what plays ends a still wherever its event is taken (EndsStill()).
 * - With a BD-J title held at a still and nothing to demux, the player does not probe: it waits for
 *   NextStream() to say OPEN, with the still's deadline applied (StillWaitStep()).
 */
namespace KODI::VIDEOPLAYER::BLURAY_STILL
{
#if defined(HAVE_LIBBLURAY)
//! The events that change what plays: a seek, a title, an angle, a playlist or a play item
constexpr bool EndsStill(uint32_t event)
{
  return event == BD_EVENT_SEEK || event == BD_EVENT_TITLE || event == BD_EVENT_ANGLE ||
         event == BD_EVENT_PLAYLIST || event == BD_EVENT_PLAYITEM;
}
#endif

enum class WaitStep
{
  OPEN, //!< the disc plays again: the demuxer is opened
  WAIT, //!< still held: wait (the still's deadline applies), and ask again
  END //!< nothing more to play: playback ends, as it would without the wait
};

//! What the player does while it waits, by what NextStream() says
constexpr WaitStep StillWaitStep(CDVDInputStream::ENextStream next)
{
  return next == CDVDInputStream::NEXTSTREAM_OPEN    ? WaitStep::OPEN
         : next == CDVDInputStream::NEXTSTREAM_RETRY ? WaitStep::WAIT
                                                     : WaitStep::END;
}
} // namespace KODI::VIDEOPLAYER::BLURAY_STILL
