/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVHdr10Plus.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace
{
using Bytes = std::vector<uint8_t>;

// an AV1 temporal unit: a temporal delimiter, then its metadata OBUs, then a frame OBU
Bytes Av1(std::initializer_list<Bytes> metadata, bool frame = true)
{
  Bytes data = {0x12, 0x00};
  for (const Bytes& payload : metadata)
  {
    data.push_back(0x2a);
    data.push_back(static_cast<uint8_t>(payload.size() + 1));
    data.insert(data.end(), payload.begin(), payload.end());
    data.push_back(0x80);
  }
  if (frame)
    data.insert(data.end(), {0x32, 0x01, 0x00});
  return data;
}

Bytes Mdcv()
{
  Bytes payload = {0x02};
  payload.resize(25, 0x11);
  return payload;
}

const Bytes HDR10PLUS_T35 = {0x04, 0xb5, 0x00, 0x3c, 0x00, 0x01, 0x04, 0x01, 0x05, 0x06};
const Bytes DOLBY_T35 = {0x04, 0xb5, 0x00, 0x3b, 0x00, 0x00, 0x08, 0x00, 0x01};

AVCodecParameters Stream(AVCodecID codec, AVColorTransferCharacteristic transfer)
{
  AVCodecParameters parameters{};
  parameters.codec_type = AVMEDIA_TYPE_VIDEO;
  parameters.codec_id = codec;
  parameters.color_trc = transfer;
  parameters.color_primaries = AVCOL_PRI_BT2020;
  parameters.color_space = AVCOL_SPC_BT2020_NCL;
  parameters.color_range = AVCOL_RANGE_MPEG;
  parameters.format = AV_PIX_FMT_YUV420P10LE;
  parameters.field_order = AV_FIELD_PROGRESSIVE;
  parameters.width = 3840;
  parameters.height = 2160;
  return parameters;
}

CDVHdr10Plus::AccessUnit Read(AVCodecID codec, const Bytes& data, int lengthSize = 0)
{
  return CDVHdr10Plus::Read(codec, data.data(), data.size(), lengthSize);
}
} // namespace

TEST(TestDVHdr10Plus, ReadsHevcAndAv1)
{
  static_assert(CDVHdr10Plus::Reads(AV_CODEC_ID_HEVC));
  static_assert(CDVHdr10Plus::Reads(AV_CODEC_ID_AV1));
  EXPECT_FALSE(CDVHdr10Plus::Reads(AV_CODEC_ID_H264));
  EXPECT_FALSE(CDVHdr10Plus::Reads(AV_CODEC_ID_VP9));
  EXPECT_FALSE(CDVHdr10Plus::Reads(AV_CODEC_ID_VVC));
  // of another codec nothing is read: an AV1 temporal unit given as H.264 has no picture
  EXPECT_FALSE(Read(AV_CODEC_ID_H264, Av1({Mdcv()})).picture);
}

TEST(TestDVHdr10Plus, HevcAsBefore)
{
  // a HEVC access unit with 4-byte lengths: an IDR slice (type 19) and an RPU (type 62)
  const Bytes hevc = {0x00, 0x00, 0x00, 0x03, 0x26, 0x01, 0xaf,
                      0x00, 0x00, 0x00, 0x03, 0x7c, 0x01, 0x19};
  const CDVHdr10Plus::AccessUnit before = CDVHdr10Plus::Read(hevc.data(), hevc.size(), 4);
  const CDVHdr10Plus::AccessUnit now = Read(AV_CODEC_ID_HEVC, hevc, 4);
  EXPECT_TRUE(before.picture);
  EXPECT_TRUE(before.dolbyVision);
  EXPECT_EQ(before.picture, now.picture);
  EXPECT_EQ(before.dolbyVision, now.dolbyVision);
  EXPECT_EQ(before.mastering, now.mastering);
  EXPECT_EQ(before.alternativeTransfer, now.alternativeTransfer);
  EXPECT_EQ(before.t35, now.t35);
}

