/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace KODI
{
namespace MULTIVIEW
{

/*!
 * \brief What is decided about a video whose two eyes are coded as two views (H.264 MVC, and
 *        MV-HEVC)
 *
 * A 3D Blu-ray, and a Matroska file made of one, code the left and the right eye as two views
 * of one H.264 stream: a base view that any decoder plays, and a second view that is predicted
 * from it. An MV-HEVC stream (Apple's spatial video, the 3D films made for the Vision Pro, of
 * them those in Dolby Vision profile 20) does the same in HEVC: the second view is a second
 * layer of the stream. A decoder that knows both gives each view as a picture of its own, the
 * two of an access unit with the same presentation time. Kodi shows a stereoscopic video from
 * one picture that holds both eyes, so the two are put side by side at their full size, the
 * left eye on the left.
 *
 * Here is what that takes to decide, and nothing else: whether a track is such a stream, which
 * eye its base view is, which two pictures are the two views of one access unit, and what to do
 * when one of them does not come, or when the processor cannot decode both in time. The rule
 * everywhere is that a doubt ends in the base view alone, shown to both eyes, and never in two
 * pictures that do not belong together.
 *
 * Nothing of FFmpeg or of Kodi is used, so that it can be tested by itself.
 */

//! The name of the decoder that outputs both views of H.264 MVC. The H.264 decoder that every
//! other stream uses is another one and is never asked for a second view.
inline constexpr const char* DECODER_NAME = "h264_mvc";

//! The name of FFmpeg's own HEVC decoder, which every HEVC stream that the processor decodes
//! goes to: from FFmpeg 7.1 on it outputs the second view of MV-HEVC too, where its option
//! view_ids asks for it (two layers at most), and never without (the base view alone)
inline constexpr const char* HEVC_DECODER_NAME = "hevc";

//! The option of those decoders that names the views to output, and its value for all of them
inline constexpr const char* DECODER_VIEWS_OPTION = "view_ids";
inline constexpr const char* DECODER_ALL_VIEWS = "-1";

//! The stereo mode of the picture that is made of the two views
inline constexpr const char* PACKED_STEREO_MODE = "left_right";
//! ... and of the pictures of such a stream when only its base view is decoded
inline constexpr const char* BASE_ONLY_STEREO_MODE = "mono";

/*!
 * \name The track
 * @{
 */

namespace DETAIL
{
inline constexpr int NAL_PPS = 8;
inline constexpr int NAL_SUBSET_SPS = 15;
inline constexpr int PROFILE_MULTIVIEW_HIGH = 118;
inline constexpr int PROFILE_STEREO_HIGH = 128;

inline size_t Be16(const uint8_t* data)
{
  return (static_cast<size_t>(data[0]) << 8) | data[1];
}

inline uint64_t Be32(const uint8_t* data)
{
  return (static_cast<uint64_t>(data[0]) << 24) | (static_cast<uint64_t>(data[1]) << 16) |
         (static_cast<uint64_t>(data[2]) << 8) | data[3];
}

/*!
 * \brief Whether a record of the form of the 'mvcC' box declares a second view
 *
 * It is laid out as the record of 'avcC': its version, the profile it is of and four bytes
 * more, a count of sequence parameter sets and each of them behind its length. The record of a
 * second view names the Multiview High or the Stereo High profile, and that is enough. One that
 * names another profile still declares a second view when one of its sets is a subset sequence
 * parameter set (NAL unit type 15) of one of those two profiles. The count has seven bits here,
 * where 'avcC' has five below three bits that are set: a writer that kept those three bits is
 * understood too.
 */
inline bool DeclaresSecondView(const uint8_t* record, size_t size)
{
  if (size < 7 || record[0] != 1)
    return false;
  if (record[1] == PROFILE_MULTIVIEW_HIGH || record[1] == PROFILE_STEREO_HIGH)
    return true;

  const unsigned int count = (record[5] & 0xe0) == 0xe0 ? record[5] & 0x1f : record[5] & 0x7f;
  bool found = false;
  size_t pos = 6;
  for (unsigned int i = 0; i < count; ++i)
  {
    if (size - pos < 2)
      return false;
    const size_t length = Be16(record + pos);
    pos += 2;
    if (size - pos < length)
      return false;
    if (length >= 2 && (record[pos] & 0x1f) == NAL_SUBSET_SPS &&
        (record[pos + 1] == PROFILE_MULTIVIEW_HIGH || record[pos + 1] == PROFILE_STEREO_HIGH))
      found = true;
    pos += length;
  }
  return found;
}
//! A parameter set as a record has it: two bytes of length, and the NAL unit
using Set = std::span<const uint8_t>;

/*!
 * \brief The parameter sets of a second view, from a record of the form of the 'mvcC' box
 * \param[out] sps its subset sequence parameter sets (what else is in that list is left out)
 * \param[out] pps its picture parameter sets
 * \return false when the record ends before what it announces
 */
inline bool SecondViewSets(const uint8_t* record,
                           size_t size,
                           std::vector<Set>& sps,
                           std::vector<Set>& pps)
{
  if (size < 7 || record[0] != 1)
    return false;

  // (the count as DeclaresSecondView() reads it)
  unsigned int count = (record[5] & 0xe0) == 0xe0 ? record[5] & 0x1f : record[5] & 0x7f;
  size_t pos = 6;
  for (int list = 0; list < 2; ++list)
  {
    if (list == 1)
    {
      if (size - pos < 1)
        return false;
      count = record[pos++];
    }
    for (unsigned int i = 0; i < count; ++i)
    {
      if (size - pos < 2)
        return false;
      const size_t length = Be16(record + pos);
      if (size - pos - 2 < length)
        return false;
      const int type = length ? record[pos + 2] & 0x1f : 0;
      if (list == 0 && type == NAL_SUBSET_SPS)
        sps.emplace_back(record + pos, 2 + length);
      else if (list == 1 && type == NAL_PPS)
        pps.emplace_back(record + pos, 2 + length);
      pos += 2 + length;
    }
  }
  return true;
}

/*!
 * \brief The number that a picture parameter set goes by (pic_parameter_set_id)
 * \param set the set behind its length
 * \return the number, or -1 when it cannot be read
 *
 * The first field of the set, an Exp-Golomb code right behind the byte of the NAL unit header.
 * The numbers go up to 255, at most 17 bits: no byte that the stream inserts against start
 * codes can stand among them.
 */
inline int PpsId(Set set)
{
  size_t bit = 8 * 3; // behind the length and the header
  const auto next = [&set, &bit]() -> int
  {
    if (bit / 8 >= set.size())
      return -1;
    const int value = (set[bit / 8] >> (7 - bit % 8)) & 1;
    ++bit;
    return value;
  };

  int zeros = 0;
  for (;;)
  {
    const int value = next();
    if (value < 0)
      return -1;
    if (value)
      break;
    if (++zeros > 8)
      return -1;
  }
  int rest = 0;
  for (int i = 0; i < zeros; ++i)
  {
    const int value = next();
    if (value < 0)
      return -1;
    rest = rest << 1 | value;
  }
  const int id = (1 << zeros) - 1 + rest;
  return id <= 255 ? id : -1;
}
} // namespace DETAIL

/*!
 * \brief Whether the codec private data of an H.264 track declares a second view
 *
 * A Matroska file made of a 3D Blu-ray carries both views in one track and says so in the
 * private data of the codec only: behind the record of the base view ('avcC', ISO/IEC 14496-15)
 * comes a box 'mvcC' with the parameter sets of the second view.
 *
 * The record of the base view is walked to the end of its parameter sets, and the box is looked
 * for from there on (the record may go on with a few bytes that a writer is free to leave out,
 * so the place of the box is not fixed). A box counts when it lies within the data and its
 * record is one of a multiview profile, or holds a subset sequence parameter set of one: the
 * four letters alone, which could stand anywhere, do not.
 */
inline bool HasMvcConfiguration(const uint8_t* data, size_t size)
{
  if (!data || size < 7 || data[0] != 1)
    return false;

  // the sequence parameter sets and the picture parameter sets of the base view
  size_t pos = 6;
  for (unsigned int i = data[5] & 0x1f; i; --i)
  {
    if (size - pos < 2)
      return false;
    const size_t length = DETAIL::Be16(data + pos);
    pos += 2;
    if (size - pos < length)
      return false;
    pos += length;
  }
  if (size - pos < 1)
    return false;
  for (unsigned int i = data[pos++]; i; --i)
  {
    if (size - pos < 2)
      return false;
    const size_t length = DETAIL::Be16(data + pos);
    pos += 2;
    if (size - pos < length)
      return false;
    pos += length;
  }

  // a box: its size in four bytes, its type in four, its content
  for (; size - pos >= 8; ++pos)
  {
    if (data[pos + 4] != 'm' || data[pos + 5] != 'v' || data[pos + 6] != 'c' ||
        data[pos + 7] != 'C')
      continue;
    const uint64_t box = DETAIL::Be32(data + pos);
    if (box < 8 || box > size - pos)
      continue;
    if (DETAIL::DeclaresSecondView(data + pos + 8, static_cast<size_t>(box) - 8))
      return true;
  }
  return false;
}

/*!
 * \brief The private data of such a track with the parameter sets of its second view put among
 *        those of the base view
 *
 * A decoder reads the record of the base view ('avcC') and nothing behind it. It then learns of
 * the second view from the stream, where the file has the subset sequence parameter set among
 * its NAL units. A decoder that learns of it with the first slices of the second view has
 * started without it: the first picture comes out with its base view alone, and what is
 * predicted from the second view of that picture is wrong until that view starts anew. A file
 * that has those parameter sets in the box only never shows its second view at all.
 *
 * So the decoder of both views is opened with a record in which they stand where it reads
 * them: the subset sequence parameter sets of the box behind the sequence parameter sets of
 * the base view, its picture parameter sets behind those of the base view. Everything else,
 * the box included, stays as it is.
 *
 * A set that the record has already is not added again. A picture parameter set of the box
 * that has the number of one of the base view and is another set is a doubt: it would take the
 * place of the one that the base view is decoded with. Nothing is added then, nor where a
 * number cannot be read or the record has no room for more sets.
 *
 * \return the private data to open the decoder of both views with; empty where there is
 *         nothing to add (the private data is then used as it is)
 */
inline std::vector<uint8_t> WithSecondViewSets(const uint8_t* data, size_t size)
{
  if (!HasMvcConfiguration(data, size))
    return {};

  // The sets of the base view. HasMvcConfiguration() has walked them: they lie within the data.
  std::vector<DETAIL::Set> baseSps;
  std::vector<DETAIL::Set> basePps;
  size_t pos = 6;
  for (unsigned int i = data[5] & 0x1f; i; --i)
  {
    const size_t length = 2 + DETAIL::Be16(data + pos);
    baseSps.emplace_back(data + pos, length);
    pos += length;
  }
  const size_t spsEnd = pos;
  for (unsigned int i = data[pos++]; i; --i)
  {
    const size_t length = 2 + DETAIL::Be16(data + pos);
    basePps.emplace_back(data + pos, length);
    pos += length;
  }
  const size_t ppsEnd = pos;

  // the box, as HasMvcConfiguration() finds it
  std::vector<DETAIL::Set> sps;
  std::vector<DETAIL::Set> pps;
  bool found = false;
  for (; !found && size - pos >= 8; ++pos)
  {
    if (data[pos + 4] != 'm' || data[pos + 5] != 'v' || data[pos + 6] != 'c' ||
        data[pos + 7] != 'C')
      continue;
    const uint64_t box = DETAIL::Be32(data + pos);
    if (box < 8 || box > size - pos)
      continue;
    const uint8_t* record = data + pos + 8;
    const size_t recordSize = static_cast<size_t>(box) - 8;
    if (!DETAIL::DeclaresSecondView(record, recordSize))
      continue;
    if (!DETAIL::SecondViewSets(record, recordSize, sps, pps))
      return {};
    found = true;
  }
  if (!found)
    return {};

  // what the record does not have yet
  const auto has = [](const std::vector<DETAIL::Set>& sets, DETAIL::Set set)
  {
    return std::ranges::any_of(sets, [set](DETAIL::Set other)
                               { return std::ranges::equal(other, set); });
  };
  std::vector<DETAIL::Set> moreSps;
  std::vector<DETAIL::Set> morePps;
  for (const DETAIL::Set set : sps)
  {
    if (!has(baseSps, set) && !has(moreSps, set))
      moreSps.push_back(set);
  }
  for (const DETAIL::Set set : pps)
  {
    if (has(basePps, set) || has(morePps, set))
      continue;
    // (the number of another set of the base view: see above)
    const int id = DETAIL::PpsId(set);
    if (id < 0)
      return {};
    for (const DETAIL::Set base : basePps)
    {
      if (DETAIL::PpsId(base) == id)
        return {};
    }
    morePps.push_back(set);
  }
  if (moreSps.empty() && morePps.empty())
    return {};
  // (the record counts its sequence parameter sets in five bits, the others in eight)
  if (baseSps.size() + moreSps.size() > 31 || basePps.size() + morePps.size() > 255)
    return {};

  std::vector<uint8_t> out;
  out.reserve(size + 4096);
  out.insert(out.end(), data, data + 5);
  out.push_back(static_cast<uint8_t>((data[5] & 0xe0) | (baseSps.size() + moreSps.size())));
  out.insert(out.end(), data + 6, data + spsEnd);
  for (const DETAIL::Set set : moreSps)
    out.insert(out.end(), set.begin(), set.end());
  out.push_back(static_cast<uint8_t>(basePps.size() + morePps.size()));
  out.insert(out.end(), data + spsEnd + 1, data + ppsEnd);
  for (const DETAIL::Set set : morePps)
    out.insert(out.end(), set.begin(), set.end());
  out.insert(out.end(), data + ppsEnd, data + size);
  return out;
}

//! Which eye the base view of a stream is
enum class BaseEye
{
  LEFT,
  RIGHT,
};

/*!
 * \brief The eye of the base view, by what the container says of the layout of the track
 *
 * A container has no word for two views in one track. A Matroska file made of a 3D Blu-ray
 * says "both eyes in one block", with the eye that comes first, or nothing at all: the base
 * view is the left eye unless it says that the right one comes first. A container that names a
 * layout within the picture (side by side, top and bottom...) or says that the track is not
 * stereoscopic describes another stream, which is left alone.
 */
inline std::optional<BaseEye> BaseEyeOfContainer(std::string_view stereoMode)
{
  if (stereoMode.empty() || stereoMode == "block_lr")
    return BaseEye::LEFT;
  if (stereoMode == "block_rl")
    return BaseEye::RIGHT;
  return std::nullopt;
}

/*!
 * \name MV-HEVC: the second view is a second layer of the stream
 * @{
 */

namespace DETAIL
{
inline constexpr int HEVC_NAL_VPS = 32;
inline constexpr int HEVC_NAL_SPS = 33;
inline constexpr int HEVC_NAL_PPS = 34;
//! scalability_mask_flag[1], multiview, of the 16 flags as they are read (the first one highest)
inline constexpr uint32_t HEVC_SCALABILITY_MULTIVIEW = 1u << 14;

/*!
 * \brief The bits of a NAL unit as its syntax has them: without the bytes that the stream
 *        inserts so that no start code stands inside a unit (emulation_prevention_three_byte)
 *
 * Reading past the end gives zeros and is remembered: a field that was not all there makes the
 * whole reading worth nothing (Ok()).
 */
class Rbsp
{
public:
  //! \param skip bytes of the unit not read (its header)
  Rbsp(const uint8_t* nal, size_t size, size_t skip)
  {
    m_data.reserve(size);
    unsigned int zeros = 0;
    for (size_t i = skip; i < size; ++i)
    {
      if (zeros >= 2 && nal[i] == 3)
      {
        zeros = 0;
        continue;
      }
      m_data.push_back(nal[i]);
      zeros = nal[i] == 0 ? zeros + 1 : 0;
    }
  }

  uint32_t Bits(unsigned int count)
  {
    uint32_t value = 0;
    for (unsigned int i = 0; i < count; ++i)
    {
      uint32_t bit = 0;
      if (m_bit / 8 < m_data.size())
        bit = (m_data[m_bit / 8] >> (7 - m_bit % 8)) & 1;
      else
        m_overrun = true;
      ++m_bit;
      value = value << 1 | bit;
    }
    return value;
  }
  bool Bit() { return Bits(1) != 0; }
  void Skip(size_t count)
  {
    m_bit += count;
    if (m_bit > 8 * m_data.size())
      m_overrun = true;
  }
  //! An Exp-Golomb code (ue(v)) of up to 31 leading zeros; a longer one is no reading
  uint32_t Ue()
  {
    unsigned int zeros = 0;
    while (!Bit())
    {
      if (++zeros > 31 || m_overrun)
      {
        m_overrun = true;
        return 0;
      }
    }
    return static_cast<uint32_t>((uint64_t{1} << zeros) - 1 + Bits(zeros));
  }
  void Align() { m_bit = (m_bit + 7) / 8 * 8; }
  bool Ok() const { return !m_overrun; }

private:
  std::vector<uint8_t> m_data;
  size_t m_bit{0};
  bool m_overrun{false};
};

//! profile_tier_level() (ITU-T H.265 7.3.3), skipped
inline void SkipProfileTierLevel(Rbsp& bits, bool profilePresent, unsigned int maxSubLayersMinus1)
{
  // general_profile_space to general_inbld_flag: 88 bits whatever the profile says
  if (profilePresent)
    bits.Skip(88);
  bits.Skip(8); // general_level_idc
  bool profile[8] = {};
  bool level[8] = {};
  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    profile[i] = bits.Bit();
    level[i] = bits.Bit();
  }
  if (maxSubLayersMinus1 > 0)
    bits.Skip(2 * (8 - maxSubLayersMinus1)); // reserved_zero_2bits
  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    if (profile[i])
      bits.Skip(88);
    if (level[i])
      bits.Skip(8);
  }
}

//! sub_layer_hrd_parameters() (E.2.3), skipped
inline void SkipSubLayerHrd(Rbsp& bits, unsigned int cpbCount, bool subPicture)
{
  for (unsigned int i = 0; i < cpbCount; ++i)
  {
    bits.Ue(); // bit_rate_value_minus1
    bits.Ue(); // cpb_size_value_minus1
    if (subPicture)
    {
      bits.Ue(); // cpb_size_du_value_minus1
      bits.Ue(); // bit_rate_du_value_minus1
    }
    bits.Skip(1); // cbr_flag
  }
}

//! hrd_parameters() (E.2.2), skipped; false where a count is beyond what it may be
inline bool SkipHrd(Rbsp& bits, bool commonInfPresent, unsigned int maxSubLayersMinus1)
{
  bool nal = false;
  bool vcl = false;
  bool subPicture = false;
  if (commonInfPresent)
  {
    nal = bits.Bit();
    vcl = bits.Bit();
    if (nal || vcl)
    {
      subPicture = bits.Bit();
      if (subPicture)
        bits.Skip(8 + 5 + 1 + 5);
      bits.Skip(4 + 4); // bit_rate_scale, cpb_size_scale
      if (subPicture)
        bits.Skip(4); // cpb_size_du_scale
      bits.Skip(5 + 5 + 5);
    }
  }
  for (unsigned int i = 0; i <= maxSubLayersMinus1; ++i)
  {
    const bool fixedGeneral = bits.Bit();
    const bool fixedWithinCvs = fixedGeneral ? true : bits.Bit();
    bool lowDelay = false;
    if (fixedWithinCvs)
      bits.Ue(); // elemental_duration_in_tc_minus1
    else
      lowDelay = bits.Bit();
    unsigned int cpbCount = 1;
    if (!lowDelay)
    {
      const uint32_t minus1 = bits.Ue();
      if (minus1 > 31)
        return false;
      cpbCount = minus1 + 1;
    }
    if (nal)
      SkipSubLayerHrd(bits, cpbCount, subPicture);
    if (vcl)
      SkipSubLayerHrd(bits, cpbCount, subPicture);
  }
  return bits.Ok();
}

/*!
 * \brief The layer of the second view, where a video parameter set declares a stream of two
 *        views that FFmpeg's HEVC decoder decodes
 * \param nal the set, with its header of two bytes
 * \return the nuh_layer_id of the second view; nothing where the set declares anything else
 *
 * What that decoder takes (libavcodec/hevc/ps.c, decode_vps_ext()): a base layer in the stream
 * (vps_base_layer_internal_flag and vps_base_layer_available_flag), two layers and no more
 * (vps_max_layers_minus1 equal to 1), at most two layer sets, and an extension of the set whose
 * only scalability is multiview. A set that declares one layer is one of a 2D stream; one of
 * three views or more, of another scalability (spatial, SNR, depth) or of an auxiliary layer (an
 * alpha channel, which x265 also marks as multiview) is not a stereoscopic pair that the decoder
 * gives: that stream stays the 2D stream it always was. The fields are read as ITU-T H.265 7.3.2.1
 * and F.7.3.2.1.1 lay them out, up to the layer of the second view
 * (layer_id_in_nuh[1], or 1 where the set does not say it).
 */
inline std::optional<int> SecondViewLayerOfVps(const uint8_t* nal, size_t size)
{
  if (!nal || size < 6)
    return std::nullopt;
  Rbsp bits(nal, size, 2);
  bits.Skip(4); // vps_video_parameter_set_id
  const bool baseInternal = bits.Bit();
  const bool baseAvailable = bits.Bit();
  const uint32_t maxLayersMinus1 = bits.Bits(6);
  const uint32_t maxSubLayersMinus1 = bits.Bits(3);
  bits.Skip(1); // vps_temporal_id_nesting_flag
  if (!baseInternal || !baseAvailable || maxLayersMinus1 != 1 || maxSubLayersMinus1 > 6 ||
      bits.Bits(16) != 0xffff)
    return std::nullopt;

  SkipProfileTierLevel(bits, true, maxSubLayersMinus1);
  const bool orderingPresent = bits.Bit();
  for (uint32_t i = orderingPresent ? 0 : maxSubLayersMinus1; i <= maxSubLayersMinus1; ++i)
  {
    bits.Ue(); // vps_max_dec_pic_buffering_minus1
    bits.Ue(); // vps_max_num_reorder_pics
    bits.Ue(); // vps_max_latency_increase_plus1
  }
  const uint32_t maxLayerId = bits.Bits(6);
  const uint32_t layerSetsMinus1 = bits.Ue();
  if (layerSetsMinus1 > 1)
    return std::nullopt;
  bits.Skip(static_cast<size_t>(layerSetsMinus1) * (maxLayerId + 1)); // layer_id_included_flag
  if (bits.Bit()) // vps_timing_info_present_flag
  {
    bits.Skip(32 + 32); // vps_num_units_in_tick, vps_time_scale
    if (bits.Bit()) // vps_poc_proportional_to_timing_flag
      bits.Ue();
    const uint32_t hrdCount = bits.Ue();
    if (hrdCount > layerSetsMinus1 + 1)
      return std::nullopt;
    for (uint32_t i = 0; i < hrdCount; ++i)
    {
      bits.Ue(); // hrd_layer_set_idx
      const bool common = i == 0 ? true : bits.Bit();
      if (!SkipHrd(bits, common, maxSubLayersMinus1))
        return std::nullopt;
    }
  }
  if (!bits.Bit()) // vps_extension_flag: a set of one layer
    return std::nullopt;
  bits.Align(); // vps_extension_alignment_bit_equal_to_one

  // vps_extension()
  SkipProfileTierLevel(bits, false, maxSubLayersMinus1);
  const bool splitting = bits.Bit();
  if (bits.Bits(16) != HEVC_SCALABILITY_MULTIVIEW)
    return std::nullopt;
  unsigned int dimensionLength = 5;
  if (!splitting)
    dimensionLength = bits.Bits(3) + 1; // dimension_id_len_minus1[0]
  int layer = 1;
  if (bits.Bit()) // vps_nuh_layer_id_present_flag
    layer = static_cast<int>(bits.Bits(6)); // layer_id_in_nuh[1]
  if (!splitting)
    bits.Skip(dimensionLength); // dimension_id[1][0]
  if (!bits.Ok() || layer <= 0 || layer > 62)
    return std::nullopt;
  return layer;
}

//! The type and the layer of a NAL unit of HEVC, from its header of two bytes
struct HevcNal
{
  int type{-1};
  int layer{-1};
};

inline HevcNal HevcNalHeader(const uint8_t* nal, size_t size)
{
  if (!nal || size < 2 || (nal[0] & 0x80))
    return {};
  return {(nal[0] >> 1) & 0x3f, ((nal[0] & 1) << 5) | (nal[1] >> 3)};
}

/*!
 * \brief Calls \p each with every NAL unit of the private data of an HEVC track: a record of
 *        the form of 'hvcC' (ISO/IEC 14496-15 8.3.3), with the arrays that FFmpeg appends to it
 *        from 'lhvC', or units behind start codes (MPEG-TS, an elementary stream)
 * \return false where the data ends before what it announces
 */
template<typename Each>
bool ForEachHevcNal(const uint8_t* data, size_t size, Each each)
{
  if (!data || size < 4)
    return false;
  if (data[0] == 1)
  {
    if (size < 23)
      return false;
    size_t pos = 23;
    for (unsigned int array = data[22]; array; --array)
    {
      if (size - pos < 3)
        return false;
      size_t count = Be16(data + pos + 1);
      pos += 3;
      for (; count; --count)
      {
        if (size - pos < 2)
          return false;
        const size_t length = Be16(data + pos);
        pos += 2;
        if (size - pos < length)
          return false;
        each(data + pos, length);
        pos += length;
      }
    }
    return true;
  }
  // start codes of three bytes (one of four is one of three behind a zero)
  size_t start = 0;
  bool open = false;
  for (size_t i = 0; i + 3 <= size; ++i)
  {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
      continue;
    if (open)
    {
      size_t end = i;
      while (end > start && data[end - 1] == 0)
        --end;
      each(data + start, end - start);
    }
    start = i + 3;
    open = true;
    i += 2;
  }
  if (!open)
    return false;
  each(data + start, size - start);
  return true;
}
} // namespace DETAIL

