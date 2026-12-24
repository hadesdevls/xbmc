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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: the safe picture, a signal that every screen takes, for one that shows nothing: 1920x1080 at 60 Hz, RGB,
 *        8 bits, with no Dolby Vision, no HDR, no variable refresh rate and no 3D
 *
 * It is some settings with a value of their own for a while. What they had is kept beside the settings of the profile
 * (Text()), and there it is until somebody goes back to it, or says that the safe picture stays: a start of Kodi does
 * not end it. The output that Kodi uses stays: it is another screen, not another picture. And so does "Dolby Vision on
 * this Radeon": it is a word of the boot menus, for the next start, whose change is written there and asks whether to
 * restart, and with native Dolby Vision off, and HDR over its transport, nothing goes out that way.
 *
 * Nothing of Kodi is here: a test on the host runs it, and looks there that every setting that may leave the screen
 * black (SettingsList.h) is in VALUES, with a value that settings.xml has for it.
 */
namespace KODI::SETTINGS::SAFE_SIGNAL
{

struct Value
{
  std::string_view id;
  std::string_view value;
};

constexpr std::string_view SCREEN_MODE = "videoscreen.screenmode";

//! In the order in which they are given: first what the menus and the films are sent in, the mode at the end
inline constexpr std::array VALUES{
    Value{"videoscreen.hadesdvmenus", "false"},
    Value{"videoscreen.hadesdvsdrvideo", "false"},
    Value{"videoscreen.hadesdvllalways", "false"},
    Value{"videoscreen.hadesdvlowlatency", "false"},
    Value{"videoscreen.hadesdvhdmi14b", "false"},
    Value{"videoscreen.hadesdvconverter", "0"},
    Value{"videoscreen.hadesdvtransport", "2"},
    Value{"videoscreen.hadesdvavibt2020", "false"},
    Value{"videoscreen.hadesdv1080", "false"},
    Value{"videoscreen.hadesdvprofile20", "false"},
    Value{"videoscreen.hadesdvtrydisplay", "false"},
    Value{"videoscreen.hadesdvnative", "false"},
    Value{"videoscreen.hadeshdr10plusdp", "false"},
    Value{"videoscreen.hadeshdr10menus", "false"},
    Value{"videoscreen.hadessdrashdr10", "0"},
    Value{"videoscreen.hadeshdr10tunnelall", "false"},
    Value{"videoscreen.hadeshdr10tunnel", "false"},
    Value{"videoscreen.hadeshdrrgb12", "false"},
    Value{"videoscreen.hadeshdr420", "0"},
    Value{"videoscreen.hadeshdrdepth", "8"},
    Value{"videoscreen.hadeshdrmorebits", "false"},
    Value{"videoscreen.hadeshdrdeepcolour", "false"},
    Value{"videoscreen.hadeshdrgmp", "false"},
    Value{"winsystem.ishdrdisplay", "false"},
    Value{"videoscreen.stereoscopicmode", "0"},
    Value{"videoscreen.hades3doutput", "0"},
    Value{"videoscreen.hades3dcolour", "0"},
    Value{"videoscreen.hadesvrrvideomode", "0"},
    Value{"videoscreen.hadesamdhdr10plusvrr", "false"},
    Value{"videoscreen.hadeshdmivrr", "false"},
    Value{"videoscreen.hadesaviunderscan", "false"},
    Value{"videoscreen.hadespassivedeep", "false"},
    Value{"videoscreen.hadesfloatoutput", "false"},
    Value{"videoscreen.10bitsurfaces", "0"},
    Value{"videoscreen.hadesmaxbpc", "8"},
    Value{"videoscreen.hadescolorformat", "1"},
    Value{"videoscreen.hadessdrbt2020", "false"},
    Value{"videoscreen.hadestry48hz", "false"},
    Value{"videoscreen.whitelist", ""},
    // (a film does not take the screen to another mode either)
    Value{"videoplayer.hadesadjustresolution", "false"},
    Value{"videoplayer.adjustrefreshrate", "0"},
    Value{"videoscreen.resolution", "16"},
    Value{SCREEN_MODE, "0192001080060.00000pstd"},
};

//! What may leave the screen black and is left as it is, with the reason above
inline constexpr std::array NOT_TOUCHED{
    std::string_view{"videoscreen.monitor"},
    std::string_view{"videoscreen.screen"},
    std::string_view{"videoscreen.hadesdvdce"},
};

inline const Value* Find(std::string_view id)
{
  const auto it = std::ranges::find(VALUES, id, &Value::id);
  return it != VALUES.end() ? &*it : nullptr;
}

//! What a setting had; with no value, the one that Kodi comes with (so that one that changes with it follows)
struct Kept
{
  std::string id;
  std::optional<std::string> value;
  bool operator==(const Kept&) const = default;
};
using KeptAll = std::vector<Kept>;

inline constexpr std::string_view FIRST_LINE = "hades-signal 1";
inline constexpr std::string_view LAST_LINE = "end";
inline constexpr size_t MOST_BYTES = 64 * 1024;

inline bool OneLine(std::string_view text)
{
  return std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

//! "id<TAB>value" on each line, or "id" alone
inline std::string Text(const KeptAll& all)
{
  std::string text(FIRST_LINE);
  text += '\n';
  for (const Kept& one : all)
  {
    if (!Find(one.id) || (one.value && !OneLine(*one.value)))
      continue;
    text += one.id;
    if (one.value)
      text += '\t' + *one.value;
    text += '\n';
  }
  text += LAST_LINE;
  text += '\n';
  return text;
}

//! Whole or not at all: only of the settings above, each one once
inline std::optional<KeptAll> Parse(std::string_view text)
{
  const auto line = [&text]() -> std::optional<std::string_view>
  {
    const size_t end = text.find('\n');
    if (end == std::string_view::npos)
      return std::nullopt;
    const std::string_view out = text.substr(0, end);
    text.remove_prefix(end + 1);
    return out;
  };
  if (text.size() > MOST_BYTES || line() != FIRST_LINE)
    return std::nullopt;
  KeptAll all;
  while (const auto one = line())
  {
    if (*one == LAST_LINE)
      return text.empty() ? std::optional(all) : std::nullopt;
    const size_t tab = one->find('\t');
    Kept kept{std::string(one->substr(0, tab)), std::nullopt};
    if (tab != std::string_view::npos)
      kept.value = one->substr(tab + 1);
    if (!Find(kept.id) || (kept.value && !OneLine(*kept.value)) ||
        std::ranges::any_of(all, [&kept](const Kept& k) { return k.id == kept.id; }))
      return std::nullopt;
    all.push_back(std::move(kept));
  }
  return std::nullopt;
}

} // namespace KODI::SETTINGS::SAFE_SIGNAL
