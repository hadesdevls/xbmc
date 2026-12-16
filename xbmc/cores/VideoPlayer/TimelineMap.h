/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
 *
 * A jump that playback meets for the first time before a part already in the map (one found when the file was
 * opened, TimelineScan.h, or by playback after a seek past this jump) moves the player times of every part after it
 * in the file: they go on from the end of the part before, as playback now plays them (Found()). And the length of
 * the parts is the time between the first and the last timestamps less every jump: the jumps that the scan of the
 * file did not find, and playback did, are summed by FoundGap().
 */
struct Segment
{
  double from; //!< player time of its first packet (DVD time); the first part: -infinity
  double offset; //!< demuxer time = player time + offset (DVD time)
  int64_t bytes; //!< position of the input when it was found (-1: not known)
  double gap =
      0.0; //!< the jump that starts it: its offset less that of the part before it in the file
  bool seeded = false; //!< found when the file was opened (Seed()), not by playback
};

//! within this, a jump found again is the one found before (DVD time: 1 s)
inline constexpr double SAME_JUMP = 1000000.0;

//! Hades: what CTimelineMap::Merge() did
enum class MergeResult
{
  MERGED, //!< the parts of the scan are in the map
  LATER, //!< playback is past a jump of the scan that it has not met: at a seek, which takes its offset from the map
  NEVER, //!< a part found by playback has no place in the file (its bytes are not known)
};

