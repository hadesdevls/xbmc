/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/paplayer/PcmFrameConverter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace
{
AEAudioFormat Format(AEDataFormat dataFormat, AEStdChLayout layout, unsigned int rate = 48000)
{
  AEAudioFormat format;
  format.m_dataFormat = dataFormat;
  format.m_channelLayout = CAEChannelInfo(layout);
  format.m_sampleRate = rate;
  return format;
}

//! A frame with no plane, and no sample, besides those of its format. Its planes are ramps.
struct SFrame
{
  SFrame(const AEAudioFormat& format, unsigned int samples)
  {
    const bool planar = AE_IS_PLANAR(format.m_dataFormat);
    const unsigned int channels = format.m_channelLayout.Count();
    const unsigned int bytes = CAEUtil::DataFormatToBits(format.m_dataFormat) >> 3;
    frame.format = format;
    frame.nb_frames = samples;
    frame.framesize = bytes * channels;
    frame.planes = planar ? channels : 1;
    const size_t values = static_cast<size_t>(samples) * (planar ? 1 : channels);
    for (unsigned int plane = 0; plane < frame.planes; ++plane)
    {
      planes.emplace_back(new uint8_t[values * bytes]);
      for (size_t i = 0; i < values; ++i)
      {
        const double value = 0.4 * std::sin(0.01 * static_cast<double>(i));
        const auto put = [&](auto v) { std::memcpy(planes.back().get() + i * bytes, &v, bytes); };
        if (bytes == 1)
          put(static_cast<uint8_t>(128 + value * 100));
        else if (bytes == 2)
          put(static_cast<int16_t>(value * 32767));
        else if (bytes == 8)
          put(value);
        else if (format.m_dataFormat == AE_FMT_FLOAT || format.m_dataFormat == AE_FMT_FLOATP)
          put(static_cast<float>(value));
        else
          put(static_cast<int32_t>(value * 2147483647.0));
      }
      frame.data[plane] = planes.back().get();
    }
  }

  DVDAudioFrame frame{};
  std::vector<std::unique_ptr<uint8_t[]>> planes;
};

std::vector<uint8_t> Convert(CPcmFrameConverter& converter, const SFrame& frame)
{
  const uint8_t* data = nullptr;
  size_t size = 0;
  if (!converter.Convert(frame.frame, data, size))
  {
    EXPECT_EQ(0u, size);
    return {};
  }
  return {data, data + size};
}

const std::vector<AEDataFormat> FORMATS{AE_FMT_U8,     AE_FMT_U8P,    AE_FMT_S16NE, AE_FMT_S16NEP,
                                        AE_FMT_S32NE,  AE_FMT_S32NEP, AE_FMT_FLOAT, AE_FMT_FLOATP,
                                        AE_FMT_DOUBLE, AE_FMT_DOUBLEP};
const std::vector<AEStdChLayout> LAYOUTS{AE_CH_LAYOUT_1_0, AE_CH_LAYOUT_2_0, AE_CH_LAYOUT_5_1,
                                         AE_CH_LAYOUT_7_1};
} // unnamed namespace

TEST(TestPcmFrameConverter, SamplesOfItsFormatGoOnAsTheyAre)
{
  for (const AEDataFormat dataFormat :
       {AE_FMT_U8, AE_FMT_S16NE, AE_FMT_S32NE, AE_FMT_FLOAT, AE_FMT_DOUBLE})
  {
    const AEAudioFormat format = Format(dataFormat, AE_CH_LAYOUT_5_1, 96000);
    CPcmFrameConverter converter;
    ASSERT_TRUE(converter.Open(format, true));
    const SFrame frame(format, 1000);
    const uint8_t* data = nullptr;
    size_t size = 0;
    ASSERT_TRUE(converter.Convert(frame.frame, data, size));
    EXPECT_EQ(frame.frame.data[0], data);
    EXPECT_EQ(1000u * frame.frame.framesize, size);
  }
}

TEST(TestPcmFrameConverter, PlanarSamplesAreInterleavedExactly)
{
  for (const AEStdChLayout layout : LAYOUTS)
  {
    CPcmFrameConverter converter;
    ASSERT_TRUE(converter.Open(Format(AE_FMT_FLOAT, layout), true));
    const SFrame frame(Format(AE_FMT_FLOATP, layout), 777);
    const std::vector<uint8_t> out = Convert(converter, frame);
    ASSERT_EQ(777u * frame.frame.framesize, out.size());
    const float* samples = reinterpret_cast<const float*>(out.data());
    for (unsigned int i = 0; i < 777 * frame.frame.planes; ++i)
      ASSERT_EQ(reinterpret_cast<const float*>(
                    frame.frame.data[i % frame.frame.planes])[i / frame.frame.planes],
                samples[i]);
  }
}

