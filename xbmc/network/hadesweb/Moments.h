/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

//! Hades: the hour of a moment ("Hades in your browser", WebMoments.cpp)
namespace HADESWEB
{

//! "22:30" as minutes of the day; none: it is not one
inline std::optional<int> MinuteOf(std::string_view text)
{
  int hour = 0, minute = 0;
  if (text.size() != 5 || text[2] != ':' || std::from_chars(text.data(), text.data() + 2, hour).ptr != text.data() + 2 ||
      std::from_chars(text.data() + 3, text.data() + 5, minute).ptr != text.data() + 5 || hour < 0 || hour > 23 ||
      minute < 0 || minute > 59)
    return std::nullopt;
  return hour * 60 + minute;
}

//! When that minute of the day last came, not after `now`; in seconds since 1970, by the clock of the house
inline int64_t LastTime(int minute, int64_t now)
{
  const auto at = [minute](std::time_t day, int back)
  {
    std::tm t{};
    localtime_r(&day, &t);
    t.tm_mday -= back;
    t.tm_hour = minute / 60;
    t.tm_min = minute % 60;
    t.tm_sec = 0;
    t.tm_isdst = -1;
    return static_cast<int64_t>(std::mktime(&t));
  };
  const int64_t today = at(now, 0);
  return today <= now ? today : at(now, 1);
}

//! The number of a new one: of no other before it either, as a key for home automation goes by it
inline int NewNumber(const std::vector<int>& there, int last)
{
  for (const int number : there)
    last = std::max(last, number);
  return last + 1;
}

/*!
 * \brief Which of them is due: the one whose hour came last, after `since` and not more than a quarter of an hour ago
 *
 * A PC that was asleep at that hour does not change in the middle of something else hours later. Of two hours that went
 * by meanwhile only the last one counts.
 * \param minutes of each one; none: only by hand
 */
inline std::optional<size_t> DueNow(const std::vector<std::optional<int>>& minutes, int64_t since, int64_t now)
{
  constexpr int64_t LATE = 15 * 60;
  std::optional<size_t> due;
  int64_t when = 0;
  for (size_t i = 0; i < minutes.size(); ++i)
  {
    if (!minutes[i])
      continue;
    const int64_t last = LastTime(*minutes[i], now);
    if (last > since && now - last <= LATE && last >= when)
    {
      due = i;
      when = last;
    }
  }
  return due;
}

} // namespace HADESWEB
