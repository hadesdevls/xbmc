/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"

#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <string_view>

/*!
 * \file
 * \brief Hades: the names of the files of calibration that come from a phone (WebCalibration.cpp). A name is only that:
 *        nothing in it leads out of the folder, is hidden, or could not be copied to another computer. Pure logic: a host
 *        test runs it (tools/regress of LibreELEC, hades-web).
 */
namespace HADESWEB
{

inline constexpr size_t MOST_FILE_NAME = 80; //!< bytes of a name that is given here, with its end
inline constexpr size_t MOST_SHOWN = 64; //!< files of the folder that are told, also of those that somebody copied there

//! What the names of the files end in (the setting takes the same ones)
inline constexpr std::array<std::string_view, 5> ENDS{".cube", ".3dl", ".3dlut", ".cal", ".clf"};

//! What those of the corrections for a meter end in: they are of what it reads, not of the picture
inline constexpr std::array<std::string_view, 2> METER_ENDS{".ccss", ".ccmx"};

/*!
 * \brief ... by the word that it begins with; empty: it is none of them
 *
 * Only that. What is in it is for hades-meter, which reads it whole away from everything else.
 */
inline std::string_view EndOfCorrection(std::string_view text)
{
  if (text.find('\0') != std::string_view::npos)
    return {};
  text.remove_prefix(std::min(text.find_first_not_of(" \t\r\n"), text.size()));
  const bool alone = text.size() > 4 && std::string_view(" \t\r\n").find(text[4]) != std::string_view::npos;
  return !alone ? std::string_view{} : text.starts_with("CCSS") ? METER_ENDS[0] : text.starts_with("CCMX") ? METER_ENDS[1] : std::string_view{};
}

//! ... by the format that was found in it (dvbridge_lut.h: DVBRIDGE_LUT_*)
inline constexpr std::string_view EndOf(int format)
{
  return format == 2 ? ".3dl" : format == 3 ? ".3dlut" : format == 4 ? ".cal" : format == 5 ? ".clf" : ".cube";
}

inline bool EndsIn(std::string_view name, std::string_view end)
{
  return name.size() > end.size() &&
         std::ranges::equal(name.substr(name.size() - end.size()), end,
                            [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a - 'A' + 'a' : a) == b; });
}

//! Whether it is the name of one of the files of the folder: a line of text, with no folder in it, that is not hidden
inline bool IsFileName(std::string_view name)
{
  return !name.empty() && name.size() <= 255 && name[0] != '.' && IsLine(name) &&
         name.find_first_of("/\\") == std::string_view::npos &&
         std::ranges::any_of(ENDS, [&name](std::string_view end) { return EndsIn(name, end); });
}

/*!
 * \brief The name that a file of a phone gets here, with the end of what it is
 *
 * Without the folders that it came with, and with a space in the place of what a name cannot have on another computer.
 */
inline std::string CleanFileName(std::string_view name, std::string_view end)
{
  if (const size_t folder = name.find_last_of("/\\"); folder != std::string_view::npos)
    name.remove_prefix(folder + 1);
  const auto its = [&name](std::string_view one) { return EndsIn(name, one); };
  if (const auto one = std::ranges::find_if(ENDS, its); one != ENDS.end())
    name.remove_suffix(one->size());
  else if (const auto other = std::ranges::find_if(METER_ENDS, its); other != METER_ENDS.end())
    name.remove_suffix(other->size());
  std::string out;
  for (const char c : name)
  {
    const bool bad = static_cast<unsigned char>(c) < 0x20 || c == 0x7F || std::string_view(":*?\"<>|").find(c) != std::string_view::npos;
    if (const char put = bad ? ' ' : c; put != ' ' || (!out.empty() && out.back() != ' '))
      out += put;
  }
  if (const size_t most = MOST_FILE_NAME - 8; out.size() > most)
  {
    size_t at = most;
    while (at && (static_cast<unsigned char>(out[at]) & 0xC0) == 0x80)
      --at;
    out.resize(at);
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
    out.pop_back();
  out.erase(0, std::min(out.find_first_not_of(". "), out.size()));
  if (out.empty() || !IsUtf8(out))
    out = "Calibration";
  return out.append(end);
}

//! That name, or with a number after it where there is one with it: a file is never written over another
inline std::string FreeName(const std::string& name, const std::function<bool(const std::string&)>& taken)
{
  if (!taken(name))
    return name;
  const size_t dot = name.rfind('.');
  for (int n = 2;; ++n)
    if (const std::string other = name.substr(0, dot) + ' ' + std::to_string(n) + name.substr(dot); !taken(other))
      return other;
}

} // namespace HADESWEB
