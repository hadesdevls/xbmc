/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "SystemInfoLine.h"
#include "guilib/GUIWindow.h"

#if defined(TARGET_LINUX)
#include "utils/BackgroundReading.h"

#include "platform/linux/HwmonSensors.h"
#endif

#include <array>
#include <optional>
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
  static constexpr int CONTROL_TEXT_START = 2;
  static constexpr int CONTROL_TEXT_END = 13; // 12 lines
  int  m_section;
  void ResetLabels();
  void SetControlLabel(int id, const char *format, int label, int info);
  //! Hades: a line of the page; where the skin has the controls of the values (m_columns), its name
  //! in one and its value in the other
  void SetLine(int id, const std::string& text);
  void SetColumns(int id, const KODI::SYSTEMINFO::Line& line);
  void SetDiskLabels(int id);
  void LoadPrivacyPolicy();
  void SetSensorLabels(int id);
  std::vector<std::string> m_diskUsage;
  bool m_privacyPolicyLoaded{false};
  bool m_columns{false};
  //! what the two columns say
  std::array<std::optional<KODI::SYSTEMINFO::Line>, CONTROL_TEXT_END - CONTROL_TEXT_START + 1>
      m_shown;
#if defined(TARGET_LINUX)
  //! Hades: the fans and temperatures of the PC, read away from the thread that draws: a drive can
  //! take its time to answer
  KODI::UTILS::CBackgroundReading<std::vector<KODI::PLATFORM::LINUX::HWMON::Reading>> m_sensors;
#endif
};

