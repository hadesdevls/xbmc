/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

//! Hades: what comes next, in the order that somebody gives it from a phone (WebLibrary.cpp)
namespace HADESWEB
{

//! A title that was moved, as the phone saw the list. It says which ones they are, and not only where they were: the list
//! may have changed since, on the TV or from another phone, and what is in that place now may be another one
struct QueueMove
{
  int title{0}; //!< its number
  int place{0}; //!< its place in what comes next, from 0
  int after{0}; //!< the number of the one that it goes after; 0: it goes first
  int afterPlace{0}; //!< ... and the place of that one
};

//! "title place after place"; none: it is not one
inline std::optional<QueueMove> ParseQueueMove(std::string_view text)
{
  std::array<int, 4> all{};
  const char* at = text.data();
  const char* const end = at + text.size();
  for (size_t i = 0; i < all.size(); ++i)
  {
    if (i && (at == end || *at++ != ' '))
      return std::nullopt;
    if (at == end || *at < '0' || *at > '9')
      return std::nullopt;
    const auto [next, wrong] = std::from_chars(at, end, all[i]);
    if (wrong != std::errc())
      return std::nullopt;
    at = next;
  }
  const QueueMove move{all[0], all[1], all[2], all[3]};
  // (the same film may be there twice, and one of them go after the other)
  if (at != end || !move.title || (move.title == move.after && move.place == move.afterPlace))
    return std::nullopt;
  return move;
}

/*!
 * \brief From where to where it goes, in what comes next now; none: it is not there any more, or the one that it goes
 *        after is not
 * \param next the numbers of what comes next
 * \param watched the number of what is being watched, that is before all of them
 */
inline std::optional<std::pair<int, int>> PlacesOf(const QueueMove& move,
                                                   std::span<const int> next,
                                                   int watched)
{
  // (of the same film twice, the one nearest to where the phone saw it)
  const auto find = [next](int title, int place, int but)
  {
    int found = -1;
    for (int i = 0; i < static_cast<int>(next.size()); ++i)
      if (next[i] == title && i != but &&
          (found < 0 || std::abs(i - place) < std::abs(found - place)))
        found = i;
    return found;
  };
  const int from = find(move.title, move.place, -1);
  if (from < 0)
    return std::nullopt;
  if (!move.after)
    return std::pair(from, 0);
  const int after = find(move.after, move.afterPlace, from);
  if (after >= 0)
    return std::pair(from, after < from ? after + 1 : after);
  // (it began while the finger moved: what goes after it is the first)
  return move.after == watched ? std::optional(std::pair(from, 0)) : std::nullopt;
}

} // namespace HADESWEB
