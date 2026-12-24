/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProgressiveVideo.h"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <span>
#include <vector>

extern "C"
{
#include <libavutil/pixdesc.h>
}

// The parameter sets are read as FFmpeg 9 reads them (libavcodec/h264_ps.c, hevc/ps.c,
// h2645_vui.c, h2645_parse.c, h264_parse.c and hevc/parse.c), up to the flag that decides whether
// its decoder can mark a picture as interlaced. A parameter set that ends before that flag, that
// breaks a limit FFmpeg checks, or that FFmpeg's strict parse would reject (H.264 then retries in
// other ways), is not progressive.

namespace
{
using PROGRESSIVE_VIDEO::Colour;
using PROGRESSIVE_VIDEO::Result;

constexpr unsigned int H264_NAL_SPS = 7;
constexpr unsigned int HEVC_NAL_SPS = 33;

// Bits of an RBSP up to its rbsp_stop_one_bit, as FFmpeg counts them (get_bit_length()). A read past
// them fails the reader and returns zeros.
class CRbspReader
{
public:
  explicit CRbspReader(std::span<const uint8_t> rbsp) : m_rbsp(rbsp)
  {
    size_t size = rbsp.size();
    while (size > 0 && rbsp[size - 1] == 0)
      size--;
    m_bits = size * 8;
    if (size > 0)
      m_bits -= static_cast<size_t>(std::countr_zero(rbsp[size - 1])) + 1;
  }

  bool Failed() const { return m_failed; }
  size_t BitsLeft() const { return m_bits - m_pos; }

  uint32_t Bit()
  {
    if (m_pos >= m_bits)
    {
      m_failed = true;
      return 0;
    }
    const uint32_t bit = (m_rbsp[m_pos / 8] >> (7 - m_pos % 8)) & 1;
    m_pos++;
    return bit;
  }

  uint32_t PeekBit() const
  {
    return m_pos < m_bits ? (m_rbsp[m_pos / 8] >> (7 - m_pos % 8)) & 1 : 0;
  }

  // count <= 32
  uint32_t Bits(unsigned int count)
  {
    uint32_t value = 0;
    for (unsigned int i = 0; i < count; i++)
      value = (value << 1) | Bit();
    return value;
  }

  void Skip(size_t count)
  {
    if (count > m_bits - m_pos)
    {
      m_failed = true;
      m_pos = m_bits;
      return;
    }
    m_pos += count;
  }

  // ue(v) with up to 31 leading zero bits, as get_ue_golomb_long()
  uint32_t UE()
  {
    unsigned int zeros = 0;
    while (Bit() == 0)
    {
      if (m_failed || ++zeros > 31)
      {
        m_failed = true;
        return 0;
      }
    }
    return (1u << zeros) - 1 + Bits(zeros);
  }

