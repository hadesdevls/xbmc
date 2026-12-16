/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AudioFrameChannels.h"

#include "cores/AudioEngine/Utils/AEUtil.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

extern "C"
{
#include <libavutil/samplefmt.h>
}

namespace
{
constexpr float SQRT1_2 = 0.70710678f;

constexpr uint64_t Bit(AVChannel channel)
{
  return uint64_t{1} << channel;
}

constexpr bool IsNamed(AVChannel channel)
{
  return channel >= 0 && channel < 64;
}

//! The channels that Kodi knows
uint64_t KnownChannels()
{
  static const uint64_t known =
      CAEUtil::GetAVChannelLayout(CAEUtil::GetAEChannelLayout(~uint64_t{0}));
  return known;
}

AEDataFormat DataFormat(AVSampleFormat format)
{
  switch (format)
  {
    case AV_SAMPLE_FMT_U8:
      return AE_FMT_U8;
    case AV_SAMPLE_FMT_U8P:
      return AE_FMT_U8P;
    case AV_SAMPLE_FMT_S16:
      return AE_FMT_S16NE;
    case AV_SAMPLE_FMT_S16P:
      return AE_FMT_S16NEP;
    case AV_SAMPLE_FMT_S32:
      return AE_FMT_S32NE;
    case AV_SAMPLE_FMT_S32P:
      return AE_FMT_S32NEP;
    case AV_SAMPLE_FMT_FLT:
      return AE_FMT_FLOAT;
    case AV_SAMPLE_FMT_FLTP:
      return AE_FMT_FLOATP;
    case AV_SAMPLE_FMT_DBL:
      return AE_FMT_DOUBLE;
    case AV_SAMPLE_FMT_DBLP:
      return AE_FMT_DOUBLEP;
    default:
      return AE_FMT_INVALID;
  }
}

bool IsAmbisonic(AVChannel channel)
{
  return channel >= AV_CHAN_AMBISONIC_BASE && channel <= AV_CHAN_AMBISONIC_END;
}

//! A mix of the other channels in stereo, or for headphones: nothing to add to them
bool IsOtherMix(AVChannel channel)
{
  return channel == AV_CHAN_STEREO_LEFT || channel == AV_CHAN_STEREO_RIGHT ||
         channel == AV_CHAN_BINAURAL_LEFT || channel == AV_CHAN_BINAURAL_RIGHT;
}

//! Whether libswresample mixes these channels: a front, and each loudspeaker with its pair
bool IsBalanced(uint64_t mask)
{
  if (!(mask & AV_CH_LAYOUT_SURROUND))
    return false;
  for (const uint64_t pair :
       {AV_CH_FRONT_LEFT | AV_CH_FRONT_RIGHT, AV_CH_SIDE_LEFT | AV_CH_SIDE_RIGHT,
        AV_CH_BACK_LEFT | AV_CH_BACK_RIGHT,
        AV_CH_FRONT_LEFT_OF_CENTER | AV_CH_FRONT_RIGHT_OF_CENTER,
        AV_CH_TOP_FRONT_LEFT | AV_CH_TOP_FRONT_RIGHT, AV_CH_TOP_BACK_LEFT | AV_CH_TOP_BACK_RIGHT})
  {
    if ((mask & pair) && (mask & pair) != pair)
      return false;
  }
  return true;
}

//! The channels of a frame that does not say them
std::vector<AVChannel> UnspecifiedChannels(int count, uint64_t hint)
{
  AVChannelLayout layout{};
  if (std::popcount(hint) != count || av_channel_layout_from_mask(&layout, hint) < 0)
  {
    av_channel_layout_default(&layout, count);
    if (layout.order != AV_CHANNEL_ORDER_NATIVE)
      av_channel_layout_default(&layout, std::min(count, 8));
  }

  std::vector<AVChannel> channels(count, AV_CHAN_NONE);
  if (layout.order == AV_CHANNEL_ORDER_NATIVE)
  {
    for (int i = 0; i < std::min(count, layout.nb_channels); ++i)
      channels[i] = av_channel_layout_channel_from_index(&layout, i);
  }
  av_channel_layout_uninit(&layout);
  return channels;
}

//! Where each channel goes in a mix, and with which gain
class CPlaces
{
public:
  using Places = std::vector<std::pair<AVChannel, float>>;

