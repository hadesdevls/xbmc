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
namespace PENDING_PICTURE
{

/*!
 * \brief Hades: a picture that waits for the renderer goes out before another packet is taken
 *
 * The renderer has no buffer free for a picture when the clock stands for longer than the wait for one
 * (500 ms: a pause, a change of the display's mode, a reset of the display). The video thread then keeps
 * the picture (OUTPUT_AGAIN) and offers it again each time its wait for a message runs out, taking
 * priority messages only. That was remembered for one message: once any had come (the end of the pause, a
 * change of speed, the clock's resync, a question for the thread's state), the next one taken could be a
 * packet, whose picture took the place of the one kept. That one was never shown, nor counted as dropped:
 * the video skipped a picture as it went on.
 *
 * While a picture waits, packets are left in the queue whatever messages come. A flush, a reset or
 * another stream lets the picture go (its buffer is released), and packets are taken again.
 */
struct Take
{
  int priority; //!< the least priority of the message to take: 1 leaves the packets in the queue
  std::chrono::milliseconds timeout;
};

/*!
 * \param waitSync the first picture is out and the clock's message is waited for
 * \param paused GENERAL_PAUSE
 * \param priorityOnly what was last done asks for priority messages only (a packet that the decoder
 *        refused, a picture that the renderer did not take)
 * \param pictureWaits a picture is kept for the renderer
 * \param timeout the wait for a message otherwise
 */
constexpr Take NextMessage(bool waitSync,
                           bool paused,
                           bool priorityOnly,
                           bool pictureWaits,
                           std::chrono::milliseconds timeout)
{
  constexpr std::chrono::milliseconds SOON{1};
  if (priorityOnly)
    return {1, SOON};
  if (waitSync || paused)
    return {1, timeout};
  if (pictureWaits)
    return {1, SOON};
  return {0, timeout};
}

} // namespace PENDING_PICTURE
} // namespace VIDEOPLAYER
} // namespace KODI