/*!
 * \brief The layer of the second view of an HEVC track, where its private data declares one that
 *        FFmpeg's HEVC decoder decodes and carries the parameter sets that decode it
 *
 * A stream of two views says so in its video parameter set (DETAIL::SecondViewLayerOfVps()). The
 * second view is decoded with a sequence and a picture parameter set of its own layer: an MP4 or
 * MOV file has them in its box 'lhvC', which FFmpeg appends to the record of the base view, and a
 * track of another container in its private data, in its packets, or nowhere. A track that is
 * opened with them in its private data is one of two views from its start. One whose private
 * data does not have them (a Matroska file made by a muxer that keeps the base layer's sets
 * only, which FFmpeg's and mkvmerge do) is not taken as one of two views before its packets
 * show them, ahead of the first picture of the second view (LookInPacket()): taking it so on a
 * guess would switch a 3D display to 3D and back once its first packets were decoded, or never
 * show its second view. Where they are nowhere, it stays the 2D stream it always was, and the
 * log says why (MvHevcDeclared()).
 */
inline std::optional<int> MvHevcSecondLayer(const uint8_t* data, size_t size)
{
  std::optional<int> layer;
  bool sps[64] = {};
  bool pps[64] = {};
  const bool whole = DETAIL::ForEachHevcNal(
      data, size,
      [&](const uint8_t* nal, size_t length)
      {
        const DETAIL::HevcNal header = DETAIL::HevcNalHeader(nal, length);
        if (header.type == DETAIL::HEVC_NAL_VPS && header.layer == 0 && !layer)
          layer = DETAIL::SecondViewLayerOfVps(nal, length);
        else if (header.type == DETAIL::HEVC_NAL_SPS && header.layer >= 0)
          sps[header.layer] = true;
        else if (header.type == DETAIL::HEVC_NAL_PPS && header.layer >= 0)
          pps[header.layer] = true;
      });
  if (!whole || !layer || !sps[*layer] || !pps[*layer])
    return std::nullopt;
  return layer;
}

