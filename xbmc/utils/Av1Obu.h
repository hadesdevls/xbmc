/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

/*!
 * \brief Hades: the OBUs of an AV1 temporal unit as a demuxer gives it, read without decoding it
 *
 * The low-overhead bitstream format of the AV1 specification (section 5.2), which Matroska, WebM,
 * MP4 and IVF carry and FFmpeg's demuxers give: each OBU a header, an extension header where
 * obu_extension_flag says, and its size (leb128()) where obu_has_size_field says; an OBU without a
 * size runs to the end of the data. Read for the demuxer before a picture is decoded (what
 * CDVHdr10Plus takes of an access unit: ReadTemporalUnit()) and for the Dolby Vision RPU of the
 * label Player.Process(video.sidedata) (SIDEDATA::Av1DoviT35()). Nothing is read at or past the end
 * of the data: an OBU whose header, extension or size runs past it ends the walk as malformed.
 */
namespace KODI::UTILS::AV1
{
// obu_type (6.2.2)
constexpr unsigned int OBU_TEMPORAL_DELIMITER = 2;
constexpr unsigned int OBU_FRAME_HEADER = 3;
constexpr unsigned int OBU_METADATA = 5;
constexpr unsigned int OBU_FRAME = 6;
// metadata_type (6.7.1)
constexpr uint64_t METADATA_TYPE_HDR_MDCV = 2;
constexpr uint64_t METADATA_TYPE_ITUT_T35 = 4;
//! the bytes of metadata_hdr_mdcv() (5.8.4): three primaries and the white point (two 16-bit
//! values each), the maximum and the minimum luminance (32 bits each)
constexpr size_t HDR_MDCV_SIZE = 24;

//! leb128() (4.10.5): at most 8 bytes, from data[pos], none at or past end; pos is left after it
inline bool ReadLeb128(const uint8_t* data, size_t end, size_t& pos, uint64_t& value)
{
  value = 0;
  for (int i = 0; i < 8; ++i)
  {
    if (!data || pos >= end)
      return false;
    const uint8_t b = data[pos++];
    value |= static_cast<uint64_t>(b & 0x7f) << (7 * i);
    if (!(b & 0x80))
      return true;
  }
  return false;
}

struct Obu
{
  unsigned int type = 0; //!< obu_type
  unsigned int temporalId = 0; //!< of its extension header; 0 without one
  unsigned int spatialId = 0; //!< of its extension header; 0 without one
  const uint8_t* payload = nullptr; //!< its payload, after the header, the extension and the size
  size_t size = 0; //!< the bytes of its payload
};

/*!
 * \brief Calls visit(const Obu&) for each OBU of the data, in order, until it returns false
 * \return false where the data are malformed: the forbidden bit set, or an extension header or a
 *         size that runs past the end of the data (the OBUs before it were visited)
 */
template<typename Visit>
bool ForEachObu(const uint8_t* data, size_t size, Visit&& visit)
{
  size_t pos = 0;
  while (data && pos < size)
  {
    const uint8_t header = data[pos++];
    if (header & 0x80) // obu_forbidden_bit
      return false;
    Obu obu;
    obu.type = (header >> 3) & 0x0f;
    if (header & 0x04) // obu_extension_flag
    {
      if (pos >= size)
        return false;
      const uint8_t extension = data[pos++];
      obu.temporalId = extension >> 5;
      obu.spatialId = (extension >> 3) & 0x03;
    }
    // (without obu_has_size_field, the OBU runs to the end of the data: the specification allows
    // that for the last OBU only)
    uint64_t length = size - pos;
    if ((header & 0x02) && (!ReadLeb128(data, size, pos, length) || length > size - pos))
      return false;
    obu.payload = data + pos;
    obu.size = static_cast<size_t>(length);
    pos += obu.size;
    if (!visit(static_cast<const Obu&>(obu)))
      break;
  }
  return true;
}

//! The metadata_type of a metadata OBU (metadata_obu(), 5.8.1), and the offset in its payload of
//! the syntax of that type
inline bool ReadMetadata(const Obu& obu, uint64_t& type, size_t& offset)
{
  offset = 0;
  type = 0;
  return obu.type == OBU_METADATA && ReadLeb128(obu.payload, obu.size, offset, type);
}

//! The bytes of the payload of an ITU-T T.35 metadata OBU from itu_t_t35_country_code on, without
//! the trailing bits that end the OBU (trailing_bits(), 5.3.4: its last byte that is not zero, and
//! the zero bytes after it): the payload as FFmpeg's reader of AV1 (cbs_av1_get_payload_bytes_left())
//! and dav1d give it to the decoders
inline size_t T35Size(const uint8_t* t35, size_t size)
{
  while (size > 0 && t35[size - 1] == 0)
    --size;
  return size > 0 ? size - 1 : 0;
}

//! ITU-T T.35 of Dolby (country code 0xB5, provider code 0x003B): the RPU of Dolby Vision, or
//! anything else that Dolby puts there
inline bool IsDolbyT35(const uint8_t* t35, size_t size)
{
  return size >= 3 && t35[0] == 0xb5 && t35[1] == 0x00 && t35[2] == 0x3b;
}

//! ITU-T T.35 of HDR10+ (SMPTE ST 2094-40), by the rule of CHevcSei::FindHdr10PlusSeiMessage():
//! country code 0xB5, provider code 0x003C, provider oriented code 0x0001, application identifier
//! 4, application version 0 or 1
inline bool IsHdr10PlusT35(const uint8_t* t35, size_t size)
{
  return size >= 7 && t35[0] == 0xb5 && t35[1] == 0x00 && t35[2] == 0x3c && t35[3] == 0x00 &&
         t35[4] == 0x01 && t35[5] == 4 && t35[6] <= 1;
}

//! Bytes inside the data given
struct Payload
{
  const uint8_t* data = nullptr;
  size_t size = 0;
};

/*!
 * \brief The RPU of Dolby Vision of a temporal unit, in its container: the payload of its first
 *        ITU-T T.35 metadata of Dolby with the provider oriented code 0x00000800, after that code
 *        and without trailing bits (T35Size()), as FFmpeg's AV1 decoders give it to
 *        ff_dovi_rpu_parse() (ff_itut_t35_parse_buffer()); none (nullptr) where there is no such
 *        metadata
 */
inline Payload DolbyVisionRpuPayload(const uint8_t* data, size_t size)
{
  Payload found;
  ForEachObu(data, size,
             [&found](const Obu& obu)
             {
               uint64_t type = 0;
               size_t offset = 0;
               if (!ReadMetadata(obu, type, offset) || type != METADATA_TYPE_ITUT_T35)
                 return true;
               const uint8_t* t35 = obu.payload + offset;
               const size_t t35Size = T35Size(t35, obu.size - offset);
               if (t35Size < 7 || !IsDolbyT35(t35, t35Size) || t35[3] != 0x00 || t35[4] != 0x00 ||
                   t35[5] != 0x08 || t35[6] != 0x00)
                 return true;
               found.data = t35 + 7;
               found.size = t35Size - 7;
               return false;
             });
  return found;
}

//! What a temporal unit says of its picture and its HDR metadata before it is decoded
struct TemporalUnit
{
  //! a frame header or a frame OBU of spatial layer 0; never in a malformed temporal unit
  bool picture = false;
  //! ITU-T T.35 metadata of Dolby (IsDolbyT35())
  bool dolbyVision = false;
  //! metadata of the mastering display colour volume, whole (METADATA_TYPE_HDR_MDCV)
  bool mastering = false;
  //! the payload of the first ITU-T T.35 metadata of HDR10+ (IsHdr10PlusT35()), from its country
  //! code on, without trailing bits (T35Size()): the bytes that CHevcSei gives of an SEI of HEVC
  std::vector<uint8_t> hdr10Plus;
  //! the walk ended on malformed data (ForEachObu()): what was read before is kept, but for picture
  bool malformed = false;
};

/*!
 * \brief What a temporal unit says of its picture and its HDR metadata
 *
 * A malformed temporal unit has no picture: nothing is decided from it. What it has of Dolby
 * Vision and HDR10+ before the fault is kept, which only ever holds a stream back from being made
 * Dolby Vision, or gives it back.
 */
inline TemporalUnit ReadTemporalUnit(const uint8_t* data, size_t size)
{
  TemporalUnit unit;
  unit.malformed = !ForEachObu(data, size,
                               [&unit](const Obu& obu)
                               {
                                 if (obu.type == OBU_FRAME_HEADER || obu.type == OBU_FRAME)
                                 {
                                   unit.picture = unit.picture || obu.spatialId == 0;
                                   return true;
                                 }
                                 uint64_t type = 0;
                                 size_t offset = 0;
                                 if (!ReadMetadata(obu, type, offset))
                                   return true;
                                 if (type == METADATA_TYPE_HDR_MDCV)
                                   unit.mastering =
                                       unit.mastering || obu.size - offset >= HDR_MDCV_SIZE;
                                 else if (type == METADATA_TYPE_ITUT_T35)
                                 {
                                   const uint8_t* t35 = obu.payload + offset;
                                   const size_t t35Size = T35Size(t35, obu.size - offset);
                                   if (IsDolbyT35(t35, t35Size))
                                     unit.dolbyVision = true;
                                   else if (unit.hdr10Plus.empty() && IsHdr10PlusT35(t35, t35Size))
                                     unit.hdr10Plus.assign(t35, t35 + t35Size);
                                 }
                                 return true;
                               });
  if (unit.malformed)
    unit.picture = false;
  return unit;
}
} // namespace KODI::UTILS::AV1
