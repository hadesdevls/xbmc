/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*!
 * \brief The lines of System information as a name and its value, for a skin that shows them in two
 * columns (CGUIWindowSystemInfo).
 */
namespace KODI::SYSTEMINFO
{
struct Line
{
  std::string name;
  std::string value;

  bool operator==(const Line&) const = default;
};

inline std::string_view Trim(std::string_view text)
{
  constexpr std::string_view SPACE = " \t\r\n";
  const size_t from = text.find_first_not_of(SPACE);
  if (from == std::string_view::npos)
    return {};
  return text.substr(from, text.find_last_not_of(SPACE) - from + 1);
}

/*!
 * \brief A line cut at its first colon with a space after it, or at the wide colon of Chinese and
 * Japanese. Without one, or with nothing before it, all of it is the value: it says itself what it is
 */
inline Line Split(std::string_view text)
{
  constexpr std::string_view WIDE = "\uFF1A";
  const size_t narrow = text.find(": ");
  const size_t wide = text.find(WIDE);
  const size_t cut = std::min(narrow, wide);
  if (cut == std::string_view::npos || Trim(text.substr(0, cut)).empty())
  {
    // (a name whose value is still empty: "Screen resolution:")
    const std::string_view all = Trim(text);
    if (all.size() > 1 && all.back() == ':')
      return {std::string(Trim(all.substr(0, all.size() - 1))), ""};
    return {"", std::string(all)};
  }
  return {std::string(Trim(text.substr(0, cut))),
          std::string(Trim(text.substr(cut + (cut == wide ? WIDE.size() : 1))))};
}

/*! \brief A size of df -h (43G) as a person writes it (43 GB) */
inline std::string DiskSize(std::string_view size)
{
  if (size.empty() || std::string_view("KMGTPE").find(size.back()) == std::string_view::npos)
    return std::string(size);
  return std::string(size.substr(0, size.size() - 1)) + " " + size.back() + "B";
}

/*!
 * \brief A disk, from its line of df -h: where it is mounted, and how much of it is used
 * \return nullopt if it is not the line of a disk: the headings of the columns
 */
inline std::optional<Line> Disk(std::string_view text)
{
  // the columns, and where each one starts: a name or a folder can have spaces in it, so they are
  // counted from the one of the use, a percentage with a folder after it
  std::vector<std::pair<size_t, std::string_view>> columns;
  for (size_t at = 0; at < text.size();)
  {
    const size_t from = text.find_first_not_of(" \t\r\n", at);
    if (from == std::string_view::npos)
      break;
    const size_t to = std::min(text.find_first_of(" \t\r\n", from), text.size());
    columns.emplace_back(from, text.substr(from, to - from));
    at = to;
  }
  for (size_t i = 4; i + 1 < columns.size(); ++i)
  {
    const std::string_view use = columns[i].second;
    if (use.size() < 2 || use.back() != '%' ||
        !std::ranges::all_of(use.substr(0, use.size() - 1),
                             [](char c) { return c >= '0' && c <= '9'; }) ||
        columns[i + 1].second.front() != '/')
      continue;
    return Line{std::string(Trim(text.substr(columns[i + 1].first))),
                DiskSize(columns[i - 2].second) + " / " + DiskSize(columns[i - 3].second) + ", " +
                    std::string(use)};
  }
  return std::nullopt;
}
} // namespace KODI::SYSTEMINFO
