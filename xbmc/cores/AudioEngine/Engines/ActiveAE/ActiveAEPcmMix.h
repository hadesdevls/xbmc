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

#include <atomic>

namespace ActiveAE
{
// Prepared away from playback. Only the mixer owns the filter history. The
// sink sees completed samples and a revocable permission for this opening.
class CPcmMix final : public CActiveAEBufferPool
{
public:
  static std::unique_ptr<CPcmMix> Prepare(const AE::PEQ::Selection& selection,
                                         const AEAudioFormat& input,
                                         const AEAudioFormat& device,
                                         AEQuality quality,
                                         unsigned int durationMs);
  ~CPcmMix() override;
  bool AllowsPcm(uint64_t opening) const override;
  void Revoke() { m_active.store(false, std::memory_order_release); }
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
  std::atomic<bool> m_active{true};
};
} // namespace ActiveAE
