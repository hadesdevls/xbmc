/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/guiinfo/GUIInfoProvider.h"
#include "utils/BackgroundReading.h"
#include "utils/Temperature.h"

#include <atomic>

namespace KODI::GUILIB::GUIINFO
{

class CGUIInfo;

class CSystemGUIInfo : public CGUIInfoProvider
{
public:
  CSystemGUIInfo();
  ~CSystemGUIInfo() override = default;

  // KODI::GUILIB::GUIINFO::IGUIInfoProvider implementation
  bool InitCurrentItem(CFileItem* item) override;
  bool GetLabel(std::string& value,
                const CFileItem* item,
                int contextWindow,
                const CGUIInfo& info,
                std::string* fallback) const override;
  bool GetInt(int& value,
              const CGUIListItem* item,
              int contextWindow,
              const CGUIInfo& info) const override;
  bool GetBool(bool& value,
               const CGUIListItem* item,
               int contextWindow,
               const CGUIInfo& info) const override;

  float GetFPS() const { return m_fps.load(std::memory_order_relaxed); }
  void UpdateFPS();

private:
  std::string GetSystemHeatInfo(int info) const;

  static const int SYSTEM_HEAT_UPDATE_INTERVAL = 60000;

  //! Hades: each temperature read where a label asks for it, at most once in the interval, and
  //! never on the thread that draws the GUI and presents the frames of a video
  //! (CBackgroundReading: LibreELEC's gputemp runs nvidia-smi, which held that thread ~100 ms)
  mutable KODI::UTILS::CBackgroundReading<CTemperature> m_cpuTemp;
  mutable KODI::UTILS::CBackgroundReading<CTemperature> m_gpuTemp;
  int m_fanSpeed = 0;
  //! Set by the application's thread once a second (UpdateFPS()), read on any thread (System.FPS)
  std::atomic<float> m_fps{0.0f};
  unsigned int m_frameCounter = 0;
  unsigned int m_lastFPSTime = 0;
};

} // namespace KODI::GUILIB::GUIINFO
