/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/DVDCodecs/Audio/AudioFrameChannels.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/samplefmt.h>
}

namespace
{
constexpr int SAMPLES = 37;

struct FrameDeleter
{
  void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

//! The value of a sample of a channel, different in each, within +/- 0.5
double Value(int channel, int sample)
{
  return ((channel * 7 + sample * 13) % 64 - 32) / 64.0;
}

void Put(uint8_t* to, AVSampleFormat packed, double value)
{
  const auto put = [to](auto v) { std::memcpy(to, &v, sizeof(v)); };
  switch (packed)
  {
    case AV_SAMPLE_FMT_U8:
      return put(static_cast<uint8_t>(value * 128 + 128));
    case AV_SAMPLE_FMT_S16:
      return put(static_cast<int16_t>(value * 32768));
    case AV_SAMPLE_FMT_S32:
      return put(static_cast<int32_t>(value * 2147483648.0));
    case AV_SAMPLE_FMT_S64:
      return put(static_cast<int64_t>(value * 9223372036854775808.0));
    case AV_SAMPLE_FMT_FLT:
      return put(static_cast<float>(value));
    default:
      return put(value);
  }
}

//! A frame whose planes are no larger than its samples
FramePtr Frame(const AVChannelLayout& layout, AVSampleFormat format, int samples = SAMPLES)
{
  FramePtr frame(av_frame_alloc());
  frame->format = format;
  frame->nb_samples = samples;
  frame->sample_rate = 48000;
  EXPECT_EQ(0, av_channel_layout_copy(&frame->ch_layout, &layout));
  EXPECT_EQ(0, av_frame_get_buffer(frame.get(), 1));

  const AVSampleFormat packed = av_get_packed_sample_fmt(format);
  const int bytes = av_get_bytes_per_sample(format);
  const int channels = layout.nb_channels;
  for (int channel = 0; channel < channels; ++channel)
  {
    for (int sample = 0; sample < samples; ++sample)
    {
      uint8_t* to = av_sample_fmt_is_planar(format)
                        ? frame->extended_data[channel] + sample * bytes
                        : frame->extended_data[0] + (sample * channels + channel) * bytes;
      Put(to, packed, Value(channel, sample));
    }
  }
  return frame;
}

AVChannelLayout Native(uint64_t mask)
{
  AVChannelLayout layout{};
  EXPECT_EQ(0, av_channel_layout_from_mask(&layout, mask));
  return layout;
}

AVChannelLayout Unspecified(int channels)
{
  AVChannelLayout layout{};
  layout.order = AV_CHANNEL_ORDER_UNSPEC;
  layout.nb_channels = channels;
  return layout;
}

struct SLayout
{
  explicit SLayout(const std::vector<AVChannel>& channels)
  {
    EXPECT_EQ(0, av_channel_layout_custom_init(&layout, static_cast<int>(channels.size())));
    for (size_t i = 0; i < channels.size(); ++i)
      layout.u.map[i].id = channels[i];
  }
  ~SLayout() { av_channel_layout_uninit(&layout); }
  SLayout(const SLayout&) = delete;
  SLayout& operator=(const SLayout&) = delete;

