/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscPipSound.h"

#include "DVDClock.h"
#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
}

using namespace KODI::DISCPIP;

namespace
{
//! A commentary that no one takes is left out from this many packets
constexpr size_t MOST_PACKETS{2000};
//! Two samples follow each other within this: the times of the film's sound are rounded
constexpr double SAME_TIME{0.005 * DVD_TIME_BASE};

template<typename Sample>
void Read(const uint8_t* data, size_t stride, std::vector<double>& to, double full)
{
  const Sample* at{reinterpret_cast<const Sample*>(data)};
  for (double& sample : to)
  {
    sample = static_cast<double>(*at) / full;
    at += stride;
  }
}

template<typename Sample>
void Write(uint8_t* data, size_t stride, const std::vector<double>& from, double full)
{
  Sample* at{reinterpret_cast<Sample*>(data)};
  for (const double sample : from)
  {
    if constexpr (std::is_floating_point_v<Sample>)
      *at = static_cast<Sample>(sample);
    else
      *at = static_cast<Sample>(std::llround(std::clamp(sample * full, -full, full - 1.0)));
    at += stride;
  }
}

struct Format
{
  void (*read)(const uint8_t*, size_t, std::vector<double>&, double);
  void (*write)(uint8_t*, size_t, const std::vector<double>&, double);
  double full;
};

std::optional<Format> FormatOf(AEDataFormat format)
{
  switch (format)
  {
    case AE_FMT_FLOAT:
    case AE_FMT_FLOATP:
      return Format{Read<float>, Write<float>, 1.0};
    case AE_FMT_S32NE:
    case AE_FMT_S32NEP:
      return Format{Read<int32_t>, Write<int32_t>, 2147483648.0};
    case AE_FMT_S16NE:
    case AE_FMT_S16NEP:
      return Format{Read<int16_t>, Write<int16_t>, 32768.0};
    default:
      return std::nullopt;
  }
}

std::string Db(float amplitude)
{
  return amplitude > 0.0f ? StringUtils::Format("{:.1f} dB", 20.0f * std::log10(amplitude))
                          : "silence";
}
} // unnamed namespace

// ------------------------------------------------------------------------------------ the decoders

void FreeDecoder::operator()(AVCodecContext* context) const
{
  avcodec_free_context(&context);
}

void FreeFrame::operator()(AVFrame* frame) const
{
  av_frame_free(&frame);
}

