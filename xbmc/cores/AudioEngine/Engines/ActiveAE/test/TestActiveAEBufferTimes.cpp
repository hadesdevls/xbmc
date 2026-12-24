/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFilter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

TEST(TestActiveAEBufferTimes, ShortPcmPeriods)
{
  // The request is in milliseconds. A packet shorter than one must
  // advance the reservation by its samples, not by a whole millisecond.
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 24), 10), 20u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(44100, 44), 10), 11u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(192000, 128), 10), 15u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(768000, 512), 6000), 9000u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 24), 0), 5u);

  CActiveAEBufferPool pool(Pcm(48000, 24));
  ASSERT_TRUE(pool.Create(10));
  ASSERT_EQ(pool.m_freeSamples.size(), 20u);
  EXPECT_EQ(pool.m_freeSamples.front()->pkt->max_nb_samples, 24);
}

TEST(TestActiveAEBufferTimes, KeepWholeMillisecondReservations)
{
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 48), 10), 10u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 96), 25), 13u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 512), 200), 20u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 512), 10), 5u);

  auto raw = Pcm(192000, 0);
  raw.m_dataFormat = AE_FMT_RAW;
  raw.m_streamInfo.m_sampleRate = 48000;
  raw.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 200), 7u);
  raw.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 200), 10u);
  raw.m_streamInfo.m_sampleRate = 44100;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 420), 20u);
  raw.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTS_512;
  raw.m_streamInfo.m_sampleRate = 48000;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 200), 20u);
}

TEST(TestActiveAEBufferTimes, ShortRawPeriod)
{
  // A synthetic duration at the shortest carrier period the packer accepts.
  auto raw = Pcm(192000, 0);
  raw.m_dataFormat = AE_FMT_RAW;
  raw.m_streamInfo.m_sampleRate = 192000;
  raw.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
  raw.m_streamInfo.m_dtsSamples = 128;
  raw.m_streamInfo.m_dtsPeriod = 512;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 10), 15u);
  EXPECT_TRUE(CActiveAEBufferPool::HasPeriod(raw));
  EXPECT_FALSE(CActiveAEBufferPool::HasSinkPeriod(raw));
  raw.m_frames = 512;
  EXPECT_TRUE(CActiveAEBufferPool::HasSinkPeriod(raw));
}

TEST(TestActiveAEBufferTimes, MissingPeriod)
{
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(48000, 0), 10), 0u);
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(Pcm(0, 48), 10), 0u);
  auto raw = Pcm(48000, 0);
  raw.m_dataFormat = AE_FMT_RAW;
  raw.m_streamInfo.m_sampleRate = 48000;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 10), 0u);
  raw.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
  raw.m_streamInfo.m_dtsSamples = 0;
  ASSERT_EQ(CActiveAEBufferPool::BufferCount(raw, 10), 0u);
  CActiveAEBufferPool pool(raw);
  EXPECT_FALSE(pool.Create(10));
  EXPECT_TRUE(pool.m_allSamples.empty());
  raw.m_streamInfo.m_dtsSamples = 512;
  raw.m_streamInfo.m_sampleRate = 0;
  EXPECT_EQ(CActiveAEBufferPool::BufferCount(raw, 10), 0u);
}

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
    {
      EXPECT_DOUBLE_EQ(Ms(buffer->timestamp), *times[i]) << i;
    }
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

TEST(TestActiveAEBufferTimes, UnavailableTempoKeepsTheInputAndCanRecover)
{
  class Pool final : public CActiveAEBufferPoolAtempo
  {
  public:
    using CActiveAEBufferPoolAtempo::CActiveAEBufferPoolAtempo;
    void Configure(int rate) { m_pTempoFilter->Init(AV_SAMPLE_FMT_FLT, rate, AV_CH_LAYOUT_STEREO); }
    bool Active() const { return m_pTempoFilter->IsActive(); }
  };

  const AEAudioFormat format = Pcm(48000, 2400);
  CActiveAEBufferPool input(format);
  Pool pool(format);
  ASSERT_TRUE(input.Create(100));
  ASSERT_TRUE(pool.Create(100));
  pool.Configure(0);
  pool.SetTempo(0.96f);
  CSampleBuffer* sample = Filled(input, 2400);
  sample->timestamp = 234.5;
  pool.m_inputSamples.push_back(sample);
  ASSERT_TRUE(pool.ProcessBuffers());
  ASSERT_FALSE(pool.Active());
  EXPECT_FLOAT_EQ(pool.GetTempo(), 1.0f);
  ASSERT_TRUE(pool.ProcessBuffers());
  ASSERT_EQ(pool.m_outputSamples.size(), 1u);
  EXPECT_EQ(pool.m_outputSamples.front(), sample);
  EXPECT_DOUBLE_EQ(Ms(sample->timestamp), 234.5);
  pool.m_outputSamples.pop_front();
  sample->Return();
  EXPECT_FLOAT_EQ(pool.GetDelay(), 0.0f);

  // Do not retry on every packet. Reopening the stage can retry the request.
  pool.Configure(48000);
  pool.SetTempo(0.96f);
  EXPECT_FALSE(pool.ProcessBuffers());
  EXPECT_FALSE(pool.Active());
  pool.Flush();
  ASSERT_TRUE(pool.Active());
  EXPECT_FLOAT_EQ(pool.GetTempo(), 0.96f);
  pool.SetTempo(1.0f);
  ASSERT_TRUE(pool.ProcessBuffers());
  EXPECT_FALSE(pool.Active());
  EXPECT_FLOAT_EQ(pool.GetTempo(), 1.0f);
}