  explicit CPlaces(const std::vector<AVChannel>& channels)
  {
    uint64_t present = 0;
    for (const AVChannel channel : channels)
    {
      if (IsNamed(channel))
        present |= Bit(channel);
      else if (channel == AV_CHAN_AMBISONIC_BASE + 1 || channel == AV_CHAN_AMBISONIC_BASE + 3)
        m_directional = true;
    }
    m_lfe = (present & AV_CH_LOW_FREQUENCY) != 0;
    m_side = (present &
              (AV_CH_SIDE_LEFT | AV_CH_SIDE_RIGHT | AV_CH_SURROUND_DIRECT_LEFT |
               AV_CH_SURROUND_DIRECT_RIGHT | Bit(AV_CHAN_SIDE_SURROUND_LEFT) |
               Bit(AV_CHAN_SIDE_SURROUND_RIGHT) | AV_CH_TOP_SIDE_LEFT | AV_CH_TOP_SIDE_RIGHT)) != 0;
    m_back = (present & (AV_CH_BACK_LEFT | AV_CH_BACK_RIGHT | AV_CH_BACK_CENTER |
                         AV_CH_TOP_BACK_LEFT | AV_CH_TOP_BACK_RIGHT | AV_CH_TOP_BACK_CENTER |
                         Bit(AV_CHAN_TOP_SURROUND_LEFT) | Bit(AV_CHAN_TOP_SURROUND_RIGHT))) != 0;
  }

