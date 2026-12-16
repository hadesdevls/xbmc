/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/ISubSettings.h"
#include "settings/lib/Setting.h"

#include <cstdint>
#include <vector>

class CServicesSettings : public ISubSettings
{
public:
  static void SettingOptionsChunkSizesFiller(const SettingConstPtr& setting,
                                             std::vector<IntegerSettingOption>& list,
                                             int& current);
  static void SettingOptionsBufferModesFiller(const SettingConstPtr& setting,
                                              std::vector<IntegerSettingOption>& list,
                                              int& current);
  static void SettingOptionsMemorySizesFiller(const SettingConstPtr& setting,
                                              std::vector<IntegerSettingOption>& list,
                                              int& current);
  //! The default of filecache.memorysize, in MB, for a machine with this much RAM in bytes (0 when
  //! unknown): from Kodi's 64 MB up to 2 GB, about 1/14 of the RAM at each step, among the setting's
  //! choices (FileCacheDefaults.h)
  static int DefaultMemorySize(uint64_t totalRam);
  static void SettingOptionsReadFactorsFiller(const SettingConstPtr& setting,
                                              std::vector<IntegerSettingOption>& list,
                                              int& current);
  static void SettingOptionsCacheChunkSizesFiller(const SettingConstPtr& setting,
                                                  std::vector<IntegerSettingOption>& list,
                                                  int& current);
  static void SettingOptionsSmbVersionsFiller(const SettingConstPtr& setting,
                                              std::vector<IntegerSettingOption>& list,
                                              int& current);
};