  AVChannelLayout layout{};
};

//! Reads all that a frame of the player says it has, as the audio engine does
std::vector<uint8_t> ReadAll(const CAudioFrameChannels::SOutput& out)
{
  std::vector<uint8_t> all;
  const size_t frameSize = out.layout.Count() * (CAEUtil::DataFormatToBits(out.dataFormat) >> 3);
  EXPECT_LE(out.planes, DVD_AUDIO_MAX_PLANES);
  EXPECT_EQ(AE_IS_PLANAR(out.dataFormat) ? out.layout.Count() : 1u, out.planes);
  for (unsigned int plane = 0; plane < out.planes; ++plane)
  {
    const size_t size = out.samples * frameSize / out.planes;
    EXPECT_NE(nullptr, out.data[plane]);
    all.insert(all.end(), out.data[plane], out.data[plane] + size);
  }
  return all;
}

float Mixed(const CAudioFrameChannels::SOutput& out, AEChannel channel, int sample)
{
  EXPECT_EQ(AE_FMT_FLOATP, out.dataFormat);
  for (unsigned int i = 0; i < out.layout.Count(); ++i)
  {
    if (out.layout[i] == channel)
      return reinterpret_cast<const float*>(out.data[i])[sample];
  }
  ADD_FAILURE() << "no such channel in " << static_cast<std::string>(out.layout);
  return 0.0f;
}

const std::vector<AVSampleFormat> FORMATS{
    AV_SAMPLE_FMT_U8,  AV_SAMPLE_FMT_U8P,  AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P,
    AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S32P, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_FLTP,
    AV_SAMPLE_FMT_DBL, AV_SAMPLE_FMT_DBLP};
} // unnamed namespace

//! What Kodi played before is not touched: the samples of the frame, where they are
TEST(TestAudioFrameChannels, KnownLayoutsAreTheSamplesOfTheFrame)
{
  for (const uint64_t mask : {AV_CH_LAYOUT_MONO,
                              AV_CH_LAYOUT_STEREO,
                              AV_CH_LAYOUT_2POINT1,
                              AV_CH_LAYOUT_2_1,
                              AV_CH_LAYOUT_SURROUND,
                              AV_CH_LAYOUT_QUAD,
                              AV_CH_LAYOUT_2_2,
                              AV_CH_LAYOUT_4POINT0,
                              AV_CH_LAYOUT_5POINT0,
                              AV_CH_LAYOUT_5POINT1,
                              AV_CH_LAYOUT_5POINT1_BACK,
                              AV_CH_LAYOUT_6POINT1,
                              AV_CH_LAYOUT_7POINT0,
                              AV_CH_LAYOUT_7POINT1,
                              AV_CH_LAYOUT_7POINT1_WIDE,
                              AV_CH_LAYOUT_5POINT1POINT2,
                              AV_CH_LAYOUT_5POINT1POINT4_BACK,
                              AV_CH_LAYOUT_7POINT1POINT2,
                              AV_CH_LAYOUT_7POINT1POINT4_BACK,
                              AV_CH_LAYOUT_9POINT1POINT4_BACK})
  {
    for (const AVSampleFormat format : FORMATS)
    {
      const FramePtr frame = Frame(Native(mask), format);
      CAudioFrameChannels channels;
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << mask << " " << format;
      EXPECT_EQ(CAEUtil::GetAEChannelLayout(mask), out.layout);
      EXPECT_EQ(format, CAEUtil::GetAVSampleFormat(out.dataFormat));
      EXPECT_EQ(static_cast<unsigned int>(SAMPLES), out.samples);
      for (unsigned int plane = 0; plane < out.planes; ++plane)
        EXPECT_EQ(frame->extended_data[plane], out.data[plane]);
      EXPECT_TRUE(channels.Describe().empty());
      ReadAll(out);
    }
  }
}

//! Channels that say nothing of their place are what Kodi took them for
TEST(TestAudioFrameChannels, UnspecifiedChannels)
{
  for (int count = 1; count <= 8; ++count)
  {
    AVChannelLayout byDefault{};
    av_channel_layout_default(&byDefault, count);
    const FramePtr frame = Frame(Unspecified(count), AV_SAMPLE_FMT_S16P);
    CAudioFrameChannels channels;
    CAudioFrameChannels::SOutput out;
    ASSERT_TRUE(channels.Convert(*frame, 0, true, out));
    EXPECT_EQ(CAEUtil::GetAEChannelLayout(byDefault.u.mask), out.layout);
    EXPECT_EQ(frame->extended_data[0], out.data[0]);
  }

  // as the container says, if it says as many, and not otherwise
  const FramePtr frame = Frame(Unspecified(6), AV_SAMPLE_FMT_S16);
  CAudioFrameChannels channels;
  CAudioFrameChannels::SOutput out;
  ASSERT_TRUE(channels.Convert(*frame, AV_CH_LAYOUT_5POINT1, true, out));
  EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_5POINT1), out.layout);
  ASSERT_TRUE(channels.Convert(*frame, AV_CH_LAYOUT_7POINT1, true, out));
  EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_5POINT1_BACK), out.layout);
}

//! Every number of channels, however it is stored, gives samples that can be read whole
TEST(TestAudioFrameChannels, AnyNumberOfChannelsIsHeard)
{
  for (int count = 1; count <= 300; count = count < 70 ? count + 1 : count + 37)
  {
    for (const AVSampleFormat format :
         {AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S64P})
    {
      const FramePtr frame = Frame(Unspecified(count), format);
      CAudioFrameChannels channels;
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << count;
      const std::vector<uint8_t> all = ReadAll(out);
      EXPECT_TRUE(std::ranges::any_of(all, [](uint8_t byte) { return byte != 0; })) << count;
    }
  }
}

