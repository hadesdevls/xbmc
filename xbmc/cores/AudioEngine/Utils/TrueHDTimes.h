/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

namespace AE
{

/*!
 * \brief Hades: the time of each access unit of a TrueHD stream that passes through
 *
 * A decoder of TrueHD starts at a major sync, and there are up to 128 units (107 ms) from one to
 * the next. The packets of a stream that is opened or sought may start between two: the parser
 * skips the units before the next one. The time of what comes out is that of the unit it starts
 * with, not that of the first packet that came in.
 *
 * Bytes are counted from the last Reset(). A packet gives its time to the first unit that starts in
 * it. A unit without one has the time that the nearest unit gives it, if every unit between them
 * was found, one right after the other. Nothing else is guessed.
 */
class CTrueHDTimes
{
public:
  static constexpr unsigned int UNIT_SAMPLES = 40; //!< at 48 and 44.1 kHz, and for as long above

  //! \brief What a unit lasts, in seconds, with this sample rate
  static double UnitSeconds(unsigned int sampleRate)
  {
    return UNIT_SAMPLES / (sampleRate % 48000 == 0 ? 48000.0 : 44100.0);
  }

  //! \brief What follows is not after what came before. The numbers of the units go on: those
  //! from before it have no time.
  void Reset()
  {
    m_received = 0;
    m_packets.clear();
    m_firstUnit += static_cast<int64_t>(m_units.size());
    m_units.clear();
  }

  //! \brief A packet, in the order of the stream
  //! \param time in seconds, if it has one
  void AddPacket(size_t size, std::optional<double> time)
  {
    if (size == 0)
      return;
    m_packets.push_back({m_received, time});
    m_received += size;
    if (m_packets.size() > MAX_PACKETS)
      m_packets.pop_front();
  }

  /*!
   * \brief A unit that the parser found
   * \param start its first byte
   * \param seconds what it lasts
   * \return its number, for TimeOf()
   */
  int64_t AddUnit(uint64_t start, size_t size, double seconds)
  {
    const bool follows = !m_units.empty() && m_units.back().end == start;
    SUnit unit{start, start + size, seconds, follows, std::nullopt};

    // the packet that it starts in, if it is the first one that does
    while (m_packets.size() > 1 && m_packets[1].start <= start)
      m_packets.pop_front();
    if (!m_packets.empty() && m_packets.front().start <= start)
    {
      const SPacket& packet = m_packets.front();
      if (packet.start == start || (follows && m_units.back().start < packet.start))
        unit.time = packet.time;
    }

    m_units.push_back(unit);
    if (m_units.size() > MAX_UNITS)
    {
      // A single packet can hold more units than the history window.
      // Preserve its time only across a continuous run of parsed bytes.
      if (m_units[0].time && m_units[1].follows && !m_units[1].time)
        m_units[1].time = *m_units[0].time + m_units[0].seconds;
      m_units.pop_front();
      ++m_firstUnit;
    }
    return m_firstUnit + static_cast<int64_t>(m_units.size()) - 1;
  }

  //! The last unit starts a new run even if the byte offsets meet.
  void BreakBeforeLastUnit()
  {
    if (!m_units.empty())
      m_units.back().follows = false;
  }

  //! \brief The time of a unit, in seconds
  std::optional<double> TimeOf(int64_t number) const
  {
    if (number < m_firstUnit || number >= m_firstUnit + static_cast<int64_t>(m_units.size()))
      return std::nullopt;

    const size_t unit = number - m_firstUnit;
    double between = 0;
    for (size_t i = unit;; --i)
    {
      if (m_units[i].time)
        return *m_units[i].time + between;
      if (i == 0 || !m_units[i].follows)
        break;
      between += m_units[i - 1].seconds;
    }
    between = 0;
    for (size_t i = unit + 1; i < m_units.size() && m_units[i].follows; ++i)
    {
      between += m_units[i - 1].seconds;
      if (m_units[i].time)
        return *m_units[i].time - between;
    }
    return std::nullopt;
  }

private:
  // more than from one major sync to the next but one, and than the parser holds
  static constexpr size_t MAX_UNITS = 300;
  static constexpr size_t MAX_PACKETS = 1000;

  struct SPacket
  {
    uint64_t start;
    std::optional<double> time;
  };

  struct SUnit
  {
    uint64_t start;
    uint64_t end;
    double seconds;
    bool follows; //!< the one before it, with no byte between them
    std::optional<double> time; //!< by its packet
  };

  uint64_t m_received{0};
  std::deque<SPacket> m_packets;
  std::deque<SUnit> m_units;
  int64_t m_firstUnit{0};
};

} // namespace AE
