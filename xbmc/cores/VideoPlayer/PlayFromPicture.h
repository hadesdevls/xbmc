/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>

/*!
 * \brief Hades: from fast forward to play, whether the playback goes on from the picture on screen
 *
 * A decoder can only begin at a key frame. From fast forward, Kodi went on at the next one: nothing
 * to wait for, but up to the whole distance between two key frames of the film was skipped, half of
 * it on average (half a second in most discs, five seconds in a file with one every ten). To go on
 * from the picture that was on screen, the file is read from the key frame before it, and the
 * pictures in between are decoded and not shown, which takes their number over the pace of the
 * decoder.
 *
 * It is done where that wait is short: MAX_WAIT_S. On an RTX 4080 SUPER, the first picture after a
 * step to a key frame came to the screen 240 ms after the file was sought (the median of 21 steps),
 * and between 97 and 311 ms for eight of every ten: a wait within that spread is not told from what
 * a step takes already. Where the wait would be longer, or any part of it is not known, the playback
 * goes on at the next key frame, as before.
 *
 * Pure: a host test runs it (own/pausedseek.py).
 */
namespace KODI::VIDEOPLAYER::PLAY_FROM_PICTURE
{
constexpr double MAX_WAIT_S = 0.2;

//! The key frames around the picture, from the index of the file (CDVDDemuxFFmpeg::KeyFramesAround())
struct KeyFrames
{
  double before = -1.0; //!< seconds from the key frame before the picture to the picture
  double after = -1.0; //!< ... and from the picture to the key frame after it (< 0: none known)
  int64_t beforePos = -1; //!< where the file is read from for the one before
  int64_t afterPos = -1; //!< ... and for the one after (-1: none known)
};

//! Whether a place of the file is read from memory (CDVDInputStream::InCache())
enum class Cached
{
  UNKNOWN, //!< not known how the file is read
  NO, //!< the source has to be asked for it again
  YES, //!< in the cache, or the file is on a disk of this machine
};

struct Case
{
  KeyFrames keys;
  double fps = 0.0; //!< pictures a second of the video
  double pace = 0.0; //!< pictures a second that the decoder has given (CPace)
  Cached before = Cached::UNKNOWN; //!< the key frame before the picture
  Cached after = Cached::UNKNOWN; //!< the one after it
  double sourceRate = 0.0; //!< bytes a second that the source has given (0: not known)
};

//! How much longer it takes to go on from the picture than from the next key frame, in seconds
//! (infinity: not known)
inline double Wait(const Case& c)
{
  constexpr double UNKNOWN = std::numeric_limits<double>::infinity();
  if (!(c.keys.before >= 0.0) || !(c.fps > 0.0) || !(c.pace > 0.0))
    return UNKNOWN;
  const double decode = c.keys.before * c.fps / c.pace;
  if (c.before == Cached::YES)
    return decode;
  // A source is asked again: a second or more over the internet. That is only no loss where the next
  // key frame would have to be asked for too, and the bytes in between are waited for.
  if (c.before != Cached::NO || c.after != Cached::NO || !(c.sourceRate > 0.0) ||
      !(c.keys.after >= 0.0) || c.keys.before + c.keys.after <= 0.0 ||
      c.keys.afterPos <= c.keys.beforePos)
    return UNKNOWN;
  const double bytes = static_cast<double>(c.keys.afterPos - c.keys.beforePos) * c.keys.before /
                       (c.keys.before + c.keys.after);
  return decode + bytes / c.sourceRate;
}

/*!
 * \brief The pace of the decoder: the most pictures a second that it has given for a second
 *
 * What it has shown that it does on this machine with this video, never a guess: in fast forward it
 * decodes as many times faster as the speed says, or as fast as it can, and the reading of the file
 * counts in it. The video player's thread counts the pictures; the player's reads the pace.
 */
class CPace
{
public:
  using Clock = std::chrono::steady_clock;

  void Reset()
  {
    m_since = {};
    m_best = 0.0;
  }
  void Picture(Clock::time_point now)
  {
    if (m_since == Clock::time_point{})
    {
      m_since = now;
      m_pictures = 0;
      return;
    }
    ++m_pictures;
    const double window = std::chrono::duration<double>(now - m_since).count();
    if (window < 1.0)
      return;
    m_best = std::max(m_best.load(), m_pictures / window);
    m_since = now;
    m_pictures = 0;
  }
  double Best() const { return m_best; }

private:
  Clock::time_point m_since{};
  int m_pictures = 0;
  std::atomic<double> m_best{0.0};
};
} // namespace KODI::VIDEOPLAYER::PLAY_FROM_PICTURE
