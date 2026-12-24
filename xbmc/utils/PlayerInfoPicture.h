/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfiles.h"

#include <cmath>
#include <string>
#include <string_view>

namespace KODI::UTILS::PLAYERINFO
{
//! Capture the same decisions that produce the two labels on the Video page.
//! The label numbers are independent of the viewer's language. Zero means
//! no method, curve or confirmed transport for the picture.
struct PictureProcessing
{
  int scaling{};
  int method{};
  int mapping{};
  int curve{}; // 1 + dvbridge_hdr10_curve
  int transport{}; // 1 for TV-led, 2 for low latency
};

//! One versioned property under the detail revision. Do not join separately
//! refreshed display, video and profile properties in a second reader.
//! Only fixed codes and numbers belong here. Never include profile names,
//! display identifiers, settings, file data or a translated description.
inline std::string PictureDetails(std::string_view source,
                                  bool plus,
                                  int profile,
                                  int compatibility,
                                  std::string_view layers,
                                  int width,
                                  int height,
                                  double fps,
                                  const PictureProcessing& processing,
                                  std::string_view signal,
                                  double hz,
                                  const KODI::SETTINGS::PROFILES::Decision* decision)
{
  namespace P = KODI::SETTINGS::PROFILES;
  const auto rate = [](double value)
  {
    return value > 0 && value <= 1000 ? static_cast<int>(std::lround(value * 1000)) : 0;
  };
  const bool dv = source == "dolbyvision";
  const bool size = width > 0 && height > 0 && width <= P::MAX_PIXELS && height <= P::MAX_PIXELS;

  std::string out;
  out.reserve(128);
  const auto number = [&out](int value)
  {
    out += ':';
    out += std::to_string(value);
  };
  out += "1|";
  if (dv)
    out += "dv";
  else if (source == "hdr10plus" || (source == "hdr10" && plus))
    out += "hdr10plus";
  else if (source == "hdr10" || source == "hlg" || source == "sdr")
    out += source;
  else
    out += '-';
  number(dv && profile > 0 && profile <= 127 ? profile : 0);
  number(dv && (profile == 8 || profile == 10 || profile == 20) && compatibility > 0 &&
                 compatibility <= 15
             ? compatibility
             : 0);
  out += ':';
  if (dv && (layers == "FEL" || layers == "FELGAP" || layers == "MEL" ||
             layers == "MELSKIP" || layers == "BL"))
    out += layers;
  else
    out += '-';
  number(size ? width : 0);
  number(size ? height : 0);
  number(rate(fps));

  out += '|';
  out += std::to_string(processing.scaling);
  number(processing.method);
  number(processing.mapping);
  number(processing.curve);

  out += '|';
  if (signal == "dv" || signal == "pq" || signal == "hlg" || signal == "hdr10plus" ||
      signal == "sdr" || signal == "hdrgamma")
    out += signal;
  else
    out += '-';
  number(signal == "dv" ? processing.transport : 0);
  number(rate(hz));

  out += '|';
  if (!decision || !decision->on || (!decision->count && !decision->forced))
  {
    out += '-';
    return out;
  }
  const auto& d = *decision;
  out += d.forced ? "manual" : "auto";
  number(d.profile + 1);
  number(static_cast<int>(d.count));
  if (!d.forced && d.profile >= 0)
  {
    out += ':';
    out += P::KeyOf(d.format).key;
    number(d.matched.width);
    number(d.matched.height);
    number(d.matched.scan == P::Scan::PROGRESSIVE ? 1 :
           d.matched.scan == P::Scan::INTERLACED ? 2 : 0);
    number(d.matched.milliFps);
    number(d.peak.any ? 0 : d.peak.above);
    number(d.peak.any ? 0 : d.peak.upTo);
    number(d.display);
  }
  return out;
}
} // namespace KODI::UTILS::PLAYERINFO
