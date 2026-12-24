/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayPipClip.h
 * \brief Hades: a clip of a Blu-ray that has only a picture-in-picture commentary (a sub-path of
 *        type 5 or 6), read without a demuxer: the playlist names its streams and says what they
 *        are, its index where a picture can begin, and a unit of a stream is what the disc puts in
 *        one PES packet.
 */

#include "BlurayPipPackets.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace KODI::BLURAYPIP
{
//! The units of the streams that are wanted, put together from the packets of a clip
class CUnits
{
public:
  struct Unit
  {
    uint16_t pid{0};
    std::vector<uint8_t> data;
    std::optional<int64_t> pts; //!< 1/90000 s, 33 bits
    std::optional<int64_t> dts;
  };

  explicit CUnits(const std::vector<uint16_t>& pids)
  {
    for (const uint16_t pid : pids)
      m_streams[pid];
  }

  //! \param give void(CUnits::Unit&&): a unit is given when it is whole
  template<typename Give>
  void Read(std::span<const uint8_t> data, Give&& give)
  {
    m_packets.Read(data, [&](std::span<const uint8_t> packet) { Take(packet, give); });
  }

  //! There is no more: what is still open is given as it is
  template<typename Give>
  void End(Give&& give)
  {
    for (auto& [pid, open] : m_streams)
      Close(open, give);
    m_packets.Clear();
  }

  //! The bytes that follow are of another place, where a packet begins
  void Clear()
  {
    for (auto& [pid, open] : m_streams)
      open.reset();
    m_packets.Clear();
  }

private:
  static constexpr size_t MOST_BYTES{8 * 1024 * 1024};

  struct Open
  {
    Unit unit;
    std::optional<size_t> missing;
  };

  template<typename Give>
  static void Close(std::optional<Open>& open, Give&& give)
  {
    if (open && !open->unit.data.empty())
      give(std::move(open->unit));
    open.reset();
  }

  template<typename Give>
  void Take(std::span<const uint8_t> packet, Give&& give)
  {
    const auto stream{m_streams.find(PidOf(packet))};
    if (stream == m_streams.end())
      return;
    std::optional<Open>& open{stream->second};
    std::span<const uint8_t> payload{PayloadOf(packet)};
    if (payload.empty())
      return;
    if (Begins(packet))
    {
      Close(open, give);
      const std::optional<UnitHeader> header{ReadUnitHeader(payload)};
      if (!header)
        return;
      open = Open{{stream->first, {}, header->pts, header->dts}, header->length};
      payload = payload.subspan(header->size);
    }
    if (!open)
      return; // (of one whose beginning was not read)
    if (open->missing)
    {
      payload = payload.first(std::min(payload.size(), *open->missing));
      *open->missing -= payload.size();
    }
    std::vector<uint8_t>& data{open->unit.data};
    if (data.size() + payload.size() > MOST_BYTES)
    {
      open.reset();
      return;
    }
    data.insert(data.end(), payload.begin(), payload.end());
    if (open->missing && *open->missing == 0)
      Close(open, give);
  }

  CPackets m_packets;
  std::map<uint16_t, std::optional<Open>> m_streams;
};

/*!
 * \brief Where the pictures of a clip can begin (the entry points of CLIPINF/nnnnn.clpi): of each
 *        stream that has them, the time and the place in the file, in the file's order
 */
class CIndex
{
public:
  //! \return an index with nothing where the bytes are not one
  static CIndex Parse(std::span<const uint8_t> data)
  {
    CIndex index;
    const auto get{[&](size_t at, size_t bytes) -> std::optional<uint64_t>
                   {
                     if (at > data.size() || data.size() - at < bytes)
                       return std::nullopt;
                     uint64_t value{0};
                     for (size_t n = 0; n < bytes; ++n)
                       value = value << 8 | data[at + n];
                     return value;
                   }};
    if (data.size() < 40 || data[0] != 'H' || data[1] != 'D' || data[2] != 'M' || data[3] != 'V')
      return index;
    const size_t cpi{static_cast<size_t>(*get(16, 4))};
    // after its length and its type: a reserved byte and how many streams have entry points
    const size_t map{cpi + 6};
    const uint64_t streams{get(map + 1, 1).value_or(0)};
    if (get(cpi, 4).value_or(0) == 0)
      return index;
    size_t total{0};
    for (uint64_t s = 0; s < streams; ++s)
    {
      const auto pid{get(map + 2 + 12 * s, 2)};
      const auto counts{get(map + 4 + 12 * s, 6)}; // 10 reserved bits, 4 of the type, 16 and 18
      const auto from{get(map + 10 + 12 * s, 4)};
      if (!pid || !counts || !from)
        break;
      const size_t coarse{static_cast<size_t>(*counts >> 18 & 0xFFFF)};
      const size_t fine{static_cast<size_t>(*counts & 0x3FFFF)};
      const size_t table{map + static_cast<size_t>(*from)};
      const auto fineTable{get(table, 4)};
      if (!fineTable)
        continue;
      std::vector<Entry> entries;
      size_t begun{0}; // each fine entry is of one coarse entry
      for (size_t c = 0; c < coarse; ++c)
      {
        const auto entry{get(table + 4 + 8 * c, 8)};
        if (!entry)
          break;
        const auto next{c + 1 < coarse ? get(table + 4 + 8 * (c + 1), 8) : std::nullopt};
        const size_t first{std::max(begun, static_cast<size_t>(*entry >> 46))};
        const size_t last{next ? std::min(static_cast<size_t>(*next >> 46), fine) : fine};
        // (of the time its lowest bit is in both; so is the highest of the place, which the coarse
        // one has whole)
        const uint32_t time{static_cast<uint32_t>(*entry >> 32 & 0x3FFE) << 18};
        const uint32_t place{static_cast<uint32_t>(*entry) & ~0x1FFFFu};
        begun = std::max(first, last);
        for (size_t f = first; f < last && total < MOST_ENTRIES; ++f, ++total)
        {
          const auto point{get(table + static_cast<size_t>(*fineTable) + 4 * f, 4)};
          if (!point)
            break;
          entries.push_back({time + (static_cast<uint32_t>(*point >> 17 & 0x7FF) << 8),
                             static_cast<int64_t>(place + static_cast<uint32_t>(*point & 0x1FFFF)) *
                                 static_cast<int64_t>(PACKET)});
        }
      }
      index.m_streams[static_cast<uint16_t>(*pid)] = std::move(entries);
    }
    return index;
  }

  /*!
   * \brief Where to read from for the picture of a time
   * \param pid the stream that is wanted first: where it has no entry points, those of another
   * \param time on the clock of the clip, 1/45000 s
   * \return in bytes; 0, the start of the clip, where nothing before that time is known
   */
  int64_t Find(uint16_t pid, uint32_t time) const
  {
    auto stream{m_streams.find(pid)};
    if (stream == m_streams.end())
      stream = m_streams.begin();
    int64_t place{0};
    if (stream != m_streams.end())
    {
      for (const Entry& entry : stream->second)
      {
        if (entry.time <= time)
          place = entry.place;
      }
    }
    return place;
  }

private:
  //! Of all the streams of a clip: some days of video
  static constexpr size_t MOST_ENTRIES{1u << 20};

  struct Entry
  {
    uint32_t time;
    int64_t place;
  };
  std::map<uint16_t, std::vector<Entry>> m_streams;
};

//! The headers that the decoder of VC-1 needs before anything else, of a unit that has them: from
//! the sequence header to the picture
inline std::vector<uint8_t> HeadersOfVc1(std::span<const uint8_t> unit)
{
  std::optional<size_t> from;
  for (size_t n = 0; n + 3 < unit.size(); ++n)
  {
    if (unit[n] != 0 || unit[n + 1] != 0 || unit[n + 2] != 1)
      continue;
    const uint8_t what{unit[n + 3]};
    if (what == 0x0F && !from)
      from = n;
    else if (what == 0x0D || what == 0x0C || what == 0x0B) // a picture, a field, a slice
      return from ? std::vector<uint8_t>(unit.begin() + static_cast<std::ptrdiff_t>(*from),
                                         unit.begin() + static_cast<std::ptrdiff_t>(n))
                  : std::vector<uint8_t>{};
  }
  return {};
}
} // namespace KODI::BLURAYPIP