TEST(TestAudioFrameChannels, NineChannelsWithoutPlacesAreTheFirstEight)
{
  for (const AVSampleFormat format : {AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P})
  {
    const FramePtr frame = Frame(Unspecified(9), format);
    CAudioFrameChannels channels;
    CAudioFrameChannels::SOutput out;
    ASSERT_TRUE(channels.Convert(*frame, 0, true, out));
    EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_7POINT1), out.layout);
    EXPECT_EQ(AE_FMT_S16NEP, out.dataFormat);
    for (int channel = 0; channel < 8; ++channel)
    {
      for (int sample = 0; sample < SAMPLES; ++sample)
        EXPECT_EQ(static_cast<int16_t>(Value(channel, sample) * 32768),
                  reinterpret_cast<const int16_t*>(out.data[channel])[sample]);
    }
    EXPECT_FALSE(channels.Describe().empty());
  }
}

//! The channels that Kodi does not know are heard in the place that is nearest
TEST(TestAudioFrameChannels, ChannelsThatKodiDoesNotKnowAreMixed)
{
  struct STest
  {
    uint64_t mask;
    uint64_t output;
  };
  for (const auto& [mask, output] : std::vector<STest>{
           {AV_CH_LAYOUT_9POINT1POINT6, AV_CH_LAYOUT_7POINT1},
           {AV_CH_LAYOUT_7POINT2POINT3, AV_CH_LAYOUT_7POINT1},
           {AV_CH_LAYOUT_22POINT2, AV_CH_LAYOUT_7POINT1},
           {AV_CH_LAYOUT_HEXADECAGONAL, AV_CH_LAYOUT_7POINT0},
           {AV_CH_LAYOUT_STEREO_DOWNMIX, AV_CH_LAYOUT_STEREO},
           {AV_CH_LAYOUT_BINAURAL, AV_CH_LAYOUT_STEREO},
           {AV_CH_LAYOUT_STEREO | AV_CH_LAYOUT_BINAURAL, AV_CH_LAYOUT_STEREO},
           {AV_CH_LAYOUT_5POINT1 | AV_CH_LAYOUT_STEREO_DOWNMIX, AV_CH_LAYOUT_5POINT1},
           {AV_CH_LAYOUT_STEREO | AV_CH_WIDE_LEFT | AV_CH_WIDE_RIGHT, AV_CH_LAYOUT_STEREO},
           {AV_CH_FRONT_LEFT, AV_CH_LAYOUT_STEREO},
           {AV_CH_LOW_FREQUENCY, AV_CH_LAYOUT_STEREO | AV_CH_LOW_FREQUENCY}})
  {
    for (const AVSampleFormat format : {AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_FLTP})
    {
      const FramePtr frame = Frame(Native(mask), format);
      CAudioFrameChannels channels;
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << mask;
      EXPECT_EQ(CAEUtil::GetAEChannelLayout(output), out.layout) << mask;
      ReadAll(out);
      // (two channels for headphones are the samples of the frame, with another name)
      EXPECT_EQ(std::popcount(mask) == 2, channels.Describe().empty()) << mask;
    }
  }
}

//! Each channel of 22.2 alone, at full scale, is heard, and all of them together stay within it
TEST(TestAudioFrameChannels, MixHasEveryChannelWithinFullScale)
{
  const AVChannelLayout layout = Native(AV_CH_LAYOUT_22POINT2);
  for (int alone = -1; alone < layout.nb_channels; ++alone)
  {
    const FramePtr frame = Frame(layout, AV_SAMPLE_FMT_FLTP, 1);
    for (int channel = 0; channel < layout.nb_channels; ++channel)
      *reinterpret_cast<float*>(frame->extended_data[channel]) =
          alone == -1 || alone == channel ? 1.0f : 0.0f;

    CAudioFrameChannels channels;
    CAudioFrameChannels::SOutput out;
    ASSERT_TRUE(channels.Convert(*frame, 0, true, out));
    float highest = 0.0f;
    for (unsigned int plane = 0; plane < out.planes; ++plane)
      highest = std::max(highest, std::abs(*reinterpret_cast<const float*>(out.data[plane])));
    if (alone == -1)
      EXPECT_NEAR(1.0f, highest, 1e-5f);
    else
      EXPECT_GT(highest, 0.05f) << alone;

    // without that limit, the channels that Kodi knows keep their level
    ASSERT_TRUE(channels.Convert(*frame, 0, false, out));
    if (alone == 0)
      EXPECT_EQ(1.0f, Mixed(out, AE_CH_FL, 0));
  }
}

