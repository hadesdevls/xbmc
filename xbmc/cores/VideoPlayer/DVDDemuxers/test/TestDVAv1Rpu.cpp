/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: an AV1 stream with Dolby Vision RPUs and no record is made Dolby Vision of profile 10 as a
// HEVC one is made 5 or 8 (CDVDDemuxFFmpeg::ProbeDolbyVision())

#include "cores/VideoPlayer/DVDDemuxers/DVLayerMerge.h"
#include "utils/Av1Obu.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include "dvbridge_probe.h"

#include <libavcodec/codec_par.h>
}

namespace
{
using Bytes = std::vector<uint8_t>;

class Bits
{
public:
  void Put(uint64_t value, unsigned int n)
  {
    for (unsigned int i = n; i-- > 0;)
    {
      if (m_bit % 8 == 0)
        m_bytes.push_back(0);
      m_bytes.back() |= ((value >> i) & 1) << (7 - m_bit % 8);
      ++m_bit;
    }
  }
  void Ue(uint64_t value)
  {
    unsigned int n = 0;
    while ((value + 1) >> (n + 1))
      ++n;
    Put(0, n);
    Put(value + 1, n + 1);
  }
  Bytes Get() const { return m_bytes; }

private:
  Bytes m_bytes;
  size_t m_bit = 0;
};

struct Shape
{
  unsigned int rpuProfile = 1;
  bool fullRange = false;
  unsigned int vdrMinus8 = 4;
  bool elResampling = false;
  bool residualDisabled = true;
};

// an RPU of type 2 (its header, then bytes that no zero byte ends)
Bytes Rpu(const Shape& s, size_t size = 16)
{
  Bits b;
  b.Put(2, 6); // rpu_type
  b.Put(0, 11); // rpu_format
  b.Put(s.rpuProfile, 4);
  b.Put(0, 4); // vdr_rpu_level
  b.Put(1, 1); // vdr_seq_info_present_flag
  b.Put(0, 1); // chroma_resampling_explicit_filter_flag
  b.Put(0, 2); // coefficient_data_type
  b.Ue(23); // coefficient_log2_denom
  b.Put(1, 2); // vdr_rpu_normalized_idc
  b.Put(s.fullRange, 1);
  b.Ue(2); // bl_bit_depth_minus8
  b.Ue(2); // el_bit_depth_minus8
  b.Ue(s.vdrMinus8);
  b.Put(0, 1); // spatial_resampling_filter_flag
  b.Put(0, 3); // reserved
  b.Put(s.elResampling, 1);
  b.Put(s.residualDisabled, 1);
  Bytes rpu = b.Get();
  rpu.resize(size, 0xaa);
  return rpu;
}

// the EMDF container of AV1 around it, as ff_dovi_rpu_parse() reads it
Bytes Emdf(const Bytes& rpu, uint32_t magic = 0x01be6841u, uint32_t protection = 0x400)
{
  Bits b;
  b.Put(magic, 27);
  // variable_bits(8): one group of 8 bits up to 255, two up to 65791
  if (rpu.size() < 256)
  {
    b.Put(rpu.size(), 8);
    b.Put(0, 1);
  }
  else
  {
    b.Put((rpu.size() >> 8) - 1, 8);
    b.Put(1, 1);
    b.Put(rpu.size() & 0xff, 8);
    b.Put(0, 1);
  }
  for (const uint8_t byte : rpu)
    b.Put(byte, 8);
  b.Put(protection, 17);
  return b.Get();
}

// a temporal unit: a temporal delimiter, its ITU-T T.35 metadata of Dolby, a frame
Bytes TemporalUnit(const Bytes& emdf, uint8_t oriented = 0x08)
{
  Bytes body = {0x04, 0xb5, 0x00, 0x3b, 0x00, 0x00, oriented, 0x00};
  body.insert(body.end(), emdf.begin(), emdf.end());
  body.push_back(0x80);
  Bytes data = {0x12, 0x00, 0x2a, static_cast<uint8_t>(body.size())};
  data.insert(data.end(), body.begin(), body.end());
  data.insert(data.end(), {0x32, 0x01, 0x00});
  return data;
}

dvbridge_rpu_probe ProbeAv1(const Bytes& data)
{
  const KODI::UTILS::AV1::Payload rpu =
      KODI::UTILS::AV1::DolbyVisionRpuPayload(data.data(), data.size());
  dvbridge_rpu_probe probe{};
  dvbridge_rpu_probe_av1(rpu.data, rpu.size, &probe);
  return probe;
}

AVCodecParameters Colour(AVColorPrimaries primaries, AVColorTransferCharacteristic transfer)
{
  AVCodecParameters parameters{};
  parameters.codec_type = AVMEDIA_TYPE_VIDEO;
  parameters.codec_id = AV_CODEC_ID_AV1;
  parameters.color_primaries = primaries;
  parameters.color_trc = transfer;
  parameters.width = 3840;
  parameters.height = 2160;
  return parameters;
}

const AVRational RATE = {24000, 1001};
} // namespace