//! Any frame after any other: what comes out is of the format of the track, for the time that the
//! frame lasts
TEST(TestPcmFrameConverter, AnyFrameAfterAnyOther)
{
  for (const AEAudioFormat& output :
       {Format(AE_FMT_FLOAT, AE_CH_LAYOUT_2_0), Format(AE_FMT_S16NE, AE_CH_LAYOUT_5_1, 44100)})
  {
    CPcmFrameConverter converter;
    ASSERT_TRUE(converter.Open(output, true));
    const size_t frameSize =
        (CAEUtil::DataFormatToBits(output.m_dataFormat) >> 3) * output.m_channelLayout.Count();
    for (const AEDataFormat dataFormat : FORMATS)
    {
      for (const AEStdChLayout layout : LAYOUTS)
      {
        for (const unsigned int rate : {output.m_sampleRate, 96000u, 22050u})
        {
          const AEAudioFormat input = Format(dataFormat, layout, rate);
          EXPECT_TRUE(converter.Accepts(input));
          size_t size = 0;
          constexpr unsigned int FRAMES = 20;
          for (unsigned int i = 0; i < FRAMES; ++i)
          {
            const std::vector<uint8_t> out = Convert(converter, SFrame(input, 1024));
            EXPECT_EQ(0u, out.size() % frameSize);
            size += out.size();
          }
          // (the resampler keeps less than 64 samples)
          const double expected = 1024.0 * FRAMES * output.m_sampleRate / rate;
          EXPECT_NEAR(expected, static_cast<double>(size / frameSize),
                      rate == output.m_sampleRate ? 0.1 : 64.0)
              << dataFormat << " " << layout << " " << rate;
        }
      }
    }
  }
}

//! A mono frame in a stereo track is heard in both channels
TEST(TestPcmFrameConverter, MonoInStereo)
{
  CPcmFrameConverter converter;
  ASSERT_TRUE(converter.Open(Format(AE_FMT_FLOAT, AE_CH_LAYOUT_2_0), true));
  EXPECT_FALSE(Convert(converter, SFrame(Format(AE_FMT_FLOATP, AE_CH_LAYOUT_2_0), 512)).empty());
  const std::vector<uint8_t> out =
      Convert(converter, SFrame(Format(AE_FMT_FLOATP, AE_CH_LAYOUT_1_0), 512));
  ASSERT_EQ(512u * 8, out.size());
  const float* samples = reinterpret_cast<const float*>(out.data());
  float highest = 0.0f;
  for (unsigned int i = 0; i < 512; ++i)
  {
    EXPECT_EQ(samples[i * 2], samples[i * 2 + 1]);
    highest = std::max(highest, std::abs(samples[i * 2]));
  }
  EXPECT_GT(highest, 0.2f);
}

TEST(TestPcmFrameConverter, WhatCannotBeReadIsLeftOut)
{
  const AEAudioFormat stereo = Format(AE_FMT_FLOATP, AE_CH_LAYOUT_2_0);
  CPcmFrameConverter converter;
  EXPECT_TRUE(Convert(converter, SFrame(stereo, 512)).empty()); // (closed)

  EXPECT_FALSE(converter.Open(stereo, true)); // (planar)
  EXPECT_FALSE(converter.Open(AEAudioFormat{}, true));
  EXPECT_FALSE(converter.Open(Format(AE_FMT_FLOAT, AE_CH_LAYOUT_2_0, 0), true));
  ASSERT_TRUE(converter.Open(Format(AE_FMT_FLOAT, AE_CH_LAYOUT_2_0), true));

  SFrame frame(stereo, 512);
  frame.frame.data[1] = nullptr;
  EXPECT_TRUE(Convert(converter, frame).empty());
  SFrame fewer(stereo, 512);
  fewer.frame.planes = 1;
  EXPECT_TRUE(Convert(converter, fewer).empty());
  SFrame none(stereo, 512);
  none.frame.nb_frames = 0;
  EXPECT_TRUE(Convert(converter, none).empty());
  SFrame noRate(stereo, 512);
  noRate.frame.format.m_sampleRate = 0;
  EXPECT_TRUE(Convert(converter, noRate).empty());
  SFrame raw(stereo, 512);
  raw.frame.format.m_dataFormat = AE_FMT_RAW;
  EXPECT_TRUE(Convert(converter, raw).empty());

  // and what comes after it is heard
  EXPECT_EQ(512u * 8, Convert(converter, SFrame(stereo, 512)).size());
  converter.Reset();
  EXPECT_EQ(512u * 8, Convert(converter, SFrame(stereo, 512)).size());
  converter.Close();
  EXPECT_TRUE(Convert(converter, SFrame(stereo, 512)).empty());
}