Decoder KODI::DISCPIP::OpenDecoder(const CDVDStreamInfo& hints)
{
  const AVCodec* codec{avcodec_find_decoder(hints.codec)};
  Decoder context{codec ? avcodec_alloc_context3(codec) : nullptr};
  if (!context)
    return nullptr;
  if (hints.extradata)
  {
    context->extradata =
        static_cast<uint8_t*>(av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (context->extradata)
    {
      std::memcpy(context->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
      context->extradata_size = static_cast<int>(hints.extradata.GetSize());
    }
  }
  // (what the headers of VC-1 do not say of the size is in the container)
  context->width = hints.width;
  context->height = hints.height;
  context->thread_count = 1;
  context->pkt_timebase = AVRational{1, DVD_TIME_BASE};
  if (avcodec_open2(context.get(), codec, nullptr) < 0)
    return nullptr;
  return context;
}

bool KODI::DISCPIP::Decode(AVCodecContext& context, const DemuxPacket* from)
{
  if (!from)
    return avcodec_send_packet(&context, nullptr) >= 0;
  AVPacket* packet{av_packet_alloc()};
  // (a copy: the memory of the packet is not the decoder's to keep)
  if (!packet || from->iSize <= 0 || av_new_packet(packet, from->iSize) < 0)
  {
    av_packet_free(&packet);
    return false;
  }
  std::memcpy(packet->data, from->pData, static_cast<size_t>(from->iSize));
  packet->pts = from->pts == DVD_NOPTS_VALUE ? AV_NOPTS_VALUE : std::llround(from->pts);
  packet->dts = from->dts == DVD_NOPTS_VALUE ? AV_NOPTS_VALUE : std::llround(from->dts);
  const int result{avcodec_send_packet(&context, packet)};
  av_packet_free(&packet);
  return result >= 0;
}

// ----------------------------------------------------------------------------------- CDiscPipSound

CDiscPipSound::~CDiscPipSound()
{
  swr_free(&m_resample);
  if (m_mixer.Limited() > 0)
    CLog::Log(LOGINFO,
              "CDiscPipSound: {} samples of the film and the commentary together were "
              "lowered to stay within the scale",
              m_mixer.Limited());
}

void CDiscPipSound::SetGains(float film, float commentary)
{
  const bool same{m_filmGain == film && m_commentaryGain == commentary};
  m_filmGain = film;
  m_commentaryGain = commentary;
  if (!same)
    CLog::Log(LOGINFO,
              "CDiscPipSound: the disc's program wants the film at {} and the commentary "
              "at {}",
              Db(film), Db(commentary));
}

void CDiscPipSound::Add(Packet packet)
{
  std::unique_lock lock(m_section);
  if (!m_leaving && m_packets.size() < MOST_PACKETS)
    m_packets.push_back(std::move(packet));
}

void CDiscPipSound::Flush()
{
  std::unique_lock lock(m_section);
  m_packets.clear();
  ++m_flushes;
}

void CDiscPipSound::Leave()
{
  m_leaving = true;
}

void CDiscPipSound::Silence()
{
  m_samples.clear();
  m_steps.clear();
  m_mixing = false;
  m_mixedSaid = false;
  m_heard = false;
}

double CDiscPipSound::End(int rate) const
{
  return m_samplesPts + static_cast<double>(m_samples.size() / m_sides) * DVD_TIME_BASE / rate;
}

bool CDiscPipSound::Open(const std::shared_ptr<const CDVDStreamInfo>& hints)
{
  if (m_decoder && m_hints == hints)
    return true;
  const bool other{!m_hints || m_hints->codec != hints->codec};
  m_hints = hints;
  if (m_decoder && !other)
    return true;
  m_decoder = OpenDecoder(*hints);
  if (!m_sound)
    m_sound.reset(av_frame_alloc());
  CLog::Log(m_decoder ? LOGINFO : LOGERROR, "CDiscPipSound: the commentary's sound ({}): {}",
            avcodec_get_name(hints->codec), m_decoder ? "added to the film's" : "no decoder");
  return m_decoder && m_sound;
}

void CDiscPipSound::ReadLevels(const DemuxPacket& packet)
{
  if (packet.iSize <= 0 || packet.pts == DVD_NOPTS_VALUE)
    return;
  const std::span<const uint8_t> frame{packet.pData, static_cast<size_t>(packet.iSize)};
  std::optional<Levels> levels;
  if (m_hints->codec == AV_CODEC_ID_EAC3)
    levels = ReadEac3(frame);
  else if (m_hints->codec == AV_CODEC_ID_DTS)
    levels = ReadDts(frame);
  if (levels && (m_steps.empty() || m_steps.back().levels != *levels))
    m_steps.push_back({packet.pts, *levels});
}

void CDiscPipSound::Say(const std::vector<AEChannel>& film, const std::vector<Gains>& gains)
{
  Step& step{m_steps.front()};
  if (std::exchange(step.said, true) || m_stepsSaid >= 8)
    return;
  ++m_stepsSaid;
  std::string levels;
  std::array<std::string, 2> voice;
  for (size_t c = 0; c < film.size(); ++c)
  {
    const char* name{CAEChannelInfo::GetChName(film[c])};
    levels += StringUtils::Format("{}{} {}", c > 0 ? ", " : "", name, Db(gains[c].film));
    for (unsigned int side = 0; side < m_sides; ++side)
    {
      if (const float gain{gains[c].commentary[side]}; gain > 0.0f)
        voice[side] +=
            StringUtils::Format("{}{} {}", voice[side].empty() ? "" : ", ", name, Db(gain));
    }
  }
  CLog::Log(
      LOGINFO,
      "CDiscPipSound: from {:.3f} s, as the disc has them, the film is at {}; the commentary{} "
      "at {}{}{}",
      step.pts / DVD_TIME_BASE, levels, m_sides == 2 ? ": its left" : "",
      voice[0].empty() ? "silence" : voice[0], m_sides == 2 ? ", its right at " : "",
      m_sides == 2 ? (voice[1].empty() ? "silence" : voice[1]) : "");
}

void CDiscPipSound::Take(const AVFrame& sound, int rate)
{
  const int channels{sound.ch_layout.nb_channels};
  if (!m_resample || m_toRate != rate || m_fromRate != sound.sample_rate ||
      m_fromChannels != channels)
  {
    swr_free(&m_resample);
    // one channel stays one, to be put where the film has its voices; the others are heard as two
    const unsigned int sides{channels == 1 ? 1u : 2u};
    if (sides != m_sides || m_toRate != rate)
      m_samples.clear();
    m_sides = sides;
    m_toRate = rate;
    m_fromRate = sound.sample_rate;
    m_fromChannels = channels;
    AVChannelLayout to{};
    av_channel_layout_default(&to, static_cast<int>(sides));
    if (swr_alloc_set_opts2(&m_resample, &to, AV_SAMPLE_FMT_FLT, rate, &sound.ch_layout,
                            static_cast<AVSampleFormat>(sound.format), sound.sample_rate, 0,
                            nullptr) < 0 ||
        swr_init(m_resample) < 0)
    {
      swr_free(&m_resample);
      return;
    }
  }
  if (sound.pts != AV_NOPTS_VALUE)
  {
    const double pts{static_cast<double>(sound.pts)};
    // not where the sound before it ended (which may be all in the film's frames already): silence
    // between, or it begins again
    if (const double gap{pts - End(rate)};
        (m_samples.empty() && !m_mixing) || gap < -SAME_TIME || gap > DVD_TIME_BASE)
    {
      m_samples.clear();
      m_samplesPts = pts;
    }
    else if (gap > SAME_TIME)
      m_samples.resize(m_samples.size() +
                       m_sides * static_cast<size_t>(std::llround(gap * rate / DVD_TIME_BASE)));
  }
  const int most{std::max(swr_get_out_samples(m_resample, sound.nb_samples), 0)};
  const size_t before{m_samples.size()};
  m_samples.resize(before + m_sides * static_cast<size_t>(most));
  uint8_t* out{reinterpret_cast<uint8_t*>(m_samples.data() + before)};
  const int got{swr_convert(m_resample, &out, most,
                            const_cast<const uint8_t**>(sound.extended_data), sound.nb_samples)};
  m_samples.resize(before + m_sides * static_cast<size_t>(std::max(got, 0)));
}

void CDiscPipSound::DecodeUntil(double until, int rate)
{
  while (m_samples.empty() || End(rate) < until)
  {
    Packet packet;
    {
      std::unique_lock lock(m_section);
      if (m_packets.empty())
        return;
      const double pts{m_packets.front().data->pts};
      if (pts != DVD_NOPTS_VALUE && pts > until)
        return;
      packet = std::move(m_packets.front());
      m_packets.pop_front();
    }
    if (!Open(packet.hints))
      continue;
    ReadLevels(*packet.data);
    if (!Decode(*m_decoder, packet.data.get()))
      continue;
    while (avcodec_receive_frame(m_decoder.get(), m_sound.get()) >= 0)
      Take(*m_sound, rate);
  }
}

bool CDiscPipSound::Mix(DVDAudioFrame& frame, std::vector<std::vector<uint8_t>>& planes)
{
  const bool leaving{m_leaving};
  if (frame.nb_frames == 0 || frame.pts == DVD_NOPTS_VALUE)
    return true;
  if (const unsigned int flushes{m_flushes}; flushes != m_flushesSeen)
  {
    m_flushesSeen = flushes;
    Silence();
    m_mixer.Jump();
    if (m_decoder)
      avcodec_flush_buffers(m_decoder.get());
  }

  const std::optional<Format> format{FormatOf(frame.format.m_dataFormat)};
  const unsigned int channels{frame.format.m_channelLayout.Count()};
  const bool planar{AE_IS_PLANAR(frame.format.m_dataFormat)};
  if (frame.passthrough || !format || channels == 0 || frame.planes == 0 ||
      frame.planes > DVD_AUDIO_MAX_PLANES || frame.planes != (planar ? channels : 1))
  {
    // the film's sound goes out as the disc has it: nothing can be added to it. What is due by now
    // was not heard; the rest waits, as the film's sound may be decoded from here on
    std::unique_lock lock(m_section);
    bool due{false};
    while (!m_packets.empty() && (m_packets.front().data->pts == DVD_NOPTS_VALUE ||
                                  m_packets.front().data->pts <= frame.pts + frame.duration))
    {
      m_packets.pop_front();
      due = true;
    }
    if (due && !leaving && !(frame.passthrough && m_decodeFilm) &&
        !std::exchange(m_unmixedSaid, true))
    {
      m_unheard = frame.passthrough;
      CLog::Log(LOGINFO, "CDiscPipSound: the commentary is not heard: the film's sound goes out {}",
                frame.passthrough ? "in passthrough, as the disc has it" : "in a format not mixed");
    }
    Silence();
    return !leaving;
  }

  const int rate{static_cast<int>(frame.format.m_sampleRate)};
  const double length{static_cast<double>(frame.nb_frames) * DVD_TIME_BASE / rate};
  DecodeUntil(frame.pts + length, rate);

  // where the frame begins in the samples: next to where the one before ended, by its time
  // otherwise
  const double off{frame.pts - m_samplesPts};
  const int64_t from{
      m_mixing && std::abs(off) <= SAME_TIME ? 0 : std::llround(off * rate / DVD_TIME_BASE)};
  const int64_t have{static_cast<int64_t>(m_samples.size() / m_sides)};
  const int64_t frames{static_cast<int64_t>(frame.nb_frames)};
  const int64_t first{std::clamp<int64_t>(-from, 0, frames)}; // of the frame, with commentary
  const int64_t last{std::clamp<int64_t>(have - from, 0, frames)};
  const bool any{have > 0 && last > first};
  if (any || !m_mixer.Idle())
  {
    std::vector<AEChannel> layout(channels);
    for (unsigned int c = 0; c < channels; ++c)
      layout[c] = frame.format.m_channelLayout[c];
    while (m_steps.size() > 1 && m_steps[1].pts <= frame.pts + length / 2)
      m_steps.pop_front();
    std::vector<Gains> gains(channels);
    if (!leaving)
    {
      gains = Route(m_steps.empty() ? Levels{} : m_steps.front().levels, layout, m_sides);
      for (Gains& gain : gains)
      {
        gain.film *= m_filmGain;
        for (float& side : gain.commentary)
          side *= m_commentaryGain;
      }
      if (any && !m_steps.empty())
        Say(layout, gains);
    }
    m_added.clear();
    if (any)
    {
      m_added.assign(static_cast<size_t>(frames) * m_sides, 0.0f);
      std::copy(m_samples.begin() + m_sides * (from + first),
                m_samples.begin() + m_sides * (from + last), m_added.begin() + m_sides * first);
    }

    m_work.resize(channels);
    const size_t sampleBytes{static_cast<size_t>(frame.framesize) / channels};
    const size_t stride{planar ? 1u : channels};
    const auto place{[&](uint8_t* const* data, unsigned int channel)
                     { return planar ? data[channel] : data[0] + channel * sampleBytes; }};
    for (unsigned int c = 0; c < channels; ++c)
    {
      m_work[c].resize(static_cast<size_t>(frames));
      format->read(place(frame.data, c), stride, m_work[c], format->full);
    }
    m_mixer.Run(m_work, gains, static_cast<size_t>(frames), m_added, m_sides, rate);
    // (the buffer of the decoder is not written to)
    planes.resize(frame.planes);
    for (unsigned int p = 0; p < frame.planes; ++p)
    {
      planes[p].resize(static_cast<size_t>(frames) * frame.framesize / frame.planes);
      frame.data[p] = planes[p].data();
    }
    for (unsigned int c = 0; c < channels; ++c)
      format->write(place(frame.data, c), stride, m_work[c], format->full);

    if (any && !std::exchange(m_mixedSaid, true))
      CLog::Log(LOGINFO, "CDiscPipSound: the commentary is added to the film's sound from {:.3f} s",
                (frame.pts + static_cast<double>(first) * DVD_TIME_BASE / rate) / DVD_TIME_BASE);
  }

  // what the frame has taken, or what is before it, goes
  if (const int64_t taken{std::clamp<int64_t>(from + frames, 0, have)}; taken > 0)
  {
    m_samples.erase(m_samples.begin(), m_samples.begin() + m_sides * taken);
    m_samplesPts = frame.pts + length;
  }
  m_mixing = any && last == frames;
  m_heard = any && !leaving;
  return !leaving || !m_mixer.Idle() || (any && !m_mixer.Silent());
}
