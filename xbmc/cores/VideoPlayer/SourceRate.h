/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>

/*!
 * \brief Hades: what the source of a cached input (CFileCache: a network share, HTTP) sends while
 *        the player buffers, and what the skin shows of that buffering
 *
 * After a seek the player buffers (CACHESTATE_FULL) until what the cache and its queues hold lasts
 * longer than its queue time (HandlePlaySpeed(): CacheInfo::time). The skin shows that buffering
 * with Player.CacheLevel, which was the read-ahead level of the cache alone (the bytes ahead of the
 * reader over the 1.5 GiB that a cache of 2 GiB keeps ahead). While a slow source sends, the
 * demuxer takes every byte as it comes: that level stays at 0, Estuary shows its ring only above 0,
 * and the picture stood still with nothing on it. A laptop that played a 3D film of 3840x2160 at 48
 * frames a second over Wi-Fi from a network share waited 14.7 s so after a seek of 30 minutes, then
 * played at a third of its speed: its source sent less than the film takes.
 *
 * So, while the player buffers, the level is how far it got to playing on (Progress()), and what
 * the source sends is measured from the first pass of the buffering to its end: kodi.log says it
 * once the buffering ends, and where the source sent less than the video takes on average (its
 * length over its duration) for TELL_AFTER_MS, the user is told once a file that the source is
 * slower than the video.
 *
 * What the source sent is what the cache took from it (XFILE::SCacheStatus::sourceBytes), with how
 * long the cache waited for the source's reads and seeks meanwhile and how many seeks of the source
 * there were. 1.2.2 measured it from where the input was and what the cache held ahead of it, which
 * a seek or a demuxer that reads far apart in the file turns into the length of the jump: an MP4
 * whose index is at its end gave 50998.7 MB in 4 s. The source is what the player waits for only
 * where the cache waited for it most of the time (SourceLimited()). The log separates source
 * seeks requested by the reader from those made by the cache to refill its zones. Neither number
 * counts the user's jumps through the video.
 */
namespace SOURCE_RATE
{

//! Megabits a second of `bytes` in `ms` milliseconds (0 without a time)
constexpr double Mbits(int64_t bytes, int64_t ms)
{
  return ms > 0 ? static_cast<double>(bytes) * 8.0 / (static_cast<double>(ms) * 1000.0) : 0.0;
}

/*!
 * \brief The level that the skin shows while the player buffers, [0, 1]
 * \param level the read-ahead level of the cache (CacheInfo::level; -1 where Kodi found the source
 *        too slow once the cache was full)
 * \param time the seconds that the cache and the queues hold (CacheInfo::time)
 * \param queueSeconds the queue time that the player waits for (m_messageQueueTimeSize)
 */
constexpr double Progress(double level, double time, double queueSeconds)
{
  const double toPlay = queueSeconds > 0 ? time / queueSeconds : 0.0;
  return std::clamp(std::max(level, toPlay), 0.0, 1.0);
}

//! A buffering that lasts this long, with a source slower than the video, is told to the user
constexpr int64_t TELL_AFTER_MS = 3000;

/*!
 * \brief Whether the source is what a buffering waited for: the cache waited for its reads and
 *        seeks 80 % of the time or more (sourceWaitMs; < 0: not known, taken as yes)
 */
constexpr bool SourceLimited(int64_t elapsedMs, int64_t sourceWaitMs)
{
  return sourceWaitMs < 0 || sourceWaitMs * 10 >= elapsedMs * 8;
}

/*!
 * \brief The source sent less than the video takes, over a buffering long enough to tell it
 * \param elapsedMs since the first pass of the buffering
 * \param bytes what came from the source meanwhile (< 0: not known)
 * \param neededBytesPerSecond what the video takes on average (its length over its duration)
 */
constexpr bool Slower(int64_t elapsedMs, int64_t bytes, uint32_t neededBytesPerSecond)
{
  return elapsedMs >= TELL_AFTER_MS && neededBytesPerSecond > 0 && bytes >= 0 &&
         bytes * 1000 < static_cast<int64_t>(neededBytesPerSecond) * elapsedMs;
}

} // namespace SOURCE_RATE
