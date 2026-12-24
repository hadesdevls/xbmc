/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEPcmMix.h"

#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Utils/AEUtil.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace ActiveAE
{
namespace
{
constexpr size_t MAX_PLANES = 16;

bool Fits(const CSoundPacket& packet, int frames, int planes, size_t bytes)
{
  if (!packet.data || frames <= 0 || frames > packet.max_nb_samples || packet.planes != planes ||
      packet.linesize <= 0 || bytes > static_cast<size_t>(packet.linesize))
    return false;
  for (int i = 0; i < planes; ++i)
    if (!packet.data[i])
      return false;
  return true;
}
} // namespace

CPcmMix::CPcmMix(std::unique_ptr<AE::PEQ::Processor> processor,
                 const AEAudioFormat& input,
                 const AEAudioFormat& device)
  : CActiveAEBufferPool(device), m_input(input), m_processor(std::move(processor))
{
}

CPcmMix::~CPcmMix() = default;

std::unique_ptr<CPcmMix> CPcmMix::Prepare(const AE::PEQ::Selection& selection,
                                         const AEAudioFormat& input,
                                         const AEAudioFormat& device,
                                         AEQuality quality,
                                         unsigned int durationMs)
{
  auto effect = AE::PEQ::Processor::Create(selection);
  if (!effect || (input.m_dataFormat != AE_FMT_FLOAT && input.m_dataFormat != AE_FMT_FLOATP) ||
      device.m_dataFormat == AE_FMT_RAW || device.m_dataFormat == AE_FMT_INVALID ||
      !input.m_frames || input.m_frames != device.m_frames || input.m_frames > 65536 ||
      input.m_sampleRate != device.m_sampleRate || !durationMs)
    return {};

  const auto& target = effect->Destination();
  const auto channels = input.m_channelLayout.Count();
  const auto outChannels = device.m_channelLayout.Count();
  if (!channels || channels > MAX_PLANES || !outChannels || outChannels > MAX_PLANES ||
      target.sampleRate != input.m_sampleRate || target.layout.size() != channels ||
      !target.opening || target.account < 0)
    return {};
  for (unsigned int i = 0; i < channels; ++i)
    if (target.layout[i] != input.m_channelLayout[i] ||
        !device.m_channelLayout.HasChannel(target.layout[i]))
      return {};

  // Bound the extra reservation separately. A rejected format leaves the
  // original stream and the device's own buffer limits alone.
  const uint64_t count = BufferCount(device, durationMs);
  if (!count || count > 8192 || count * device.m_frames * outChannels > 4 * 1024 * 1024)
    return {};
  auto mix = std::unique_ptr<CPcmMix>(new CPcmMix(std::move(effect), input, device));
  if (!mix->CActiveAEBufferPool::Create(durationMs))
    return {};
  for (const auto* entry : mix->m_allSamples)
  {
    const auto& packet = *entry->pkt;
    if (packet.bytes_per_sample <= 0 || packet.planes <= 0 ||
        !Fits(packet, device.m_frames, packet.planes,
              size_t{device.m_frames} * outChannels * packet.bytes_per_sample / packet.planes))
      return {};
  }

  SampleConfig src{};
  src.fmt = CAEUtil::GetAVSampleFormat(input.m_dataFormat);
  src.channel_layout = CAEUtil::GetAVChannelLayout(input.m_channelLayout);
  src.channels = channels;
  src.sample_rate = input.m_sampleRate;
  src.bits_per_sample = CAEUtil::DataFormatToUsedBits(input.m_dataFormat);
  src.dither_bits = CAEUtil::DataFormatToDitherBits(input.m_dataFormat);
  mix->m_work = std::make_unique<CSoundPacket>(src, input.m_frames);
  const int planes = input.m_dataFormat == AE_FMT_FLOAT ? 1 : channels;
  if (!Fits(*mix->m_work, input.m_frames, planes,
            size_t{input.m_frames} * channels * sizeof(float) / planes))
    return {};
  if (input.m_channelLayout != device.m_channelLayout || input.m_dataFormat != device.m_dataFormat)
  {
    mix->m_convert = CAEResampleFactory::Create();
    const auto& dst = mix->m_allSamples.front()->pkt->config;
    if (!mix->m_convert ||
        !mix->m_convert->Init(dst, src, false, true, M_SQRT1_2, M_SQRT1_2,
                              &mix->m_format.m_channelLayout, quality, false, 0.0f))
      return {};
  }
  return mix;
}

bool CPcmMix::AllowsPcm(uint64_t opening) const
{
  return opening == Opening() && m_active.load(std::memory_order_acquire);
}

CSoundPacket* CPcmMix::Render(const CSoundPacket& original,
                              int programFrames,
                              const AEAudioFormat& input,
                              const AEAudioFormat& device)
{
  if (!AllowsPcm(Opening()))
    return nullptr;
  if (input.m_sampleRate != m_input.m_sampleRate || input.m_dataFormat != m_input.m_dataFormat ||
      input.m_channelLayout != m_input.m_channelLayout || input.m_frames != m_input.m_frames ||
      device.m_dataFormat != m_format.m_dataFormat || device.m_sampleRate != m_format.m_sampleRate ||
      device.m_channelLayout != m_format.m_channelLayout || device.m_frames != m_format.m_frames)
  {
    Revoke();
    return nullptr;
  }
  if (!programFrames)
    return nullptr;

  auto& work = *m_work;
  const int n = original.nb_samples;
  if (n <= 0 || programFrames < 0 || programFrames > n || n > work.max_nb_samples ||
      m_freeSamples.empty() || original.config.fmt != work.config.fmt ||
      original.config.channels != work.config.channels ||
      original.config.sample_rate != work.config.sample_rate ||
      original.config.channel_layout != work.config.channel_layout)
  {
    Discontinuity();
    return nullptr;
  }
  const size_t length = static_cast<size_t>(n) * work.config.channels / work.planes;
  if (!Fits(original, n, work.planes, length * sizeof(float)))
  {
    Discontinuity();
    return nullptr;
  }
  std::array<AE::PEQ::Plane, MAX_PLANES> planes;
  for (int i = 0; i < work.planes; ++i)
  {
    planes[i].original = {reinterpret_cast<const float*>(original.data[i]), length};
    planes[i].processed = {reinterpret_cast<float*>(work.data[i]), length};
  }
  const auto& target = m_processor->Destination();
  auto stamp = m_processor->RenderProgram(target, std::span(planes).first(work.planes), n,
                                          programFrames);
  if (!stamp.Matches(target.account, target.opening))
    return nullptr;
  work.nb_samples = n;
  return &work;
}

void CPcmMix::Finish(CSampleBuffer& original)
{
  auto& work = *m_work;
  const int frames = work.nb_samples;
  work.nb_samples = 0;
  if (frames <= 0 || frames != original.pkt->nb_samples || original.HasPcmPair() ||
      !AllowsPcm(Opening()))
    return;
  auto* next = GetFreeBuffer();
  if (!next)
  {
    Discontinuity();
    return;
  }
  auto& packet = *next->pkt;
  if (m_convert)
  {
    if (m_convert->Resample(packet.data, packet.max_nb_samples, work.data, frames, 1.0) != frames ||
        m_convert->GetBufferedSamples() != 0)
    {
      next->Return();
      Revoke();
      return;
    }
  }
  else
  {
    const size_t bytes = static_cast<size_t>(frames) * work.config.channels * sizeof(float) /
                         work.planes;
    for (int p = 0; p < work.planes; ++p)
      std::memcpy(packet.data[p], work.data[p], bytes);
  }
  packet.nb_samples = frames;
  original.PairPcm(*next);
}
} // namespace ActiveAE