// Through atempo (the sync by resampling at a ratio 2 % or more off, "Sync playback to display"
// with 25 fps at 24 Hz): the time of each buffer is where its first frame is in the stream. Every
// frame given carries its number (left channel, against 0.5 on the right: what atempo mixes of two
// places, it mixes on both), so the frames out say where they come from. Before 1.3.1 every buffer
// was stamped a frame of atempo early (2400 frames, 50 ms at 48 kHz): the filter's samples out were
// counted from the first sample of the frame it gave, and that frame in hand as well
// (ActiveAEFilter.cpp, GetBufferedSamples()).
TEST(TestActiveAEBufferTimes, ThroughAtempo)
{
  constexpr double SCALE = 524288.0;
  // what atempo moves a frame by, putting together the pieces of the stream it keeps (3.6 ms
  // at most here)
  constexpr double ATEMPO_MS = 5.0;
  // (buffers of 50 ms, the period of the engine's output on the simulated device: atempo hands out
  // frames as large as what it is given)
  const AEAudioFormat format = Pcm(48000, 2400);
  CActiveAEBufferPool input(format);
  ASSERT_TRUE(input.Create(1000));
  CActiveAEBufferPoolAtempo pool(format);
  ASSERT_TRUE(pool.Create(1000));
  pool.SetTempo(0.96f);

  int produced = 0;
  const double start = 1000.25;
  int n = 0;
  size_t checked = 0;
  double worst = 0;
  for (int k = 0; k < 100; ++k)
  {
    CSampleBuffer* buffer = input.GetFreeBuffer();
    ASSERT_NE(buffer, nullptr);
    buffer->pkt->nb_samples = 2400;
    buffer->pkt_start_offset = 0;
    auto* samples = reinterpret_cast<float*>(buffer->pkt->data[0]);
    for (int i = 0; i < 2400; ++i, ++n)
    {
      samples[2 * i] = static_cast<float>((n + 1) / SCALE);
      samples[2 * i + 1] = 0.5f;
    }
    buffer->timestamp = start + k * 2400 * 1000.0 / 48000;
    pool.m_inputSamples.push_back(buffer);
    while (pool.ProcessBuffers())
    {
    }
    while (!pool.m_outputSamples.empty())
    {
      CSampleBuffer* out = pool.m_outputSamples.front();
      pool.m_outputSamples.pop_front();
      produced += out->pkt->nb_samples;
      const auto* frames = reinterpret_cast<const float*>(out->pkt->data[0]);
      // (past the start of the filter, which builds up from silence)
      if (k >= 8 && Has(out->timestamp) && out->pkt->nb_samples > 0 && frames[1] > 0.25f)
      {
        const double index = static_cast<double>(frames[0] / frames[1]) * 0.5 * SCALE - 1;
        const double truth = start + index * 1000 / 48000;
        const double told = Ms(out->timestamp) - static_cast<double>(out->pkt_start_offset) * 1000 /
                                                     out->pkt->config.sample_rate;
        worst = std::max(worst, std::fabs(told - truth));
        ++checked;
        EXPECT_NEAR(told, truth, ATEMPO_MS)
            << "buffer " << checked << " (input buffer " << k << ")";
      }
      out->Return();
    }
  }
  printf("ThroughAtempo: %zu buffers, their time at worst %.3f ms off their first frame\n", checked,
         worst);
  EXPECT_GE(checked, 80u);
  // Slowing the input must produce more frames even before the final drain.
  EXPECT_GT(produced, n);
}