/*!
 * \brief The layer of the second view that the private data of an HEVC track declares, with or
 *        without the parameter sets that decode it
 */
inline std::optional<int> MvHevcDeclaredLayer(const uint8_t* data, size_t size)
{
  std::optional<int> layer;
  DETAIL::ForEachHevcNal(data, size,
                         [&](const uint8_t* nal, size_t length)
                         {
                           const DETAIL::HevcNal header = DETAIL::HevcNalHeader(nal, length);
                           if (header.type == DETAIL::HEVC_NAL_VPS && header.layer == 0 && !layer)
                             layer = DETAIL::SecondViewLayerOfVps(nal, length);
                         });
  return layer;
}

/*!
 * \brief Whether the private data of an HEVC track declares a second view, with or without the
 *        parameter sets that decode it (for the log: MvHevcSecondLayer() decides)
 */
inline bool MvHevcDeclared(const uint8_t* data, size_t size)
{
  return MvHevcDeclaredLayer(data, size).has_value();
}

/*!
 * \name The parameter sets of the second view in the stream
 *
 * A Matroska track of MV-HEVC carries the parameter sets of its base layer in its private data,
 * and those of the second layer only where its muxer kept them there, which FFmpeg's and
 * mkvmerge's do not (MvHevcSecondLayer()). Where the stream it was made of had them in band
 * (an elementary stream, an MP4 file of the sample entry 'hev1'), they are in the packets too,
 * before the first picture of their layer: the demuxer looks for them in the first packets, and
 * where they come before that picture, the track is opened again as one of two views, with them
 * added to its private data as 'lhvC' would have added them (HvccWithSets()). That happens
 * before the first picture is shown, so the display switches to 3D once. Where the first
 * picture of the second layer comes without them, the track stays the 2D stream it was: its
 * second view would not be decoded there, and a later switch to 3D is what is avoided.
 * @{
 */

//! The packets of the track that are looked through before the search is given up
inline constexpr unsigned int IN_BAND_PACKETS = 120;
//! The parameter sets of the layer that are kept at most (ITU-T H.265: 16 sequence parameter
//! sets, 64 picture parameter sets)
inline constexpr size_t IN_BAND_SPS_MAX = 16;
inline constexpr size_t IN_BAND_PPS_MAX = 64;

//! What a search through the packets of a track has seen
struct InBandSearch
{
  int layer{1}; //!< the nuh_layer_id of the second view (MvHevcDeclaredLayer())
  unsigned int lengthSize{4}; //!< the bytes of the length of each NAL unit of a packet
  unsigned int packets{0};
  std::vector<std::vector<uint8_t>> sps; //!< the sequence parameter sets of the layer, each once
  std::vector<std::vector<uint8_t>> pps; //!< ... and its picture parameter sets
};

enum class InBand
{
  LOOKING, //!< nothing decided yet
  FOUND, //!< the sets came before the first picture of the layer
  NOT_THERE, //!< they did not: the track stays 2D
};

/*!
 * \brief The bytes of the length of a NAL unit in the samples of a track whose private data is a
 *        record of the form of 'hvcC' (lengthSizeMinusOne + 1: 1, 2 or 4); nothing for any other
 */
inline std::optional<unsigned int> HvccLengthSize(const uint8_t* data, size_t size)
{
  if (!data || size < 23 || data[0] != 1)
    return std::nullopt;
  const unsigned int length = (data[21] & 3u) + 1;
  if (length == 3)
    return std::nullopt;
  return length;
}

/*!
 * \brief Looks through one packet of the track, its NAL units in their order
 *
 * A packet that does not hold together (a length beyond its end) ends the search: nothing that
 * follows in it can be read as the decoder reads it.
 */
inline InBand LookInPacket(InBandSearch& search, const uint8_t* data, size_t size)
{
  if (search.lengthSize < 1 || search.lengthSize > 4)
    return InBand::NOT_THERE;
  ++search.packets;
  const auto addOnce =
      [](std::vector<std::vector<uint8_t>>& sets, const uint8_t* nal, size_t length, size_t most)
  {
    for (const auto& set : sets)
      if (set.size() == length && std::equal(set.begin(), set.end(), nal))
        return;
    if (sets.size() < most)
      sets.emplace_back(nal, nal + length);
  };
  size_t pos = 0;
  while (data && size - pos >= search.lengthSize)
  {
    size_t length = 0;
    for (unsigned int i = 0; i < search.lengthSize; ++i)
      length = length << 8 | data[pos + i];
    pos += search.lengthSize;
    if (length > size - pos)
      return InBand::NOT_THERE;
    const DETAIL::HevcNal header = DETAIL::HevcNalHeader(data + pos, length);
    if (header.layer == search.layer)
    {
      if (header.type == DETAIL::HEVC_NAL_SPS)
        addOnce(search.sps, data + pos, length, IN_BAND_SPS_MAX);
      else if (header.type == DETAIL::HEVC_NAL_PPS)
        addOnce(search.pps, data + pos, length, IN_BAND_PPS_MAX);
      else if (header.type >= 0 && header.type < 32) // a slice of the layer (VCL)
        return !search.sps.empty() && !search.pps.empty() ? InBand::FOUND : InBand::NOT_THERE;
    }
    pos += length;
  }
  return search.packets >= IN_BAND_PACKETS ? InBand::NOT_THERE : InBand::LOOKING;
}

/*!
 * \brief A record of the form of 'hvcC' with the sets that a search found appended to it, as
 *        FFmpeg appends those of 'lhvC' (one array of each type, numOfArrays counting them)
 * \return nothing where it cannot be made: not such a record, or too many arrays
 */
inline std::vector<uint8_t> HvccWithSets(const uint8_t* record,
                                         size_t size,
                                         const InBandSearch& search)
{
  std::vector<uint8_t> out;
  if (!HvccLengthSize(record, size) || search.sps.empty() || search.pps.empty() || record[22] > 253)
    return out;
  out.assign(record, record + size);
  for (const auto* sets : {&search.sps, &search.pps})
  {
    const int type = sets == &search.sps ? DETAIL::HEVC_NAL_SPS : DETAIL::HEVC_NAL_PPS;
    out.push_back(static_cast<uint8_t>(type)); // array_completeness 0: they may come in band too
    out.push_back(static_cast<uint8_t>(sets->size() >> 8));
    out.push_back(static_cast<uint8_t>(sets->size() & 0xff));
    for (const auto& set : *sets)
    {
      if (set.size() > 0xffff)
        return {};
      out.push_back(static_cast<uint8_t>(set.size() >> 8));
      out.push_back(static_cast<uint8_t>(set.size() & 0xff));
      out.insert(out.end(), set.begin(), set.end());
    }
  }
  out[22] = static_cast<uint8_t>(out[22] + 2);
  return out;
}
//! @}

//! What the container says of the layout of an HEVC track, as FFmpeg gives it (AVStereo3D: from
//! the boxes 'vexu', 'eyes' and 'stri' of MP4 and MOV, from StereoMode of Matroska)
enum class ContainerLayout
{
  NONE, //!< nothing (no AVStereo3D)
  //! both eyes, not within the picture (AV_STEREO3D_UNSPEC with both eyes, as 'stri' says it, or
  //! AV_STEREO3D_FRAMESEQUENCE, as Matroska's "both eyes in one block")
  TWO_VIEWS,
  ONE_EYE, //!< ... one eye only ('stri' with the left or the right eye alone)
  OTHER, //!< a layout within the picture (side by side, top and bottom...), or 2D
};

/*!
 * \brief The eye of the base view of an HEVC track of two views, by what its container says
 * \param inverted the container says that the eyes are the other way round
 *        (AV_STEREO3D_FLAG_INVERT: eye_views_reversed of 'stri', or Matroska's "right eye first")
 * \param stereoMode what Kodi read of the track's StereoMode, in the words of Matroska, where
 *        there was no AVStereo3D
 *
 * The base view is the left eye (Apple's HEVC Stereo Video Profile: the hero eye aside, the
 * first view of the stream is the left one) unless the container says that the eyes are the
 * other way round. A container that says that the track is one eye, or names a layout within the
 * picture, contradicts two views: the track stays the 2D stream it always was. The stream itself
 * may say which eye each view is, in its 3D reference displays information
 * (EyeOfBaseView(): that is believed first).
 */
inline std::optional<BaseEye> BaseEyeOfHevcContainer(ContainerLayout layout,
                                                     bool inverted,
                                                     std::string_view stereoMode)
{
  switch (layout)
  {
    case ContainerLayout::NONE:
      return BaseEyeOfContainer(stereoMode);
    case ContainerLayout::TWO_VIEWS:
      return inverted ? BaseEye::RIGHT : BaseEye::LEFT;
    case ContainerLayout::ONE_EYE:
    case ContainerLayout::OTHER:
      break;
  }
  return std::nullopt;
}

//! What a picture of the base view says of its own eye (the 3D reference displays information
//! SEI of MV-HEVC, which FFmpeg gives as AVStereo3D of the type AV_STEREO3D_FRAMESEQUENCE with
//! the view of the picture)
enum class PictureEye
{
  UNSAID,
  LEFT,
  RIGHT,
};

/*!
 * \brief The eye of the base view of a picture: what the stream says of it, else what the
 *        container says
 *
 * The stream is believed first: its 3D reference displays information names the left and the
 * right view by their view ids (ITU-T H.265 G.14.3.1), written by the encoder that made the
 * views, where a container's word may come from a later step that knew less.
 */
constexpr BaseEye EyeOfBaseView(BaseEye container, PictureEye stream)
{
  return stream == PictureEye::LEFT    ? BaseEye::LEFT
         : stream == PictureEye::RIGHT ? BaseEye::RIGHT
                                       : container;
}

//! @}

