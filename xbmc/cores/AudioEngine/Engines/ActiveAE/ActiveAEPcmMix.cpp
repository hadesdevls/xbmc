/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEPcmMix.h"

#include "ActiveAESink.h"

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
  : CPcmCopyPool(device, std::make_shared<PcmHistory>(processor->Destination().opening)),
    m_input(input),
    m_processor(std::move(processor))
{
}

CPcmMix::~CPcmMix() = default;

std::unique_ptr<CPcmMix> CPcmMix::Prepare(const AE::PEQ::Selection& selection,
                                         const AEAudioFormat& input,
                                         const AEAudioFormat& device,
                                         AEQuality quality,
                                         unsigned int durationMs,
                                         unsigned int rewindFrames)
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

  if (rewindFrames)
  {
    const auto& packet = *mix->m_allSamples.front()->pkt;
    if (packet.planes != 1 || device.m_frameSize != outChannels * packet.bytes_per_sample ||
        uint64_t{rewindFrames} * outChannels > 4 * 1024 * 1024)
      return {};
    mix->m_history->tail.Reset(device.m_frameSize, rewindFrames);
    mix->m_history->interrupted.reserve(static_cast<size_t>(device.m_frames) * device.m_frameSize);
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

bool CPcmCopyPool::AllowsPcm(uint64_t opening, std::shared_ptr<PcmHistory>* remember) const
{
  if (opening != m_history->opening || !m_history->active->load(std::memory_order_acquire))
    return false;
  if (remember && *remember != m_history)
    *remember = m_history;
  return true;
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

void CPcmControl::RevokeLocked()
{
  if (m_allowed)
    m_allowed->store(false, std::memory_order_release);
  m_allowed.reset();
  if (m_outgoing)
    m_outgoing->store(false, std::memory_order_release);
  m_outgoing.reset();
}

void CPcmControl::LeaveProfile()
{
  // A pending worker does not own this lock. Reject its result even if
  // the same user logs back in before the owner processes the callback.
  std::lock_guard lock(m_lock);
  RevokeLocked();
  if (m_session)
    ++m_session;
}

void CPcmControl::Withdraw()
{
  std::lock_guard lock(m_lock);
  RevokeLocked();
  m_route.reset();
}

void CPcmControl::Publish(const AEAudioFormat& input,
                          const AEAudioFormat& device,
                          AEQuality quality,
                          unsigned int durationMs)
{
  if ((input.m_dataFormat != AE_FMT_FLOAT && input.m_dataFormat != AE_FMT_FLOATP) ||
      device.m_dataFormat == AE_FMT_RAW || device.m_dataFormat == AE_FMT_INVALID ||
      !input.m_sampleRate || input.m_sampleRate != device.m_sampleRate ||
      !input.m_frames || input.m_frames != device.m_frames || !durationMs)
    return Withdraw();

  std::lock_guard lock(m_lock);
  if (m_route && m_route->input == input && m_route->device == device &&
      m_route->quality == quality && m_route->durationMs == durationMs)
    return;
  RevokeLocked();
  try
  {
    m_route = std::make_shared<const Route>(input, device, quality, durationMs);
  }
  catch (const std::bad_alloc&)
  {
    m_route.reset();
  }
}

std::optional<AE::PEQ::Output> CPcmControl::Bind(int account)
{
  auto opening = m_sink.PcmOpening();
  std::shared_ptr<const Route> route;
  uint64_t session;
  {
    std::lock_guard lock(m_lock);
    route = m_route;
    session = m_session;
  }
  if (account < 0 || !session || !route || !opening ||
      opening->sampleRate != route->device.m_sampleRate ||
      opening->channels != route->device.m_channelLayout ||
      !m_sink.MatchesPcmOpening(opening->generation))
  {
    Unbind();
    return {};
  }
  if (session == m_boundSession && route == m_bound && m_output &&
      m_output->opening == opening->generation &&
      m_output->account == account)
    return m_output;

  Unbind();
  AE::PEQ::Output target{account, opening->generation, opening->sampleRate, {}};
  const auto& layout = route->input.m_channelLayout;
  if (!layout.Count() || layout.Count() > MAX_PLANES)
    return {};
  for (unsigned int i = 0; i < layout.Count(); ++i)
  {
    if (!opening->channels.HasChannel(layout[i]))
      return {};
    target.layout.push_back(layout[i]);
  }
  m_choice.Bind(target);
  m_output = std::move(target);
  m_bound = std::move(route);
  m_boundSession = session;
  if (!Matches(account))
    Unbind();
  return m_output;
}

void CPcmControl::Unbind()
{
  {
    std::lock_guard lock(m_lock);
    RevokeLocked();
  }
  m_choice.Bind({});
  m_output.reset();
  m_bound.reset();
}

bool CPcmControl::Matches(int account) const
{
  if (!m_output || account != m_output->account)
    return false;
  std::lock_guard lock(m_lock);
  return m_bound && m_session == m_boundSession &&
         m_route == m_bound && m_sink.MatchesPcmOpening(m_output->opening);
}

CPcmControl::Ticket CPcmControl::Begin(int account, const AE::PEQ::Limits& limits)
{
  return Matches(account) ? m_choice.Begin(limits) : Ticket{};
}

bool CPcmControl::Queue(const Selection& next)
{
  // Prepare without the handoff lock. A reopen, even with the same format,
  // must invalidate the work between the last UI read and this handoff.
  std::unique_ptr<CPcmMix> ready;
  if (next.Current())
  {
    try
    {
      const auto opening = m_sink.PcmOpening();
      if (!opening || opening->generation != m_output->opening)
        return false;
      ready = CPcmMix::Prepare(next, m_bound->input, m_bound->device, m_bound->quality,
                               m_bound->durationMs, opening->rewindFrames);
    }
    catch (const std::bad_alloc&)
    {
      return false;
    }
    if (!ready)
      return false;
  }
  std::lock_guard lock(m_lock);
  if (m_session != m_boundSession || m_bound != m_route ||
      !m_sink.MatchesPcmOpening(m_output->opening))
    return false;
  if (ready)
  {
    // The packets already queued were made with the previous version. Without
    // its preamp the original can be much louder, so let them play until this
    // version reaches the device. One the mixer never took has no packets.
    if (!Pending())
    {
      if (m_outgoing)
        m_outgoing->store(false, std::memory_order_release);
      m_outgoing = std::move(m_allowed);
    }
    m_allowed = ready->m_active;
  }
  else
    RevokeLocked();
  m_exchange.swap(ready);
  m_pending.store(true, std::memory_order_release);
  return true;
}

bool CPcmControl::Confirm(int account,
                         const Ticket& ticket,
                         const AE::PEQ::Import::Candidate& candidate)
{
  return Matches(account) && m_choice.Pending(ticket) &&
         m_choice.Confirm(candidate, [this](const Selection& next) { return Queue(next); });
}

bool CPcmControl::Disable(int account)
{
  if (!Matches(account) || !m_choice.Current())
    return false;
  if (!Queue(Selection{}))
    return false;
  return m_choice.Disable();
}

bool CPcmControl::Undo(int account)
{
  return Matches(account) &&
         m_choice.Undo([this](const Selection& next) { return Queue(next); });
}

bool CPcmControl::CanUndo(int account)
{
  return Matches(account) && m_choice.CanUndo();
}

CPcmControl::Selection::View CPcmControl::Selected(int account)
{
  if (!Matches(account))
    return {};
  std::lock_guard lock(m_lock);
  if (m_session != m_boundSession || m_route != m_bound || !m_allowed ||
      !m_allowed->load(std::memory_order_acquire) || !m_sink.MatchesPcmOpening(m_output->opening))
    return {};
  return m_choice.Current();
}

void CPcmControl::Transfer(std::unique_ptr<CPcmMix>& active)
{
  // Only the mixer touches the pool lists. Wait for queued packets by
  // deferring a swap, never by blocking playback. A withdrawn version has
  // already stopped at the point of delivery. The owner collects a free
  // pool on its next change, so repeated edits cannot grow a discard list.
  if (m_previous && m_previous->m_freeSamples.size() != m_previous->m_allSamples.size())
    return;
  std::unique_lock lock(m_lock, std::try_to_lock);
  if (!lock.owns_lock() || !Pending())
    return;
  if (m_exchange && !m_sink.MatchesPcmOpening(m_exchange->Opening()))
    m_exchange->Revoke();
  m_previous.swap(active);
  active.swap(m_exchange);
  m_pending.store(false, std::memory_order_release);
}
} // namespace ActiveAE
