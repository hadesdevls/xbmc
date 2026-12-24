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
#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING
{
//! The display that a picture was mastered on, in the units of HDR_OUTPUT_METADATA (CTA-861.3): what
//! a picture does not give, or gives out of the range of the field, is signaled as zero.
struct HDRMastering
{
  std::array<uint16_t, 8> xy{}; //!< x and y of red, green, blue and the white point, in 0.00002
  uint16_t max{0}; //!< cd/m2
  uint16_t min{0}; //!< 0.0001 cd/m2
  bool primaries{false};
  bool luminance{false};

  bool operator==(const HDRMastering&) const = default;

  template<class Picture>
  static HDRMastering Of(const Picture& picture)
  {
    HDRMastering m;
    if (!picture.hasDisplayMetadata)
      return m;
    const auto code = [](const auto& value, double steps) -> uint16_t
    {
      const double n = value.den ? std::round(value.num / static_cast<double>(value.den) * steps) : 0;
      return n >= 0 && n <= UINT16_MAX ? static_cast<uint16_t>(n) : 0;
    };
    const auto& display = picture.displayMetadata;
    m.primaries = display.has_primaries != 0;
    m.luminance = display.has_luminance != 0;
    if (m.primaries)
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 2; ++j)
          m.xy[2 * i + j] =
              code(i < 3 ? display.display_primaries[i][j] : display.white_point[j], 50000.0);
    if (m.luminance)
    {
      m.max = code(display.max_luminance, 1.0);
      m.min = code(display.min_luminance, 10000.0);
    }
    return m;
  }
};

//! The static metadata of a picture: its content light levels in cd/m2, and the display it was
//! mastered on. A missing value is signaled as zero, separately for each field.
struct HDRLight
{
  uint16_t cll{0};
  uint16_t fall{0};
  bool given{false};
  HDRMastering display{};

  bool operator==(const HDRLight&) const = default;

  template<class Picture>
  static HDRLight Of(const Picture& picture)
  {
    const HDRMastering display = HDRMastering::Of(picture);
    if (!picture.hasLightMetadata)
      return {0, 0, false, display};
    const auto value = [](unsigned int n) -> uint16_t { return n <= UINT16_MAX ? n : 0; };
    return {value(picture.lightMetadata.MaxCLL), value(picture.lightMetadata.MaxFALL), true,
            display};
  }

  //! As it is signaled: at most the limit of the user, and a missing value is a zero like another
  HDRLight Limited(uint16_t limit) const
  {
    return {std::min(cll, limit), std::min(fall, limit), true,
            {display.xy, std::min(display.max, limit), display.min, true, true}};
  }

  //! The fields of hdr_metadata_infoframe that say it. The driver copies the three primaries to the
  //! InfoFrame in the order given here. CTA-861 has the display tell them apart by their values, but
  //! HEVC and SMPTE ST 2086 list them green, blue, red, and a display that expects that order is
  //! given it.
  template<class InfoFrame>
  void Fill(InfoFrame& frame) const
  {
    for (int i = 0; i < 3; ++i)
    {
      const int primary = (i + 1) % 3;
      frame.display_primaries[i].x = display.xy[2 * primary];
      frame.display_primaries[i].y = display.xy[2 * primary + 1];
    }
    frame.white_point.x = display.xy[6];
    frame.white_point.y = display.xy[7];
    frame.max_display_mastering_luminance = display.max;
    frame.min_display_mastering_luminance = display.min;
    frame.max_cll = cll;
    frame.max_fall = fall;
  }
};

//! Kept in the same slot as the picture. Only a picture drawn as it is supplies both to the output.
struct HDRFrame
{
  HDRLight light;
  std::optional<std::array<uint8_t, 27>> plus;
};
} // namespace KODI::WINDOWING
