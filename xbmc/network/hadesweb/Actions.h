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
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: the keys for home automation ("Hades in your browser"). Who has one may do a few things that were
 *        chosen when it was made, and nothing else: it sees nothing, and has no session. Whoever makes no key has none.
 *
 * What is sent to /a of the page is a line of text:
 *
 *   <key> <time> <word> <action> <HMAC-SHA256 of all before the last space, with the secret of the key, in hex>
 *
 * the time in seconds since 1970, and a word of letters and digits that is another one each time. A line counts once,
 * and only within a minute of its time: one that somebody saw in the network does nothing again. What is asked for is
 * seen there; the secret is not.
 */
namespace HADESWEB
{

struct Action
{
  std::string_view name;
  Op op;
  int32_t number{0};
};

//! For Op::PLAY_PAUSE, in Order::number: only one way of the two
inline constexpr int32_t ONLY_PAUSE = 1;
inline constexpr int32_t ONLY_PLAY = 2;

//! What a remote control does too (Level::REMOTE), and "moment-<n>", one of the moments that were made (Op::MOMENT)
inline constexpr std::array ACTIONS{
    Action{"play", Op::PLAY_PAUSE, ONLY_PLAY}, Action{"pause", Op::PLAY_PAUSE, ONLY_PAUSE},
    Action{"toggle", Op::PLAY_PAUSE},          Action{"stop", Op::STOP},
    Action{"home", Op::HOME},                  Action{"mute", Op::MUTE},
    Action{"louder", Op::VOLUME_BY, 5},        Action{"softer", Op::VOLUME_BY, -5},
    Action{"suspend", Op::REST, 1},            Action{"off", Op::REST, 2},
};
inline constexpr std::string_view MOMENT_ACTION = "moment-";

inline std::optional<Action> FindAction(std::string_view name)
{
  if (name.starts_with(MOMENT_ACTION))
  {
    const std::string_view digits = name.substr(MOMENT_ACTION.size());
    int32_t n = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
    if (error != std::errc() || end != digits.data() + digits.size() || n < 1 || digits.front() == '0')
      return std::nullopt;
    return Action{MOMENT_ACTION, Op::MOMENT, n};
  }
  const auto found = std::ranges::find(ACTIONS, name, &Action::name);
  return found == ACTIONS.end() ? std::nullopt : std::optional(*found);
}

//! A line as it came, in its parts; signed: all before the last space
struct Line
{
  std::string_view key;
  int64_t time{0};
  std::string_view word;
  std::string_view action;
  std::string_view mac;
  std::string_view of; //!< what the mac is of
};

inline std::optional<Line> ParseLine(std::string_view text)
{
  if (!text.empty() && text.back() == '\n')
    text.remove_suffix(1);
  if (text.size() > 256)
    return std::nullopt;
  std::array<std::string_view, 5> parts;
  std::string_view rest = text;
  for (size_t i = 0; i < parts.size(); ++i)
  {
    const size_t at = rest.find(' ');
    if ((at == std::string_view::npos) != (i == parts.size() - 1))
      return std::nullopt;
    parts[i] = rest.substr(0, at);
    if (parts[i].empty() || !std::ranges::all_of(parts[i], [](char c)
                                                 { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }))
      return std::nullopt;
    if (at != std::string_view::npos)
      rest.remove_prefix(at + 1);
  }
  Line line{parts[0], 0, parts[2], parts[3], parts[4], text.substr(0, text.rfind(' '))};
  const auto [end, error] = std::from_chars(parts[1].data(), parts[1].data() + parts[1].size(), line.time);
  if (error != std::errc() || end != parts[1].data() + parts[1].size() || line.word.size() > 32 || line.mac.size() != 64)
    return std::nullopt;
  return line;
}

} // namespace HADESWEB