//! Hades: a jump found by the scan of the file (TimelineScan.h) is met in playback on the end of the stream
//! that meets it, which can be later or earlier than that of the stream the scan read; within this, with the
//! same offset, it is the same jump (DVD time: 5 s)
inline constexpr double SAME_JUMP_ANY_STREAM = 5000000.0;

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
   * \brief A jump found: from the player time \p from on, the demuxer time is the player time plus \p offset;
   * \p gap is the jump (the new offset less the one of the part that playback was in)
   * \return the offset to use: the one this jump had when it was found before, or \p offset
   *
   * The parts after a new jump in the file (by the bytes where every part has them, else by the player time) had
   * player times that went on as if it were not there: they move back by its gap, and their offsets grow by as
   * much, so that the player time of each part goes on from the end of the one before, as CheckContinuity() puts
   * it when playback crosses them.
   */
  double Found(double from, double offset, double gap, int64_t bytes)
  {
    for (auto& s : m_segments)
    {
      if (std::isfinite(s.from) && (std::fabs(s.from - from) < SAME_JUMP ||
                                    (std::fabs(s.from - from) < SAME_JUMP_ANY_STREAM &&
                                     std::fabs(s.offset - offset) < SAME_JUMP)))
      {
        if (s.bytes < 0)
          s.bytes = bytes;
        return s.offset;
      }
    }

    const bool byBytes = bytes >= 0 && std::all_of(m_segments.begin(), m_segments.end(),
                                                   [](const Segment& s) { return s.bytes >= 0; });
    for (Segment& s : m_segments)
    {
      if (std::isfinite(s.from) && (byBytes ? s.bytes > bytes : s.from > from))
      {
        s.from -= gap;
        s.offset += gap;
      }
    }
    m_segments.push_back({from, offset, bytes, gap, false});
    std::stable_sort(m_segments.begin(), m_segments.end(),
                     [](const Segment& x, const Segment& y) { return x.from < y.from; });
    return offset;
  }

  /*!
   * \brief Hades: the parts of the file found when it was opened (TimelineScan.h), before playback meets them
   * \param jumps in the order of the file: where each part ends and the next one starts (demuxer times) and
   * the byte where it starts. The player time of a part goes on from the end of the one before, as
   * CheckContinuity() puts it.
   */
  template<typename Jumps>
  void Seed(const Jumps& jumps)
  {
    Reset();
    double offset = 0.0;
    for (const auto& j : jumps)
    {
      const double from = j.end - offset;
      offset += j.first - j.end;
      if (from > m_segments.back().from)
        m_segments.push_back({from, offset, j.bytes, j.first - j.end, true});
    }
  }

  /*!
   * \brief Hades: the parts found by the scan of the file when playback has already put jumps in the map (the scan
   * of an internet source ends in the background, TimelineScan.h)
   * \param jumps as Seed() takes them
   * \param position the byte that playback reads, or -1 at a seek (the offset of the part it goes to comes from
   * the map)
   *
   * A part found by playback whose jump has the same step of the demuxer's times as one of the scan (within the
   * margins of Found()) is that jump, the nearest in the file: it is counted by the scan from now on (FoundGap()).
   * The other jumps of the scan go in as Found() puts a new one: the parts after each one in the file move by its
   * gap. Where one of them lies before \p position, playback is in a part whose offset lacks it (it went there by
   * a seek before the map had it): not now (LATER), at the next seek.
   */
  template<typename Jumps>
  MergeResult Merge(const Jumps& jumps, int64_t position)
  {
    for (const Segment& s : m_segments)
    {
      if (std::isfinite(s.from) && s.bytes < 0)
        return MergeResult::NEVER;
    }
    // each part of playback: the jump of the scan with the same step, the nearest in the file
    std::vector<int> partOf(jumps.size(), -1);
    for (std::size_t i = 0; i < m_segments.size(); ++i)
    {
      const Segment& s = m_segments[i];
      if (!std::isfinite(s.from) || s.seeded)
        continue;
      int nearest = -1;
      for (std::size_t k = 0; k < jumps.size(); ++k)
      {
        const auto& j = jumps[k];
        if (std::fabs(s.from + s.offset - j.first) >= SAME_JUMP_ANY_STREAM ||
            std::fabs(s.gap - (j.first - j.end)) >= SAME_JUMP)
          continue;
        if (nearest < 0 ||
            std::llabs(s.bytes - j.bytes) < std::llabs(s.bytes - jumps[nearest].bytes))
          nearest = static_cast<int>(k);
      }
      if (nearest >= 0 && (partOf[nearest] < 0 || std::llabs(s.bytes - jumps[nearest].bytes) <
                                                      std::llabs(m_segments[partOf[nearest]].bytes -
                                                                 jumps[nearest].bytes)))
        partOf[nearest] = static_cast<int>(i);
    }
    if (position >= 0)
    {
      for (std::size_t k = 0; k < jumps.size(); ++k)
      {
        if (partOf[k] < 0 && jumps[k].bytes <= position)
          return MergeResult::LATER;
      }
    }
    for (const int i : partOf)
    {
      if (i >= 0)
        m_segments[i].seeded = true;
    }
    for (std::size_t k = 0; k < jumps.size(); ++k)
    {
      if (partOf[k] >= 0)
        continue;
      const auto& j = jumps[k];
      const double gap = j.first - j.end;
      // the part before it in the file
      const Segment* before = &m_segments.front();
      for (const Segment& s : m_segments)
      {
        if (s.bytes <= j.bytes && s.bytes >= before->bytes)
          before = &s;
      }
      const double from = j.end - before->offset;
      const double offset = before->offset + gap;
      for (Segment& s : m_segments)
      {
        if (std::isfinite(s.from) && s.bytes > j.bytes)
        {
          s.from -= gap;
          s.offset += gap;
        }
      }
      m_segments.push_back({from, offset, j.bytes, gap, true});
      std::stable_sort(m_segments.begin(), m_segments.end(),
                       [](const Segment& x, const Segment& y) { return x.from < y.from; });
    }
    return MergeResult::MERGED;
  }

  //! the sum of the jumps that playback found and Seed() did not have (DVD time): the length of the parts is the
  //! length from the first and the last timestamps less this, and less the jumps of the scan
  double FoundGap() const
  {
    double gap = 0.0;
    for (const Segment& s : m_segments)
    {
      if (std::isfinite(s.from) && !s.seeded)
        gap += s.gap;
    }
    return gap;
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