//! The values of the setting for the two views (videoplayer.hades3dmvc): never,
inline constexpr int SETTING_OFF = 0;
//! ... where the display says that it takes stereoscopic 3D, or shows two pictures side by side
//! (Hades: CWinSystem::ShowsTwoPictures(), AR glasses in 3D),
inline constexpr int SETTING_AUTOMATIC = 1;
//! ... on any display
inline constexpr int SETTING_ALWAYS = 2;

/*!
 * \brief Whether the setting has both views of a stream decoded
 * \param setting its value; one that is none of the three is taken as off
 * \param stereoDisplay the display says that it takes stereoscopic 3D
 *
 * Decoding the second view takes the decoding of the video from the hardware, and makes of it
 * a stereoscopic video, with all that Kodi asks and does for one. Where nothing says that the
 * second view can be shown, a video of two views stays the 2D video that it always was, unless
 * the user says otherwise (for anaglyph glasses, or for a 3D display that does not say what it
 * is).
 */
constexpr bool Allowed(int setting, bool stereoDisplay)
{
  return setting == SETTING_ALWAYS || (setting == SETTING_AUTOMATIC && stereoDisplay);
}

/*!
 * \brief Whether a Dolby Vision stream of two views is kept to one view: its base layer is in
 *        IPT-PQ-c2 (profile 20 with base layer signal compatibility 0, which Dolby defines as
 *        profile 5 does: "None, Dolby Vision proprietary 10 bit", IPT-PQ-C2 of SMPTE ST 2128)
 *
 * Such a picture is no picture by itself: shown as it is, its colours are wrong (green and
 * purple). Only the Dolby Vision bridge rebuilds it, and no display takes Dolby Vision in 3D over
 * HDMI. Hades: the bridge rebuilds a 3D picture a view at a time, each view as the same picture in
 * 2D (KODI::UTILS::STEREO3D), where the window system can copy the views out
 * (CWinSystemBase::RebuildsDolbyVisionIn3D(): rebuiltIn3D); both views are decoded then, and the
 * film goes out in 3D, rebuilt as HDR10 or mapped to SDR. Elsewhere its base view plays alone, in
 * 2D, rebuilt with its metadata (DVBRIDGE::BaseLayerIsNoPicture()). A profile 20 stream whose
 * base layer is HLG (compatibility 4) is a picture by itself, and goes as any other stream of two
 * views.
 */
constexpr bool KeptToOneView(int dvProfile, int dvCompatibility, bool rebuiltIn3D = false)
{
  return dvProfile == 20 && dvCompatibility == 0 && !rebuiltIn3D;
}

/*!
 * \name The graphics card of NVIDIA, decoding both views
 *
 * NVIDIA's video decoder (NVDEC) decodes the two layers of MV-HEVC where FFmpeg (9.1 on,
 * nvdec_hevc.c) gives it the fields of the Video Codec SDK 13.1 that say the layer of each
 * picture and its references in the other layer. The SDK asks for driver 610 or later (its
 * Read Me: "Driver version 610 and above", Linux and Windows): an older driver does not know
 * those fields and would decode the slices of the second view as pictures of the first. So
 * NVDEC is asked for the two views only with such a driver (Hades: the 620 series for Turing
 * and later; the 580 series of the older cards is not), and only through the copy back to
 * memory that the processor's path ends in: the views are copied from the card, put side by
 * side as the processor's are, and shown the same way. Where NVDEC cannot be had or fails, the
 * processor decodes both views; where that does not keep up, the base view plays alone (2D).
 * @{
 */

//! The first driver series whose NVDEC takes the two layers of MV-HEVC (Video Codec SDK 13.1)
inline constexpr int NVDEC_TWO_VIEWS_DRIVER = 610;

/*!
 * \brief The series of the NVIDIA driver that is loaded, from what its module says of its
 *        version (/sys/module/nvidia/version: "620.73.04"); nothing where it says nothing
 */
inline std::optional<int> NvidiaDriverSeries(std::string_view version)
{
  int series = 0;
  size_t digits = 0;
  for (; digits < version.size() && version[digits] >= '0' && version[digits] <= '9'; ++digits)
  {
    if (digits >= 6)
      return std::nullopt;
    series = series * 10 + (version[digits] - '0');
  }
  if (digits == 0 || (digits < version.size() && version[digits] != '.'))
    return std::nullopt;
  return series;
}

//! Whether NVDEC is asked for both views of a stream, and why not where it is not
enum class Nvdec
{
  ASKED,
  NOT_HEVC, //!< H.264 MVC: NVDEC has no MVC
  SOFTWARE, //!< the player asked for decoding by the processor
  NOT_ALLOWED, //!< hardware decoding is off (the setting of VAAPI, NVIDIA's other path to NVDEC)
  FAILED_BEFORE, //!< it failed for this stream: the processor decodes both views from then on
  NO_DRIVER, //!< no NVIDIA driver is loaded
  OLD_DRIVER, //!< ... or one before NVDEC_TWO_VIEWS_DRIVER
};

constexpr Nvdec NvdecForTwoViews(bool hevc,
                                 bool softwareAsked,
                                 bool hardwareAllowed,
                                 bool failedBefore,
                                 std::optional<int> driverSeries)
{
  if (!hevc)
    return Nvdec::NOT_HEVC;
  if (softwareAsked)
    return Nvdec::SOFTWARE;
  if (!hardwareAllowed)
    return Nvdec::NOT_ALLOWED;
  if (failedBefore)
    return Nvdec::FAILED_BEFORE;
  if (!driverSeries)
    return Nvdec::NO_DRIVER;
  if (*driverSeries < NVDEC_TWO_VIEWS_DRIVER)
    return Nvdec::OLD_DRIVER;
  return Nvdec::ASKED;
}

//! ... in words for the log
constexpr const char* NvdecWhyNot(Nvdec nvdec)
{
  switch (nvdec)
  {
    case Nvdec::ASKED:
      return "asked";
    case Nvdec::NOT_HEVC:
      return "not HEVC";
    case Nvdec::SOFTWARE:
      return "the player asked for decoding by the processor";
    case Nvdec::NOT_ALLOWED:
      return "hardware decoding (VAAPI) is off";
    case Nvdec::FAILED_BEFORE:
      return "it failed for this stream before";
    case Nvdec::NO_DRIVER:
      return "no NVIDIA driver is loaded";
    case Nvdec::OLD_DRIVER:
      return "the NVIDIA driver is older than the 610 series, whose NVDEC takes the two views";
  }
  return "";
}
//! @}

/*!
 * \name The graphics card's decoder for the base view, the processor for the second (MV-HEVC)
 *
 * Where no decoder of the graphics card takes both views of MV-HEVC (only NVDEC does, above),
 * most take its base view: a plain HEVC stream of Main or Main 10, which the decoders of AMD
 * (VCN, Mesa's radeonsi) and of Intel (media-driver) decode through VAAPI as any other; the
 * second view, the layer above, they do not know. Hades' FFmpeg (ffmpeg-9976, the HEVC decoder's
 * option base_layer_decoder) then decodes the base layer with a second decoder of its own on the
 * device that Kodi gives it, copies each of its pictures to memory, and decodes the second view
 * on the processor from them: the processor does about half the work it does for both views
 * (measured: the base view is 47 to 62 % of it). The pictures are those of the processor's own
 * decoding of both views: FFmpeg parses all of the base layer itself (its parameter sets, slice
 * headers, references, order and output), takes only the samples of its pictures from the
 * graphics card, and checks that those are its own, bit for bit, on the first 8 pictures (it
 * decodes them too) and on 4 more about every 480 from a key frame. At the first difference, a
 * picture the card does not give, an error of it, or a picture whose second view predicts its
 * motion from an inter-coded base picture (the card gives no motion), FFmpeg decodes the base
 * layer itself again, says why in the pictures (lavc.hevc.base_layer_error) and marks corrupt
 * any picture it could then not decode as it would have been; Kodi then opens the stream again
 * with the processor decoding both views, as before (HybridSaw()).
 *
 * When: never where NVDEC takes both views; else as the setting says (HYBRID_DEFAULT): only for a
 * stream whose two views the processor alone did not decode in time, in place of its base view
 * alone in 2D, or for every stream from its start. The processor alone decodes both views of any
 * other stream as before. Where the card does not keep up either, what each way took decides
 * (AfterSlow()): the processor alone again where the card took longer, 2D otherwise.
 * @{
 */

//! The option of FFmpeg's HEVC decoder that has the base layer decoded by a second decoder, on
//! the device of AVCodecContext::hw_device_ctx
inline constexpr const char* BASE_LAYER_OPTION = "base_layer_decoder";
inline constexpr const char* BASE_LAYER_SEPARATE = "separate";
//! What each picture says of its base view: "separate" (the card's), "checking" (decoded by the
//! processor and compared with the card's) or "internal" (the processor's)
inline constexpr const char* BASE_LAYER_KEY = "lavc.hevc.base_layer";
//! ... the pictures of the card found the same as the processor's so far
inline constexpr const char* BASE_LAYER_CHECKS_KEY = "lavc.hevc.base_layer_checks";
//! ... and, once the card's decoder was given up, why
inline constexpr const char* BASE_LAYER_ERROR_KEY = "lavc.hevc.base_layer_error";

//! The setting of the graphics card's decoder for the base view (videoplayer.hades3dmvcbase): never,
inline constexpr int HYBRID_NEVER = 0;
//! ... only for a stream whose two views the processor alone did not decode in time, in place of
//! playing its base view alone in 2D (the processor decodes both views otherwise, as in 1.2.2)
inline constexpr int HYBRID_WHERE_SLOW = 1;
//! ... for every stream, from its start (the processor's work halved, once the card's pictures
//! are found the same as its own)
inline constexpr int HYBRID_ALWAYS = 2;
//! The default of that setting (system/settings/settings.xml has the same value): where the
//! processor does not keep up, until a test on hardware has shown that the card's pictures are the
//! processor's, that nothing is dropped and that the processor works less with it (then: always)
inline constexpr int HYBRID_DEFAULT = HYBRID_WHERE_SLOW;

//! Whether the graphics card's decoder is asked for the base view, and why not where it is not
enum class HybridBase
{
  ASKED,
  NOT_HEVC, //!< H.264 MVC
  SOFTWARE, //!< the player asked for decoding by the processor
  NOT_ALLOWED, //!< hardware decoding of HEVC is off (the settings of VAAPI)
  FAILED_BEFORE, //!< it was given up for this stream: the processor decodes both views
  SLOWER, //!< this stream did not keep up with it, nor took less than the processor (AfterSlow())
  NVDEC, //!< NVIDIA's decoder takes both views
  TURNED_OFF, //!< the setting says never
  PROCESSOR_KEEPS_UP, //!< the setting says where the processor does not keep up, and it has
  NO_DEVICE, //!< no VAAPI device of the display could be had
};

/*!
 * \param setting the value of videoplayer.hades3dmvcbase (HYBRID_*); another is taken as the
 *        default
 * \param processorSlow the processor alone did not decode both views of this stream in time
 * \param slowerBefore with the card this stream took longer than with the processor alone
 */
constexpr HybridBase HybridBaseForTwoViews(bool hevc,
                                           bool softwareAsked,
                                           bool hardwareAllowed,
                                           bool failedBefore,
                                           bool nvdecAsked,
                                           int setting,
                                           bool processorSlow,
                                           bool device,
                                           bool slowerBefore)
{
  const int wanted =
      setting == HYBRID_NEVER || setting == HYBRID_WHERE_SLOW || setting == HYBRID_ALWAYS
          ? setting
          : HYBRID_DEFAULT;
  // (in this order: the first that holds is the reason)
  return !hevc                                           ? HybridBase::NOT_HEVC
         : softwareAsked                                 ? HybridBase::SOFTWARE
         : !hardwareAllowed                              ? HybridBase::NOT_ALLOWED
         : failedBefore                                  ? HybridBase::FAILED_BEFORE
         : slowerBefore                                  ? HybridBase::SLOWER
         : nvdecAsked                                    ? HybridBase::NVDEC
         : wanted == HYBRID_NEVER                        ? HybridBase::TURNED_OFF
         : wanted == HYBRID_WHERE_SLOW && !processorSlow ? HybridBase::PROCESSOR_KEEPS_UP
         : !device                                       ? HybridBase::NO_DEVICE
                                                         : HybridBase::ASKED;
}