  Places Of(AVChannel channel) const
  {
    const AVChannel surroundLeft = m_side ? AV_CHAN_SIDE_LEFT : AV_CHAN_BACK_LEFT;
    const AVChannel surroundRight = m_side ? AV_CHAN_SIDE_RIGHT : AV_CHAN_BACK_RIGHT;
    const bool surrounds = m_side || m_back;

    switch (channel)
    {
      case AV_CHAN_FRONT_LEFT:
      case AV_CHAN_FRONT_RIGHT:
      case AV_CHAN_FRONT_CENTER:
      case AV_CHAN_LOW_FREQUENCY:
      case AV_CHAN_BACK_LEFT:
      case AV_CHAN_BACK_RIGHT:
      case AV_CHAN_SIDE_LEFT:
      case AV_CHAN_SIDE_RIGHT:
        return {{channel, 1.0f}};
      case AV_CHAN_FRONT_LEFT_OF_CENTER:
      case AV_CHAN_TOP_FRONT_LEFT:
      case AV_CHAN_BOTTOM_FRONT_LEFT:
      case AV_CHAN_STEREO_LEFT:
      case AV_CHAN_BINAURAL_LEFT:
        return {{AV_CHAN_FRONT_LEFT, 1.0f}};
      case AV_CHAN_FRONT_RIGHT_OF_CENTER:
      case AV_CHAN_TOP_FRONT_RIGHT:
      case AV_CHAN_BOTTOM_FRONT_RIGHT:
      case AV_CHAN_STEREO_RIGHT:
      case AV_CHAN_BINAURAL_RIGHT:
        return {{AV_CHAN_FRONT_RIGHT, 1.0f}};
      case AV_CHAN_TOP_FRONT_CENTER:
      case AV_CHAN_BOTTOM_FRONT_CENTER:
        return {{AV_CHAN_FRONT_CENTER, 1.0f}};
      case AV_CHAN_WIDE_LEFT:
        if (!surrounds)
          return {{AV_CHAN_FRONT_LEFT, 1.0f}};
        return {{AV_CHAN_FRONT_LEFT, SQRT1_2}, {surroundLeft, SQRT1_2}};
      case AV_CHAN_WIDE_RIGHT:
        if (!surrounds)
          return {{AV_CHAN_FRONT_RIGHT, 1.0f}};
        return {{AV_CHAN_FRONT_RIGHT, SQRT1_2}, {surroundRight, SQRT1_2}};
      case AV_CHAN_SURROUND_DIRECT_LEFT:
      case AV_CHAN_SIDE_SURROUND_LEFT:
      case AV_CHAN_TOP_SIDE_LEFT:
        return {{AV_CHAN_SIDE_LEFT, 1.0f}};
      case AV_CHAN_SURROUND_DIRECT_RIGHT:
      case AV_CHAN_SIDE_SURROUND_RIGHT:
      case AV_CHAN_TOP_SIDE_RIGHT:
        return {{AV_CHAN_SIDE_RIGHT, 1.0f}};
      case AV_CHAN_TOP_BACK_LEFT:
      case AV_CHAN_TOP_SURROUND_LEFT:
        return {{AV_CHAN_BACK_LEFT, 1.0f}};
      case AV_CHAN_TOP_BACK_RIGHT:
      case AV_CHAN_TOP_SURROUND_RIGHT:
        return {{AV_CHAN_BACK_RIGHT, 1.0f}};
      case AV_CHAN_BACK_CENTER:
      case AV_CHAN_TOP_BACK_CENTER:
        return {{AV_CHAN_BACK_LEFT, SQRT1_2}, {AV_CHAN_BACK_RIGHT, SQRT1_2}};
      case AV_CHAN_TOP_CENTER:
        if (!surrounds)
          return {{AV_CHAN_FRONT_LEFT, SQRT1_2}, {AV_CHAN_FRONT_RIGHT, SQRT1_2}};
        return {{AV_CHAN_FRONT_LEFT, 0.5f},
                {AV_CHAN_FRONT_RIGHT, 0.5f},
                {surroundLeft, 0.5f},
                {surroundRight, 0.5f}};
      case AV_CHAN_LOW_FREQUENCY_2:
        return {{AV_CHAN_LOW_FREQUENCY, m_lfe ? SQRT1_2 : 1.0f}};
      default:
        break;
    }

    if (!IsAmbisonic(channel))
      return {};

    // FFmpeg's ambisonics are in the order of ACN and the scale of SN3D: W, Y (to the left), Z (up)
    // and X (to the front). Four cardioids, at 45 and 135 degrees: the components above the first
    // order would only make them narrower, and Z is the same in all four.
    constexpr float FIRST = 0.5f * SQRT1_2;
    switch (channel - AV_CHAN_AMBISONIC_BASE)
    {
      case 0:
        if (!m_directional)
          return {{AV_CHAN_FRONT_CENTER, 1.0f}};
        return {{AV_CHAN_FRONT_LEFT, 0.5f},
                {AV_CHAN_FRONT_RIGHT, 0.5f},
                {AV_CHAN_BACK_LEFT, 0.5f},
                {AV_CHAN_BACK_RIGHT, 0.5f}};
      case 1:
        return {{AV_CHAN_FRONT_LEFT, FIRST},
                {AV_CHAN_FRONT_RIGHT, -FIRST},
                {AV_CHAN_BACK_LEFT, FIRST},
                {AV_CHAN_BACK_RIGHT, -FIRST}};
      case 3:
        return {{AV_CHAN_FRONT_LEFT, FIRST},
                {AV_CHAN_FRONT_RIGHT, FIRST},
                {AV_CHAN_BACK_LEFT, -FIRST},
                {AV_CHAN_BACK_RIGHT, -FIRST}};
      default:
        return {};
    }
  }

private:
  bool m_lfe{false};
  bool m_side{false};
  bool m_back{false};
  bool m_directional{false};
};

template<typename T>
void AddSamples(
    const uint8_t* source, size_t stride, size_t samples, double scale, double offset, float* out)
{
  const T* in = reinterpret_cast<const T*>(source);
  for (size_t i = 0; i < samples; ++i)
    out[i] += static_cast<float>((static_cast<double>(in[i * stride]) + offset) * scale);
}

//! Adds a channel of the frame to a plane
void AddChannel(const AVFrame& frame, int channel, double gain, float* out)
{
  const AVSampleFormat format = static_cast<AVSampleFormat>(frame.format);
  const bool planar = av_sample_fmt_is_planar(format);
  const uint8_t* in = planar ? frame.extended_data[channel]
                             : frame.extended_data[0] +
                                   static_cast<size_t>(av_get_bytes_per_sample(format)) * channel;
  const size_t stride = planar ? 1 : frame.ch_layout.nb_channels;
  const size_t samples = frame.nb_samples;

  switch (av_get_packed_sample_fmt(format))
  {
    case AV_SAMPLE_FMT_U8:
      AddSamples<uint8_t>(in, stride, samples, gain / 128.0, -128.0, out);
      break;
    case AV_SAMPLE_FMT_S16:
      AddSamples<int16_t>(in, stride, samples, gain / 32768.0, 0.0, out);
      break;
    case AV_SAMPLE_FMT_S32:
      AddSamples<int32_t>(in, stride, samples, gain / 2147483648.0, 0.0, out);
      break;
    case AV_SAMPLE_FMT_S64:
      AddSamples<int64_t>(in, stride, samples, gain / 9223372036854775808.0, 0.0, out);
      break;
    case AV_SAMPLE_FMT_FLT:
      AddSamples<float>(in, stride, samples, gain, 0.0, out);
      break;
    case AV_SAMPLE_FMT_DBL:
      AddSamples<double>(in, stride, samples, gain, 0.0, out);
      break;
    default:
      break;
  }
}
} // unnamed namespace

