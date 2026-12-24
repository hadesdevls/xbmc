/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIWindow.h"

#if defined(TARGET_LINUX)
#include "utils/BackgroundReading.h"

#include "platform/linux/HwmonSensors.h"
#endif

#include <string>
#include <vector>

class CGUIWindowSystemInfo : public CGUIWindow
{
public:
  CGUIWindowSystemInfo(void);
  ~CGUIWindowSystemInfo(void) override;
  bool OnMessage(CGUIMessage& message) override;
  void FrameMove() override;
private:
  int  m_section;
  void ResetLabels();
  void SetControlLabel(int id, const char *format, int label, int info);
  void LoadPrivacyPolicy();
  void SetSensorLabels(int id);
  std::vector<std::string> m_diskUsage;
  bool m_privacyPolicyLoaded{false};
#if defined(TARGET_LINUX)
  //! Hades: the fans and temperatures of the PC, read away from the thread that draws: a drive can
  //! take its time to answer
  KODI::UTILS::CBackgroundReading<std::vector<KODI::PLATFORM::LINUX::HWMON::Reading>> m_sensors;
#endif
};