//! ... in words for the log
constexpr const char* HybridBaseWhyNot(HybridBase hybrid)
{
  switch (hybrid)
  {
    case HybridBase::ASKED:
      return "asked";
    case HybridBase::NOT_HEVC:
      return "not HEVC";
    case HybridBase::SOFTWARE:
      return "the player asked for decoding by the processor";
    case HybridBase::NOT_ALLOWED:
      return "hardware decoding of HEVC (VAAPI) is off";
    case HybridBase::FAILED_BEFORE:
      return "it was given up for this stream before";
    case HybridBase::SLOWER:
      return "this stream did not keep up with it, and the processor alone was not found slower";
    case HybridBase::NVDEC:
      return "NVIDIA's decoder takes both views";
    case HybridBase::TURNED_OFF:
      return "the setting says never";
    case HybridBase::PROCESSOR_KEEPS_UP:
      return "asked only where the processor alone does not keep up (the setting), and it has";
    case HybridBase::NO_DEVICE:
      return "the display's graphics card has no VAAPI device";
  }
  return "";
}

/*!
 * \brief What each way of decoding both views without NVDEC took for a pair of pictures of a
 *        stream, measured where it did not keep up (CMultiviewPacker::SlowMs()), and what was
 *        decided from it (AfterSlow())
 */
struct HybridTimes
{
  double processorMs{0.0}; //!< the processor alone; 0 where it was not found slow
  double cardMs{0.0}; //!< the card for the base view and the processor for the second; the same
  bool tried{false}; //!< the card was asked because the processor alone did not keep up
  bool slower{false}; //!< the card did not take less: it is not asked for this stream again
};

//! How a stream whose two views were not decoded in time goes on (AfterSlow())
enum class WhenSlow
{
  WITH_CARD, //!< opened again with the graphics card's decoder for the base view
  WITHOUT_CARD, //!< opened again with the processor alone for both views
  BASE_VIEW, //!< its base view alone, in 2D
};

/*!
 * \brief The two views of a stream were not decoded in time: how it goes on
 * \param times what is known of the stream; what was measured and decided now is added
 * \param withCard the graphics card's decoder gave the base view
 * \param pairMs the time that the player waited in the decoder for a pair of pictures (0: not
 *        known)
 * \param wouldBe HybridBaseForTwoViews() with processorSlow and what is known of the device
 *
 * The card's decoder is not faster on every computer: its pictures have to be copied out of the
 * card, which some do slowly, above all while their clock is low (a Radeon 780M: 16 to 20 ms a
 * pair with it at 48 pictures a second, and 0.1 ms without). So where a stream does not keep up
 * with the card, the time a pair took is compared with the one of the processor alone, and the
 * processor goes on alone where the card took longer, or where the processor was never tried (the
 * setting has the card asked for every stream). Each way is taken up again once at most: a stream
 * that keeps up with neither plays in 2D.
 */
constexpr WhenSlow AfterSlow(HybridTimes& times, bool withCard, double pairMs, HybridBase wouldBe)
{
  if (!withCard)
  {
    times.processorMs = pairMs;
    if (times.tried || times.slower || wouldBe != HybridBase::ASKED)
      return WhenSlow::BASE_VIEW;
    times.tried = true;
    return WhenSlow::WITH_CARD;
  }
  times.cardMs = pairMs;
  if (times.processorMs > 0.0 && times.cardMs < times.processorMs)
    return WhenSlow::BASE_VIEW;
  times.slower = true;
  return WhenSlow::WITHOUT_CARD;
}

//! What Kodi does with what a picture says of its base view (HybridSaw())
enum class HybridStep
{
  NONE,
  FIRST_SEPARATE, //!< the first picture whose base view the card gave: it is said in the log
  GIVEN_UP, //!< given up before the card gave one: the processor goes on with both, said once
  REOPEN, //!< given up after: the stream is opened again with the processor decoding both views
};

//! The pictures of a stream seen so far (HybridSaw())
struct HybridState
{
  bool separate{false};
  bool givenUp{false};
};

/*!
 * \brief A picture of the decoder of both views came out: what it says of its base view
 * \param mode its BASE_LAYER_KEY, empty where it has none
 * \param error its BASE_LAYER_ERROR_KEY, empty where it has none
 *
 * A card's decoder given up before any of its pictures was used leaves pictures that are all the
 * processor's: nothing to do but say it. Given up after, FFmpeg decodes as it would have from the
 * next key frame, but a picture before that may not be (it is then marked corrupt, or not
 * decoded): the stream is opened again at once, the processor decoding both views, and the player
 * sends the packets since the last key frame again (as where NVDEC is given up). (FFmpeg marks a
 * picture corrupt for this only after it gave the card up, so the error says it first.) A picture
 * whose base view the card gave and that says the error was set up before the card's decoder was
 * given up and returned after (FFmpeg marks it as it is returned): it may hold the card's wrong
 * picture, so it is not shown either, and the stream is opened again, also where it is the first
 * picture of the card that Kodi sees.
 */
inline HybridStep HybridSaw(HybridState& state, std::string_view mode, std::string_view error)
{
  if (state.givenUp)
    return HybridStep::NONE;
  if (!error.empty())
  {
    state.givenUp = true;
    return state.separate || mode == "separate" ? HybridStep::REOPEN : HybridStep::GIVEN_UP;
  }
  if (mode == "separate" && !state.separate)
  {
    state.separate = true;
    return HybridStep::FIRST_SEPARATE;
  }
  return HybridStep::NONE;
}
//! @}

/*!
 * \brief How far the left eye's picture is moved sideways for the disparity adjustment that a
 *        spatial video of Apple carries, in pixels to the right (the right eye's goes as far the
 *        other way)
 * \param adjustment the adjustment in ten-thousandths of the width of a view, -10000 to 10000
 *        (the box 'dadj' of 'cmfy' in 'eyes', which FFmpeg gives as
 *        AVStereo3D::horizontal_disparity_adjustment over 10000); 0 where there is none
 * \param width the width of a view
 * \param step the pixels that a chroma sample spans across (2 for 4:2:0): the move is a whole
 *        number of them, so that the chroma moves with the luma
 *
 * Apple's "QuickTime and ISO Base Media File Formats and Spatial and Immersive Media" (1.9.8,
 * StereoComfortDisparityAdjustmentBox) maps the value over the width of a view's image and
 * applies half of it to each eye, positive denoting more disparity from the parallel direction,
 * negative toward the viewer; Apple's Compressor says it plainly: "When horizontal disparity is
 * negative, content in the footage appears closer; when it's positive, content seems farther
 * away". Content goes farther when the left eye's picture moves left and the right eye's right.
 * The cameras of a spatial video look in parallel, which puts everything far away at the plane
 * of the screen and everything else in front of it; the adjustment is where its maker put that
 * plane instead, as the Vision Pro shows it.
 */
constexpr int LeftEyeShift(int adjustment, int width, int step)
{
  if (adjustment == 0 || adjustment < -10000 || adjustment > 10000 || width <= 0 || step <= 0)
    return 0;
  // half of adjustment / 10000 of the width, to the nearest whole step (and away from 0 at .5)
  const int64_t numerator = static_cast<int64_t>(adjustment) * width;
  const int64_t denominator = int64_t{20000} * step;
  const int64_t steps = numerator >= 0 ? (numerator + denominator / 2) / denominator
                                       : -((-numerator + denominator / 2) / denominator);
  return static_cast<int>(-steps * step);
}

//! What is known of a track when its stream is made
struct Track
{
  bool h264{false};
  bool hevc{false};
  bool allowed{false}; //!< the setting has both views of such a stream decoded (Allowed())
  bool decoder{false}; //!< this build has the decoder that outputs both views
  const uint8_t* extradata{nullptr}; //!< the private data of the codec
  size_t extradataSize{0};
  std::string_view stereoMode; //!< what the container says of the layout, in the words of Matroska
  //! HEVC: what the container says of the layout as FFmpeg gives it, and whether it says that the
  //! eyes are the other way round (BaseEyeOfHevcContainer())
  ContainerLayout layout{ContainerLayout::NONE};
  bool inverted{false};
  //! HEVC: the Dolby Vision configuration of the track (dv_profile, dv_bl_signal_compatibility_id;
  //! 0 without): KeptToOneView()
  int dvProfile{0};
  int dvCompatibility{0};
  //! Hades: such a stream can be rebuilt in 3D here (KeptToOneView())
  bool rebuiltIn3D{false};
};

/*!
 * \brief Whether a track is decoded as two views, and which eye its base view is then
 *
 * Everything has to hold: any other track is the stream it always was.
 */
inline std::optional<BaseEye> TwoViews(const Track& track)
{
  if (!track.allowed || !track.decoder)
    return std::nullopt;
  if (track.h264)
  {
    if (!HasMvcConfiguration(track.extradata, track.extradataSize))
      return std::nullopt;
    return BaseEyeOfContainer(track.stereoMode);
  }
  if (track.hevc)
  {
    if (KeptToOneView(track.dvProfile, track.dvCompatibility, track.rebuiltIn3D) ||
        !MvHevcSecondLayer(track.extradata, track.extradataSize))
      return std::nullopt;
    return BaseEyeOfHevcContainer(track.layout, track.inverted, track.stereoMode);
  }
  return std::nullopt;
}

/*!
 * \brief Hades: whether a track of two views that plays its base view alone is a 2D video, though its
 *        container names a stereo mode
 *
 * Matroska says "both eyes laced in one block" of a track whose eyes are not within its picture
 * ("block_lr", "block_rl"). With one of them decoded, nothing of the picture is 3D: taken for 3D, it
 * had the output, the mode and the signal of a 3D video, and never native Dolby Vision, where the same
 * film in MP4, whose stereo mode Kodi does not read, plays as the 2D video it is. Any other name is of
 * a layout within the picture, and stays.
 */
constexpr bool OneViewIs2D(std::string_view stereoMode)
{
  return stereoMode == "block_lr" || stereoMode == "block_rl";
}

//! @}

/*!
 * \name The disc
 * @{
 */

/*!
 * \brief What is known before a Blu-ray disc is opened
 *
 * A 3D Blu-ray has its second view in a clip of its own, beside the clip that every player
 * plays. That clip is read where both views of a file would be decoded, and only there.
 */
struct Player
{
  bool allowed{false}; //!< the setting has both views decoded on this display (Allowed())
  bool decoder{false}; //!< this build has the decoder that outputs both views
  bool mono{false}; //!< the user has stereoscopic videos played as 2D (their playback mode)
};

/*!
 * \brief Whether the second view of a 3D Blu-ray disc is wanted
 *
 * Everything has to hold. Where it does not, a disc is opened, listed and played as it always
 * was, whatever it holds: each of the functions below says "as before" then.
 */
constexpr bool DiscWanted(const Player& player)
{
  return player.allowed && player.decoder && !player.mono;
}

/*!
 * \brief Whether a 3D disc is left to find the player and display of 3D
 *
 * The library that plays a disc gives a 3D disc the registers of a 3D player and of a display
 * that shows 3D (libbluray's psr_init_3D(): profile 5, 3D preferred, the four 3D capabilities of
 * the display), unless a profile was announced before (ProfileBeforeOpen()). That is done where
 * the second view is wanted, and where "Simulate a 3D display" is on (bluray.hadessimulate3d,
 * off by default): some 3D discs do not start, or stay on a black screen, on a player that says
 * that its display has no 3D. With the setting and without the second view, such a disc takes
 * its way for 3D and plays its base view, in 2D, as the rest of the video does here.
 *
 * \param wanted the second view is wanted (DiscWanted())
 * \param simulate "Simulate a 3D display" is on
 */
constexpr bool Persona3D(bool wanted, bool simulate)
{
  return wanted || simulate;
}

/*!
 * \brief Whether the player profile is announced before the disc is opened, as it always was
 *
 * Kodi announces the profile of a UHD player (profile 6) before it opens a disc. The library
 * that plays the disc gives a 3D disc the registers of a 3D player (profile 5) when it reads
 * the index of the disc, but not over a profile that was announced: the disc then takes the
 * player for one without 3D, which is what happens today. Only where a disc is left to find the
 * player of 3D (Persona3D()) is the profile held back until the disc has said what it is.
 *
 * \param persona3D Persona3D()
 */
constexpr bool ProfileBeforeOpen(bool persona3D)
{
  return !persona3D;
}

/*!
 * \brief Whether the profile that was held back is announced once the disc is open
 *
 * For every disc that does not declare 3D content: before anything of it plays it has the
 * registers that it always had. A disc that declares 3D content keeps what the library gave it.
 *
 * \param persona3D Persona3D()
 */
constexpr bool ProfileAfterOpen(bool persona3D, bool declares3D)
{
  return persona3D && !declares3D;
}

/*!
 * \brief Whether a disc is read by the demuxer that reads the second view too
 * \param fileinfo the disc is opened for its details or a thumbnail, not to be played
 */
constexpr bool DiscSecondView(bool wanted, bool declares3D, bool fileinfo)
{
  return wanted && declares3D && !fileinfo;
}

