/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Noise.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

//! Hades: what a phone may ask of Kodi, and which phone may ask it. This list is all there is: an order is one byte
//! of it with a number or a text, never a path, an address or the name of a function.
namespace HADESWEB
{

//! What a phone is allowed; each one may do what the one before it may. The numbers are saved (CPhones).
enum class Level : uint8_t
{
  GUEST = 1, //!< sees what plays; pauses it and turns the volume
  REMOTE = 2, //!< a remote control: uses everything, sets up nothing
  PICTURE = 3, //!< and the picture and the sound
  ADMINISTER = 4, //!< and the settings, the add-ons and the files
};

inline std::optional<Level> AsLevel(int value)
{
  if (value < static_cast<int>(Level::GUEST) || value > static_cast<int>(Level::ADMINISTER))
    return std::nullopt;
  return static_cast<Level>(value);
}

//! What installing an add-on, removing one, turning one on or off and setting one up need, and the settings: using
//! the add-ons does not (Place of the windows: Windows.h; what is asked over any window: InputLevel.h)
inline constexpr Level SETTINGS_AND_ADDONS = Level::ADMINISTER;

//! The numbers are what goes over the wire: never used again for something else
enum class Op : uint8_t
{
  UP = 1,
  DOWN = 2,
  LEFT = 3,
  RIGHT = 4,
  OK = 5,
  BACK = 6,
  HOME = 7,
  OPTIONS = 8,
  INFO = 9,
  PLAY_PAUSE = 16,
  STOP = 17,
  SEEK_BY = 18, //!< seconds, signed
  SEEK_TO = 19, //!< the second
  CHAPTER = 20, //!< 1: the next one; -1: the one before
  VOLUME_BY = 32, //!< steps, signed
  VOLUME_TO = 33, //!< in hundredths
  MUTE = 34,
  TYPED = 48, //!< what the text that the TV asks for is so far
  TEXT_DONE = 49, //!< ... and it is whole
  COVER = 64, //!< the picture of what plays
};

enum class Arg : uint8_t
{
  NONE,
  NUMBER, //!< 4 bytes, little endian, signed
  WORDS, //!< UTF-8 to the end of the message
};

//! What has to be in front on the TV
enum class Needs : uint8_t
{
  NOTHING,
  PLACE, //!< windows that the phone may use (Windows.h)
  WAY_OUT, //!< any window but a question for who is at the TV: Back and Home
  KEYBOARD, //!< a text asked for, over windows that the phone may use
};

struct Rule
{
  Op op;
  Level level;
  Arg arg;
  Needs needs;
  int32_t least{0};
  int32_t most{0};
};

inline constexpr size_t MOST_TEXT = 2048;
inline constexpr int32_t DAY = 24 * 60 * 60;

inline constexpr std::array RULES{
    Rule{Op::UP, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::DOWN, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::LEFT, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::RIGHT, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::OK, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::BACK, Level::REMOTE, Arg::NONE, Needs::WAY_OUT},
    Rule{Op::HOME, Level::REMOTE, Arg::NONE, Needs::WAY_OUT},
    Rule{Op::OPTIONS, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::INFO, Level::REMOTE, Arg::NONE, Needs::PLACE},
    Rule{Op::PLAY_PAUSE, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::STOP, Level::REMOTE, Arg::NONE, Needs::NOTHING},
    Rule{Op::SEEK_BY, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -DAY, DAY},
    Rule{Op::SEEK_TO, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, 0, 7 * DAY},
    Rule{Op::CHAPTER, Level::REMOTE, Arg::NUMBER, Needs::NOTHING, -1, 1},
    Rule{Op::VOLUME_BY, Level::GUEST, Arg::NUMBER, Needs::NOTHING, -20, 20},
    Rule{Op::VOLUME_TO, Level::GUEST, Arg::NUMBER, Needs::NOTHING, 0, 100},
    Rule{Op::MUTE, Level::GUEST, Arg::NONE, Needs::NOTHING},
    Rule{Op::TYPED, Level::REMOTE, Arg::WORDS, Needs::KEYBOARD},
    Rule{Op::TEXT_DONE, Level::REMOTE, Arg::WORDS, Needs::KEYBOARD},
    Rule{Op::COVER, Level::GUEST, Arg::NONE, Needs::NOTHING},
};

inline const Rule* FindRule(uint8_t op)
{
  const auto rule = std::ranges::find_if(RULES, [op](const Rule& r) { return static_cast<uint8_t>(r.op) == op; });
  return rule == RULES.end() ? nullptr : &*rule;
}

//! UTF-8 as RFC 3629 has it: no overlong forms, no surrogates, nothing over U+10FFFF
inline bool IsUtf8(std::string_view text)
{
  for (size_t i = 0; i < text.size();)
  {
    const auto at = [&text](size_t k) { return static_cast<uint8_t>(k < text.size() ? text[k] : 0); };
    const uint8_t first = at(i);
    if (first < 0x80)
    {
      ++i;
      continue;
    }
    const size_t more = first >= 0xC2 && first <= 0xDF ? 1 : (first & 0xF0) == 0xE0 ? 2 : first >= 0xF0 && first <= 0xF4 ? 3 : 0;
    if (!more)
      return false;
    for (size_t k = 1; k <= more; ++k)
      if ((at(i + k) & 0xC0) != 0x80)
        return false;
    const uint8_t second = at(i + 1);
    if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second > 0x9F) || (first == 0xF0 && second < 0x90) ||
        (first == 0xF4 && second > 0x8F))
      return false;
    i += more + 1;
  }
  return true;
}

