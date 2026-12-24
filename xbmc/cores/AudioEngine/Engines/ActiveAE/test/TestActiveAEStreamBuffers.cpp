/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"

#include <cstring>
#include <optional>

#include <gtest/gtest.h>

using namespace ActiveAE;

namespace
{
AEAudioFormat Format(AEDataFormat data, const CAEChannelInfo& layout)
{
  AEAudioFormat format;
  format.m_dataFormat = data;
  format.m_sampleRate = 48000;
  format.m_channelLayout = layout;
  format.m_frames = 480;
  format.m_frameSize = layout.Count() * 4;
  return format;
}
} // namespace

// The stages of a stream whose resampler does not open (an output of no channel, as the engine
// makes it of channels that FFmpeg does not know): Create() says so, and the stages are there all
// the same, holding nothing and passing nothing on, until the engine makes them anew
TEST(TestActiveAEStreamBuffers, MadeWhereTheResamplerDoesNotOpen)
{
  const CAEChannelInfo none;
  CActiveAEStreamBuffers buffers(Format(AE_FMT_FLOATP, CAEChannelInfo(AE_CH_LAYOUT_2_0)),
                                 Format(AE_FMT_FLOAT, none), AE_QUALITY_MID);
  EXPECT_FALSE(buffers.Create(200, false, false, false, 0.0f));
  EXPECT_TRUE(buffers.ResamplerFailed());
  EXPECT_EQ(0.0f, buffers.GetDelay());
  EXPECT_FALSE(buffers.ProcessBuffers());
  EXPECT_FALSE(buffers.HasWork());
  buffers.Flush();
  EXPECT_EQ(0.0f, buffers.GetDelay());
}

// ... and of one whose resampler opens, as before
TEST(TestActiveAEStreamBuffers, MadeWhereTheResamplerOpens)
{
  CActiveAEStreamBuffers buffers(Format(AE_FMT_FLOATP, CAEChannelInfo(AE_CH_LAYOUT_5_1)),
                                 Format(AE_FMT_FLOAT, CAEChannelInfo(AE_CH_LAYOUT_2_0)),
                                 AE_QUALITY_MID);
  EXPECT_TRUE(buffers.Create(200, false, false, false, 0.0f));
  EXPECT_FALSE(buffers.ResamplerFailed());
  EXPECT_EQ(0.0f, buffers.GetDelay());
}

namespace
{
// Both stages can fill gaps between real timestamps. Only the converter
// sees the original packet on the planar path, so test both paths.
void CheckPcmFlush(AEDataFormat format)
{
  const CAEChannelInfo stereo(AE_CH_LAYOUT_2_0);
  const auto in = Format(format, stereo);
  CActiveAEBufferPool input(in);
  ASSERT_TRUE(input.Create(100));
  CActiveAEStreamBuffers buffers(in, Format(AE_FMT_FLOAT, stereo), AE_QUALITY_MID);
  ASSERT_TRUE(buffers.Create(100, false, false));

  const auto packet = [&](std::optional<double> pts, int offset, std::optional<double> start)
  {
    auto* src = input.GetFreeBuffer();
    ASSERT_NE(nullptr, src);
    src->timestamp = pts;
    src->pkt_start_offset = offset;
    src->pkt->nb_samples = 480;
    for (int i = 0; i < src->pkt->planes; ++i)
      std::memset(src->pkt->data[i], 0, src->pkt->linesize);
    buffers.m_inputSamples.push_back(src);
    ASSERT_TRUE(buffers.ProcessBuffers());
    ASSERT_EQ(1u, buffers.m_outputSamples.size());
    auto* dst = buffers.m_outputSamples.front();
    EXPECT_EQ(480, dst->pkt->nb_samples);
    EXPECT_EQ(1, dst->pkt->planes);
    EXPECT_EQ(format == AE_FMT_FLOAT, dst == src);
    // The timestamp can refer to the first frame, an offset, or the end.
    std::optional<double> head = dst->timestamp;
    if (head)
      *head -= dst->pkt_start_offset * 1000.0 / dst->pkt->config.sample_rate;
    EXPECT_EQ(start, head);
    buffers.m_outputSamples.pop_front();
    dst->Return();
  };

  packet(1200.25, 24, 1199.75);
  packet(std::nullopt, 0, 1209.75);
  buffers.Flush();
  buffers.SetRR(1.0, 0.02);
  EXPECT_TRUE(buffers.IsDrained());
  packet(std::nullopt, 0, std::nullopt);
  packet(std::nullopt, 0, std::nullopt);
  packet(0.0, 0, 0.0);
  packet(std::nullopt, 0, 10.0);
  EXPECT_EQ(input.m_allSamples.size(), input.m_freeSamples.size());
}
} // namespace

TEST(TestActiveAEStreamBuffers, PcmFlushDropsOldTime)
{
  CheckPcmFlush(AE_FMT_FLOAT);
}

TEST(TestActiveAEStreamBuffers, ConvertedPcmFlushDropsOldTime)
{
  CheckPcmFlush(AE_FMT_FLOATP);
}