TEST(TestDVAv1Rpu, Payload)
{
  const Bytes emdf = Emdf(Rpu({}));
  const Bytes data = TemporalUnit(emdf);
  const KODI::UTILS::AV1::Payload rpu =
      KODI::UTILS::AV1::DolbyVisionRpuPayload(data.data(), data.size());
  ASSERT_EQ(emdf.size(), rpu.size);
  EXPECT_EQ(emdf, Bytes(rpu.data, rpu.data + rpu.size));
  // another provider oriented code, and none
  const Bytes other = TemporalUnit(emdf, 0x09);
  EXPECT_EQ(nullptr, KODI::UTILS::AV1::DolbyVisionRpuPayload(other.data(), other.size()).data);
  const Bytes none = {0x12, 0x00, 0x32, 0x01, 0x00};
  EXPECT_EQ(0u, KODI::UTILS::AV1::DolbyVisionRpuPayload(none.data(), none.size()).size);
}

TEST(TestDVAv1Rpu, ReadAsHevc)
{
  // the same RPU in an HEVC access unit (a slice, then the RPU in a unit of type 62) and in AV1
  for (const Shape& s : {Shape{}, Shape{0, true, 2, false, true}, Shape{1, false, 4, true, false}})
  {
    Bytes rpu = Rpu(s);
    Bytes hevc = {0x00, 0x00, 0x00, 0x03, 0x26, 0x01, 0xaf, 0x00, 0x00, 0x00};
    hevc.push_back(static_cast<uint8_t>(rpu.size() + 3));
    hevc.insert(hevc.end(), {0x7c, 0x01, 0x19});
    hevc.insert(hevc.end(), rpu.begin(), rpu.end());
    dvbridge_rpu_probe fromHevc{};
    dvbridge_rpu_probe_packet(hevc.data(), hevc.size(), 4, &fromHevc);
    const dvbridge_rpu_probe fromAv1 = ProbeAv1(TemporalUnit(Emdf(rpu)));
    EXPECT_TRUE(fromHevc.rpu);
    EXPECT_TRUE(fromAv1.rpu);
    EXPECT_FALSE(fromAv1.layer);
    EXPECT_EQ(fromHevc.rpu_profile, fromAv1.rpu_profile);
    EXPECT_EQ(fromHevc.vdr_bit_depth, fromAv1.vdr_bit_depth);
    EXPECT_EQ(fromHevc.bl_full_range, fromAv1.bl_full_range);
    EXPECT_EQ(fromHevc.el_resampling, fromAv1.el_resampling);
    EXPECT_EQ(fromHevc.residual_disabled, fromAv1.residual_disabled);
    EXPECT_EQ(fromHevc.profile, fromAv1.profile);
  }
}

TEST(TestDVAv1Rpu, NotAnRpu)
{
  const Bytes rpu = Rpu({});
  EXPECT_FALSE(ProbeAv1(TemporalUnit(Emdf(rpu, 0x01be6840u))).rpu) << "its header";
  EXPECT_FALSE(ProbeAv1(TemporalUnit(Emdf(rpu, 0x01be6841u, 0x401))).rpu) << "its protection";
  EXPECT_FALSE(ProbeAv1(TemporalUnit(Emdf(Bytes(rpu.begin(), rpu.begin() + 5)))).rpu) << "5 bytes";
  for (const size_t less : {1, 2})
  {
    Bytes cut = Emdf(rpu);
    cut.resize(cut.size() - less);
    EXPECT_FALSE(ProbeAv1(TemporalUnit(cut)).rpu) << "cut short by " << less;
  }
  Bytes type = rpu;
  type[0] ^= 0x04; // rpu_type 3
  EXPECT_FALSE(ProbeAv1(TemporalUnit(Emdf(type))).rpu) << "another type";
  dvbridge_rpu_probe probe{};
  probe.rpu = true;
  dvbridge_rpu_probe_av1(nullptr, 20, &probe);
  EXPECT_FALSE(probe.rpu);
}