CAudioFrameChannels::~CAudioFrameChannels()
{
  av_channel_layout_uninit(&m_layout);
}

bool CAudioFrameChannels::Map(const AVChannelLayout& layout,
                              int format,
                              uint64_t hint,
                              bool normalize)
{
  m_mapped = false;
  m_sources.clear();

  // the channels that have a place, where the layout gives any
  const int count = layout.nb_channels;
  std::vector<AVChannel> channels(count, AV_CHAN_NONE);
  bool placed = false;
  if (layout.order != AV_CHANNEL_ORDER_UNSPEC)
  {
    for (int i = 0; i < count; ++i)
      channels[i] = av_channel_layout_channel_from_index(&layout, i);
    const CPlaces places(channels);
    const auto hasPlace = [&places](AVChannel channel) { return !places.Of(channel).empty(); };
    const bool loudspeakers = std::ranges::any_of(
        channels, [&](AVChannel channel) { return hasPlace(channel) && !IsOtherMix(channel); });
    for (AVChannel& channel : channels)
    {
      if (!hasPlace(channel) || (loudspeakers && IsOtherMix(channel)))
        channel = AV_CHAN_NONE;
      else
        placed = true;
    }
  }
  if (!placed)
    channels = UnspecifiedChannels(count, hint);

  uint64_t mask = 0;
  int known = 0;
  int unplaced = 0;
  for (const AVChannel channel : channels)
  {
    if (channel == AV_CHAN_NONE)
      ++unplaced;
    else if (IsNamed(channel) && (Bit(channel) & KnownChannels() & ~mask))
    {
      mask |= Bit(channel);
      ++known;
    }
  }

  // (a std::map has them in the order of their numbers, which is that of FFmpeg's masks and of
  // CAEUtil::GetAEChannelLayout())
  std::map<AVChannel, std::vector<SSource>> outputs;
  if (known + unplaced == count && known <= static_cast<int>(DVD_AUDIO_MAX_PLANES) &&
      IsBalanced(mask))
  {
    for (int i = 0; i < count; ++i)
    {
      if (channels[i] != AV_CHAN_NONE)
        outputs[channels[i]] = {{i, 1.0f}};
    }
  }
  else
  {
    const CPlaces places(channels);
    for (int i = 0; i < count; ++i)
    {
      for (const auto& [channel, gain] : places.Of(channels[i]))
        outputs[channel].push_back({i, gain});
    }

    // a front, and each loudspeaker with its pair
    const auto addPair = [&outputs](AVChannel left, AVChannel right)
    {
      if (outputs.contains(left) || outputs.contains(right))
      {
        outputs[left];
        outputs[right];
      }
    };
    if (!outputs.contains(AV_CHAN_FRONT_CENTER))
      outputs[AV_CHAN_FRONT_LEFT];
    addPair(AV_CHAN_FRONT_LEFT, AV_CHAN_FRONT_RIGHT);
    addPair(AV_CHAN_BACK_LEFT, AV_CHAN_BACK_RIGHT);
    addPair(AV_CHAN_SIDE_LEFT, AV_CHAN_SIDE_RIGHT);

    float highest = 1.0f;
    if (normalize)
    {
      for (const auto& [channel, sources] : outputs)
      {
        float sum = 0.0f;
        for (const SSource& source : sources)
          sum += std::abs(source.gain);
        highest = std::max(highest, sum);
      }
    }
    if (highest > 1.0f)
    {
      for (auto& [channel, sources] : outputs)
      {
        for (SSource& source : sources)
          source.gain /= highest;
      }
    }
  }

  bool selected = true;
  bool inOrder = static_cast<int>(outputs.size()) == count;
  m_outputMask = 0;
  for (auto& [channel, sources] : outputs)
  {
    const bool one = sources.size() == 1 && sources[0].gain == 1.0f;
    selected = selected && one;
    inOrder = inOrder && one && sources[0].channel == static_cast<int>(m_sources.size());
    m_outputMask |= Bit(channel);
    m_sources.emplace_back(std::move(sources));
  }
  m_outputLayout = CAEUtil::GetAEChannelLayout(m_outputMask);
  if (m_sources.empty() || m_sources.size() > DVD_AUDIO_MAX_PLANES ||
      m_outputLayout.Count() != m_sources.size())
    return false;

  m_outputFormat = DataFormat(static_cast<AVSampleFormat>(format));
  if (!selected || m_outputFormat == AE_FMT_INVALID)
  {
    m_mode = Mode::MIX;
    m_outputFormat = AE_FMT_FLOATP;
  }
  else if (inOrder)
  {
    m_mode = Mode::DIRECT;
  }
  else
  {
    m_mode = Mode::SELECT;
    m_outputFormat = DataFormat(av_get_planar_sample_fmt(static_cast<AVSampleFormat>(format)));
  }

  if (av_channel_layout_copy(&m_layout, &layout) < 0)
    return false;
  m_format = format;
  m_hint = hint;
  m_normalize = normalize;
  m_mapped = true;
  return true;
}

