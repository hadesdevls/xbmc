/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "../Phones.h"

#include <array>
#include <bitset>
#include <optional>
#include <string>
#include <string_view>

/*!
 * \file
 * \brief Hades: the key with which one phone that nobody let in before gets to see why the TV shows nothing: it is made
 *        on another computer and put in the boot partition, and packages/mediacenter/hades-web/scripts/rescue-key of
 *        LibreELEC Hades keeps it here
 *
 * It is one file, that has first the key and then, in the same place, the phone that came with it: to let a phone in and
 * to spend the key are the same write. A file that is neither of the two lets nobody in.
 *
 *   hades-key 1<newline>key <the 22 letters of the code><newline>
 *   hades-key 1<newline>, and the text of CPhones, with one phone at most
 *
 * It is a lock of its own, that has nothing to do with the phones that somebody at the TV let in, and what it opens is
 * Level::RESCUE and nothing else.
 */
namespace HADESWEB::KEY
{

inline constexpr const char* FOLDER = "/storage/.hades-key";
inline constexpr const char* LOCK = "/storage/.hades-key/lock";
inline constexpr std::string_view FIRST_LINE = "hades-key 1\n";
inline constexpr size_t LETTERS = 22; //!< of the code: 16 bytes in base64url, as those of the code on the TV
//! A key made at random has about 19 letters that are not the same: one with less than these was typed without thinking
inline constexpr size_t LEAST_DIFFERENT = 10;
inline constexpr size_t MOST_BYTES = 4096;

using Secret = std::array<uint8_t, 16>;

inline std::optional<Secret> SecretOf(std::string_view code)
{
  if (code.size() != LETTERS)
    return std::nullopt;
  std::bitset<64> seen;
  Secret out{};
  uint32_t bits = 0;
  size_t have = 0, at = 0;
  for (const char c : code)
  {
    const int value = c >= 'A' && c <= 'Z'   ? c - 'A'
                      : c >= 'a' && c <= 'z' ? c - 'a' + 26
                      : c >= '0' && c <= '9' ? c - '0' + 52
                      : c == '-'             ? 62
                      : c == '_'             ? 63
                                             : -1;
    if (value < 0)
      return std::nullopt;
    seen.set(static_cast<size_t>(value));
    bits = bits << 6 | static_cast<uint32_t>(value);
    have += 6;
    // (what is left of the last letter counts for nothing, as in the page)
    if (have >= 8 && at < out.size())
    {
      have -= 8;
      out[at++] = static_cast<uint8_t>(bits >> have);
    }
  }
  if (at != out.size() || seen.count() < LEAST_DIFFERENT)
    return std::nullopt;
  return out;
}

struct Lock
{
  std::optional<Secret> secret; //!< of the key that no phone came with yet
  CPhones phones;
};

inline std::optional<Lock> Read(std::string_view text)
{
  if (text.size() > MOST_BYTES || !text.starts_with(FIRST_LINE))
    return std::nullopt;
  text.remove_prefix(FIRST_LINE.size());
  Lock lock;
  if (text.starts_with("key ") && text.ends_with('\n'))
  {
    lock.secret = SecretOf(text.substr(4, text.size() - 5));
    return lock.secret ? std::optional(lock) : std::nullopt;
  }
  if (!lock.phones.Read(text, true) || lock.phones.All().size() > 1 || !lock.phones.Keys().empty())
    return std::nullopt;
  return lock;
}

inline std::string Text(const std::string& phones)
{
  return std::string(FIRST_LINE) + phones;
}

} // namespace HADESWEB::KEY
