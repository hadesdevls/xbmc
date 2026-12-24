/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ActiveAEBuffer.h"
#include "cores/AudioEngine/Utils/AEPeqProcessor.h"
#include "cores/AudioEngine/Utils/PcmPause.h"

#include <atomic>
#include <mutex>

namespace ActiveAE
{
// Only the sink accesses the tail. It contains device bytes, never filter state.
// A replacement on the same device gets its own history and permission.
struct PcmHistory
{
  const uint64_t opening;
  const std::shared_ptr<std::atomic<bool>> active{std::make_shared<std::atomic<bool>>(true)};
  AE::PCMPAUSE::CWrittenTail tail;
  std::vector<uint8_t> interrupted;
};

// Copies kept for a resume share the permission, but have their own packets.
// They cannot take packets away from the mixer while the player is paused.
class CPcmCopyPool : public CActiveAEBufferPool
{
public:
  CPcmCopyPool(const AEAudioFormat& device, std::shared_ptr<PcmHistory> history)
    : CActiveAEBufferPool(device), m_history(std::move(history))
  {
  }
  bool AllowsPcm(uint64_t opening, std::shared_ptr<PcmHistory>* remember = nullptr) const override;
  const std::shared_ptr<PcmHistory>& History() const { return m_history; }

protected:
  const std::shared_ptr<PcmHistory> m_history;
};

// Prepared away from playback. Only the mixer owns the filter history. The
// sink sees completed samples and a revocable permission for this opening.
class CPcmMix final : public CPcmCopyPool
{
public:
  static std::unique_ptr<CPcmMix> Prepare(const AE::PEQ::Selection& selection,
                                         const AEAudioFormat& input,
                                         const AEAudioFormat& device,
                                         AEQuality quality,
                                         unsigned int durationMs,
                                         unsigned int rewindFrames = 0);
  ~CPcmMix() override;
  void Revoke() { m_active->store(false, std::memory_order_release); }
  void Discontinuity() { m_processor->Discontinuity(); }
  CSoundPacket* Render(const CSoundPacket& original,
                       int programFrames,
                       const AEAudioFormat& input,
                       const AEAudioFormat& device);
  void Finish(CSampleBuffer& original);
  uint64_t Opening() const { return m_processor->Destination().opening; }

private:
  CPcmMix(std::unique_ptr<AE::PEQ::Processor> processor,
          const AEAudioFormat& input,
          const AEAudioFormat& device);
  const AEAudioFormat m_input;
  std::unique_ptr<AE::PEQ::Processor> m_processor;
  std::unique_ptr<IAEResample> m_convert;
  std::unique_ptr<CSoundPacket> m_work;
  friend class CPcmControl;
  const std::shared_ptr<std::atomic<bool>> m_active{m_history->active};
};

class CActiveAESink;

// Account and import operations belong to the local profile owner. Only the
// immutable import ticket may leave it. The mixer never reads the selection.
class CPcmControl
{
public:
  explicit CPcmControl(const CActiveAESink& sink) : m_sink(sink) {}
  using Selection = AE::PEQ::Selection;
  using Ticket = Selection::Ticket;

  std::optional<AE::PEQ::Output> Bind(int account);
  void Unbind();
  bool IsCurrent(const AE::PEQ::Output& output) const
  {
    return m_output && *m_output == output && Matches(output.account);
  }
  Ticket Begin(int account, const AE::PEQ::Limits& limits);
  bool Cancel(const Ticket& ticket) { return m_choice.Cancel(ticket); }
  bool Confirm(int account, const Ticket& ticket, const AE::PEQ::Import::Candidate& candidate);
  bool Disable(int account);
  bool Undo(int account);
  bool CanUndo(int account);
  Selection::View Selected(int account);

  // Engine only. Publish after configuring the sink and withdraw before
  // releasing it. Accept a prepared revision between two batches of samples.
  void Publish(const AEAudioFormat& input,
               const AEAudioFormat& device,
               AEQuality quality,
               unsigned int durationMs);
  void Withdraw();
  // Invalidate the outgoing user even when opening the login screen leaves
  // the same audio engine, device and master profile in place.
  void LeaveProfile();
  bool Pending() const { return m_pending.load(std::memory_order_acquire); }
  void Transfer(std::unique_ptr<CPcmMix>& active);

private:
  struct Route
  {
    AEAudioFormat input;
    AEAudioFormat device;
    AEQuality quality;
    unsigned int durationMs;
  };
  void RevokeLocked();
  bool Matches(int account) const;
  bool Queue(const Selection& next);
  const CActiveAESink& m_sink;

  // Owner thread.
  Selection m_choice;
  std::optional<AE::PEQ::Output> m_output;
  std::shared_ptr<const Route> m_bound;
  uint64_t m_boundSession{};
  // Shared. No allocation or waiting on the mixing path.
  mutable std::mutex m_lock;
  std::shared_ptr<const Route> m_route;
  uint64_t m_session{1};
  std::shared_ptr<std::atomic<bool>> m_allowed;
  // The version it replaced, for the packets that still wait for the device.
  std::shared_ptr<std::atomic<bool>> m_outgoing;
  std::unique_ptr<CPcmMix> m_exchange;
  std::atomic<bool> m_pending{false};
  // Engine only. Keep a previous pool alive until the last write returns.
  std::unique_ptr<CPcmMix> m_previous;
};
} // namespace ActiveAE
