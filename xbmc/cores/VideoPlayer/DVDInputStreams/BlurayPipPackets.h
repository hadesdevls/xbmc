/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/*!
 * \file BlurayPipPackets.h
 * \brief Hades: the packets of a clip of a Blu-ray, for what is read of one beside the demuxer: the
 *        last pictures of a window (BlurayPipTail.h), its subtitles, and a commentary that has a
 *        file of its own (BlurayPipClip.h).
 */
namespace KODI::BLURAYPIP
{
//! 4 bytes with the time that it arrives, and 188 of MPEG-TS
inline constexpr size_t PACKET{192};

//! Bytes read one after another, given as whole packets: a read may end inside one
class CPackets
{
public:
  //! \param give void(std::span<const uint8_t>): a packet, its first byte of MPEG-TS seen
  template<typename Give>
  void Read(std::span<const uint8_t> data, Give&& give)
  {
    const auto one{[&](std::span<const uint8_t> packet)
                   {
                     if (packet[4] == 0x47)
                       give(packet);
                   }};
    if (!m_rest.empty())
    {
      const size_t size{std::min(PACKET - m_rest.size(), data.size())};
      m_rest.insert(m_rest.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(size));
      data = data.subspan(size);
      if (m_rest.size() < PACKET)
        return;
      const std::vector<uint8_t> packet{std::exchange(m_rest, {})};
      one(packet);
    }
    for (; data.size() >= PACKET; data = data.subspan(PACKET))
      one(data.first(PACKET));
    m_rest.assign(data.begin(), data.end());
  }

  //! The bytes that follow are of another place, where a packet begins
  void Clear() { m_rest.clear(); }

private:
  std::vector<uint8_t> m_rest;
};

inline uint16_t PidOf(std::span<const uint8_t> packet)
{
  return static_cast<uint16_t>((packet[5] & 0x1F) << 8 | packet[6]);
}

//! Whether a unit of its stream (a picture, some sound, a part of a subtitle) begins in a packet
inline bool Begins(std::span<const uint8_t> packet)
{
  return (packet[5] & 0x40) != 0;
}

//! What a packet has of its stream; nothing where it has none
inline std::span<const uint8_t> PayloadOf(std::span<const uint8_t> packet)
{
  const unsigned int control{packet[7] >> 4 & 3u};
  size_t from{8};
  if (control & 2)
    from += 1 + packet[8];
  if (!(control & 1) || from >= PACKET)
    return {};
  return packet.subspan(from);
}

//! What is before the bytes of a unit
struct UnitHeader
{
  size_t size{0}; //!< of the header itself
  std::optional<size_t> length; //!< of the bytes that follow, where it is said
  std::optional<int64_t> pts; //!< 1/90000 s, 33 bits
  std::optional<int64_t> dts;
};

inline std::optional<UnitHeader> ReadUnitHeader(std::span<const uint8_t> payload)
{
  if (payload.size() < 9 || payload[0] != 0 || payload[1] != 0 || payload[2] != 1 ||
      payload.size() < 9u + payload[8])
    return std::nullopt;
  const auto time{[&](size_t from) -> int64_t
                  {
                    const auto at{payload.subspan(from, 5)};
                    return static_cast<int64_t>(at[0] >> 1 & 7) << 30 |
                           static_cast<int64_t>(at[1]) << 22 |
                           static_cast<int64_t>(at[2] >> 1) << 15 |
                           static_cast<int64_t>(at[3]) << 7 | at[4] >> 1;
                  }};
  UnitHeader header;
  const size_t length{static_cast<size_t>(payload[4]) << 8 | payload[5]};
  const size_t more{payload[8]};
  header.size = 9 + more;
  if (length > 3 + more)
    header.length = length - 3 - more;
  if (payload[7] & 0x80 && more >= 5)
    header.pts = time(9);
  if (payload[7] & 0x40 && more >= 10)
    header.dts = time(14);
  return header;
}
} // namespace KODI::BLURAYPIP
