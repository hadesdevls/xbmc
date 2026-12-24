/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/Av1Obu.h"
#include "utils/SideData.h"

#include <cstdint>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::UTILS::AV1;

namespace
{
using Bytes = std::vector<uint8_t>;

const Bytes TEMPORAL_DELIMITER = {0x12, 0x00};
// a frame OBU (obu_has_size_field) of one byte
const Bytes FRAME = {0x32, 0x01, 0x00};
// the HDR10+ header: country 0xB5, provider 0x003C, oriented code 0x0001, application 4, version 1
const Bytes HDR10PLUS = {0xb5, 0x00, 0x3c, 0x00, 0x01, 0x04, 0x01, 0x05, 0x06};
// the Dolby Vision header: country 0xB5, provider 0x003B, oriented code 0x00000800
const Bytes DOLBY = {0xb5, 0x00, 0x3b, 0x00, 0x00, 0x08, 0x00};

// a metadata OBU with obu_has_size_field: its type, the payload and the trailing bits
Bytes Metadata(uint8_t type, const Bytes& payload, const Bytes& trailing = {0x80})
{
  Bytes body = {type};
  body.insert(body.end(), payload.begin(), payload.end());
  body.insert(body.end(), trailing.begin(), trailing.end());
  Bytes obu = {0x2a, static_cast<uint8_t>(body.size())};
  obu.insert(obu.end(), body.begin(), body.end());
  return obu;
}

Bytes Join(std::initializer_list<Bytes> parts)
{
  Bytes all;
  for (const Bytes& part : parts)
    all.insert(all.end(), part.begin(), part.end());
  return all;
}

TemporalUnit Read(const Bytes& data)
{
  return ReadTemporalUnit(data.data(), data.size());
}
} // namespace

TEST(TestAv1Obu, Leb128)
{
  const Bytes one = {0x05};
  size_t pos = 0;
  uint64_t value = 0;
  EXPECT_TRUE(ReadLeb128(one.data(), one.size(), pos, value));
  EXPECT_EQ(5u, value);
  EXPECT_EQ(1u, pos);
  const Bytes two = {0x80, 0x01};
  pos = 0;
  EXPECT_TRUE(ReadLeb128(two.data(), two.size(), pos, value));
  EXPECT_EQ(128u, value);
  EXPECT_EQ(2u, pos);
  // runs past the end, and more than 8 bytes
  const Bytes cut = {0x80, 0x80};
  pos = 0;
  EXPECT_FALSE(ReadLeb128(cut.data(), cut.size(), pos, value));
  const Bytes nine = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
  pos = 0;
  EXPECT_FALSE(ReadLeb128(nine.data(), nine.size(), pos, value));
}

TEST(TestAv1Obu, TemporalDelimiterOnly)
{
  const TemporalUnit unit = Read(TEMPORAL_DELIMITER);
  EXPECT_FALSE(unit.malformed);
  EXPECT_FALSE(unit.picture);
  EXPECT_FALSE(unit.mastering);
  EXPECT_FALSE(unit.dolbyVision);
  EXPECT_TRUE(unit.hdr10Plus.empty());
}

TEST(TestAv1Obu, FrameWithMasteringDisplay)
{
  const TemporalUnit unit =
      Read(Join({TEMPORAL_DELIMITER, Metadata(METADATA_TYPE_HDR_MDCV, Bytes(24, 0x11)), FRAME}));
  EXPECT_FALSE(unit.malformed);
  EXPECT_TRUE(unit.picture);
  EXPECT_TRUE(unit.mastering);
  EXPECT_FALSE(unit.dolbyVision);
  EXPECT_TRUE(unit.hdr10Plus.empty());
  // a mastering display that is not whole is none
  EXPECT_FALSE(
      Read(Join({Metadata(METADATA_TYPE_HDR_MDCV, Bytes(23, 0x11), {}), FRAME})).mastering);
  // a frame header alone is a picture too
  EXPECT_TRUE(Read(Join({TEMPORAL_DELIMITER, Bytes{0x1a, 0x01, 0x00}})).picture);
}

