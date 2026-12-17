/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/DTSFirstFrame.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using KODI::AE::CDTSFirstFrame;

namespace
{
// the frames of TestAEStreamParser.cpp: a 16-bit big-endian DTS core of 512 samples at 48 kHz, 5.1
std::vector<uint8_t> CoreFrame()
{
  std::vector<uint8_t> frame(2012, 0);
  const uint8_t header[] = {0x7F, 0xFE, 0x80, 0x01, 0x00, 0x3C, 0x7D, 0xB2, 0x77, 0x00, 0x02};
  std::copy(std::begin(header), std::end(header), frame.begin());
  return frame;
}

// ... and an extension substream whose first asset starts with the sync word given
std::vector<uint8_t> WithExtension(const std::vector<uint8_t>& sync)
{
  std::vector<uint8_t> frame = CoreFrame();
  std::vector<uint8_t> ext(1000, 0);
  const uint8_t header[] = {0x64, 0x58, 0x20, 0x25, 0x00, 0x01, 0xE0, 0x7C, 0xE0};
  std::copy(std::begin(header), std::end(header), ext.begin());
  std::copy(sync.begin(), sync.end(), ext.begin() + 16);
  frame.insert(frame.end(), ext.begin(), ext.end());
  return frame;
}

const std::vector<uint8_t> XLL{0x41, 0xA2, 0x95, 0x47};
const std::vector<uint8_t> XBR{0x65, 0x5E, 0x31, 0x5E};
const std::vector<uint8_t> X96{0x1D, 0x95, 0xF2, 0x62};

std::vector<uint8_t> Twice(const std::vector<uint8_t>& frame)
{
  std::vector<uint8_t> stream(frame);
  stream.insert(stream.end(), frame.begin(), frame.end());
  return stream;
}

//! What it says after the stream is given in packets of \p packet bytes
std::optional<int> Read(CDTSFirstFrame& first, const std::vector<uint8_t>& stream, size_t packet)
{
  std::optional<int> profile;
  for (size_t at = 0; at < stream.size() && !profile; at += packet)
    profile = first.Feed(stream.data() + at, std::min(packet, stream.size() - at));
  return profile;
}
} // namespace

TEST(TestDTSFirstFrame, MasterAudioFromItsFirstFrame)
{
  CDTSFirstFrame first;
  const std::vector<uint8_t> frame = WithExtension(XLL);
  EXPECT_EQ(AV_PROFILE_DTS_HD_MA, first.Feed(frame.data(), frame.size()));
  EXPECT_EQ(frame.size(), first.Bytes());
}

TEST(TestDTSFirstFrame, HighResolutionFromItsFirstFrame)
{
  for (const auto& sync : {XBR, X96})
  {
    CDTSFirstFrame first;
    const std::vector<uint8_t> frame = WithExtension(sync);
    EXPECT_EQ(AV_PROFILE_DTS_HD_HRA, first.Feed(frame.data(), frame.size()));
  }
}

// a core alone counts once the next frame starts where it ends (CAEStreamParser::SyncDTS())
TEST(TestDTSFirstFrame, DtsOnceTheNextFrameStarts)
{
  CDTSFirstFrame first;
  const std::vector<uint8_t> frame = CoreFrame();
  EXPECT_FALSE(first.Feed(frame.data(), frame.size()));
  EXPECT_FALSE(first.GaveUp());
  EXPECT_EQ(AV_PROFILE_DTS, first.Feed(frame.data(), frame.size()));
}

TEST(TestDTSFirstFrame, AFrameInManyPackets)
{
  for (size_t packet : {1u, 100u, 2011u, 2012u, 3011u})
  {
    CDTSFirstFrame first;
    EXPECT_EQ(AV_PROFILE_DTS_HD_MA, Read(first, Twice(WithExtension(XLL)), packet)) << packet;
  }
}

// a stream that starts in the middle of a frame: the first whole one
TEST(TestDTSFirstFrame, FromTheMiddleOfAFrame)
{
  CDTSFirstFrame first;
  std::vector<uint8_t> stream = WithExtension(XLL);
  stream.erase(stream.begin(), stream.begin() + 700);
  const std::vector<uint8_t> frame = WithExtension(XLL);
  stream.insert(stream.end(), frame.begin(), frame.end());
  stream.insert(stream.end(), frame.begin(), frame.end());
  EXPECT_EQ(AV_PROFILE_DTS_HD_MA, Read(first, stream, 1500));
}

// no whole frame: it gives up after MAX_BYTES, and says nothing
TEST(TestDTSFirstFrame, GivesUp)
{
  CDTSFirstFrame first;
  const std::vector<uint8_t> noise(70000, 0x5A);
  for (int i = 0; i < 4; ++i)
    EXPECT_FALSE(first.Feed(noise.data(), noise.size()));
  EXPECT_TRUE(first.GaveUp());
  EXPECT_EQ(CDTSFirstFrame::MAX_BYTES, first.Bytes());
  EXPECT_FALSE(first.Feed(noise.data(), noise.size()));
}

// after a seek, what it read before does not count
TEST(TestDTSFirstFrame, Reset)
{
  CDTSFirstFrame first;
  const std::vector<uint8_t> ma = WithExtension(XLL);
  EXPECT_FALSE(first.Feed(ma.data(), 1500));
  first.Reset();
  EXPECT_EQ(0u, first.Bytes());
  const std::vector<uint8_t> hra = WithExtension(XBR);
  EXPECT_EQ(AV_PROFILE_DTS_HD_HRA, first.Feed(hra.data(), hra.size()));
}

TEST(TestDTSFirstFrame, Known)
{
  EXPECT_FALSE(CDTSFirstFrame::Known(AV_PROFILE_UNKNOWN));
  EXPECT_FALSE(CDTSFirstFrame::Known(0));
  for (int profile : {AV_PROFILE_DTS, AV_PROFILE_DTS_ES, AV_PROFILE_DTS_96_24,
                      AV_PROFILE_DTS_HD_HRA, AV_PROFILE_DTS_HD_MA, AV_PROFILE_DTS_HD_MA_X,
                      AV_PROFILE_DTS_HD_MA_X_IMAX, AV_PROFILE_DTS_EXPRESS})
    EXPECT_TRUE(CDTSFirstFrame::Known(profile)) << profile;
}
