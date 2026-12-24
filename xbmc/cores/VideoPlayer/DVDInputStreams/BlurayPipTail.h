/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayPipTail.h
 * \brief Hades: the last pictures of the window of a Blu-ray (CDiscPip), from the bytes of the
 *        disc.
 *
 * The demuxer gives a picture when the next one begins, and its parser waits for one more. For the
 * film that is right. The window ends in the middle of the film, and its next picture may be
 * minutes away: its last two arrived with that one, too late to be shown. Here the last pictures of
 * a secondary video stream are kept as they are read, so that they can be asked for once nothing
 * else comes. The demuxer and the film know nothing of it.
 */

#include "BlurayPipPackets.h"
#include "threads/CriticalSection.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace KODI::BLURAYPIP
{
class CTail
{
public:
  static constexpr uint16_t FIRST_PID{0x1B00}; //!< the secondary video streams
  static constexpr uint16_t LAST_PID{0x1B1F};

  struct Picture
  {
    std::vector<uint8_t> data;
    std::optional<int64_t> pts; //!< 1/90000 s, 33 bits
    std::optional<int64_t> dts;
  };

  //! What was read from the disc, in its order. A read may end inside a packet
  void Read(std::span<const uint8_t> data)
  {
    m_packets.Read(data, [this](std::span<const uint8_t> packet) { ReadPacket(packet); });
  }

  //! The bytes that follow are of another place, where a packet begins
  void Clear()
  {
    m_packets.Clear();
    std::unique_lock lock(m_section);
    m_streams.clear();
  }

  /*!
   * \brief The pictures of a stream that came after one, which is found by its bytes
   * \param last a packet of the demuxer: one of these pictures, or the two fields of one
   * \param before the times of that one in the stream
   * \return those that are whole; none where the last one is not found
   */
  std::vector<Picture> After(uint16_t pid, std::span<const uint8_t> last, Picture& before) const
  {
    std::vector<Picture> result;
    std::unique_lock lock(m_section);
    const auto stream{m_streams.find(pid)};
    if (stream == m_streams.end() || last.empty())
      return result;
    const std::deque<Kept>& kept{stream->second};
    for (size_t end = kept.size(); end-- > 0;)
    {
      const std::optional<size_t> first{Match(kept, end, last)};
      if (!first)
        continue;
      before.pts = kept[*first].picture.pts;
      before.dts = kept[*first].picture.dts;
      for (size_t n = end + 1; n < kept.size() && (n + 1 < kept.size() || Whole(kept[n])); ++n)
        result.push_back(kept[n].picture);
      break;
    }
    return result;
  }

private:
  static constexpr size_t MOST{8}; //!< pictures kept of each stream
  static constexpr size_t MOST_BYTES{4 * 1024 * 1024};
  //! 0.1 s of the disc's 27 MHz with nothing more of a picture that does not say its length: whole
  static constexpr uint32_t QUIET{2700000};
  static constexpr uint32_t ARRIVAL_MASK{0x3FFFFFFF};

  struct Kept
  {
    Picture picture;
    size_t missing{0}; //!< bytes that its packet still says; 0 where it does not say
    bool bounded{false};
    bool filled{false}; //!< its last packet was filled up, as the last one of a picture is
    uint32_t arrival{0};
  };

  void ReadPacket(std::span<const uint8_t> packet)
  {
    const uint16_t pid{PidOf(packet)};
    if (pid >= FIRST_PID && pid <= LAST_PID)
    {
      std::unique_lock lock(m_section);
      Take(m_streams[pid], packet);
    }
    m_now = Arrival(packet);
  }

  static uint32_t Arrival(std::span<const uint8_t> packet)
  {
    return (static_cast<uint32_t>(packet[0]) << 24 | static_cast<uint32_t>(packet[1]) << 16 |
            static_cast<uint32_t>(packet[2]) << 8 | packet[3]) &
           ARRIVAL_MASK;
  }

  //! Whether a packet has bytes that are there only to fill it
  static bool Filled(std::span<const uint8_t> packet)
  {
    if (!(packet[7] & 0x20))
      return false;
    const size_t length{packet[8]};
    if (length == 0)
      return true;
    const uint8_t flags{packet[9]};
    size_t used{1};
    used += flags & 0x10 ? 6 : 0; // PCR
    used += flags & 0x08 ? 6 : 0; // OPCR
    used += flags & 0x04 ? 1 : 0; // splice_countdown
    for (const uint8_t part : {uint8_t{0x02}, uint8_t{0x01}}) // private data, the extension
    {
      if (flags & part)
        used += 1 + (9 + used < PACKET ? packet[9 + used] : 0);
    }
    return length > used;
  }

  static void Take(std::deque<Kept>& kept, std::span<const uint8_t> packet)
  {
    const uint32_t arrival{Arrival(packet)};
    std::span<const uint8_t> payload{PayloadOf(packet)};
    if (payload.empty())
      return;
    if (Begins(packet))
    {
      const std::optional<UnitHeader> header{ReadUnitHeader(payload)};
      if (!header)
      {
        kept.clear();
        return;
      }
      kept.push_back({{{}, header->pts, header->dts},
                      header->length.value_or(0),
                      header->length.has_value(),
                      false,
                      0});
      if (kept.size() > MOST)
        kept.pop_front();
      payload = payload.subspan(header->size);
    }
    if (kept.empty())
      return;
    Kept& last{kept.back()};
    last.arrival = arrival;
    last.filled = Filled(packet);
    if (last.bounded)
    {
      payload = payload.first(std::min(payload.size(), last.missing));
      last.missing -= payload.size();
    }
    if (last.picture.data.size() + payload.size() > MOST_BYTES)
      kept.clear();
    else
      last.picture.data.insert(last.picture.data.end(), payload.begin(), payload.end());
  }

  //! The first of the pictures that are, one after another up to end, these bytes
  static std::optional<size_t> Match(const std::deque<Kept>& kept,
                                     size_t end,
                                     std::span<const uint8_t> bytes)
  {
    for (size_t n = end + 1; n-- > 0;)
    {
      const std::vector<uint8_t>& data{kept[n].picture.data};
      if (data.empty() || data.size() > bytes.size() ||
          !std::equal(data.begin(), data.end(), bytes.end() - static_cast<ptrdiff_t>(data.size())))
        return std::nullopt;
      bytes = bytes.first(bytes.size() - data.size());
      if (bytes.empty())
        return n;
    }
    return std::nullopt;
  }

  //! Whether the last one that is kept is all there
  bool Whole(const Kept& kept) const
  {
    if (kept.bounded)
      return kept.missing == 0;
    if (kept.filled)
      return true;
    const uint32_t since{(m_now - kept.arrival) & ARRIVAL_MASK};
    return since > QUIET && since < ARRIVAL_MASK / 2;
  }

  CPackets m_packets;
  mutable CCriticalSection m_section;
  std::map<uint16_t, std::deque<Kept>> m_streams;
  std::atomic<uint32_t> m_now{0};
};
} // namespace KODI::BLURAYPIP
