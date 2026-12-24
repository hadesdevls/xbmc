/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"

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
