/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>

namespace KODI
{
namespace VIDEOPLAYER
{
namespace EOF_PRESENTATION
{

/*!
 * \brief Hades: the last pictures of a file are shown before the player ends
 *
 * At the end of a file the player closes its streams (CVideoPlayer::OnExit()): the video one once
 * its thread has drained the decoder and handed the last pictures to the render manager, which
 * keeps them in its queue until the clock reaches their times. Then the player stopped taking part
 * in the render loop and flushed the render manager: what was still queued, the last pictures of
 * the file, up to the depth of the queue and the latency of the display, was never shown. With the
 * sound longer than the picture, the wait for the sound to end showed them; a file without sound,
 * or whose picture outlasts its sound, lost them. (CroqueMr's build waits for them in the loop of
 * the player, commit 2da20195f1 of CroqueMr/xbmc; there the last pictures that the video thread
 * still hands over after the loop are not waited for.)
 *
 * Here, at the end of a file that played to its end (not a stop), once the video stream is closed,
 * the player waits while the queue holds pictures, for at most MAX_WAIT: a render loop that does
 * not present (the clock stopped, no display) does not hold the end of playback up.
 */
inline constexpr std::chrono::milliseconds MAX_WAIT{2000};
inline constexpr std::chrono::milliseconds STEP{10};

//! Whether the player waits for the queue of the render manager at the end of the file
//! \param ended the file played to its end (not a stop, an error or another file asked for)
//! \param video the file has a video stream
//! \param queued pictures in the queue of the render manager, not shown yet
//! \param waited how long it has waited for them
constexpr bool Waits(bool ended, bool video, int queued, std::chrono::milliseconds waited)
{
  return ended && video && queued > 0 && waited < MAX_WAIT;
}

} // namespace EOF_PRESENTATION
} // namespace VIDEOPLAYER
} // namespace KODI