//! The same channels in another order keep their samples, in Kodi's order
TEST(TestAudioFrameChannels, AnotherOrderIsPutInOrder)
{
  const SLayout custom({AV_CHAN_FRONT_CENTER, AV_CHAN_FRONT_LEFT, AV_CHAN_UNUSED,
                        AV_CHAN_FRONT_RIGHT, AV_CHAN_LOW_FREQUENCY, AV_CHAN_SIDE_LEFT,
                        AV_CHAN_SIDE_RIGHT});
  const std::vector<int> order{1, 3, 0, 4, 5, 6};
  for (const AVSampleFormat format : FORMATS)
  {
    const FramePtr frame = Frame(custom.layout, format);
    CAudioFrameChannels channels;
    CAudioFrameChannels::SOutput out;
    ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << format;
    EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_5POINT1), out.layout);
    EXPECT_EQ(av_get_planar_sample_fmt(format), CAEUtil::GetAVSampleFormat(out.dataFormat));

    const size_t bytes = av_get_bytes_per_sample(format);
    ASSERT_EQ(order.size(), out.planes);
    for (size_t plane = 0; plane < order.size(); ++plane)
    {
      for (int sample = 0; sample < SAMPLES; ++sample)
      {
        uint8_t expected[8]{};
        Put(expected, av_get_packed_sample_fmt(format), Value(order[plane], sample));
        EXPECT_EQ(0, std::memcmp(expected, out.data[plane] + sample * bytes, bytes));
      }
    }
  }
}

TEST(TestAudioFrameChannels, CustomLayoutsOfAnyKindAreHeard)
{
  for (const std::vector<AVChannel>& custom : std::vector<std::vector<AVChannel>>{
           {AV_CHAN_UNKNOWN, AV_CHAN_UNKNOWN},
           {AV_CHAN_UNUSED},
           {AV_CHAN_FRONT_LEFT, AV_CHAN_FRONT_LEFT},
           {AV_CHAN_FRONT_LEFT, AV_CHAN_FRONT_RIGHT, AV_CHAN_UNKNOWN},
           {AV_CHAN_SIDE_LEFT, AV_CHAN_BACK_RIGHT},
           std::vector<AVChannel>(40, AV_CHAN_TOP_CENTER),
           std::vector<AVChannel>(100, AV_CHAN_UNKNOWN)})
  {
    const SLayout layout(custom);
    for (const AVSampleFormat format : {AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_FLTP})
    {
      const FramePtr frame = Frame(layout.layout, format);
      CAudioFrameChannels channels;
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << custom.size();
      const std::vector<uint8_t> all = ReadAll(out);
      EXPECT_TRUE(std::ranges::any_of(all, [](uint8_t byte) { return byte != 0; }));
      EXPECT_TRUE(out.layout.HasChannel(AE_CH_FL) || out.layout.HasChannel(AE_CH_FC));
    }
  }
}

//! Ambisonics: a source in each direction is loudest in the loudspeakers of that direction
TEST(TestAudioFrameChannels, AmbisonicsAreDecoded)
{
  struct STest
  {
    float azimuth; // (degrees to the left)
    AEChannel loud;
    AEChannel quiet;
  };
  for (const char* name : {"ambisonic 1", "ambisonic 2", "ambisonic 3"})
  {
    AVChannelLayout layout{};
    ASSERT_EQ(0, av_channel_layout_from_string(&layout, name));
    for (const auto& [azimuth, loud, quiet] : std::vector<STest>{{45.0f, AE_CH_FL, AE_CH_BR},
                                                                 {-45.0f, AE_CH_FR, AE_CH_BL},
                                                                 {135.0f, AE_CH_BL, AE_CH_FR},
                                                                 {-135.0f, AE_CH_BR, AE_CH_FL}})
    {
      const FramePtr frame = Frame(layout, AV_SAMPLE_FMT_FLTP, 1);
      const float angle = azimuth * 3.14159265f / 180.0f;
      for (int channel = 0; channel < layout.nb_channels; ++channel)
        *reinterpret_cast<float*>(frame->extended_data[channel]) = channel == 0   ? 1.0f
                                                                   : channel == 1 ? std::sin(angle)
                                                                   : channel == 3 ? std::cos(angle)
                                                                                  : 0.0f;
      CAudioFrameChannels channels;
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(channels.Convert(*frame, 0, false, out));
      EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_QUAD), out.layout);
      EXPECT_NEAR(1.0f, Mixed(out, loud, 0), 1e-4f);
      EXPECT_NEAR(0.0f, Mixed(out, quiet, 0), 1e-4f);
    }
    av_channel_layout_uninit(&layout);
  }

  // with a stereo pair of its own, and with only the first component
  for (const char* name : {"ambisonic 1+stereo", "ambisonic 0"})
  {
    AVChannelLayout layout{};
    ASSERT_EQ(0, av_channel_layout_from_string(&layout, name));
    const FramePtr frame = Frame(layout, AV_SAMPLE_FMT_S16P);
    CAudioFrameChannels channels;
    CAudioFrameChannels::SOutput out;
    ASSERT_TRUE(channels.Convert(*frame, 0, true, out)) << name;
    ReadAll(out);
    av_channel_layout_uninit(&layout);
  }
}

