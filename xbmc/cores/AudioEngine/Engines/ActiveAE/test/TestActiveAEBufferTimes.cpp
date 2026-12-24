/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using namespace ActiveAE;

namespace
{
// the time of a buffer, as the engine keeps it
bool Has(const std::optional<double>& time)
{
  return time.has_value();
}
double Ms(const std::optional<double>& time)
{
  return time.value_or(0);
}
template<class T>
void None(T& time)
{
  time = T{};
}

AEAudioFormat Pcm(unsigned int rate, unsigned int frames)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = rate;
  format.m_channelLayout = CAEChannelInfo(AE_CH_LAYOUT_2_0);
  format.m_frames = frames;
  format.m_frameSize = 2 * sizeof(float);
  return format;
}

CSampleBuffer* Filled(CActiveAEBufferPool& input, int frames)
{
  CSampleBuffer* buffer = input.GetFreeBuffer();
  EXPECT_NE(buffer, nullptr);
  buffer->pkt->nb_samples = frames;
  buffer->pkt_start_offset = 0;
  for (int i = 0; i < buffer->pkt->planes; ++i)
    memset(buffer->pkt->data[i], 0, buffer->pkt->linesize);
  return buffer;
}
} // namespace

// A frame of DTS is 10.667 ms: its time goes on as it is, and a buffer without a time has none
TEST(TestActiveAEBufferTimes, PassedOnAsTheyAre)
{
  const AEAudioFormat format = Pcm(48000, 512);
  CActiveAEBufferPool input(format);
  ASSERT_TRUE(input.Create(100));
  CActiveAEBufferPoolResample pool(format, format, AE_QUALITY_MID);
  ASSERT_TRUE(pool.Create(100, false, false));

  const std::vector<std::optional<double>> times{1200.0, 1210.0 + 2.0 / 3, std::nullopt, 0.0};
  for (const auto& time : times)
  {
    CSampleBuffer* buffer = Filled(input, 512);
    if (time)
      buffer->timestamp = *time;
    else
      None(buffer->timestamp);
    pool.m_inputSamples.push_back(buffer);
  }
  pool.ResampleBuffers();
  ASSERT_EQ(pool.m_outputSamples.size(), times.size());
  for (size_t i = 0; i < times.size(); ++i)
  {
    CSampleBuffer* buffer = pool.m_outputSamples[i];
    EXPECT_EQ(Has(buffer->timestamp), times[i].has_value()) << i;
    if (times[i])
      EXPECT_DOUBLE_EQ(Ms(buffer->timestamp), *times[i]) << i;
    buffer->Return();
  }
  pool.m_outputSamples.clear();
}

// Through the resampler, 1024 frames at 44.1 kHz (23.22 ms) into buffers of 480 frames at 48 kHz:
// the time of each full buffer is 10 ms after the one before (a frame at 48 kHz is 0.021 ms; the
// times in whole ms were up to 2 ms apart). The first buffers are left out: while its filter fills,
// what the resampler says it holds is its own (up to 0.71 ms once, here)
TEST(TestActiveAEBufferTimes, ThroughTheResampler)
{
  const AEAudioFormat in = Pcm(44100, 1024);
  const AEAudioFormat out = Pcm(48000, 480);
  CActiveAEBufferPool input(in);
  ASSERT_TRUE(input.Create(1000));
  CActiveAEBufferPoolResample pool(in, out, AE_QUALITY_MID);
  ASSERT_TRUE(pool.Create(1000, false, false));

  const double start = 1000.25;
  std::vector<double> times;
  for (int k = 0; k < 40; ++k)
  {
    CSampleBuffer* buffer = Filled(input, 1024);
    // every other buffer without a time: the time goes on from the one before
    if (k % 2 == 0)
      buffer->timestamp = start + k * 1024 * 1000.0 / 44100;
    else
      None(buffer->timestamp);
    pool.m_inputSamples.push_back(buffer);
    while (pool.ResampleBuffers())
    {
    }
    while (!pool.m_outputSamples.empty())
    {
      CSampleBuffer* buffer = pool.m_outputSamples.front();
      pool.m_outputSamples.pop_front();
      if (buffer->pkt->nb_samples == 480 && buffer->pkt_start_offset == 480 &&
          Has(buffer->timestamp))
        times.push_back(Ms(buffer->timestamp));
      buffer->Return();
    }
  }
  ASSERT_GE(times.size(), 60u);
  for (size_t i = 4; i < times.size(); ++i)
    EXPECT_NEAR(times[i] - times[i - 1], 10.0, 0.05) << i;
}