  // se(v)
  int64_t SE()
  {
    const uint32_t code = UE();
    return (code & 1) ? static_cast<int64_t>(code / 2) + 1 : -static_cast<int64_t>(code / 2);
  }

private:
  std::span<const uint8_t> m_rbsp;
  size_t m_bits{0};
  size_t m_pos{0};
  bool m_failed{false};
};

// The payload of a NAL unit without its emulation prevention bytes (00 00 03 -> 00 00)
std::vector<uint8_t> Rbsp(std::span<const uint8_t> payload)
{
  std::vector<uint8_t> rbsp;
  rbsp.reserve(payload.size());
  unsigned int zeros = 0;
  for (const uint8_t byte : payload)
  {
    if (zeros >= 2 && byte == 3)
    {
      zeros = 0;
      continue;
    }
    rbsp.push_back(byte);
    zeros = byte == 0 ? zeros + 1 : 0;
  }
  return rbsp;
}

// The NAL units of an Annex B byte stream (start codes 00 00 01 and 00 00 00 01)
std::vector<std::span<const uint8_t>> AnnexBNals(std::span<const uint8_t> data)
{
  const auto findStartCode = [&data](size_t from)
  {
    for (size_t i = from; i + 2 < data.size(); i++)
      if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
        return i;
    return data.size();
  };

  std::vector<std::span<const uint8_t>> nals;
  size_t start = findStartCode(0);
  while (start < data.size())
  {
    const size_t begin = start + 3;
    const size_t next = findStartCode(begin);
    size_t end = next;
    // trailing zero bytes, and the leading zero of a four-byte start code
    while (end > begin && data[end - 1] == 0)
      end--;
    if (end > begin)
      nals.push_back(data.subspan(begin, end - begin));
    start = next;
  }
  return nals;
}

// The part of the VUI common to H.264 and HEVC (ff_h2645_decode_common_vui_params). The chroma
// sample locations go up to 5; FFmpeg reads them with get_ue_golomb_31(), which takes a longer code
// with other bits, so a larger value fails here. Hades: the colour description, where it has one,
// with its reserved values and those libavutil does not name as unspecified, as FFmpeg sets them.
bool SkipCommonVui(CRbspReader& br, std::optional<Colour>* colour = nullptr)
{
  if (br.Bit() && br.Bits(8) == 255) // aspect_ratio_info_present_flag, aspect_ratio_idc
    br.Skip(32); // sar_width, sar_height
  if (br.Bit()) // overscan_info_present_flag
    br.Skip(1); // overscan_appropriate_flag
  if (br.Bit()) // video_signal_type_present_flag
  {
    br.Skip(4); // video_format, video_full_range_flag
    if (br.Bit()) // colour_description_present_flag
    {
      Colour description;
      description.primaries = static_cast<int>(br.Bits(8)); // colour_primaries
      description.transfer = static_cast<int>(br.Bits(8)); // transfer_characteristics
      description.matrix = static_cast<int>(br.Bits(8)); // matrix_coeffs
      if (description.primaries == AVCOL_PRI_RESERVED0 ||
          description.primaries == AVCOL_PRI_RESERVED ||
          !av_color_primaries_name(static_cast<AVColorPrimaries>(description.primaries)))
        description.primaries = AVCOL_PRI_UNSPECIFIED;
      if (description.transfer == AVCOL_TRC_RESERVED0 ||
          description.transfer == AVCOL_TRC_RESERVED ||
          !av_color_transfer_name(static_cast<AVColorTransferCharacteristic>(description.transfer)))
        description.transfer = AVCOL_TRC_UNSPECIFIED;
      if (description.matrix == AVCOL_SPC_RESERVED ||
          !av_color_space_name(static_cast<AVColorSpace>(description.matrix)))
        description.matrix = AVCOL_SPC_UNSPECIFIED;
      if (colour)
        *colour = description;
    }
  }
  if (br.Bit()) // chroma_loc_info_present_flag
  {
    if (br.UE() > 5 || br.UE() > 5) // chroma_sample_loc_type_top_field, _bottom_field
      return false;
  }
  return !br.Failed();
}

// H.264 scaling_list(): its length depends on the values read
bool SkipH264ScalingList(CRbspReader& br, unsigned int size)
{
  int64_t last = 8;
  int64_t next = 8;
  for (unsigned int i = 0; i < size && next != 0; i++)
  {
    const int64_t delta = br.SE(); // delta_scale
    if (delta < -128 || delta > 127)
      return false;
    next = (last + delta) & 0xff;
    if (next != 0)
      last = next;
  }
  return !br.Failed();
}

// H.264 hrd_parameters()
bool SkipH264Hrd(CRbspReader& br)
{
  const uint64_t cpbCount = static_cast<uint64_t>(br.UE()) + 1; // cpb_cnt_minus1
  if (cpbCount > 32)
    return false;
  br.Skip(8); // bit_rate_scale, cpb_size_scale
  for (uint64_t i = 0; i < cpbCount; i++)
  {
    br.UE(); // bit_rate_value_minus1
    br.UE(); // cpb_size_value_minus1
    br.Skip(1); // cbr_flag
  }
  // initial_cpb_removal_delay_length_minus1, cpb_removal_delay_length_minus1,
  // dpb_output_delay_length_minus1, time_offset_length
  br.Skip(20);
  return !br.Failed();
}

Result H264Sps(std::span<const uint8_t> nal)
{
  const std::vector<uint8_t> rbsp = Rbsp(nal.subspan(1));
  CRbspReader br(rbsp);
  const Result rejected{false, "H.264: a sequence parameter set FFmpeg does not accept as it is"};

  const uint32_t profileIdc = br.Bits(8);
  br.Skip(16); // constraint_set0..5_flag, reserved_zero_2bits, level_idc
  if (br.UE() >= 32) // seq_parameter_set_id (MAX_SPS_COUNT)
    return rejected;

  // the profiles FFmpeg reads these fields for (h264_ps.c)
  constexpr std::array<uint32_t, 11> highProfiles{100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 144};
  uint32_t chromaFormatIdc = 1;
  if (std::ranges::find(highProfiles, profileIdc) != highProfiles.end())
  {
    chromaFormatIdc = br.UE();
    if (chromaFormatIdc > 3)
      return rejected;
    if (chromaFormatIdc == 3 && br.Bit()) // separate_colour_plane_flag: not supported by FFmpeg
      return rejected;
    const uint32_t lumaDepthMinus8 = br.UE(); // bit_depth_luma_minus8
    const uint32_t chromaDepthMinus8 = br.UE(); // bit_depth_chroma_minus8
    if (lumaDepthMinus8 != chromaDepthMinus8 || lumaDepthMinus8 > 6)
      return rejected;
    br.Skip(1); // qpprime_y_zero_transform_bypass_flag
    if (br.Bit()) // seq_scaling_matrix_present_flag
    {
      const unsigned int lists = chromaFormatIdc != 3 ? 8 : 12;
      for (unsigned int i = 0; i < lists; i++)
        if (br.Bit() && !SkipH264ScalingList(br, i < 6 ? 16 : 64)) // seq_scaling_list_present_flag
          return rejected;
    }
  }

  if (br.UE() > 12) // log2_max_frame_num_minus4
    return rejected;
  const uint32_t pocType = br.UE();
  if (pocType == 0)
  {
    if (br.UE() > 12) // log2_max_pic_order_cnt_lsb_minus4
      return rejected;
  }
  else if (pocType == 1)
  {
    br.Skip(1); // delta_pic_order_always_zero_flag
    br.UE(); // offset_for_non_ref_pic
    br.UE(); // offset_for_top_to_bottom_field
    const uint32_t cycle = br.UE(); // num_ref_frames_in_pic_order_cnt_cycle
    if (cycle > 255)
      return rejected;
    for (uint32_t i = 0; i < cycle; i++)
      br.UE(); // offset_for_ref_frame
  }
  else if (pocType != 2)
    return rejected;

  if (br.UE() > 16) // max_num_ref_frames (H264_MAX_DPB_FRAMES)
    return rejected;
  br.Skip(1); // gaps_in_frame_num_value_allowed_flag
  const uint64_t mbWidth = static_cast<uint64_t>(br.UE()) + 1; // pic_width_in_mbs_minus1
  const uint64_t mbHeight = static_cast<uint64_t>(br.UE()) + 1; // pic_height_in_map_units_minus1
  const bool frameMbsOnly = br.Bit() != 0;
  if (br.Failed())
    return rejected;
  if (!frameMbsOnly)
    return {false, "H.264: frame_mbs_only_flag is 0, field or MBAFF pictures"};

  // FFmpeg's size checks (mb_width/height overflow, av_image_check_size())
  const uint64_t width = 16 * mbWidth;
  const uint64_t height = 16 * mbHeight;
  if (mbWidth >= INT_MAX / 16 || mbHeight >= INT_MAX / 16 ||
      8 * (width + 128) * (height + 128) >= static_cast<uint64_t>(INT_MAX))
    return rejected;

  br.Skip(1); // direct_8x8_inference_flag
  if (br.Bit()) // frame_cropping_flag
  {
    const uint64_t left = br.UE();
    const uint64_t right = br.UE();
    const uint64_t top = br.UE();
    const uint64_t bottom = br.UE();
    const uint64_t stepX = (chromaFormatIdc == 1 || chromaFormatIdc == 2) ? 2 : 1;
    const uint64_t stepY = chromaFormatIdc == 1 ? 2 : 1; // frames only
    const uint64_t limitX = INT_MAX / 4 / stepX;
    const uint64_t limitY = INT_MAX / 4 / stepY;
    if (left > limitX || right > limitX || top > limitY || bottom > limitY ||
        (left + right) * stepX >= width || (top + bottom) * stepY >= height)
      return rejected;
  }

  bool picStruct = false;
  if (br.Bit()) // vui_parameters_present_flag
  {
    if (!SkipCommonVui(br))
      return rejected;
    // FFmpeg stops a VUI cut before its timing information and keeps the SPS (no pic_struct)
    if (br.PeekBit() && br.BitsLeft() < 10)
      return {true, "H.264: frame_mbs_only_flag is 1 and there is no pic_struct"};
    if (br.Bit()) // timing_info_present_flag
      br.Skip(65); // num_units_in_tick, time_scale, fixed_frame_rate_flag
    const bool nalHrd = br.Bit() != 0;
    if (nalHrd && !SkipH264Hrd(br))
      return rejected;
    const bool vclHrd = br.Bit() != 0;
    if (vclHrd && !SkipH264Hrd(br))
      return rejected;
    if (nalHrd || vclHrd)
      br.Skip(1); // low_delay_hrd_flag
    picStruct = br.Bit() != 0;
    if (!br.Failed() && br.BitsLeft() > 0 && br.Bit()) // bitstream_restriction_flag
    {
      br.Skip(1); // motion_vectors_over_pic_boundaries_flag
      for (int i = 0; i < 4; i++)
        br.UE(); // max_bytes_per_pic_denom .. log2_max_mv_length_vertical
      const uint32_t reorder = br.UE(); // max_num_reorder_frames
      br.UE(); // max_dec_frame_buffering
      if (!br.Failed() && reorder > 16)
        return rejected;
    }
  }
  // FFmpeg's strict parse fails when it reads past the parameter set
  if (br.Failed())
    return rejected;
  if (picStruct)
    return {false, "H.264: pic_struct_present_flag is 1, picture timing may signal fields"};
  return {true, "H.264: frame_mbs_only_flag is 1 and there is no pic_struct"};
}

// HEVC scaling_list_data()
void SkipHevcScalingListData(CRbspReader& br)
{
  for (unsigned int sizeId = 0; sizeId < 4; sizeId++)
  {
    for (unsigned int matrixId = 0; matrixId < 6; matrixId += sizeId == 3 ? 3 : 1)
    {
      if (!br.Bit()) // scaling_list_pred_mode_flag
      {
        br.UE(); // scaling_list_pred_matrix_id_delta
        continue;
      }
      const unsigned int coefficients = std::min(64u, 1u << (4 + (sizeId << 1)));
      if (sizeId > 1)
        br.SE(); // scaling_list_dc_coef_minus8
      for (unsigned int i = 0; i < coefficients; i++)
        br.SE(); // scaling_list_delta_coef
    }
  }
}

// HEVC st_ref_pic_set(index) of an SPS. numDeltaPocs counts, as FFmpeg does, the entries of each
// set read so far; an inter-predicted set reads one more entry than the set before it has.
bool SkipHevcShortTermRefPicSet(CRbspReader& br,
                                unsigned int index,
                                std::array<uint32_t, 64>& numDeltaPocs)
{
  if (index != 0 && br.Bit()) // inter_ref_pic_set_prediction_flag
  {
    br.Skip(1); // delta_rps_sign
    if (br.UE() > 32767) // abs_delta_rps_minus1
      return false;
    uint32_t count = 0;
    for (uint32_t j = 0; j <= numDeltaPocs[index - 1] && !br.Failed(); j++)
    {
      const bool used = br.Bit() != 0; // used_by_curr_pic_flag
      if (used || br.Bit()) // use_delta_flag
        count++;
    }
    if (count >= 32)
      return false;
    numDeltaPocs[index] = count;
  }
  else
  {
    const uint32_t negative = br.UE(); // num_negative_pics
    const uint32_t positive = br.UE(); // num_positive_pics
    if (negative >= 16 || positive >= 16)
      return false;
    for (uint32_t i = 0; i < negative + positive && !br.Failed(); i++)
    {
      if (br.UE() > 32767) // delta_poc_s0_minus1 or delta_poc_s1_minus1
        return false;
      br.Skip(1); // used_by_curr_pic_s0_flag or used_by_curr_pic_s1_flag
    }
    numDeltaPocs[index] = negative + positive;
  }
  return !br.Failed();
}

// HEVC profile_tier_level(1, maxSubLayersMinus1)
void SkipHevcProfileTierLevel(CRbspReader& br, unsigned int maxSubLayersMinus1)
{
  // general_profile_space .. general_inbld_flag or reserved bit (88 bits), general_level_idc
  br.Skip(88 + 8);
  std::array<bool, 7> subLayerProfile{};
  std::array<bool, 7> subLayerLevel{};
  for (unsigned int i = 0; i < maxSubLayersMinus1; i++)
  {
    subLayerProfile[i] = br.Bit() != 0;
    subLayerLevel[i] = br.Bit() != 0;
  }
  if (maxSubLayersMinus1 > 0)
    br.Skip(2 * (8 - maxSubLayersMinus1)); // reserved_zero_2bits
  for (unsigned int i = 0; i < maxSubLayersMinus1; i++)
  {
    if (subLayerProfile[i])
      br.Skip(88);
    if (subLayerLevel[i])
      br.Skip(8);
  }
}

// Hades: what the parse of a HEVC SPS gives: whether it is progressive for Kodi and, where it was
// read up to the flags that decide that without a fault, the colour description of its VUI (none
// where the parse failed)
struct HevcSpsRead
{
  Result result;
  std::optional<Colour> colour;
};

// Hades: the nuh_layer_id of a NAL unit (its header has at least two bytes)
unsigned int HevcLayerId(std::span<const uint8_t> nal)
{
  return ((nal[0] & 1u) << 5) | (nal[1] >> 3);
}

// An SPS of any layer, as ff_hevc_parse_sps() reads it with the nuh_layer_id of its NAL unit. Hades:
// the SPS of a layer above the base (MV-HEVC, SHVC) has the syntax of H.265 Annex F (F.7.3.2.2.1):
// where its sps_ext_or_max_sub_layers_minus1 is 7 (MultiLayerExtSpsFlag) it has no
// profile_tier_level, no picture size, bit depths or sub-layer ordering of its own (they come from
// the VPS extension), an update_rep_format_flag after its id, and a sps_infer_scaling_list_flag;
// FFmpeg rejects a set that names a rep_format other than the first or infers its scaling lists, and
// so does this. Every other SPS, of any layer, has the syntax of the base layer. The VUI, with its
// field_seq_flag and frame_field_info_present_flag, is read the same in both.
HevcSpsRead ReadHevcSps(std::span<const uint8_t> nal)
{
  const std::vector<uint8_t> rbsp = Rbsp(nal.subspan(2));
  CRbspReader br(rbsp);
  const HevcSpsRead truncated{{false, "HEVC: sequence parameter set ends early or is invalid"},
                              std::nullopt};

  br.Skip(4); // sps_video_parameter_set_id
  // sps_max_sub_layers_minus1, or sps_ext_or_max_sub_layers_minus1 above the base layer
  const uint32_t maxSubLayersMinus1 = br.Bits(3);
  const bool multiLayerExt = HevcLayerId(nal) != 0 && maxSubLayersMinus1 == 7;
  if (maxSubLayersMinus1 > 6 && !multiLayerExt)
    return truncated;
  if (!multiLayerExt)
  {
    br.Skip(1); // sps_temporal_id_nesting_flag
    SkipHevcProfileTierLevel(br, maxSubLayersMinus1);
  }
  br.UE(); // sps_seq_parameter_set_id
  if (multiLayerExt)
  {
    if (br.Bit() && br.Bits(8) != 0) // update_rep_format_flag, sps_rep_format_idx
      return {{false, "HEVC: a sequence parameter set of another layer names a rep_format FFmpeg "
                      "does not take"},
              std::nullopt};
  }
  else
  {
    const uint32_t chromaFormatIdc = br.UE();
    if (chromaFormatIdc > 3)
      return truncated;
    if (chromaFormatIdc == 3)
      br.Skip(1); // separate_colour_plane_flag
    br.UE(); // pic_width_in_luma_samples
    br.UE(); // pic_height_in_luma_samples
    if (br.Bit()) // conformance_window_flag
    {
      for (int i = 0; i < 4; i++)
        br.UE(); // conf_win_{left,right,top,bottom}_offset
    }
    br.UE(); // bit_depth_luma_minus8
    br.UE(); // bit_depth_chroma_minus8
  }
  const uint32_t log2MaxPocLsb = br.UE() + 4; // log2_max_pic_order_cnt_lsb_minus4
  if (log2MaxPocLsb > 16)
    return truncated;
  if (!multiLayerExt)
  {
    const bool subLayerOrderingInfo = br.Bit() != 0;
    for (uint32_t i = subLayerOrderingInfo ? 0 : maxSubLayersMinus1; i <= maxSubLayersMinus1; i++)
    {
      br.UE(); // sps_max_dec_pic_buffering_minus1
      br.UE(); // sps_max_num_reorder_pics
      br.UE(); // sps_max_latency_increase_plus1
    }
  }
  // log2_min_luma_coding_block_size_minus3, log2_diff_max_min_luma_coding_block_size,
  // log2_min_luma_transform_block_size_minus2, log2_diff_max_min_luma_transform_block_size,
  // max_transform_hierarchy_depth_inter, max_transform_hierarchy_depth_intra
  for (int i = 0; i < 6; i++)
    br.UE();
  if (br.Bit()) // scaling_list_enabled_flag
  {
    if (multiLayerExt && br.Bit()) // sps_infer_scaling_list_flag
      return {{false, "HEVC: a sequence parameter set of another layer infers its scaling lists, "
                      "which FFmpeg does not take"},
              std::nullopt};
    if (br.Bit()) // sps_scaling_list_data_present_flag
      SkipHevcScalingListData(br);
  }
  br.Skip(2); // amp_enabled_flag, sample_adaptive_offset_enabled_flag
  if (br.Bit()) // pcm_enabled_flag
  {
    br.Skip(8); // pcm_sample_bit_depth_luma_minus1, pcm_sample_bit_depth_chroma_minus1
    br.UE(); // log2_min_pcm_luma_coding_block_size_minus3
    br.UE(); // log2_diff_max_min_pcm_luma_coding_block_size
    br.Skip(1); // pcm_loop_filter_disabled_flag
  }
  const uint32_t shortTermRefPicSets = br.UE(); // num_short_term_ref_pic_sets
  if (shortTermRefPicSets > 64)
    return truncated;
  std::array<uint32_t, 64> numDeltaPocs{};
  for (uint32_t i = 0; i < shortTermRefPicSets; i++)
  {
    if (!SkipHevcShortTermRefPicSet(br, i, numDeltaPocs))
      return truncated;
  }
  if (br.Bit()) // long_term_ref_pics_present_flag
  {
    const uint32_t longTermRefPics = br.UE(); // num_long_term_ref_pics_sps
    if (longTermRefPics > 32)
      return truncated;
    // lt_ref_pic_poc_lsb_sps: u(v) of log2_max_pic_order_cnt_lsb bits, used_by_curr_pic_lt_sps_flag
    br.Skip(static_cast<size_t>(longTermRefPics) * (log2MaxPocLsb + 1));
  }
  br.Skip(2); // sps_temporal_mvp_enabled_flag, strong_intra_smoothing_enabled_flag

  bool fieldSeq = false;
  bool frameFieldInfo = false;
  std::optional<Colour> colour;
  if (br.Bit()) // vui_parameters_present_flag
  {
    if (!SkipCommonVui(br, &colour))
      return truncated;
    br.Skip(1); // neutral_chroma_indication_flag
    fieldSeq = br.Bit() != 0;
    frameFieldInfo = br.Bit() != 0;
  }
  if (br.Failed())
    return truncated;
  if (fieldSeq)
    return {{false, "HEVC: field_seq_flag is 1, the pictures are fields"}, colour};
  if (frameFieldInfo)
    return {
        {false, "HEVC: frame_field_info_present_flag is 1, picture timing may signal fields", true},
        colour};
  return {{true, "HEVC: no field_seq_flag and no frame_field_info_present_flag"}, colour};
}

Result HevcSps(std::span<const uint8_t> nal)
{
  return ReadHevcSps(nal).result;
}

Result CheckH264(std::span<const uint8_t> data)
{
  std::vector<std::span<const uint8_t>> nals;
  if (!data.empty() && data[0] == 1) // avcC (ff_h264_decode_extradata)
  {
    if (data.size() < 7)
      return {false, "H.264: avcC too short"};
    // the SPS array, then the PPS array: FFmpeg decodes every NAL unit of both by its own type
    size_t pos = 5;
    for (int array = 0; array < 2; array++)
    {
      if (pos >= data.size())
        break;
      const unsigned int count = array == 0 ? data[pos] & 0x1f : data[pos];
      pos++;
      for (unsigned int i = 0; i < count; i++)
      {
        if (data.size() - pos < 2)
          return {false, "H.264: avcC ends early"};
        const size_t length = (static_cast<size_t>(data[pos]) << 8) | data[pos + 1];
        pos += 2;
        if (length > data.size() - pos)
          return {false, "H.264: avcC ends early"};
        nals.push_back(data.subspan(pos, length));
        pos += length;
      }
    }
  }
  else
    nals = AnnexBNals(data);

  Result result{false, "H.264: no sequence parameter set in the extradata"};
  for (const auto& nal : nals)
  {
    if (nal.size() < 2 || (nal[0] & 0x1f) != H264_NAL_SPS)
      continue;
    result = H264Sps(nal);
    if (!result.progressive)
      return result;
  }
  return result;
}

// The NAL units of HEVC parameter sets as FFmpeg reads them: an hvcC record, also the
// configurationVersion 0 that predates the standard (hevc/parse.c), or an Annex B byte stream. False
// where an hvcC record ends early.
bool HevcNals(std::span<const uint8_t> data, std::vector<std::span<const uint8_t>>& nals)
{
  if (data.size() >= 23 && (data[0] == 1 || (data[0] == 0 && (data[1] != 0 || data[2] > 1))))
  {
    const unsigned int arrays = data[22]; // numOfArrays
    size_t pos = 23;
    for (unsigned int i = 0; i < arrays; i++)
    {
      if (data.size() - pos < 3)
        return false;
      const unsigned int count = (static_cast<unsigned int>(data[pos + 1]) << 8) | data[pos + 2];
      pos += 3;
      for (unsigned int j = 0; j < count; j++)
      {
        if (data.size() - pos < 2)
          return false;
        const size_t length = (static_cast<size_t>(data[pos]) << 8) | data[pos + 1];
        pos += 2;
        if (length > data.size() - pos)
          return false;
        nals.push_back(data.subspan(pos, length));
        pos += length;
      }
    }
  }
  else
    nals = AnnexBNals(data);
  return true;
}

Result CheckHevc(std::span<const uint8_t> data)
{
  std::vector<std::span<const uint8_t>> nals;
  if (!HevcNals(data, nals))
    return {false, "HEVC: hvcC ends early"};

  Result result{false, "HEVC: no sequence parameter set in the extradata"};
  // Hades: a set whose only bar is frame_field_info_present_flag leaves it to the picture timing
  // (byPictureTiming), unless another set says more
  std::optional<Result> byTiming;
  // Hades: FFmpeg parses the SPS of every layer (MV-HEVC, SHVC: H.265 Annex F), and each is read
  // here with its own syntax (ReadHevcSps()): a field_seq_flag in any of them is fields
  bool otherLayer = false;
  for (const auto& nal : nals)
  {
    if (nal.size() < 3 || ((nal[0] >> 1) & 0x3f) != HEVC_NAL_SPS)
      continue;
    otherLayer = otherLayer || HevcLayerId(nal) != 0;
    result = HevcSps(nal);
    if (result.byPictureTiming)
      byTiming = result;
    else if (!result.progressive)
      return result;
  }
  // FFmpeg reads a picture timing SEI of any layer it decodes into the same state, with the
  // frame_field_info_present_flag of the SPS that the SEI names, whatever its layer; the timing read
  // before playback (HevcPictureTiming()) is the base layer's only, so it proves nothing where there
  // is another layer
  if (byTiming && otherLayer)
    return {false, "HEVC: a stream of more than one layer whose sequence parameter sets let a "
                   "picture timing SEI signal fields; the timing of the other layers is not read"};
  return byTiming.value_or(result);
}

// Hades: the NAL units of an access unit: each with a length field of lengthSize bytes (1 to 4, as
// its hvcC says), or an Annex B byte stream (lengthSize 0)
std::vector<std::span<const uint8_t>> AccessUnitNals(std::span<const uint8_t> data, int lengthSize)
{
  if (lengthSize == 0)
    return AnnexBNals(data);
  std::vector<std::span<const uint8_t>> nals;
  if (lengthSize < 1 || lengthSize > 4)
    return nals;
  const size_t fieldSize = static_cast<size_t>(lengthSize);
  size_t pos = 0;
  while (data.size() - pos >= fieldSize)
  {
    size_t length = 0;
    for (size_t i = 0; i < fieldSize; i++)
      length = (length << 8) | data[pos + i];
    pos += fieldSize;
    if (length > data.size() - pos)
      break;
    nals.push_back(data.subspan(pos, length));
    pos += length;
  }
  return nals;
}

constexpr unsigned int HEVC_NAL_SEI_PREFIX = 39;
constexpr unsigned int HEVC_SEI_PIC_TIMING = 1;

// Hades: an ff_byte coded value of a SEI message (payloadType, payloadSize): 0xFF bytes and the last
// one, summed; false where the RBSP ends first
bool SeiValue(std::span<const uint8_t> rbsp, size_t& pos, size_t& value)
{
  value = 0;
  while (pos < rbsp.size())
  {
    const uint8_t byte = rbsp[pos++];
    value += byte;
    if (byte != 0xFF)
      return true;
  }
  return false;
}

// Hades: the pic_timing of a prefix SEI NAL unit of the base layer, as FFmpeg's HEVC decoder reads
// it with frame_field_info_present_flag (hevc/sei.c, decode_nal_sei_pic_timing()): pic_struct u(4),
// source_scan_type u(2), duplicate_flag u(1)
void ReadSeiPictureTiming(std::span<const uint8_t> nal, PROGRESSIVE_VIDEO::PictureTiming& timing)
{
  const std::vector<uint8_t> rbsp = Rbsp(nal.subspan(2));
  size_t pos = 0;
  // (messages up to the rbsp_trailing_bits)
  while (pos < rbsp.size() && !(rbsp.size() - pos == 1 && rbsp[pos] == 0x80))
  {
    size_t type = 0;
    size_t size = 0;
    if (!SeiValue(rbsp, pos, type) || !SeiValue(rbsp, pos, size) || size > rbsp.size() - pos)
      return;
    if (type == HEVC_SEI_PIC_TIMING && size > 0)
    {
      CRbspReader br(std::span<const uint8_t>(rbsp).subspan(pos, size));
      const uint32_t picStruct = br.Bits(4);
      const uint32_t sourceScanType = br.Bits(2);
      if (!br.Failed())
      {
        const bool frame = PROGRESSIVE_VIDEO::WholeProgressiveFrame(picStruct, sourceScanType);
        if (!timing.found || (timing.wholeFrames && !frame))
        {
          timing.picStruct = picStruct;
          timing.sourceScanType = sourceScanType;
        }
        timing.wholeFrames = (!timing.found || timing.wholeFrames) && frame;
        timing.found = true;
      }
    }
    pos += size;
  }
}
} // namespace