bool CAudioFrameChannels::Convert(const AVFrame& frame, uint64_t hint, bool normalize, SOutput& out)
{
  out = {};

  const AVSampleFormat format = static_cast<AVSampleFormat>(frame.format);
  const int count = frame.ch_layout.nb_channels;
  const int bytes = av_get_bytes_per_sample(format);
  if (count <= 0 || bytes <= 0 || frame.nb_samples <= 0 || !frame.extended_data)
    return false;

  // what is read: each plane of this frame, for its own samples and channels
  const bool planar = av_sample_fmt_is_planar(format);
  const int64_t planeSize = static_cast<int64_t>(frame.nb_samples) * bytes * (planar ? 1 : count);
  if (planeSize > std::numeric_limits<int>::max() || frame.linesize[0] < planeSize)
    return false;
  for (int i = 0; i < (planar ? count : 1); ++i)
  {
    if (!frame.extended_data[i])
      return false;
  }

  // (a layout that contradicts itself says nothing of its channels)
  AVChannelLayout unspecified{};
  unspecified.order = AV_CHANNEL_ORDER_UNSPEC;
  unspecified.nb_channels = count;
  const AVChannelLayout& layout =
      av_channel_layout_check(&frame.ch_layout) ? frame.ch_layout : unspecified;

  const bool mapped = m_mapped && m_format == frame.format && m_hint == hint &&
                      m_normalize == normalize && m_layout.order == layout.order &&
                      av_channel_layout_compare(&m_layout, &layout) == 0;
  if (!mapped && !Map(layout, frame.format, hint, normalize))
    return false;

  out.dataFormat = m_outputFormat;
  out.layout = m_outputLayout;
  out.samples = frame.nb_samples;
  switch (m_mode)
  {
    case Mode::DIRECT:
      out.planes = planar ? count : 1;
      std::copy_n(frame.extended_data, out.planes, out.data.begin());
      break;
    case Mode::SELECT:
      Select(frame, out);
      break;
    case Mode::MIX:
      Mix(frame, out);
      break;
  }
  return true;
}