struct Order
{
  Op op{Op::UP};
  int32_t number{0};
  std::string text;
};

//! The order in an opened message; none: it has not exactly the form of one of RULES
inline std::optional<Order> ParseOrder(View message)
{
  const Rule* rule = message.empty() ? nullptr : FindRule(message[0]);
  if (!rule)
    return std::nullopt;
  const View rest = message.subspan(1);
  Order order;
  order.op = rule->op;
  switch (rule->arg)
  {
    case Arg::NONE:
      if (!rest.empty())
        return std::nullopt;
      break;
    case Arg::NUMBER:
      if (rest.size() != 4)
        return std::nullopt;
      order.number = static_cast<int32_t>(static_cast<uint32_t>(rest[0]) | static_cast<uint32_t>(rest[1]) << 8 |
                                          static_cast<uint32_t>(rest[2]) << 16 | static_cast<uint32_t>(rest[3]) << 24);
      if (order.number < rule->least || order.number > rule->most)
        return std::nullopt;
      break;
    case Arg::WORDS:
      if (rest.size() > MOST_TEXT)
        return std::nullopt;
      order.text.assign(rest.begin(), rest.end());
      // (one line of it: nothing that a keyboard does not type)
      if (!IsUtf8(order.text) ||
          std::ranges::any_of(order.text, [](char c) { return static_cast<uint8_t>(c) < 0x20 || c == 0x7F; }))
        return std::nullopt;
      break;
  }
  return order;
}

inline bool May(Level level, Op op)
{
  const Rule* rule = FindRule(static_cast<uint8_t>(op));
  return rule && level >= rule->level;
}

//! What came of an order
enum class Result : uint8_t
{
  DONE,
  LEVEL, //!< the phone may not
  WINDOW, //!< not in the window that the TV has in front
  QUESTION, //!< the TV asks something that only who is at it may answer
  NOTHING, //!< there is nothing to do it to: nothing plays, no text is asked for
  BUSY, //!< too many at once
};

inline const char* ResultName(Result result)
{
  switch (result)
  {
    case Result::DONE:
      return "done";
    case Result::LEVEL:
      return "level";
    case Result::WINDOW:
      return "window";
    case Result::QUESTION:
      return "question";
    case Result::NOTHING:
      return "nothing";
    case Result::BUSY:
      break;
  }
  return "busy";
}

/*!
 * \brief How far the volume may go up at once, whatever is asked: a finger that slips on a phone in another room is not
 *        heard at once. Down, always all of it. In hundredths of the volume; the phones share it.
 */
class CVolumeLimit
{
public:
  static constexpr double PER_SECOND = 12.0;
  static constexpr double AT_ONCE = 8.0;

  //! \param now a clock in ms that goes forward
  //! \return the volume to set, from is the one that there is
  double Allow(int64_t now, double from, double to)
  {
    m_left = std::min(AT_ONCE, m_left + PER_SECOND * static_cast<double>(std::max<int64_t>(0, now - m_when)) / 1000.0);
    m_when = now;
    if (to <= from)
      return std::max(0.0, to);
    const double up = std::min({to - from, m_left, 100.0 - from});
    m_left -= std::max(0.0, up);
    return from + std::max(0.0, up);
  }

private:
  double m_left{AT_ONCE};
  int64_t m_when{0};
};

} // namespace HADESWEB