//! Each frame is taken by itself: what the one before was does not count
TEST(TestAudioFrameChannels, EveryFrameByItself)
{
  std::vector<FramePtr> frames;
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_FLTP));
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_MONO), AV_SAMPLE_FMT_FLTP));
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_22POINT2), AV_SAMPLE_FMT_FLTP));
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_9POINT1POINT6), AV_SAMPLE_FMT_S16, 4096));
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_MONO), AV_SAMPLE_FMT_S16, 1));
  frames.emplace_back(Frame(Unspecified(17), AV_SAMPLE_FMT_S32P));
  frames.emplace_back(Frame(Unspecified(17), AV_SAMPLE_FMT_S32, 2000));
  frames.emplace_back(Frame(Unspecified(2), AV_SAMPLE_FMT_U8));
  frames.emplace_back(Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_U8));

  CAudioFrameChannels one;
  for (size_t first = 0; first < frames.size(); ++first)
  {
    for (size_t second = 0; second < frames.size(); ++second)
    {
      CAudioFrameChannels::SOutput out;
      ASSERT_TRUE(one.Convert(*frames[first], 0, true, out));
      ReadAll(out);
      ASSERT_TRUE(one.Convert(*frames[second], 0, true, out));

      CAudioFrameChannels another;
      CAudioFrameChannels::SOutput expected;
      ASSERT_TRUE(another.Convert(*frames[second], 0, true, expected));
      EXPECT_EQ(expected.layout, out.layout);
      EXPECT_EQ(expected.dataFormat, out.dataFormat);
      EXPECT_EQ(ReadAll(expected), ReadAll(out));
    }
  }
}

TEST(TestAudioFrameChannels, FramesThatCannotBeReadAreRefused)
{
  CAudioFrameChannels channels;
  CAudioFrameChannels::SOutput out;

  FramePtr frame(av_frame_alloc());
  EXPECT_FALSE(channels.Convert(*frame, 0, true, out));

  frame = Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_FLTP);
  frame->nb_samples = 0;
  EXPECT_FALSE(channels.Convert(*frame, 0, true, out));

  frame = Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_FLTP);
  frame->linesize[0] = SAMPLES * 4 - 1;
  EXPECT_FALSE(channels.Convert(*frame, 0, true, out));

  frame = Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_FLTP);
  frame->extended_data[1] = nullptr;
  EXPECT_FALSE(channels.Convert(*frame, 0, true, out));

  frame = Frame(Native(AV_CH_LAYOUT_STEREO), AV_SAMPLE_FMT_FLTP);
  frame->format = AV_SAMPLE_FMT_NONE;
  EXPECT_FALSE(channels.Convert(*frame, 0, true, out));

  // a layout that contradicts its number of channels is not one
  frame = Frame(Native(AV_CH_LAYOUT_5POINT1), AV_SAMPLE_FMT_FLTP);
  frame->ch_layout.u.mask = AV_CH_LAYOUT_STEREO;
  ASSERT_TRUE(channels.Convert(*frame, AV_CH_LAYOUT_5POINT1, true, out));
  EXPECT_EQ(CAEUtil::GetAEChannelLayout(AV_CH_LAYOUT_5POINT1), out.layout);
  ReadAll(out);
}