TEST(TestAv1Obu, Hdr10PlusAsHevcGivesIt)
{
  // from the country code on, without the trailing one bit and the zero bytes after it
  const TemporalUnit unit =
      Read(Join({TEMPORAL_DELIMITER,
                 Metadata(METADATA_TYPE_ITUT_T35, HDR10PLUS, {0x80, 0x00, 0x00}), FRAME}));
  EXPECT_FALSE(unit.malformed);
  EXPECT_TRUE(unit.picture);
  EXPECT_FALSE(unit.dolbyVision);
  EXPECT_EQ(HDR10PLUS, unit.hdr10Plus);
  // the first of two
  Bytes second = HDR10PLUS;
  second.back() = 0x07;
  EXPECT_EQ(HDR10PLUS, Read(Join({Metadata(METADATA_TYPE_ITUT_T35, HDR10PLUS),
                                  Metadata(METADATA_TYPE_ITUT_T35, second), FRAME}))
                           .hdr10Plus);
  // not HDR10+: version 2, another application, another oriented code, another provider, too short
  for (const auto& [at, value] : std::vector<std::pair<size_t, uint8_t>>{
           {6, 0x02}, {5, 0x05}, {4, 0x02}, {2, 0x3d}, {0, 0xb4}})
  {
    Bytes other = HDR10PLUS;
    other[at] = value;
    const TemporalUnit not10 = Read(Join({Metadata(METADATA_TYPE_ITUT_T35, other), FRAME}));
    EXPECT_TRUE(not10.hdr10Plus.empty()) << "byte " << at;
    EXPECT_FALSE(not10.dolbyVision) << "byte " << at;
  }
  EXPECT_TRUE(
      Read(Join({Metadata(METADATA_TYPE_ITUT_T35, Bytes(HDR10PLUS.begin(), HDR10PLUS.begin() + 6)),
                 FRAME}))
          .hdr10Plus.empty());
}

TEST(TestAv1Obu, DolbyVision)
{
  Bytes rpu = DOLBY;
  rpu.resize(40, 0x22);
  const Bytes data = Join({TEMPORAL_DELIMITER, Metadata(METADATA_TYPE_ITUT_T35, rpu), FRAME});
  const TemporalUnit unit = Read(data);
  EXPECT_FALSE(unit.malformed);
  EXPECT_TRUE(unit.picture);
  EXPECT_TRUE(unit.dolbyVision);
  EXPECT_TRUE(unit.hdr10Plus.empty());
  // any ITU-T T.35 of Dolby holds a stream back, whatever its oriented code
  EXPECT_TRUE(
      Read(Join({Metadata(METADATA_TYPE_ITUT_T35, Bytes{0xb5, 0x00, 0x3b}), FRAME})).dolbyVision);
  // the RPU of the side data label: from the country code to the end of the OBU, as before
  Bytes expected = rpu;
  expected.push_back(0x80);
  EXPECT_EQ(expected, KODI::UTILS::SIDEDATA::Av1DoviT35(data.data(), data.size()));
  // HDR10+ is no RPU
  const Bytes hdr10Plus = Join({Metadata(METADATA_TYPE_ITUT_T35, HDR10PLUS), FRAME});
  EXPECT_TRUE(KODI::UTILS::SIDEDATA::Av1DoviT35(hdr10Plus.data(), hdr10Plus.size()).empty());
}

