/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <algorithm>
#include <vector>

#include <gtest/gtest.h>

TEST(TestAEBitstreamPacker, TrueHDOutputRate192kAt48k)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  info.m_sampleRate = 48000;
  EXPECT_EQ(192000u, CAEBitstreamPacker::GetOutputRate(info));
}

TEST(TestAEBitstreamPacker, TrueHDOutputRate192kAt96k)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  info.m_sampleRate = 96000;
  EXPECT_EQ(192000u, CAEBitstreamPacker::GetOutputRate(info));
}

TEST(TestAEBitstreamPacker, TrueHDOutputRate176kAt44k)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  info.m_sampleRate = 44100;
  EXPECT_EQ(176400u, CAEBitstreamPacker::GetOutputRate(info));
}

TEST(TestAEBitstreamPacker, TrueHDOutputChannels8)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  CAEChannelInfo channels = CAEBitstreamPacker::GetOutputChannelMap(info);
  EXPECT_EQ(8u, channels.Count());
}

TEST(TestAEBitstreamPacker, DTSHDMAOutputRate192k)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
  info.m_sampleRate = 48000;
  EXPECT_EQ(192000u, CAEBitstreamPacker::GetOutputRate(info));
}

TEST(TestAEBitstreamPacker, DTSHDMAOutputChannels8)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
  CAEChannelInfo channels = CAEBitstreamPacker::GetOutputChannelMap(info);
  EXPECT_EQ(8u, channels.Count());
}

TEST(TestAEBitstreamPacker, AC3OutputChannels2)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  CAEChannelInfo channels = CAEBitstreamPacker::GetOutputChannelMap(info);
  EXPECT_EQ(2u, channels.Count());
}

TEST(TestAEBitstreamPacker, EAC3OutputRate192kAt48k)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
  info.m_sampleRate = 48000;
  EXPECT_EQ(192000u, CAEBitstreamPacker::GetOutputRate(info));
}

TEST(TestAEBitstreamPacker, DTS512OutputChannels2)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_DTS_512;
  CAEChannelInfo channels = CAEBitstreamPacker::GetOutputChannelMap(info);
  EXPECT_EQ(2u, channels.Count());
}

// Hades: a pause of the same length is packed again when it is asked as zeros after pause bursts,
// or as pause bursts after zeros, and only re-used when it is the same
TEST(TestAEBitstreamPacker, APauseIsReusedOnlyAsItWasAsked)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  info.m_sampleRate = 48000;
  CAEBitstreamPacker packer;
  const auto zeros = [&packer]
  {
    const uint8_t* b = packer.GetBuffer();
    return packer.GetSize() > 0 &&
           std::all_of(b, b + packer.GetSize(), [](uint8_t v) { return v == 0; });
  };
  EXPECT_TRUE(packer.PackPause(info, 32, false));
  EXPECT_TRUE(zeros());
  EXPECT_FALSE(packer.PackPause(info, 32, false));
  EXPECT_TRUE(zeros());
  EXPECT_TRUE(packer.PackPause(info, 32, true));
  EXPECT_FALSE(zeros());
  EXPECT_FALSE(packer.PackPause(info, 32, true));
  EXPECT_TRUE(packer.PackPause(info, 32, false));
  EXPECT_TRUE(zeros());
}

// Hades: that a frame of the stream was packed is kept through a pause of zeros and a Reset()
TEST(TestAEBitstreamPacker, PackedAudioIsKept)
{
  CAEStreamInfo info;
  info.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  info.m_sampleRate = 48000;
  CAEBitstreamPacker packer;
  EXPECT_FALSE(packer.HasPackedAudio());
  packer.PackPause(info, 32, false);
  EXPECT_FALSE(packer.HasPackedAudio());
  std::vector<uint8_t> frame(2560, 0x5A);
  frame[5] = 0;
  packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
  EXPECT_TRUE(packer.HasPackedAudio());
  packer.PackPause(info, 32, false);
  EXPECT_TRUE(packer.HasPackedAudio());
  packer.Reset();
  EXPECT_TRUE(packer.HasPackedAudio());
}