/*!
 * \brief Whether what a playlist says of its second view counts when the playlists of a disc
 *        are compared (whether two are the same presentation, and which of two is kept)
 *
 * Where it does not, a playlist with a second view is compared as the playlist without one
 * that it was until now.
 */
constexpr bool PlaylistSecondView(bool wanted)
{
  return wanted;
}

//! The eye of the base view, by the flag of the playlist (MVC_Base_view_R_flag)
constexpr BaseEye BaseEyeOfPlaylist(bool baseViewIsRight)
{
  return baseViewIsRight ? BaseEye::RIGHT : BaseEye::LEFT;
}

//! Reads of the clip of the second view for one picture of the base view, after which that
//! picture goes on without its second view. A read gives an access unit of the second view or
//! nothing of use. The clip is placed up to 13 seconds before the base view, which at 60
//! pictures a second is 780 access units.
inline constexpr unsigned int DISC_READS_PER_PICTURE = 1024;

//! The type of the sub-path of a playlist that names the clips of the second view: the
//! stereoscopic video. (Type 9 is the stereoscopic menu graphics, type 10 another layer.)
inline constexpr unsigned int DISC_SUBPATH_SECOND_VIEW = 8;

//! Whether a sub-path of that type names the second view
constexpr bool IsSecondViewSubPath(unsigned int type)
{
  return type == DISC_SUBPATH_SECOND_VIEW;
}

/*!
 * \brief Which of the clips of a sub play item is the second view of the angle that plays
 * \param angle the angle that plays, counted from 0
 * \param anglesOfPlayItem the clips of the play item, one for each of its angles
 * \param clipsOfSubPlayItem the clips of the sub play item, one for each angle that it has
 *
 * A play item without the angle that plays shows its first one, as the library that plays the
 * disc does. A sub play item without a clip for the angle that is shown has no second view
 * for it: the clip of another angle is another picture.
 */
inline std::optional<size_t> SecondViewClipOfAngle(unsigned int angle,
                                                   size_t anglesOfPlayItem,
                                                   size_t clipsOfSubPlayItem)
{
  const size_t shown = angle < anglesOfPlayItem ? angle : 0;
  if (shown >= clipsOfSubPlayItem)
    return std::nullopt;
  return shown;
}

//! Times that the clip of the second view is placed again at the base view without the two
//! meeting in between, after which the clip is left alone: its base view plays, until a seek,
//! a flush or another clip
inline constexpr unsigned int DISC_PLACEMENTS_WITHOUT_PAIR = 3;

//! Whether the clip of the second view is placed once more
constexpr bool PlacedAgain(unsigned int placedWithoutPair)
{
  return placedWithoutPair < DISC_PLACEMENTS_WITHOUT_PAIR;
}

//! @}

/*!
 * \name The pictures
 * @{
 */

//! The presentation time of a picture that has none
inline constexpr int64_t NO_TIME = std::numeric_limits<int64_t>::min();

//! What tells whether two pictures are the two views of one access unit
struct View
{
  bool hasId{false}; //!< the decoder said which view the picture is
  int id{0};
  int64_t time{NO_TIME};
  int width{0};
  int height{0};
  int format{-1};

  bool operator==(const View&) const = default;
};

/*!
 * \brief Whether a picture is the base view
 *
 * The decoder names the view of each picture when it outputs more than one view; a picture
 * without that name is the only view of its access unit, the base view. The base view of the
 * others is the view of the first picture that had a name: the decoder gives the base view of
 * an access unit before its other view, and gives no other view before it has given a base
 * view. (The decoder also lists the views of the stream, the base view first, but not where
 * its user can read the list while it decodes with several threads.)
 */
inline bool IsBase(const View& view, int baseId)
{
  return !view.hasId || view.id == baseId;
}

/*!
 * \brief Whether two pictures are the two views of one access unit
 *
 * Both are named, as different views, and have the same presentation time; and they can be put
 * side by side. Two pictures without a time are not known to belong together, however they
 * follow each other.
 */
inline bool SameAccessUnit(const View& a, const View& b)
{
  return a.hasId && b.hasId && a.id != b.id && a.time != NO_TIME && a.time == b.time &&
         a.width == b.width && a.height == b.height && a.format == b.format;
}

//! What is done with a picture that comes from the decoder
enum class Step
{
  //! nothing waits: the picture waits for the other view of its access unit
  KEEP,
  //! it is the other view of the picture that waits: the two go out as one picture
  PAIR,
  //! the picture that waits is a base view whose second view did not come: it goes out alone,
  //! and this picture waits
  ALONE_THEN_KEEP,
  //! the picture that waits is a second view whose base view did not come: it is never shown,
  //! and this picture waits
  REPLACE,
};

/*!
 * \brief What is done with a picture, given the one that waits
 *
 * One picture waits at most. The order in which the decoder gives the two views of an access
 * unit is not relied upon; that they have the same time is. A base view that is left without
 * its second view goes out alone, to both eyes; a second view that is left without its base
 * view goes nowhere.
 *
 * \param waiting the picture that waits, if one does
 * \param picture the picture that comes
 * \param baseId the view that is the base view
 */
inline Step Take(const std::optional<View>& waiting, const View& picture, int baseId)
{
  if (!waiting)
    return Step::KEEP;
  if (IsBase(*waiting, baseId) != IsBase(picture, baseId) && SameAccessUnit(*waiting, picture))
    return Step::PAIR;
  return IsBase(*waiting, baseId) ? Step::ALONE_THEN_KEEP : Step::REPLACE;
}

//! When no more pictures come: whether the picture that waits goes out alone (a base view)
inline bool AloneAtEnd(const std::optional<View>& waiting, int baseId)
{
  return waiting && IsBase(*waiting, baseId);
}

//! Whether the base view goes in the left half of the picture of the two
inline bool BaseOnLeft(BaseEye eye)
{
  return eye == BaseEye::LEFT;
}

//! The picture of the two views
struct Packed
{
  int width{0};
  int height{0};
  int sarNum{1};
  int sarDen{1};

  bool operator==(const Packed&) const = default;
};

/*!
 * \brief The size and the shape of the pixels of the picture that holds both views side by side
 *
 * It is twice as wide, and its pixels are half as wide as those of a view: shown at its whole
 * width it has the shape of one view, which is what a picture with both eyes side by side is
 * taken to be (each half is stretched over the whole width). A view whose width is not a whole
 * number of chroma samples cannot be placed at the right, and one of no size or beyond what a
 * picture can be is not packed either.
 *
 * \param chromaShift the binary logarithm of the horizontal subsampling of the chroma planes
 */
inline std::optional<Packed> PackedPicture(
    int width, int height, int sarNum, int sarDen, int chromaShift)
{
  constexpr int LARGEST = 16384;
  if (width <= 0 || height <= 0 || width > LARGEST || height > LARGEST)
    return std::nullopt;
  if (chromaShift < 0 || chromaShift > 4 || (width & ((1 << chromaShift) - 1)))
    return std::nullopt;

  // unknown: square
  if (sarNum <= 0 || sarDen <= 0)
    sarNum = sarDen = 1;
  if (sarDen > std::numeric_limits<int>::max() / 2)
    return std::nullopt;

  Packed packed;
  packed.width = width * 2;
  packed.height = height;
  const int divisor = std::gcd(sarNum, sarDen * 2);
  packed.sarNum = sarNum / divisor;
  packed.sarDen = sarDen * 2 / divisor;
  return packed;
}

//! @}

/*!
 * \name Giving the second view up
 * @{
 */

//! Base views gone out alone, with none ever paired, after which the stream is taken to have
//! no second view that this decoder gives (ten seconds of film)
inline constexpr unsigned int ALONE_UNTIL_GIVEN_UP = 240;

//! Packets in a row that the decoder refused, after which it is taken not to work on the stream
inline constexpr unsigned int REFUSED_UNTIL_GIVEN_UP = 48;

//! Pictures in a row that came without the name of their view, with none ever paired, after
//! which the decoder is taken to give one view of the stream only (two seconds of film: a
//! stream of three views or more, or one whose second view the decoder never learnt of)
inline constexpr unsigned int UNNAMED_UNTIL_GIVEN_UP = 48;

//! Pictures in a row from the decoder of which none went out, after which what it gives is
//! taken to be nothing that can be shown (second views alone: the video would stand still
//! for as long as they come)
inline constexpr unsigned int UNSHOWN_UNTIL_GIVEN_UP = 48;

/*!
 * \brief Whether the stream goes back to the decoder of every other stream, for its base view
 *
 * Not for a second view that is missing for a while once it has been there (a damaged part, the
 * pictures after a seek that wait for the next one that starts from nothing): then the base
 * view goes out alone and the second one is taken again when it comes. Only when it never came,
 * or when the decoder takes nothing, or gives nothing that can be shown: such a stream plays
 * as it did before, with what that decoder has (hardware decoding).
 *
 * \param paired pictures of two views that went out
 * \param alone base views that went out alone
 * \param refusedInARow packets in a row that the decoder refused
 * \param unnamedInARow pictures in a row that came without the name of their view
 * \param unshownInARow pictures in a row from the decoder of which none went out
 */
inline bool GiveUp(uint64_t paired,
                   uint64_t alone,
                   unsigned int refusedInARow,
                   unsigned int unnamedInARow = 0,
                   unsigned int unshownInARow = 0)
{
  return (paired == 0 &&
          (alone >= ALONE_UNTIL_GIVEN_UP || unnamedInARow >= UNNAMED_UNTIL_GIVEN_UP)) ||
         refusedInARow >= REFUSED_UNTIL_GIVEN_UP || unshownInARow >= UNSHOWN_UNTIL_GIVEN_UP;
}

//! Count pictures after a start or seek while the queue fills and the display mode may change.
//! These intervals depend on the video rate. At 48 fps the grace period covers one second.
inline constexpr unsigned int PACE_GRACE = 48;
//! Pictures in each playback window (four seconds at 24 fps, two at 48 fps)
inline constexpr unsigned int PACE_WINDOW = 96;
//! Of them, those that went out while the player was behind, at which a window is a slow one
//! (one picture in eight)
inline constexpr unsigned int PACE_LATE_IN_WINDOW = 12;
//! Consecutive slow windows needed to signal sustained playback delay
inline constexpr unsigned int PACE_SLOW_WINDOWS = 2;

//! Hades: what holds back a playback of two views that falls behind (WhoHoldsBack())
enum class HeldBy
{
  NOTHING, //!< it does not fall behind
  DECODER, //!< the player waits for the decoder of the views
  COPY, //!< the copies of the pictures: out of the graphics card, the two views into one picture
  DRAW, //!< what comes after: the player waits for the pictures before to be uploaded and drawn
};

//! Hades: ... in the word of the player information (PLAYERINFO::ViewsWord()). A decoder that is
//! slow is left, and that is said by what comes after it
constexpr const char* HeldByWord(HeldBy heldBy)
{
  return heldBy == HeldBy::DRAW ? "draw" : heldBy == HeldBy::COPY ? "copy" : "";
}

/*!
 * \brief Hades: where the time from a picture of two views to the next one went, in the thread that
 *        asks the decoder for them (all of them 0: not measured)
 */
struct PairTimes
{
  double decoderMs{0.0}; //!< in the decoder: sending it packets, asking it for pictures
  double copyMs{0.0}; //!< copying: a view out of the graphics card, both views into one picture
  double elapsedMs{0.0}; //!< from the picture before to this one, with all that is not above
  double videoMs{0.0}; //!< and in the video, by the times of the two (0: not known; VideoMs())
};

//! Hades: the share of the time spent neither in the decoder nor in copies (it is spent waiting
//! for a free picture of the render queue) from which it is the drawing that holds back: the
//! render queue is full only where the pictures come sooner than they are drawn
inline constexpr double HELD_BY_DRAW_SHARE = 0.25;
//! Hades: with less than that, the share of the time spent in the decoder from which it is the
//! decoder, and under which it is the copies
inline constexpr double HELD_BY_DECODER_SHARE = 0.25;
//! Hades: the pictures come faster than those of the video by this much: a playback that is late
//! still, for something that is over (a source that stalled, a decoder opened again), and catches up
inline constexpr double CATCHING_UP = 0.95;
//! Hades: a longer time between two pictures is a pause or a source that had nothing: not counted
inline constexpr double PAIR_GAP_MS = 1000.0;

/*!
 * \brief Hades: how long the video lasts from a picture to the next one, by their times in
 *        microseconds and not by the rate that the file declares, which can be wrong
 * \return in milliseconds; 0 where it is not known: a jump, a time that is missing or repeated
 */
constexpr double VideoMs(int64_t before, int64_t now)
{
  if (before == INT64_MIN || now == INT64_MIN || now <= before ||
      now - before >= static_cast<int64_t>(PAIR_GAP_MS * 1000.0))
    return 0.0;
  return static_cast<double>(now - before) / 1000.0;
}

