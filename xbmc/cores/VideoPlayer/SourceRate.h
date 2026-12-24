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
 * \brief The level that the skin shows while the player buffers, [0, 1]: how far it got to going on
 *
 * Only what the queues hold, which grows until then. The read-ahead of the cache goes up and down
 * meanwhile, from what it held before a jump to nothing and from one place of the file to another,
 * and the circle went with it (#51).
 *
 * \param lowSeconds what the emptier queue got since the buffering began
 * \param highSeconds what the fuller one did (where a stream sends nothing, one full queue is enough)
 * \param toPlay SecondsToPlay()
 * \param queueSeconds the queue time that the player waits for (m_messageQueueTimeSize)
 */
constexpr double Progress(double lowSeconds, double highSeconds, double toPlay, double queueSeconds)
{
  const double low = toPlay > 0 ? lowSeconds / toPlay : 0.0;
  const double high = queueSeconds > 0 ? highSeconds / queueSeconds : 0.0;
  return std::clamp(std::max(low, high), 0.0, 1.0);
}

/*!
 * \brief The seconds that every queue has to get for the video to go on, after a jump or a stall
 *
 * Kodi 20 went on at once where the source sent more than the video took. Since then it waits until
 * a queue is full (4 s, or what the user chose), however fast the source is, and where the tracks lie
 * apart in the file for all that lies between them too (#51). A source several times faster than the
 * video goes on filling the queues while it plays: half of them is enough.
 *
 * A part of what the user chose, because a long queue is chosen for a source that stops now and then.
 * What is not waited for is what is missing when it does: over sources of 0.7 to 12 times the video
 * with stops of up to half the queue, from each moment of them and with up to 6 s held already where
 * the jump goes, half of the queue from 3 times the video on, and all of it up to twice, is the least
 * that never stopped the video where the whole queue did not. With longer stops it did in one of 100
 * at most.
 *
 * \param queueSeconds the queue time that the player waits for (m_messageQueueTimeSize)
 * \param speed how fast the queues fill, in seconds of the video a second (CRefill)
 */
constexpr double SecondsToPlay(double queueSeconds, double speed)
{
  constexpr double PART = 0.5; // of the queue
  constexpr double LEAST = 2.0; // seconds: a queue that the user made that short is waited for whole
  constexpr double ALL_UP_TO = 2.0; // times as fast as the video plays
  constexpr double LEAST_FROM = 3.0;
  const double least = std::max(LEAST, queueSeconds * PART);
  if (least >= queueSeconds)
    return queueSeconds;
  const double spare = std::clamp((speed - ALL_UP_TO) / (LEAST_FROM - ALL_UP_TO), 0.0, 1.0);
  return queueSeconds - spare * (queueSeconds - least);
}

/*!
 * \brief A buffering of the player, as far as it decides when the video goes on
 *
 * How fast the queues fill counts what the video needs of the source, wherever that lies in the file,
 * and the time that the source took to answer. But they fill from the cache as well, at once and
 * whatever the source is, where it holds the place already or a part of what follows it. So what the
 * source itself sent counts too, against what the video takes on average, and the slower of the two
 * is taken.
 */
class CRefill
{
public:
  /*!
   * \brief It begins
   * \param queueSeconds the queue time that the player waits for
   * \param sourceBytes what the source has sent since the file was opened (< 0: not known)
   */
  void Begin(double queueSeconds, int64_t sourceBytes)
  {
    m_queue = m_low = m_high = queueSeconds;
    m_sourceBytes = sourceBytes;
    m_onItsWay = true;
    m_level = 0.0;
  }
  //! The video stopped for want of data: from then on the whole queue is waited for, in this file
  void RanDry() { m_dry = true; }
  /*!
   * \brief Each pass of it
   * \param low what the emptier queue holds (seconds), \param high what the fuller one does
   * \param needed the bytes a second that the video takes on average (0: not known)
   * \param elapsedMs since it began
   * \return whether the video goes on before the queue is full; never where all of it is waited
   *         for, which Kodi's own rule ends (CVideoPlayer::HandlePlaySpeed())
   */
  bool Pass(double low, double high, int64_t sourceBytes, uint32_t needed, int64_t elapsedMs)
  {
    // from the least they held in it: after a jump, until the threads of the players flush their
    // queues, the levels are those of before
    m_low = std::min(m_low, low);
    m_high = std::min(m_high, high);
    // the first that came was on its way before
    if (m_onItsWay && sourceBytes != m_sourceBytes)
    {
      m_onItsWay = false;
      m_sourceBytes = sourceBytes;
    }
    const double gained = low - m_low;
    double speed = 0.0;
    if (!m_dry && elapsedMs > 0 && needed > 0 && sourceBytes >= 0)
    {
      const double sent = static_cast<double>(sourceBytes - m_sourceBytes) / needed;
      speed = std::min(gained, sent) * 1000.0 / static_cast<double>(elapsedMs);
    }
    const double toPlay = SecondsToPlay(m_queue, speed);
    m_level = std::max(m_level, Progress(gained, high - m_high, toPlay, m_queue));
    return toPlay < m_queue && gained >= toPlay;
  }
  //! How far it got to playing on, which the skin shows [0, 1] and does not go back
  double Level() const { return m_level; }

private:
  double m_queue{0.0};
  double m_low{0.0}; // the least that the queues held in it, the emptier and the fuller one
  double m_high{0.0};
  int64_t m_sourceBytes{-1};
  bool m_onItsWay{true};
  bool m_dry{false};
  double m_level{0.0};
};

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
