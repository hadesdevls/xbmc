/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: a 3D film that goes out with fewer lines, because the display says that it takes that layout only up to
 *        1080p (STEREO::Allowed::fewerLines): it is said, and the 2160p can be kept there and then, by whoever knows
 *        that the display is then switched to 3D by hand (or by Hades, a projector that it controls over the network)
 *
 * It is asked while the film plays, and nothing changes until it is answered: "stay" is remembered for that display,
 * "keep" is the setting (videoscreen.hades3doutput, "Automatic, keep 2160p"). With no answer in time the film goes on
 * as it is, and it is asked again the next time that Kodi starts. StereoLines.cpp asks; what is decided is here, with
 * no Kodi in it.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::GBM::STEREO_LINES
{

//! What goes out, and what could
struct Lines
{
  bool sideBySide = false; //!< else one eye above the other
  int width = 0; //!< of the mode that it goes out in
  int height = 0;
  int fullWidth = 0; //!< of the mode that Kodi chose for the film
  int fullHeight = 0;

  bool operator==(const Lines&) const = default;
};

//! "960x1080": what each eye has of a frame of that size
inline std::string EyeText(bool sideBySide, int width, int height)
{
  return std::to_string(sideBySide ? width / 2 : width) + "x" + std::to_string(sideBySide ? height : height / 2);
}

//! The displays that stay as they are, by the hash of their EDID: "0123456789abcdef,..."
constexpr size_t MOST_DISPLAYS = 16;

inline std::string DisplayText(uint64_t display)
{
  char text[17];
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(display));
  return text;
}

inline std::vector<std::string> DisplaysOf(std::string_view kept)
{
  std::vector<std::string> displays;
  while (!kept.empty())
  {
    const std::string_view one = kept.substr(0, kept.find(','));
    kept.remove_prefix(std::min(kept.size(), one.size() + 1));
    if (one.size() == 16 && one.find_first_not_of("0123456789abcdef") == std::string_view::npos)
      displays.emplace_back(one);
  }
  return displays;
}

inline bool Stays(std::string_view kept, uint64_t display)
{
  const auto displays = DisplaysOf(kept);
  return std::find(displays.begin(), displays.end(), DisplayText(display)) != displays.end();
}

//! ... with one more, the last that was answered at the end; the oldest go
inline std::string WithDisplay(std::string_view kept, uint64_t display)
{
  auto displays = DisplaysOf(kept);
  std::erase(displays, DisplayText(display));
  displays.push_back(DisplayText(display));
  std::string text;
  for (size_t i = displays.size() > MOST_DISPLAYS ? displays.size() - MOST_DISPLAYS : 0; i < displays.size(); ++i)
    text += (text.empty() ? "" : ",") + displays[i];
  return text;
}

//! What the answer does
enum class Answer
{
  KEEP, //!< the full lines, from now on
  STAY, //!< as it is, on this display
  NOTHING, //!< nobody said anything: as it is, and asked again another day
};
struct Answered
{
  bool setting = false; //!< the setting goes to "Automatic, keep 2160p", and the mode is chosen again
  std::string kept; //!< the displays that stay as they are
};
inline Answered What(Answer answer, std::string_view kept, uint64_t display)
{
  if (answer == Answer::KEEP)
    return {true, std::string(kept)};
  return {false, answer == Answer::STAY ? WithDisplay(kept, display) : std::string(kept)};
}

//! How long the question stays
constexpr int ASK_SECONDS = 25;

/*!
 * \brief A 3D video goes out so on that display (the hash of its EDID; 0: not known): asked, where it is due. Never
 *        blocks: the question is a job's (the thread that sets modes)
 */
void GoesOut(const Lines& lines, uint64_t display);

} // namespace KODI::WINDOWING::GBM::STEREO_LINES
