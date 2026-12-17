/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

namespace KODI
{
namespace VIDEOPLAYER
{
namespace TIMELINE_MAP
{

/*!
 * \brief Hades: the map of the discontinuities of a file, between the times of its demuxer and of the player
 *
 * A file whose timestamps jump (a transport stream or program stream made of several recordings or cells, a
 * recording with a broken clock) has them made continuous by CVideoPlayer::CheckContinuity(): from each jump on,
 * every packet has m_offset_pts taken off (UpdateCorrection()), so that the player's time (the clock, the time
 * shown) goes on. The demuxer's time of a packet is its player time plus the offset of its part of the file.
 *
 * A seek in time has the time of the player, and was handed to the demuxer as if it were the demuxer's time; the
 * start that the demuxer gave back, in its time, was then compared with packets in the player's time
 * (CheckPlayerInit()) for an accurate seek, and the packets read after it kept the offset of the part the playback
 * was in before. After a jump, a seek landed elsewhere than asked by the offset, an accurate seek dropped too much or
 * too little, and the time shown after it was wrong by as much.
 *
 * The map keeps each part found: from which player time on (From) the demuxer's time is the player time plus Offset.
 * A seek takes the part that holds its target (the first one before any jump; a target past the last part found, the
 * last one): the demuxer is asked for the target plus its offset, and the start it gives back, less the offset, is
 * the player time the packets are compared with; the packets read from there on take that offset. A jump met again
 * (after a seek back) keeps the offset it had (Found()), so the player times of the parts after it do not move.
 * A part whose demuxer times are also those of another part (a file whose timestamps start again from the same value)
 * is told by its place in the file (Bytes, the position of the input when the jump was found): Locate() says where
 * a part lies, for a check after the seek.
 */
struct Segment
{
  double from; //!< player time of its first packet (DVD time); the first part: -infinity
  double offset; //!< demuxer time = player time + offset (DVD time)
  int64_t bytes; //!< position of the input when it was found (-1: not known)
};

//! within this, a jump found again is the one found before (DVD time: 1 s)
inline constexpr double SAME_JUMP = 1000000.0;

class CTimelineMap
{
public:
  CTimelineMap() { Reset(); }

  //! a new file (or input): one part, without offset
  void Reset()
  {
    m_segments.clear();
    m_segments.push_back({-std::numeric_limits<double>::infinity(), 0.0, 0});
  }

  /*!
   * \brief A jump found: from the player time \p from on, the demuxer time is the player time plus \p offset
   * \return the offset to use: the one this jump had when it was found before, or \p offset
   */
  double Found(double from, double offset, int64_t bytes)
  {
    for (auto& s : m_segments)
    {
      if (std::isfinite(s.from) && std::fabs(s.from - from) < SAME_JUMP)
      {
        if (s.bytes < 0)
          s.bytes = bytes;
        return s.offset;
      }
    }
    auto at = m_segments.begin();
    while (at != m_segments.end() && at->from <= from)
      ++at;
    m_segments.insert(at, {from, offset, bytes});
    return offset;
  }

  //! the part that holds the player time \p t
  const Segment& At(double t) const
  {
    std::size_t i = 0;
    while (i + 1 < m_segments.size() && m_segments[i + 1].from <= t)
      ++i;
    return m_segments[i];
  }

  //! the part whose demuxer times hold \p demuxTime, the first in the file (a chapter's start)
  const Segment& AtDemuxTime(double demuxTime) const
  {
    for (std::size_t i = 0; i < m_segments.size(); ++i)
    {
      const double first = m_segments[i].from + m_segments[i].offset;
      const double end = i + 1 < m_segments.size() ? m_segments[i + 1].from + m_segments[i].offset
                                                   : std::numeric_limits<double>::infinity();
      if ((i == 0 || demuxTime >= first) && demuxTime < end)
        return m_segments[i];
    }
    return m_segments.back();
  }

  //! the bytes of the part that holds the player time \p t: [first, end) (end -1: the end of the file);
  //! nothing where a bound is not known
  std::optional<std::pair<int64_t, int64_t>> Locate(double t) const
  {
    std::size_t i = 0;
    while (i + 1 < m_segments.size() && m_segments[i + 1].from <= t)
      ++i;
    const int64_t first = m_segments[i].bytes;
    const int64_t end = i + 1 < m_segments.size() ? m_segments[i + 1].bytes : -1;
    if (first < 0 || (i + 1 < m_segments.size() && end < 0))
      return std::nullopt;
    return std::make_pair(first, end);
  }

  bool HasJumps() const { return m_segments.size() > 1; }
  std::size_t Parts() const { return m_segments.size(); }
  const std::vector<Segment>& Segments() const { return m_segments; }

private:
  std::vector<Segment> m_segments;
};

} // namespace TIMELINE_MAP
} // namespace VIDEOPLAYER
} // namespace KODI