uint8_t* CAudioFrameChannels::Plane(unsigned int plane, size_t planeSize)
{
  // (the size is the same for every plane of a frame: it is set with the first)
  const size_t words = (planeSize + sizeof(uint64_t) - 1) / sizeof(uint64_t);
  if (m_buffer.size() < words * m_sources.size())
    m_buffer.resize(words * m_sources.size());
  return reinterpret_cast<uint8_t*>(m_buffer.data() + words * plane);
}

void CAudioFrameChannels::Select(const AVFrame& frame, SOutput& out)
{
  out.planes = static_cast<unsigned int>(m_sources.size());

  const AVSampleFormat format = static_cast<AVSampleFormat>(frame.format);
  if (av_sample_fmt_is_planar(format))
  {
    for (unsigned int i = 0; i < out.planes; ++i)
      out.data[i] = frame.extended_data[m_sources[i][0].channel];
    return;
  }

  const size_t bytes = av_get_bytes_per_sample(format);
  const size_t stride = bytes * frame.ch_layout.nb_channels;
  for (unsigned int i = 0; i < out.planes; ++i)
  {
    const uint8_t* source = frame.extended_data[0] + bytes * m_sources[i][0].channel;
    out.data[i] = Plane(i, bytes * out.samples);
    for (size_t sample = 0; sample < out.samples; ++sample)
      std::memcpy(out.data[i] + sample * bytes, source + sample * stride, bytes);
  }
}

void CAudioFrameChannels::Mix(const AVFrame& frame, SOutput& out)
{
  out.planes = static_cast<unsigned int>(m_sources.size());
  for (unsigned int i = 0; i < out.planes; ++i)
  {
    out.data[i] = Plane(i, sizeof(float) * out.samples);
    float* plane = reinterpret_cast<float*>(out.data[i]);
    std::fill_n(plane, out.samples, 0.0f);
    for (const SSource& source : m_sources[i])
      AddChannel(frame, source.channel, static_cast<double>(source.gain), plane);
  }
}

std::string CAudioFrameChannels::Describe() const
{
  if (!m_mapped || m_mode == Mode::DIRECT)
    return {};

  char input[128]{};
  av_channel_layout_describe(&m_layout, input, sizeof(input));
  AVChannelLayout layout{};
  av_channel_layout_from_mask(&layout, m_outputMask);
  char output[128]{};
  av_channel_layout_describe(&layout, output, sizeof(output));
  av_channel_layout_uninit(&layout);

  const char* format = av_get_sample_fmt_name(static_cast<AVSampleFormat>(m_format));
  return std::to_string(m_layout.nb_channels) + " channels (" + input + ", " +
         (format ? format : "?") + ") " + (m_mode == Mode::SELECT ? "taken" : "mixed") + " as " +
         output;
}