TEST(TestAv1Obu, WithoutSizeField)
{
  // the last OBU without obu_has_size_field runs to the end of the data
  const TemporalUnit frame = Read(Join({TEMPORAL_DELIMITER, Bytes{0x30, 0x00, 0x01, 0x02}}));
  EXPECT_FALSE(frame.malformed);
  EXPECT_TRUE(frame.picture);
  Bytes t35 = {0x28, METADATA_TYPE_ITUT_T35};
  t35.insert(t35.end(), HDR10PLUS.begin(), HDR10PLUS.end());
  t35.push_back(0x80);
  const TemporalUnit last = Read(Join({TEMPORAL_DELIMITER, FRAME, t35}));
  EXPECT_FALSE(last.malformed);
  EXPECT_TRUE(last.picture);
  EXPECT_EQ(HDR10PLUS, last.hdr10Plus);
  // a header alone at the end, without a size
  const TemporalUnit header = Read(Join({FRAME, Bytes{0x10}}));
  EXPECT_FALSE(header.malformed);
  EXPECT_TRUE(header.picture);
}

TEST(TestAv1Obu, ExtensionHeader)
{
  // a frame of spatial layer 1 is no picture of the base layer; one of spatial layer 0 is
  EXPECT_FALSE(Read(Bytes{0x36, 0x08, 0x01, 0x00}).picture);
  const TemporalUnit base = Read(Bytes{0x36, 0x20, 0x01, 0x00});
  EXPECT_FALSE(base.malformed);
  EXPECT_TRUE(base.picture);
  // an extension flag on the last byte
  const TemporalUnit cut = Read(Join({FRAME, Bytes{0x36}}));
  EXPECT_TRUE(cut.malformed);
  EXPECT_FALSE(cut.picture);
}

TEST(TestAv1Obu, TruncatedAndMalformed)
{
  // a size past the end of the data: nothing is read past it, and a malformed unit has no picture
  const Bytes past = Join({FRAME, Bytes{0x2a, 0x20, 0x04, 0xb5}});
  const TemporalUnit cut = Read(past);
  EXPECT_TRUE(cut.malformed);
  EXPECT_FALSE(cut.picture);
  // a size one byte past the end, of a frame and of metadata
  EXPECT_TRUE(Read(Join({FRAME, Bytes{0x32, 0x02, 0x00}})).malformed);
  EXPECT_TRUE(Read(Join({FRAME, Bytes{0x2a, 0x03, 0x04, 0xb5}})).malformed);
  // a size whose leb128 runs off the end
  EXPECT_TRUE(Read(Join({FRAME, Bytes{0x32, 0x80}})).malformed);
  // a size field with no byte for it
  EXPECT_TRUE(Read(Join({FRAME, Bytes{0x32}})).malformed);
  // the forbidden bit
  const TemporalUnit forbidden = Read(Join({FRAME, Bytes{0x92, 0x00}}));
  EXPECT_TRUE(forbidden.malformed);
  EXPECT_FALSE(forbidden.picture);
  // what was found of Dolby Vision and HDR10+ before the fault is kept: it only holds a stream back
  const TemporalUnit kept =
      Read(Join({Metadata(METADATA_TYPE_ITUT_T35, DOLBY),
                 Metadata(METADATA_TYPE_ITUT_T35, HDR10PLUS), FRAME, Bytes{0x32, 0x05, 0x00}}));
  EXPECT_TRUE(kept.malformed);
  EXPECT_FALSE(kept.picture);
  EXPECT_TRUE(kept.dolbyVision);
  EXPECT_EQ(HDR10PLUS, kept.hdr10Plus);
  // a metadata OBU without its type, and an ITU-T T.35 payload of trailing bits only
  EXPECT_FALSE(Read(Join({Bytes{0x2a, 0x00}, FRAME})).malformed);
  EXPECT_TRUE(Read(Join({Metadata(METADATA_TYPE_ITUT_T35, {}), FRAME})).hdr10Plus.empty());
  EXPECT_TRUE(
      Read(Join({Metadata(METADATA_TYPE_ITUT_T35, {}, {0x00, 0x00}), FRAME})).hdr10Plus.empty());
  // no data
  EXPECT_FALSE(ReadTemporalUnit(nullptr, 4).picture);
  EXPECT_FALSE(ReadTemporalUnit(past.data(), 0).picture);
  EXPECT_TRUE(KODI::UTILS::SIDEDATA::Av1DoviT35(past.data(), past.size()).empty());
}
