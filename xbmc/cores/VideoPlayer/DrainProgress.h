/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace KODI
{
namespace VIDEOPLAYER
{
namespace DRAIN_PROGRESS
{

/*!
 * \brief Hades: a drain of the video decoder counts as data until its last picture has gone out
 *
 * At the end of a stream the player sends VIDEO_DRAIN to the video thread, which drains the
 * decoder for its last pictures and hands them to the renderer (DecoderDrain.h). Two things only
 * looked at the queue of packets:
 * - CVideoPlayerVideo::HasData(), with which the player keeps going at the end of the input "to
 *   allow seekbacks": it said "no data" as soon as the last packet was taken from the queue, while
 *   the decoder still held its last pictures; the player left its loop then, and a seek asked for
 *   during those last pictures ended playback instead;
 * - CVideoPlayerVideo::CloseStream(), which waits for the queue with WaitUntilEmpty(). While that
 *   waits, the queue hands out every message whatever its priority (CDVDMessageQueue::m_drain), so
 *   the video thread answers the wait while a drain is still under way: a drain that stopped with a
 *   picture kept for the renderer (Result::WAITING, the renderer not taking it for the waits of
 *   DecoderDrain.h) went on in the loop of the thread, and the stream was closed under it. That
 *   picture and those the decoder still held (with a Dolby Vision enhancement layer, their pairs)
 *   were never shown.
 *
 * Here a drain asked for (Asked(), when VIDEO_DRAIN is sent) is outstanding until the video thread
 * finds the decoder without a picture and none kept for the renderer (Over()), or lets them go (a
 * flush, a reset, another stream or a new packet). HasData() counts an outstanding drain, and
 * CloseStream() waits for it after the queue, until the renderer is let go (a stop). The wait is
 * bounded: a drain that hands no picture to the renderer for MAX_STALL no longer counts. MAX_STALL
 * is the time DecoderDrain.h offers a picture before it keeps it (four waits of up to 500 ms) and
 * as long again for the renderer to take it. Moved() is called for every picture that goes out and
 * when output may move again (playback resumed).
 */
inline constexpr std::chrono::milliseconds MAX_STALL{4000};
inline constexpr std::chrono::milliseconds STEP{10};

class CDrainProgress
{
public:
  using Clock = std::chrono::steady_clock;

  //! the player asks for a drain (before the message is put in the queue)
  void Asked(Clock::time_point now)
  {
    Moved(now);
    m_asked.fetch_add(1);
  }
  //! a picture went out, or output may move again
  void Moved(Clock::time_point now) { m_moved.store(now.time_since_epoch().count()); }
  //! every drain asked for so far is over: the decoder has no picture left and none is kept, or
  //! they were let go
  void Over() { m_over.store(m_asked.load()); }
  //! a drain asked for is not over (whether it moves or not)
  bool Outstanding() const { return m_asked.load() != m_over.load(); }
  //! a drain asked for is not over and has moved within MAX_STALL
  bool Pending(Clock::time_point now) const
  {
    return Outstanding() && now - Clock::time_point(Clock::duration(m_moved.load())) < MAX_STALL;
  }

private:
  std::atomic<uint64_t> m_asked{0};
  std::atomic<uint64_t> m_over{0};
  std::atomic<Clock::rep> m_moved{0};
};

/*!
 * \brief Waits while a drain is pending, in steps of STEP
 * \param now gives the time
 * \param sleep sleeps for a step
 * \param stop whether the wait is called off
 * \return whether the drain was over (false: it stalled for MAX_STALL, or the wait was called off)
 */
template<typename Now, typename Sleep, typename Stop>
bool WaitWhilePending(const CDrainProgress& progress, Now now, Sleep sleep, Stop stop)
{
  while (progress.Pending(now()))
  {
    if (stop())
      return false;
    sleep(STEP);
  }
  return !progress.Outstanding();
}

} // namespace DRAIN_PROGRESS
} // namespace VIDEOPLAYER
} // namespace KODI
