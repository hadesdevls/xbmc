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
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades (3.0): what the settings say of a display, kept for each one (special://profile/hades-display-values.txt),
 *        as its 3D LUTs are (DisplayLut.h): a PC that goes from a TV to a projector has the light, the black, the colours
 *        and the fine adjustment of each.
 *
 * The settings show those of the display that is connected. For one not seen before, what is made by hand for one display
 * alone (the fine adjustment, its greys, its colours, its shape) starts at nothing, and what the user declares of a display (its
 * light, its black...) stays as the settings have it, which is what they did before; from then on it is its own. The first
 * time, with nothing kept, all of it is of the display in use: nothing changes for who has one. Pure logic: a host test
 * runs it (tools/regress of LibreELEC, kodi-host: display_values_test.cpp).
 */
namespace KODI::WINDOWING::GBM::DISPLAY_VALUES
{

//! At most this many displays: the ones used last stay
constexpr size_t LIMIT = 32;

//! A setting that is of the display; own: made by hand for one display alone
struct Entry
{
  const char* setting;
  bool own;
};

inline const std::array<Entry, 22>& Entries()
{
  static constexpr std::array<Entry, 22> entries{{
      {"videoscreen.hadesfinesdr", true},
      {"videoscreen.hadesfinehdr", true},
      {"videoscreen.hadesgreysdr", true},
      {"videoscreen.hadesgreyhdr", true},
      {"videoscreen.hadesdisplaycolours", true},
      {"videoscreen.hadesscreenshape", true},
      {"videoscreen.hadesscreenat", true},
      {"videoscreen.hadesedgetop", true},
      {"videoscreen.hadesedgebottom", true},
      {"videoscreen.hadesedgeleft", true},
      {"videoscreen.hadesedgeright", true},
      {"videoscreen.hadesscreendv", true},
      {"videoscreen.hadesdvhdr10peak", false},
      {"videoscreen.hadesdvhdr10black", false},
      {"videoscreen.hadesdvhdr10gamut", false},
      {"videoscreen.hadesdvsdrtarget", false},
      {"videoscreen.hadesdvsdrwhite", false},
      {"videoscreen.hadesdvsdrgamma", false},
      {"videoscreen.hadesdvllmanual", false},
      {"videoscreen.hadesdvllpeak", false},
      {"videoscreen.hadesdvllgamut", false},
      {"videoscreen.hadesdvllblack", false},
  }};
  return entries;
}

inline const Entry* EntryOf(const std::string& setting)
{
  const auto at = std::find_if(Entries().begin(), Entries().end(), [&](const Entry& e) { return setting == e.setting; });
  return at == Entries().end() ? nullptr : &*at;
}

//! The values of the settings, as text
using Values = std::map<std::string, std::string>;

class CDisplayValues
{
public:
  //! Lines of "display<TAB>setting<TAB>value" (an empty value too); anything else is left out
  void Parse(const std::string& text)
  {
    m_displays.clear();
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line))
    {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      const size_t first = line.find('\t');
      const size_t second = first == std::string::npos ? first : line.find('\t', first + 1);
      if (first == 0 || second == std::string::npos || line.find('\t', second + 1) != std::string::npos)
        continue;
      const std::string setting = line.substr(first + 1, second - first - 1);
      if (EntryOf(setting))
        Of(line.substr(0, first))[setting] = line.substr(second + 1);
    }
  }
  std::string Text() const
  {
    std::string text;
    for (const auto& [display, values] : m_displays)
      for (const auto& [setting, value] : values)
        text += display + '\t' + setting + '\t' + value + '\n';
    return text;
  }
  bool Empty() const { return m_displays.empty(); }

  //! Notes the value of a setting for a display; whether anything changed
  bool Remember(const std::string& display, const std::string& setting, const std::string& value)
  {
    const auto bad = [](const std::string& s) { return s.find_first_of("\t\n\r") != std::string::npos; };
    if (display.empty() || bad(display) || bad(value) || !EntryOf(setting))
      return false;
    Values& values = Of(display);
    const auto at = values.find(setting);
    if (at != values.end() && at->second == value)
      return false;
    values[setting] = value;
    return true;
  }

  /*!
   * \brief The values that the settings are to have for a display that is connected
   * \param now the ones that they have
   * \param defaults the ones that they come with
   */
  Values For(const std::string& display, const Values& now, const Values& defaults) const
  {
    if (display.empty() || m_displays.empty())
      return now;
    const auto at = std::find_if(m_displays.begin(), m_displays.end(), [&](const auto& d) { return d.first == display; });
    Values out = now;
    for (auto& [setting, value] : out)
    {
      const Entry* entry = EntryOf(setting);
      if (!entry)
        continue;
      if (at != m_displays.end())
        if (const auto kept = at->second.find(setting); kept != at->second.end())
        {
          value = kept->second;
          continue;
        }
      if (const auto original = defaults.find(setting); entry->own && original != defaults.end())
        value = original->second;
    }
    return out;
  }

private:
  Values& Of(const std::string& display)
  {
    auto at = std::find_if(m_displays.begin(), m_displays.end(), [&](const auto& d) { return d.first == display; });
    if (at == m_displays.end())
    {
      if (m_displays.size() == LIMIT)
        m_displays.erase(m_displays.begin());
      m_displays.emplace_back(display, Values());
    }
    else
      // (the last used at the end)
      std::rotate(at, at + 1, m_displays.end());
    return m_displays.back().second;
  }
  std::vector<std::pair<std::string, Values>> m_displays;
};

} // namespace KODI::WINDOWING::GBM::DISPLAY_VALUES
