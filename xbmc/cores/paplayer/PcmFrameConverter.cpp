/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PcmFrameConverter.h"

#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "utils/log.h"

#include <cmath>
#include <limits>
#include <string>

namespace
{
// (of a frame: what is computed from it fits an int, at any of the rates)
constexpr unsigned int MAX_SAMPLES = 1 << 22;

bool SameSamples(const AEAudioFormat& lhs, const AEAudioFormat& rhs)
{
  return lhs.m_dataFormat == rhs.m_dataFormat && lhs.m_sampleRate == rhs.m_sampleRate &&
         lhs.m_channelLayout == rhs.m_channelLayout;
}

bool HasSamples(const AEAudioFormat& format)
{
  return format.m_dataFormat != AE_FMT_RAW && CAEUtil::DataFormatToBits(format.m_dataFormat) >= 8 &&
         format.m_sampleRate != 0 && format.m_channelLayout.Count() != 0;
}

SampleConfig Config(const AEAudioFormat& format)
{
  SampleConfig config;
  config.channel_layout = CAEUtil::GetAVChannelLayout(format.m_channelLayout);
  config.channels = format.m_channelLayout.Count();
  config.sample_rate = format.m_sampleRate;
  config.fmt = CAEUtil::GetAVSampleFormat(format.m_dataFormat);
  config.bits_per_sample = CAEUtil::DataFormatToUsedBits(format.m_dataFormat);
  config.dither_bits = CAEUtil::DataFormatToDitherBits(format.m_dataFormat);
  return config;
}
} // unnamed namespace

bool CPcmFrameConverter::Open(const AEAudioFormat& output, bool normalize)
{
  Close();
  if (!HasSamples(output) || AE_IS_PLANAR(output.m_dataFormat))
    return false;

  m_output = output;
  m_normalize = normalize;
  m_frameSize =
      (CAEUtil::DataFormatToBits(output.m_dataFormat) >> 3) * output.m_channelLayout.Count();
  m_open = true;
  return true;
}

void CPcmFrameConverter::Close()
{
  m_open = false;
  Reset();
}

void CPcmFrameConverter::Reset()
{
  m_resampler.reset();
  m_input = {};
  m_refused = false;
}

bool CPcmFrameConverter::Accepts(const AEAudioFormat& input)
{
  if (!m_open || !HasSamples(input))
    return false;
  return SameSamples(input, m_output) || OpenResampler(input);
}

void CPcmFrameConverter::SetDownmixLevels(double centre, double surround)
{
  if (centre == m_centre && surround == m_surround)
    return;
  m_centre = centre;
  m_surround = surround;
  // (a resampler of other levels is made again for the next frame that needs one)
  m_resampler.reset();
  m_input = {};
}

bool CPcmFrameConverter::OpenResampler(const AEAudioFormat& input)
{
  if (SameSamples(input, m_input))
    return m_resampler != nullptr;

  m_input = input;
  m_resampler = ActiveAE::CAEResampleFactory::Create();
  if (!m_resampler->Init(Config(m_output), Config(input), false, m_normalize, m_centre, m_surround,
                         nullptr, AE_QUALITY_UNKNOWN, false, 0.0f))
  {
    CLog::Log(
        LOGERROR,
        "CPcmFrameConverter: the resampler from {} ({} Hz, {}) to {} ({} Hz, {}) did not open",
        CAEUtil::DataFormatToStr(input.m_dataFormat), input.m_sampleRate,
        static_cast<std::string>(input.m_channelLayout),
        CAEUtil::DataFormatToStr(m_output.m_dataFormat), m_output.m_sampleRate,
        static_cast<std::string>(m_output.m_channelLayout));
    m_resampler.reset();
    return false;
  }
  return true;
}

bool CPcmFrameConverter::Convert(const DVDAudioFrame& frame, const uint8_t*& data, size_t& size)
{
  data = nullptr;
  size = 0;
  if (!m_open || frame.nb_frames == 0 || frame.nb_frames > MAX_SAMPLES)
    return false;

  // the planes that its format has
  const unsigned int planes =
      AE_IS_PLANAR(frame.format.m_dataFormat) ? frame.format.m_channelLayout.Count() : 1;
  bool valid = !frame.passthrough && frame.planes == planes && planes <= DVD_AUDIO_MAX_PLANES;
  for (unsigned int i = 0; valid && i < planes; ++i)
    valid = frame.data[i] != nullptr;

  if (!valid || !Accepts(frame.format))
  {
    if (!m_refused)
      CLog::Log(LOGERROR, "CPcmFrameConverter: frames of {} ({} Hz, {}) are left out",
                CAEUtil::DataFormatToStr(frame.format.m_dataFormat), frame.format.m_sampleRate,
                static_cast<std::string>(frame.format.m_channelLayout));
    m_refused = true;
    return false;
  }
  m_refused = false;

  if (SameSamples(frame.format, m_output))
  {
    data = frame.data[0];
    size = static_cast<size_t>(frame.nb_frames) * m_frameSize;
    return true;
  }

  // (with a change of rate, the resampler keeps some samples from one frame to the next)
  const int samples = static_cast<int>(frame.nb_frames);
  const int room =
      m_resampler->GetBufferedSamples() +
      m_resampler->CalcDstSampleCount(samples, m_output.m_sampleRate, frame.format.m_sampleRate) +
      1;
  const size_t words = (static_cast<size_t>(room) * m_frameSize + 7) / sizeof(uint64_t);
  if (m_buffer.size() < words)
    m_buffer.resize(words);

  uint8_t* out = reinterpret_cast<uint8_t*>(m_buffer.data());
  const int converted =
      m_resampler->Resample(&out, room, const_cast<uint8_t**>(frame.data), samples, 1.0);
  if (converted <= 0)
    return false;

  data = out;
  size = static_cast<size_t>(converted) * m_frameSize;
  return true;
}