namespace PROGRESSIVE_VIDEO
{
Result Check(AVCodecID codec, const uint8_t* extradata, size_t size)
{
  const std::span<const uint8_t> data =
      extradata ? std::span<const uint8_t>(extradata, size) : std::span<const uint8_t>();
  switch (codec)
  {
    case AV_CODEC_ID_AV1:
    case AV_CODEC_ID_VP8:
    case AV_CODEC_ID_VP9:
      return {true, "codec without interlaced coding"};
    case AV_CODEC_ID_H264:
      return CheckH264(data);
    case AV_CODEC_ID_HEVC:
      return CheckHevc(data);
    default:
      return {false, "codec with interlaced coding, not inspected"};
  }
}

int HevcLengthSize(const uint8_t* extradata, size_t size)
{
  // (an hvcC record, as HevcNals() takes one: lengthSizeMinusOne in its byte 21)
  if (extradata && size >= 23 &&
      (extradata[0] == 1 || (extradata[0] == 0 && (extradata[1] != 0 || extradata[2] > 1))))
    return (extradata[21] & 3) + 1;
  return 0;
}

PictureTiming HevcPictureTiming(const uint8_t* data, size_t size, int lengthSize)
{
  PictureTiming timing;
  if (!data || size == 0)
    return timing;
  for (const auto& nal : AccessUnitNals(std::span<const uint8_t>(data, size), lengthSize))
  {
    // (a prefix SEI of the base layer: nuh_layer_id 0)
    if (nal.size() < 3 || ((nal[0] >> 1) & 0x3f) != HEVC_NAL_SEI_PREFIX ||
        (((nal[0] & 1) << 5) | (nal[1] >> 3)) != 0)
      continue;
    ReadSeiPictureTiming(nal, timing);
  }
  return timing;
}

std::optional<Colour> HevcVuiColour(const uint8_t* extradata, size_t size)
{
  std::vector<std::span<const uint8_t>> nals;
  if (!extradata || !HevcNals(std::span<const uint8_t>(extradata, size), nals))
    return {};
  std::optional<Colour> colour;
  for (const auto& nal : nals)
  {
    if (nal.size() < 3 || ((nal[0] >> 1) & 0x3f) != HEVC_NAL_SPS)
      continue;
    if ((((nal[0] & 1) << 5) | (nal[1] >> 3)) != 0) // nuh_layer_id: another layer, not looked into
      return {};
    const HevcSpsRead sps = ReadHevcSps(nal);
    if (!sps.colour || (colour && *colour != *sps.colour))
      return {};
    colour = sps.colour;
  }
  return colour;
}
} // namespace PROGRESSIVE_VIDEO
