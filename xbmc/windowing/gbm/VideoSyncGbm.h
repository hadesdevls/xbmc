/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/DispResource.h"
#include "windowing/VideoSync.h"

#include <atomic>

class CWinSystemBase;

class CVideoSyncGbm : public CVideoSync, IDispResource
{
public:
  explicit CVideoSyncGbm(CVideoReferenceClock* clock);
  CVideoSyncGbm() = delete;
  ~CVideoSyncGbm() override = default;

  // CVideoSync overrides
  bool Setup() override;
  void Run(CEvent& stopEvent) override;
  void Cleanup() override;
  float GetFps() override;
  void RefreshChanged() override;

  // IDispResource overrides
  void OnResetDisplay() override;

private:
  //! Hades: the vblanks of Kodi's clock at the times of the flips of a video at its own rate with
  //! VRR, where Kodi times them (CWinSystemGbm::VrrClockSlots(), windowing/gbm/VrrVideo.h)
  void RunVrrSlots(CEvent& stopEvent, int64_t first, double period);

private:
  int m_fd = -1;
  uint32_t m_crtcId = 0;
  uint64_t m_sequence = 0;
  std::atomic<bool> m_abort{false};

  CWinSystemBase* m_winSystem;
};