/*!
 * \brief Hades: which stage holds back a playback that falls behind, by where the time went
 *
 * A thread that takes from a stage and gives to the next one waits for the slower of the two.
 * Measured on a Radeon 780M with 3D of 4K per eye at 48 pictures a second (its log): 0.12 ms a
 * picture of wait for the decoder and 28 ms from one to the next; until then such a playback was
 * put down to the processor, the stream opened again with the graphics card's decoder for the base
 * view, and there each picture took 37 ms.
 * Where the time was not measured, it is taken for the decoder. Nothing holds back a playback that
 * catches up: it is late still, and each stage is faster than the video.
 */
inline HeldBy WhoHoldsBack(const PairTimes& times)
{
  if (!(times.elapsedMs > 0.0))
    return HeldBy::DECODER;
  if (times.elapsedMs < CATCHING_UP * times.videoMs)
    return HeldBy::NOTHING;
  const double elsewhere = times.elapsedMs - times.decoderMs - times.copyMs;
  if (elsewhere >= HELD_BY_DRAW_SHARE * times.elapsedMs)
    return HeldBy::DRAW;
  return times.decoderMs >= HELD_BY_DECODER_SHARE * times.elapsedMs ? HeldBy::DECODER
                                                                   : HeldBy::COPY;
}

//! How the pictures of two views keep up with the playback (Paced())
struct Pace
{
  unsigned int seen{0}; //!< pictures since the start or the last seek, up to PACE_GRACE
  unsigned int inWindow{0};
  unsigned int lateInWindow{0};
  unsigned int slowWindows{0}; //!< slow windows in a row that the decoder is to blame for
  // Hades:
  PairTimes window; //!< the times of the window, added up
  unsigned int timed{0}; //!< the pictures that they are of
  PairTimes said; //!< the times of the last whole window, a picture on average
  unsigned int saidLate{0}; //!< the late pictures of the last whole window
  HeldBy heldBy{HeldBy::NOTHING}; //!< what held back the playback in the last whole window
};

/*!
 * \brief Check for sustained playback delay as each picture leaves the decoder. This signal
 *        alone does not identify which stage held back playback.
 * \param late the player was behind when the picture went out: it asked the decoder to drop
 *        pictures to catch up (DVD_CODEC_CTRL_DROP_ANY), which this decoder never does (a view
 *        would be dropped without the other: CDVDVideoCodecFFmpeg::SetCodecControl()), so the
 *        player drops them after they are decoded
 * \param judged the picture counts: the player plays at the normal speed and is not dropping
 *        what comes before the target of a seek
 *
 * Ignore the first PACE_GRACE pictures after a start or seek. The next PACE_SLOW_WINDOWS
 * windows of PACE_WINDOW pictures must each have at least PACE_LATE_IN_WINDOW late pictures.
 * One window that keeps up resets the streak. The caller can try hardware decoding of the
 * base view before switching to 2D.
 *
 * Hades: and only the windows that the decoder is to blame for count (WhoHoldsBack()): another
 * decoder, or one view, changes nothing where the drawing or the copies take the time, and a view
 * is never lost for them.
 * \param times where the time since the picture before went; nothing in it: not measured
 */
inline bool Paced(Pace& pace, bool late, bool judged, const PairTimes& times = {})
{
  if (!judged)
    return false;
  if (pace.seen < PACE_GRACE)
  {
    ++pace.seen;
    return false;
  }
  ++pace.inWindow;
  if (late)
    ++pace.lateInWindow;
  if (times.elapsedMs > 0.0 && times.elapsedMs < PAIR_GAP_MS)
  {
    pace.window.decoderMs += times.decoderMs;
    pace.window.copyMs += times.copyMs;
    pace.window.elapsedMs += times.elapsedMs;
    pace.window.videoMs += times.videoMs;
    ++pace.timed;
  }
  if (pace.inWindow < PACE_WINDOW)
    return false;
  const bool behind = pace.lateInWindow >= PACE_LATE_IN_WINDOW;
  pace.heldBy = behind ? WhoHoldsBack(pace.window) : HeldBy::NOTHING;
  pace.slowWindows = pace.heldBy == HeldBy::DECODER ? pace.slowWindows + 1 : 0;
  const double pictures = pace.timed ? pace.timed : 1.0;
  pace.said = {pace.window.decoderMs / pictures, pace.window.copyMs / pictures,
               pace.window.elapsedMs / pictures, pace.window.videoMs / pictures};
  pace.saidLate = pace.lateInWindow;
  pace.window = {};
  pace.timed = 0;
  pace.inWindow = 0;
  pace.lateInWindow = 0;
  return pace.slowWindows >= PACE_SLOW_WINDOWS;
}

/*!
 * \brief Hades: the pace after the pictures from before are let go
 * \param behind the playback was behind then: the player let them go because the picture had fallen
 *        so far behind the sound that the sound ran out (a jump), or the user moved in a video that
 *        does not keep up
 *
 * After a seek of a playback that keeps up, all starts again. Behind, what was found is kept, the
 * window that is not whole too, and only the first pictures are left out again: from a jump of the
 * sound to the next there was time for one window only (a Radeon 780M: about ten seconds), and for
 * none where a picture takes 150 ms, so that what did not keep up was never found, and the sound
 * jumped until the end of the film.
 */
inline Pace PaceAfterFlush(const Pace& pace, bool behind)
{
  if (!behind)
    return {};
  Pace after = pace;
  after.seen = 0;
  return after;
}

/*!
 * \brief Hades: which pictures of two views are shown when the graphics cannot draw them all
 *
 * A picture that comes too late for its refresh is skipped by the render manager: the two views of
 * it together, before they are copied to the graphics card. That is how a playback that fell behind
 * catches up, and it is enough for a moment. When it does not end, what is left of 48 pictures a
 * second is 30 or so of them at uneven distances, which is seen as a stutter. Then every second
 * picture, or every third, always at the same distance, is the better output, and the graphics card
 * has the time to draw each: that is what is chosen here, after WINDOWS windows in a row of which a
 * quarter of the pictures were skipped. (A higher clock of the graphics card and a lower fidelity of
 * Dolby Vision are tried before, and take less than that.)
 *
 * Only where it is better: with fewer pictures than the graphics card draws, one of every N has to
 * give FILM_FPS of them or most of those it draws. Only for the graphics card, never for a slow
 * decoder: with it no picture waits to be drawn.
 *
 * It stays until the end of the video, but a break in it (a seek, a pause) is used to see whether
 * all of them are drawn by now, as what held the graphics card back may be over: not within
 * PATIENCE_S of the last time, which is twice as long each time that they are not.
 */
class CPairPace
{
public:
  static constexpr double WINDOW_S = 2.0;
  static constexpr double GAP_S = 1.0; //!< a longer time between two pictures is a break
  static constexpr double SKIPPED_PART = 0.25; //!< of a window, from which it is behind
  static constexpr double WAITING = 1.0; //!< the pictures that wait, on average: the decoder keeps up
  static constexpr int WINDOWS = 8;
  static constexpr int WINDOWS_AGAIN = 2; //!< ... where it was seen before in this video
  static constexpr double SKIPPED_STILL = 0.1; //!< of one of every N, the part that may be skipped
  static constexpr double FILM_FPS = 23.0;
  static constexpr double MOST_OF_THEM = 0.75;
  static constexpr int MOST = 12;
  static constexpr double PATIENCE_S = 60.0;

  /*!
   * \brief A picture of two views came from the decoder, in steady playback at normal speed
   * \param now a steady clock, in seconds
   * \param pts its time, in seconds
   * \param fps the pictures a second of the video
   * \param skipped the pictures that the render manager skipped since the start of the video
   * \param waiting the pictures that wait to be drawn
   * \return whether it is shown; otherwise it is let go, both views of it
   */
  bool Show(double now, double pts, double fps, int skipped, int waiting)
  {
    if (!(fps > 0.0))
      return true;
    if (m_window.pictures && (now - m_last > GAP_S || now < m_last))
      Break(now);
    m_last = now;
    if (m_window.pictures == 0)
    {
      m_window.start = now;
      m_window.skipped = skipped;
    }
    else if (now - m_window.start >= WINDOW_S)
    {
      Judge(now, fps, skipped);
      m_window = {now, 0, 0, skipped, 0};
    }
    // (by the time since the last one that was shown, so that a rate that is not quite the video's
    // moves nothing with time)
    const double since = pts - m_shown;
    const bool show = m_every == 1 || since < 0.0 || since * fps > m_every - 0.5;
    ++m_window.pictures;
    m_window.waiting += waiting;
    if (show)
    {
      ++m_window.shown;
      m_shown = pts;
    }
    return show;
  }

  /*!
   * \brief The pictures before are let go: a seek, or the sound that ran out as the picture was late
   * \param now a steady clock, in seconds
   */
  void Flushed(double now) { Break(now); }

  //! One of every so many is shown; 1: all of them
  int Every() const { return m_every; }
  //! ... and the pictures a second that were drawn when that was chosen
  double Drawn() const { return m_drawn; }

private:
  struct Window
  {
    double start{0.0};
    int pictures{0};
    int shown{0};
    int skipped{0}; //!< of the render manager at its start
    long waiting{0};
  };

  void Break(double now)
  {
    // (a break of a playback that is behind is the sound that ran out: what was seen stands)
    m_window = {};
    if (m_every == 1 || m_row || now < m_retry)
      return;
    m_every = 1;
    m_tried = true;
  }

  void Judge(double now, double fps, int skipped)
  {
    const int lost = skipped - m_window.skipped;
    if (m_window.shown == 0 || lost < SKIPPED_PART * m_window.shown ||
        m_window.waiting < WAITING * m_window.pictures)
    {
      m_row = 0;
      m_rowSeconds = 0.0;
      m_rowDrawn = 0;
      return;
    }
    m_rowSeconds += now - m_window.start;
    m_rowDrawn += std::max(0, m_window.shown - lost);
    if (++m_row < (m_known && m_every == 1 ? WINDOWS_AGAIN : WINDOWS))
      return;
    const double drawn = m_rowDrawn / m_rowSeconds;
    m_row = 0;
    m_rowSeconds = 0.0;
    m_rowDrawn = 0;
    int every = m_every + 1;
    while (every < MOST && drawn < fps / every * (1.0 - SKIPPED_STILL))
      ++every;
    if (every > MOST || (fps / every < FILM_FPS && fps / every < MOST_OF_THEM * drawn))
      return;
    m_patience = m_tried ? 2.0 * m_patience : m_patience;
    m_tried = false;
    m_retry = now + m_patience;
    m_every = every;
    m_drawn = drawn;
    m_known = true;
  }

  Window m_window;
  double m_last{0.0};
  double m_shown{0.0}; //!< the time in the video of the last picture that was shown
  int m_every{1};
  double m_drawn{0.0};
  bool m_known{false}; //!< they were not all drawn in this video
  int m_row{0}; //!< windows in a row that are behind
  double m_rowSeconds{0.0};
  int m_rowDrawn{0};
  bool m_tried{false}; //!< all of them are shown again since a break
  double m_retry{0.0};
  double m_patience{PATIENCE_S};
};

/*!
 * \brief Hades: the frame threads of the decoder of both views that the processor runs, at most
 *
 * With ffmpeg-9974 FFmpeg's HEVC decoder starts the next access unit of two layers as soon as the
 * second view's picture is started, before the base view's slices are decoded, so that two views
 * gain from threads as one view does, and more than 16 still help: the threads wait on the rows of
 * their references, not on the cores. Measured with FFmpeg 9.1 and that patch on a Ryzen 9
 * 7950X3D, two views of 3840x2160 at 23.976 with one slice a picture and no WPP, 8 bits at
 * 84 Mbit/s and 10 bits at 77 Mbit/s: 8 threads 63.0 and 61.7 pictures of two views a second,
 * 16 threads 76.6 and 75.2, 24 threads 97.3 and 90.5 (and 99.1 and 94.3 with 24 threads on 8 of
 * its cores with their second threads, as an 8-core processor runs them); the decoder's largest
 * memory 1.1 and 1.6 GiB with 16 threads, 1.4 and 2.1 GiB with 24. (Kodi gives any other
 * software decoder 16 at most.)
 */
inline constexpr int MULTIVIEW_THREADS = 24;

/*!
 * \brief Hades: the stream whose two views the processor did not decode in time (Worked(),
 *        Paced()), kept while the same file plays
 *
 * A change of the output of a video in the player information opens its video stream again, and
 * the decoder of both views was tried again each time: seconds of a picture that judders before
 * the stream went back to 2D again (a Radeon 780M laptop: three times in a minute). The same
 * stream of the same file is opened for its base view at once instead, until another file is
 * played. Not where NVDEC decoded the views: it is not the processor.
 */
