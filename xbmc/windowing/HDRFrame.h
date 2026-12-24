/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING
{
//! Content light levels in cd/m2. A missing value is signaled as zero, separately for each field.
struct HDRLight
{
  uint16_t cll{0};
  uint16_t fall{0};
  bool given{false};

  bool operator==(const HDRLight&) const = default;

  template<class Picture>
  static HDRLight Of(const Picture& picture)
  {
    if (!picture.hasLightMetadata)
      return {};
    const auto value = [](unsigned int n) -> uint16_t { return n <= UINT16_MAX ? n : 0; };
    return {value(picture.lightMetadata.MaxCLL), value(picture.lightMetadata.MaxFALL), true};
  }

  HDRLight Limited(uint16_t limit) const
  {
    return {std::min(cll, limit), std::min(fall, limit), true};
  }
};

//! Kept in the same slot as the picture. Only a picture drawn as it is supplies both to the output.
struct HDRFrame
{
  HDRLight light;
  std::optional<std::array<uint8_t, 27>> plus;
};
} // namespace KODI::WINDOWING