TEST(TestDVHdr10Plus, Av1Hdr10Measured)
{
  const AVCodecParameters pq = Stream(AV_CODEC_ID_AV1, AVCOL_TRC_SMPTE2084);
  // the mastering display in the temporal unit, or in the container
  const CDVHdr10Plus::AccessUnit unit = Read(AV_CODEC_ID_AV1, Av1({Mdcv()}));
  EXPECT_TRUE(unit.picture);
  EXPECT_TRUE(unit.mastering);
  EXPECT_EQ(-1, unit.alternativeTransfer);
  EXPECT_TRUE(CDVHdr10Plus::Measurable(unit, &pq, false));
  const CDVHdr10Plus::AccessUnit bare = Read(AV_CODEC_ID_AV1, Av1({}));
  EXPECT_FALSE(CDVHdr10Plus::Measurable(bare, &pq, false));
  EXPECT_TRUE(CDVHdr10Plus::Measurable(bare, &pq, true));
  // no picture, Dolby Vision, HDR10+, a malformed temporal unit, not PQ: never measured
  EXPECT_FALSE(CDVHdr10Plus::Measurable(Read(AV_CODEC_ID_AV1, Av1({Mdcv()}, false)), &pq, true));
  EXPECT_FALSE(
      CDVHdr10Plus::Measurable(Read(AV_CODEC_ID_AV1, Av1({Mdcv(), DOLBY_T35})), &pq, true));
  EXPECT_FALSE(
      CDVHdr10Plus::Measurable(Read(AV_CODEC_ID_AV1, Av1({Mdcv(), HDR10PLUS_T35})), &pq, true));
  Bytes cut = Av1({Mdcv()});
  cut.insert(cut.end(), {0x32, 0x09, 0x00});
  EXPECT_FALSE(CDVHdr10Plus::Measurable(Read(AV_CODEC_ID_AV1, cut), &pq, true));
  const AVCodecParameters sdr = Stream(AV_CODEC_ID_AV1, AVCOL_TRC_BT709);
  EXPECT_FALSE(CDVHdr10Plus::Measurable(unit, &sdr, true));
}

TEST(TestDVHdr10Plus, Av1Hdr10Plus)
{
  const AVCodecParameters pq = Stream(AV_CODEC_ID_AV1, AVCOL_TRC_SMPTE2084);
  const CDVHdr10Plus::AccessUnit unit = Read(AV_CODEC_ID_AV1, Av1({Mdcv(), HDR10PLUS_T35}));
  // the payload as CHevcSei gives that of HEVC, from the country code on
  EXPECT_EQ(Bytes(HDR10PLUS_T35.begin() + 1, HDR10PLUS_T35.end()), unit.t35);
  // (these bytes describe no distribution of the picture: no level 1 block, measured where it lacks)
  EXPECT_EQ(CDVHdr10Plus::Verdict::NOT_YET, CDVHdr10Plus::Judge(unit, &pq, false));
  EXPECT_TRUE(CDVHdr10Plus::WithoutStatistics(unit, &pq, false));
  EXPECT_EQ(CDVHdr10Plus::Verdict::DOLBY_VISION,
            CDVHdr10Plus::Judge(Read(AV_CODEC_ID_AV1, Av1({Mdcv(), HDR10PLUS_T35, DOLBY_T35})), &pq,
                                false));
  const AVCodecParameters hlg = Stream(AV_CODEC_ID_AV1, AVCOL_TRC_ARIB_STD_B67);
  EXPECT_EQ(CDVHdr10Plus::Verdict::NOT_PQ, CDVHdr10Plus::Judge(unit, &hlg, false));
}

TEST(TestDVHdr10Plus, Av1Hlg)
{
  const AVCodecParameters hlg = Stream(AV_CODEC_ID_AV1, AVCOL_TRC_ARIB_STD_B67);
  const CDVHdr10Plus::AccessUnit unit = Read(AV_CODEC_ID_AV1, Av1({}));
  EXPECT_TRUE(CDVHdr10Plus::Hlg(&hlg, unit.alternativeTransfer));
  EXPECT_TRUE(CDVHdr10Plus::HlgMeasurable(unit, &hlg));
  EXPECT_FALSE(CDVHdr10Plus::HlgMeasurable(Read(AV_CODEC_ID_AV1, Av1({DOLBY_T35})), &hlg));
  EXPECT_FALSE(CDVHdr10Plus::HlgMeasurable(Read(AV_CODEC_ID_AV1, Av1({}, false)), &hlg));
  AVCodecParameters full = hlg;
  full.color_range = AVCOL_RANGE_JPEG;
  EXPECT_FALSE(CDVHdr10Plus::HlgMeasurable(unit, &full));
}