struct SlowStream
{
  std::string file;
  int width{0};
  int height{0};
};

//! Hades: whether a stream is the one kept in SlowStream (a file of no name never is)
inline bool StillSlow(const SlowStream& slow, const std::string& file, int width, int height)
{
  return !file.empty() && slow.file == file && slow.width == width && slow.height == height;
}

//! Hades: pictures after a start or a seek before the work of the decoder is measured (its threads
//! fill, and the first pictures of each cost more)
inline constexpr unsigned int WORK_SKIP = 8;
//! Hades: pictures in a decoder window (two seconds at 24 fps, one at 48 fps)
inline constexpr unsigned int WORK_WINDOW = 48;
//! Hades: the share of the rate of the video under which a window is a slow one: the decoder gives
//! fewer pictures a second of its own work than nine tenths of the pictures of a second of film
inline constexpr double WORK_MARGIN = 0.9;
//! Hades: consecutive windows required to report a sustained decoder wait
inline constexpr unsigned int WORK_SLOW_WINDOWS = 2;

//! Hades: the work of the decoder of both views, measured (Worked())
struct Work
{
  unsigned int skipped{0}; //!< pictures since the start or the last seek, up to WORK_SKIP
  unsigned int inWindow{0};
  double busyMs{0.0}; //!< the time spent in the decoder for the pictures of the window
  unsigned int slowWindows{0}; //!< slow windows in a row
  double rate{0.0}; //!< pictures a second of the decoder's own work, in the last window
};

/*!
 * \brief Hades: a picture of two views went out of the decoder that the processor runs; whether
 *        the processor is now taken not to keep up, by the work of the decoder itself
 * \param busyMs the time that the player spent in the decoder (sending it packets, asking it for
 *        pictures) since the picture before: with threads, the decoder takes a packet only when
 *        one of them is free, so that where the processor is what holds the playback back, this
 *        is the time it needs for a picture; where it keeps up, the player waits elsewhere (for
 *        the display, for its source) and this is short
 * \param fps the pictures a second of the video (0 where it is not known: never judged)
 * \param judged as for Paced()
 *
 * After WORK_SKIP pictures, each of WORK_SLOW_WINDOWS consecutive windows of WORK_WINDOW
 * pictures must fall below WORK_MARGIN of the video rate. A short decoder wait leaves the
 * separate playback check in Paced() active.
 */
inline bool Worked(Work& work, double busyMs, double fps, bool judged)
{
  if (!judged || !(fps > 0.0))
    return false;
  if (work.skipped < WORK_SKIP)
  {
    ++work.skipped;
    return false;
  }
  ++work.inWindow;
  work.busyMs += busyMs > 0.0 ? busyMs : 0.0;
  if (work.inWindow < WORK_WINDOW)
    return false;
  work.rate = work.busyMs > 0.0 ? work.inWindow * 1000.0 / work.busyMs : 1.0e9;
  work.slowWindows = work.rate < WORK_MARGIN * fps ? work.slowWindows + 1 : 0;
  work.inWindow = 0;
  work.busyMs = 0.0;
  return work.slowWindows >= WORK_SLOW_WINDOWS;
}

/*!
 * \brief Hades: the work after the pictures from before are let go, as PaceAfterFlush()
 * \param behind the playback was behind then
 *
 * Behind, what was measured is kept and only the first pictures are left out again. A processor that
 * needs 85 ms for a picture of a video of 48 a second gives one window and a half from a jump of the
 * sound to the next, and a decoder that needs 150 ms not even one: the second slow window in a row
 * never came, nothing was done, and the sound jumped every seven seconds until the end of the film.
 * A decoder that keeps up is not slow after a jump either, which ends the row.
 */
inline Work WorkAfterFlush(const Work& work, bool behind)
{
  if (!behind)
    return {};
  Work after = work;
  after.skipped = 0;
  return after;
}

//! Time between pairs at the edges of a decoder work window, including waits elsewhere
//! in the player. For the log only. Neither a display rate nor a reason to leave 3D.
class WorkSpan
{
public:
  // Called after Worked(). The last pair of the grace period starts the first interval.
  // A skipped sample breaks the interval even if Worked() carries on with the same window.
  template<typename Now>
  std::optional<double> Advance(const Work& work, bool eligible, Now now)
  {
    if (!eligible)
    {
      m_start.reset();
      return std::nullopt;
    }
    if (work.skipped != WORK_SKIP || work.inWindow != 0)
      return std::nullopt;

    const auto end = now();
    const auto start = m_start;
    m_start = end;
    if (!start || end <= *start)
      return std::nullopt;
    return std::chrono::duration<double, std::milli>(end - *start).count();
  }

private:
  std::optional<std::chrono::steady_clock::time_point> m_start;
};

//! Hades: what the last window of Worked() measured, as the log says it (CMultiviewPacker::Paced())
struct WorkSaid
{
  double waitedMs{0.0}; //!< the time the player waited for the decoder, a picture on average
  double pictureMs{0.0}; //!< the time of a picture of the video
  bool holdsBack{false}; //!< the wait exceeds the threshold of Worked()
};

/*!
 * \brief Hades: the last window of Worked(), for the log
 *
 * What is measured is the time that the player waited in the decoder, not the time that a picture
 * takes to decode: the decoder's threads, and the graphics card where it decodes the base view
 * (HybridBase), work ahead while the player waits for other things (the display, its source), so
 * that a decoder that keeps up keeps the player waiting a fraction of a millisecond. Said as a rate
 * ("pictures of two views a second of its work"), that went from 74 to 17000 a second from one
 * window to the next, and was read as the speed of the decoder of the processor alone, without the
 * graphics card's share. Compare this wait with the time budget and the elapsed interval
 * (WorkSpan) separately. A short wait cannot establish that playback is keeping up.
 */
inline WorkSaid SayWork(const Work& work, double fps)
{
  WorkSaid said;
  said.waitedMs = work.rate > 0.0 && work.rate < 1.0e9 ? 1000.0 / work.rate : 0.0;
  said.pictureMs = fps > 0.0 ? 1000.0 / fps : 0.0;
  said.holdsBack = fps > 0.0 && work.rate < WORK_MARGIN * fps;
  return said;
}

//! @}

/*!
 * \name The second view of a disc, picture by picture
 * @{
 */

/*!
 * \brief Whether an access unit of the second view is an anchor picture
 * \param data the access unit as a transport stream carries it: NAL units behind start codes
 *        of three or four bytes
 *
 * An anchor picture is predicted from the base view of its own access unit and from nothing
 * else, and no picture that is shown after it refers to one that was decoded before it. It is
 * where the second view can be taken up again after a gap.
 *
 * The slices of the second view are NAL units of type 20. Behind the byte of the NAL unit
 * header they have three bytes more: svc_extension_flag (1 bit, 0 for a view), non_idr_flag
 * (1), priority_id (6), view_id (10), temporal_id (3), anchor_pic_flag (1), inter_view_flag
 * (1) and one bit that is reserved. The first such unit of the access unit decides. An access
 * unit without one, or whose unit ends before the flag, is not known to be an anchor.
 */
inline bool IsAnchorOfSecondView(const uint8_t* data, size_t size)
{
  constexpr int NAL_SLICE_EXTENSION = 20;
  if (!data)
    return false;

  for (size_t i = 0; i + 3 < size; ++i)
  {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
      continue;
    // (a start code of four bytes is one of three behind a zero)
    size_t pos = i + 3;
    if ((data[pos] & 0x80) || (data[pos] & 0x1f) != NAL_SLICE_EXTENSION)
    {
      i += 2;
      continue;
    }

    // The three bytes, without a byte that the stream inserts behind two zeros so that no
    // start code stands inside a unit: with a view_id below 4 the first two are zero.
    uint8_t extension[3] = {};
    unsigned int zeros = 0;
    ++pos;
    for (uint8_t& byte : extension)
    {
      if (zeros >= 2 && pos < size && data[pos] == 3)
      {
        ++pos;
        zeros = 0;
      }
      if (pos >= size)
        return false;
      byte = data[pos++];
      zeros = byte == 0 ? zeros + 1 : 0;
    }
    if (extension[0] & 0x80)
      return false;
    return (extension[2] & 0x04) != 0;
  }
  return false;
}

//! Access units of the second view that are at hand and are dropped for want of an anchor
//! picture, after which the second view is appended again as it comes (12 seconds of film; a
//! stream marks an anchor every second or two). A picture for which no second view was at hand
//! does not count: that no anchor came is one thing, that nothing came is another.
inline constexpr unsigned int DISC_DROPPED_UNTIL_RESUMED = 300;

/*!
 * \brief Whether a packet of the base view that goes on without a second view is a picture
 *        that went on alone
 * \param hasTime the packet has a presentation time
 *
 * A packet without a time is not: it is handed on as it is, and nothing is concluded from it.
 * Where the two fields of a picture come as two packets, the second one has no time of its
 * own, and its second view came with the first: the clip of the second view is read a whole
 * PES packet at a time, both fields in one. (Only a disc whose 3D video is coded in fields
 * can tell whether that is so. Not verified.)
 */
constexpr bool IsPictureAlone(bool hasTime)
{
  return hasTime;
}

/*!
 * \brief Whether every picture of the base view has gone on with its second view since the
 *        decoder was last started or flushed, and what is remembered where one has not
 *
 * The decoder of both views gets each picture of the second view in the packet of its base
 * view. When a picture of the base view has gone on alone, the second view of the pictures
 * that follow is predicted from one that the decoder never got: it would decode them, wrongly,
 * and nothing would say so. So nothing is appended from then on until an anchor picture of the
 * second view, and of what comes behind the anchor in the stream, nothing that is shown before
 * it (such a picture may still refer to one from before the gap).
 *
 * This is about the decoder, not about a clip. It starts anew with a seek or a flush, which
 * start the decoder anew, and with nothing else: another clip, another angle, a playlist that
 * is read again leave it as it is, and a picture of the base view that passes while no clip of
 * a second view is open went on alone like any other.
 *
 * At a start and after a seek it is fresh, and what pairs is appended as it comes: the base
 * view starts there on a picture that everything behind it is decoded from. If the first
 * pictures go on alone, the wait begins with them and ends at the next anchor.
 */
struct Rejoin
{
  bool waiting{false}; //!< a picture went on alone: nothing is appended before an anchor
  bool behind{false}; //!< appended again from an anchor: what is shown before it goes on alone
  int64_t anchorTime{NO_TIME}; //!< the presentation time of that anchor
  unsigned int alone{0}; //!< pictures that went on alone since the wait began (for the log)
  //! ... of them, those whose second view was at hand and was dropped for want of an anchor:
  //! what the wait is bounded by (DISC_DROPPED_UNTIL_RESUMED)
  unsigned int dropped{0};
};

//! What is done with a picture of the base view whose second view is at hand
enum class Join
{
  APPEND, //!< the second view is appended
  APPEND_AT_ANCHOR, //!< ... again, from this anchor picture on
  APPEND_UNANCHORED, //!< ... again, though no anchor came: the wait is over
  ALONE, //!< the base view goes on alone, and its second view is dropped
};

/*!
 * \brief A picture of the base view went on without its second view: none was at hand (none
 *        met it in time, no clip is open), or the two could not be put together
 */
inline void WentAlone(Rejoin& state)
{
  if (!state.waiting)
  {
    state.alone = 0;
    state.dropped = 0;
  }
  state.waiting = true;
  state.behind = false;
  state.anchorTime = NO_TIME;
  ++state.alone;
}

/*!
 * \brief What is done with a picture of the base view whose second view is at hand
 * \param anchor that access unit of the second view is an anchor picture (IsAnchorOfSecondView())
 * \param time the presentation time of the picture
 */
inline Join Offer(Rejoin& state, bool anchor, int64_t time)
{
  if (state.waiting)
  {
    if (anchor)
    {
      state.waiting = false;
      state.behind = true;
      state.anchorTime = time;
      return Join::APPEND_AT_ANCHOR;
    }
    if (state.dropped >= DISC_DROPPED_UNTIL_RESUMED)
    {
      state.waiting = false;
      return Join::APPEND_UNANCHORED;
    }
    ++state.dropped;
    ++state.alone;
    return Join::ALONE;
  }
  if (state.behind)
  {
    if (time != NO_TIME && state.anchorTime != NO_TIME && time < state.anchorTime)
    {
      ++state.alone;
      return Join::ALONE;
    }
    // a picture that is shown after the anchor: none that is shown before it follows
    state.behind = false;
  }
  return Join::APPEND;
}

//! @}

} // namespace MULTIVIEW
} // namespace KODI
