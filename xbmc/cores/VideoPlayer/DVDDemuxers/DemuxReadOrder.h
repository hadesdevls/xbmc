/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace KODI::VIDEOPLAYER
{
/*!
 * \brief (Hades) The order in which CDemuxMultiSource reads its demuxers: a video's and those of
 * the audio files beside it (CUtil::ScanForExternalAudio())
 *
 * The demuxer read is the one furthest behind, by the time of the last packet it gave (its dts, or
 * its pts without one), and of two as far behind, the one that waited longer. That was Kodi's rule;
 * what changes is what a read that brings no time does:
 *  - a packet with data and neither time belongs with the packet before it: the demuxer keeps its
 *    place. Kodi took DVD_NOPTS_VALUE (about 1.8e19) for its time, and that demuxer was read again
 *    only once every other one had ended, or after a seek: its stream ran dry meanwhile;
 *  - a read with no data (an empty packet: a read that timed out, a packet of a stream that is not
 *    played, a change of the streams) or no packet before the end of its input: the demuxer waits
 *    one turn, behind the demuxer after it. Kodi put a demuxer that gave no packet at -1, before
 *    every other one, so that no other one was read while it failed; and one that gave an empty
 *    packet at DVD_NOPTS_VALUE, as above;
 *  - within one read every demuxer is tried at most once, until one gives a packet, and a demuxer
 *    at its end leaves the order: the read gives nothing only when none had a packet. Kodi gave
 *    nothing as soon as one demuxer had nothing, and VideoPlayer waited 100 ms before it read again
 *    (CInputStreamMultiSource::NextStream(), NEXTSTREAM_RETRY);
 *  - a demuxer whose time is not known (none read yet, or a seek that gave no start) is read before
 *    the others, in the order they came.
 *
 * \tparam Demuxer what names a demuxer (CDemuxMultiSource: a shared_ptr of it)
 */
template<typename Demuxer>
class CDemuxReadOrder
{
public:
  void Clear() { m_entries.clear(); }
  bool Empty() const { return m_entries.empty(); }
  std::size_t Size() const { return m_entries.size(); }

  //! A demuxer to read from a time: DVD_NOPTS_VALUE when it is not known (before any read)
  void Add(const Demuxer& demuxer, double time)
  {
    const double at = time != DVD_NOPTS_VALUE ? time : NOT_KNOWN;
    m_entries.push_back({demuxer, at, at, ++m_turns, 0});
  }

  /*!
   * \brief Read the demuxers in this order until one gives a packet, each at most once
   * \param read reads a demuxer: its packet (dts, pts and iSize, as DemuxPacket), or nullptr
   * \param atEnd whether a demuxer that gave no packet is at the end of its input
   * \return the packet, or nullptr when none gave one
   */
  template<typename ReadFn, typename AtEndFn>
  auto Read(ReadFn&& read, AtEndFn&& atEnd) -> decltype(read(std::declval<const Demuxer&>()))
  {
    const uint64_t call = ++m_calls;
    for (std::size_t i = Front(call, NONE); i != NONE; i = Front(call, NONE))
    {
      m_entries[i].call = call;
      const Demuxer demuxer = m_entries[i].demuxer;
      auto packet = read(demuxer);
      if (packet)
      {
        if (packet->dts != DVD_NOPTS_VALUE)
          Place(i, packet->dts);
        else if (packet->pts != DVD_NOPTS_VALUE)
          Place(i, packet->pts);
        else if (packet->iSize > 0)
          Place(i, m_entries[i].last);
        else
          Wait(i);
        return packet;
      }
      if (atEnd(demuxer))
        m_entries.erase(m_entries.begin() + static_cast<std::ptrdiff_t>(i));
      else
        Wait(i);
    }
    return {};
  }

private:
  static constexpr std::size_t NONE = std::numeric_limits<std::size_t>::max();
  static constexpr double NOT_KNOWN = std::numeric_limits<double>::lowest();

  struct SEntry
  {
    Demuxer demuxer;
    double time; //!< its place in the order
    double last; //!< the time of the last packet it gave (NOT_KNOWN: none yet)
    uint64_t turn; //!< of two at the same time, the lower is read first
    uint64_t call; //!< the read in which it was tried last
  };

  //! the first in the order, of those not tried in the read given (0: any) other than the one given
  std::size_t Front(uint64_t call, std::size_t other) const
  {
    std::size_t front = NONE;
    for (std::size_t i = 0; i < m_entries.size(); ++i)
    {
      if (i == other || (call != 0 && m_entries[i].call == call))
        continue;
      if (front == NONE || m_entries[i].time < m_entries[front].time ||
          (m_entries[i].time == m_entries[front].time && m_entries[i].turn < m_entries[front].turn))
        front = i;
    }
    return front;
  }

  void Place(std::size_t i, double time)
  {
    m_entries[i].time = time;
    m_entries[i].last = time;
    m_entries[i].turn = ++m_turns;
  }

  //! behind the demuxer after it in the order: at its time where that is later, and after it
  void Wait(std::size_t i)
  {
    const std::size_t next = Front(0, i);
    if (next != NONE && m_entries[next].time > m_entries[i].time)
      m_entries[i].time = m_entries[next].time;
    m_entries[i].turn = ++m_turns;
  }

  std::vector<SEntry> m_entries;
  uint64_t m_turns = 0;
  uint64_t m_calls = 0;
};
} // namespace KODI::VIDEOPLAYER
