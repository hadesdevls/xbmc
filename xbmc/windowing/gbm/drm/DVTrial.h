/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

/*
 * Hades (since 3.0): the trial of a way of sending native Dolby Vision, or HDR10+, that nobody can
 * promise for the display in use (CWinSystemGbm::RunDVTrial()). The person starts it, a test pattern
 * goes out that way for a few seconds, and a question that goes away by itself asks whether it shows.
 * What the trial allows is allowed in memory only, while it runs: a power cut, a Kodi that ends, a
 * display that goes or nobody at the remote control leave everything as it was. Only a Yes is kept,
 * for that display.
 *
 * Pure, so that a host test can ask it; the converter behind the output keeps its own answers, with
 * who the converter is (DVConverter.h).
 */
namespace KODI::WINDOWING::GBM::DV_TRIAL
{

//! What is tried
enum class Way
{
  NONE = 0,
  CONVERTER, //!< through the DisplayPort to HDMI converter behind the output (DVConverter.h)
  RASTER_1080, //!< at 1920x1080 (DVBRIDGE::Rasters, videoscreen.hadesdv1080)
  //! HDR10+ through a DisplayPort connector of i915 or xe (CHDR10PlusOutput::OnRequest(),
  //! videoscreen.hadeshdr10plusdp)
  HDR10PLUS_DP,
  //! of a 3D film of profile 20 that plays one view, in 2D (DVBRIDGE::NativeProfile(),
  //! videoscreen.hadesdvprofile20)
  PROFILE_20,
  //! to a display whose Dolby Vision block is of a version that nobody here knows
  //! (CDisplayInfo::DolbyVisionUnknownVersion(), videoscreen.hadesdvtrydisplay)
  DISPLAY,
};

//! What is tried is a way of sending native Dolby Vision
constexpr bool IsNative(Way way)
{
  return way == Way::CONVERTER || way == Way::RASTER_1080 || way == Way::PROFILE_20 ||
         way == Way::DISPLAY;
}

//! How it ended
enum class End
{
  LEFT, //!< the person left it, or Kodi ends: nothing is said
  INTERRUPTED, //!< the output, the video or the question changed (said): nothing is known
  NO_PATTERN, //!< the test pattern could not be played (said)
  NO_NATIVE, //!< native output (or HDR10+) did not go out
  NO, //!< it did, and the person said No, or nothing
  YES, //!< it did, and the person said Yes
};

//! ... and the person was asked, so there is an answer
constexpr bool Answered(End end)
{
  return end == End::NO || end == End::YES;
}

//! The name of a way in the file of the answers; empty for one that keeps none there
constexpr std::string_view NameOf(Way way)
{
  return way == Way::RASTER_1080    ? "1080p"
         : way == Way::HDR10PLUS_DP ? "hdr10plus"
         : way == Way::PROFILE_20   ? "profile20"
         : way == Way::DISPLAY      ? "display"
                                    : std::string_view();
}

//! The answers kept, the latest last: "<way> <display>" of every Yes that stands
using Kept = std::vector<std::string>;
constexpr size_t KEPT_LIMIT = 64;

//! ... the one of a way with a display (16 hexadecimal digits of the SHA-256 of its EDID); empty
//! where nothing can be kept: no display known, or no way
inline std::string EntryOf(Way way, std::string_view display)
{
  const std::string_view name = NameOf(way);
  const bool known = display.size() == 16 &&
                     std::all_of(display.begin(), display.end(), [](char c)
                                 { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
  return name.empty() || !known ? std::string()
                                : std::string(name) + " " + std::string(display);
}

inline bool IsKept(const Kept& kept, Way way, std::string_view display)
{
  const std::string entry = EntryOf(way, display);
  return !entry.empty() && std::find(kept.begin(), kept.end(), entry) != kept.end();
}

//! \p kept after the answer for a way with a display: a Yes is the latest, anything else takes it out
inline Kept Answer(Kept kept, Way way, std::string_view display, bool yes)
{
  const std::string entry = EntryOf(way, display);
  if (entry.empty())
    return kept;
  std::erase(kept, entry);
  if (yes)
    kept.push_back(entry);
  if (kept.size() > KEPT_LIMIT)
    kept.erase(kept.begin(), kept.end() - static_cast<std::ptrdiff_t>(KEPT_LIMIT));
  return kept;
}

//! The file: an entry a line. A line of another form is left out (edited by hand, or cut short).
inline Kept ReadKept(std::string_view text)
{
  Kept kept;
  while (!text.empty())
  {
    const size_t end = text.find('\n');
    const std::string_view line = text.substr(0, end);
    // (a last line without its end is one that was cut short)
    if (end == std::string_view::npos)
      break;
    text = text.substr(end + 1);
    for (const Way way : {Way::RASTER_1080, Way::HDR10PLUS_DP, Way::PROFILE_20, Way::DISPLAY})
    {
      const size_t space = line.find(' ');
      if (space != std::string_view::npos && EntryOf(way, line.substr(space + 1)) == line)
        kept = Answer(std::move(kept), way, line.substr(space + 1), true);
    }
  }
  return kept;
}

inline std::string WriteKept(const Kept& kept)
{
  std::string text;
  for (const std::string& entry : kept)
    text += entry + "\n";
  return text;
}

//! What is said, to whoever the person gives it, of a display that showed Dolby Vision although its
//! block is not known: this and nothing else, in English whatever the language of the interface.
//! Nothing names the person, the device on its network or the display's serial number.
struct DisplayReport
{
  std::string system; //!< LibreELEC Hades and its version
  std::string driver; //!< of the graphics card, and the kernel
  std::string make;
  std::string model;
  std::string size; //!< what went out
  std::string edid; //!< its shape and its Dolby Vision block (CDisplayInfo::EdidShape())
};

inline std::string ReportText(const DisplayReport& report)
{
  return "A display with a Dolby Vision block of an unknown version shows Dolby Vision\n\n"
         "System: " + report.system + "\nGraphics driver: " + report.driver +
         "\nDisplay: " + report.make + " " + report.model +
         "\nSent: Dolby Vision Standard at " + report.size +
         "\nSeen: the test pattern, with its colours right (the person said Yes)\nEDID: " +
         report.edid + "\n";
}

} // namespace KODI::WINDOWING::GBM::DV_TRIAL