TEST(TestDVAv1Rpu, Sizes)
{
  // 6 to 512 bytes, as ff_dovi_rpu_parse() takes them; the size in two groups of bits from 256 on
  for (const size_t size : {8, 255, 256, 300, 511, 512})
  {
    const Bytes emdf = Emdf(Rpu({}, size));
    dvbridge_rpu_probe probe{};
    dvbridge_rpu_probe_av1(emdf.data(), emdf.size(), &probe);
    EXPECT_TRUE(probe.rpu) << size;
    EXPECT_EQ(8u, probe.profile) << size;
  }
  for (const size_t size : {513, 600})
  {
    const Bytes emdf = Emdf(Rpu({}, size));
    dvbridge_rpu_probe probe{};
    dvbridge_rpu_probe_av1(emdf.data(), emdf.size(), &probe);
    EXPECT_FALSE(probe.rpu) << size;
  }
}

TEST(TestDVAv1Rpu, RecordOfProfile10)
{
  AVDOVIDecoderConfigurationRecord record{};
  const dvbridge_rpu_probe p8 = ProbeAv1(TemporalUnit(Emdf(Rpu({}))));
  ASSERT_EQ(8u, p8.profile);
  const AVCodecParameters pq = Colour(AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084);
  ASSERT_TRUE(CDVLayerMerge::RecordFromAv1Rpu(p8, &pq, RATE, record));
  EXPECT_EQ(10, record.dv_profile);
  EXPECT_EQ(1, record.dv_bl_signal_compatibility_id);
  EXPECT_EQ(1, record.rpu_present_flag);
  EXPECT_EQ(1, record.bl_present_flag);
  EXPECT_EQ(0, record.el_present_flag);
  AVDOVIDecoderConfigurationRecord hevc{};
  ASSERT_TRUE(CDVLayerMerge::RecordFromRpu(p8, &pq, RATE, hevc));
  EXPECT_EQ(8, hevc.dv_profile) << "HEVC as before";
  EXPECT_EQ(hevc.dv_level, record.dv_level);
  EXPECT_EQ(hevc.dv_bl_signal_compatibility_id, record.dv_bl_signal_compatibility_id);

  const AVCodecParameters hlg = Colour(AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67);
  ASSERT_TRUE(CDVLayerMerge::RecordFromAv1Rpu(p8, &hlg, RATE, record));
  EXPECT_EQ(10, record.dv_profile);
  EXPECT_EQ(4, record.dv_bl_signal_compatibility_id);
  const AVCodecParameters sdr = Colour(AVCOL_PRI_BT709, AVCOL_TRC_BT709);
  ASSERT_TRUE(CDVLayerMerge::RecordFromAv1Rpu(p8, &sdr, RATE, record));
  EXPECT_EQ(2, record.dv_bl_signal_compatibility_id);
  // a colour that says nothing for sure
  const AVCodecParameters unknown = Colour(AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED);
  EXPECT_FALSE(CDVLayerMerge::RecordFromAv1Rpu(p8, &unknown, RATE, record));

  // the RPU of profile 5: 10.0
  const dvbridge_rpu_probe p5 = ProbeAv1(TemporalUnit(Emdf(Rpu({0, true, 2, false, true}))));
  ASSERT_EQ(5u, p5.profile);
  ASSERT_TRUE(CDVLayerMerge::RecordFromAv1Rpu(p5, &pq, RATE, record));
  EXPECT_EQ(10, record.dv_profile);
  EXPECT_EQ(0, record.dv_bl_signal_compatibility_id);

  // the RPU of an enhancement layer (profile 7), and none: no record
  const dvbridge_rpu_probe p7 = ProbeAv1(TemporalUnit(Emdf(Rpu({1, false, 4, true, false}))));
  ASSERT_EQ(7u, p7.profile);
  EXPECT_FALSE(CDVLayerMerge::RecordFromAv1Rpu(p7, &pq, RATE, record));
  EXPECT_FALSE(CDVLayerMerge::RecordFromAv1Rpu(dvbridge_rpu_probe{}, &pq, RATE, record));
  // that of a HEVC stream with both layers (which an AV1 one never has): profile 7 for HEVC only
  dvbridge_rpu_probe layers = p7;
  layers.layer = true;
  ASSERT_TRUE(CDVLayerMerge::RecordFromRpu(layers, &pq, RATE, record));
  EXPECT_EQ(7, record.dv_profile);
  EXPECT_FALSE(CDVLayerMerge::RecordFromAv1Rpu(layers, &pq, RATE, record));
}
