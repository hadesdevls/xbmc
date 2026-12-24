/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace HADESWEB
{

using PhoneId = std::array<uint8_t, 16>;

//! Hades: when what a phone is allowed ends by itself. This is the only place that says it.
inline constexpr int64_t GUEST_LASTS = 24 * 60 * 60; //!< from when it was let in: until the next day
inline constexpr int64_t UNUSED_LASTS = 90 * 24 * 60 * 60; //!< the others, from when it was last used

//! A key for home automation (Actions.h): of a program in the house, not of a phone
struct ActionKey
{
  std::string id; //!< eight letters and digits
  Key secret{};
  std::string name;
  std::vector<std::string> may; //!< the names of its actions
};

/*!
 * \brief To whom the secret of a key for home automation is told: to the phone that made it, for as long as it takes to
 *        write it down in the program, and to nobody else. So a phone that is taken off the TV takes none along
 */
class CNewKeys
{
public:
  static constexpr int64_t TOLD_FOR_MS = 10 * 60 * 1000;

  void Made(std::string_view id, const PhoneId& by, int64_t now);
  bool Tells(std::string_view id, const PhoneId& phone, int64_t now) const;

private:
  struct One
  {
    std::string id;
    PhoneId by{};
    int64_t at{0};
  };
  std::vector<One> m_made;
};

//! A clock that says a time before this one was not set yet: nothing ends by it, and nothing is noted
inline constexpr int64_t CLOCK_IS_SET = 1767225600; // 2026-01-01

struct Phone
{
  PhoneId id{}; //!< made of its key (IdOf())
  Key pub{};
  Level level{Level::GUEST};
  int64_t since{0}; //!< when it was let in, in seconds since 1970; 0: not known
  int64_t used{0}; //!< when it was last used
  int64_t saved{0}; //!< ... of that, what the file knows: it is not written each time
  std::string name;
};

PhoneId IdOf(const Key& pub);

std::string Hex(View data);
bool Unhex(std::string_view text, std::span<uint8_t> out);

//! A name that a phone gives itself, as the TV can show it: one short line, with nothing that Kodi's labels or the
//! writing from right to left would take for more than letters
constexpr size_t LETTERS = 24;
std::string CleanName(std::string_view name, size_t most = LETTERS);

/*!
 * \brief Whether what a phone is allowed has ended
 * \param now the time, in seconds since 1970; watching: when the video that plays began, 0 with none. A phone that was
 *        still allowed then keeps on until the video ends: nobody is left without a remote control half way.
 */
bool HasEnded(const Phone& phone, int64_t now, int64_t watching);

/*!
 * \brief The phones that were let in, and Kodi's own key: the text of a file that only root reads
 *
 * A file that is not whole is not used at all: no phone gets in, and each one can be let in again.
 */
class CPhones
{
public:
  static constexpr size_t MOST = 16;

  //! \param byKey the phones are those that came with a key, and no others (rescue/Key.h)
  //! \return false: the text is not one that Text() made; there are no phones and no key then
  bool Read(std::string_view text, bool byKey = false);
  std::string Text() const;

  bool HasKey() const { return m_hasKey; }
  bool MakeKey();
  const KeyPair& Own() const { return m_own; }

  const std::vector<Phone>& All() const { return m_phones; }
  const Phone* Find(const PhoneId& id) const;
  //! A phone let in: the one with that key again, if there is one. \return false: there are too many
  bool Add(const Key& pub, std::string_view name, Level level, int64_t now);
  bool Remove(const PhoneId& id);
  bool SetLevel(const PhoneId& id, Level level, int64_t now);
  bool SetName(const PhoneId& id, std::string_view name);
  //! \return it changed enough to be saved: once an hour, not at each order
  bool Used(const PhoneId& id, int64_t now);

  static constexpr size_t MOST_KEYS = 8;
  static constexpr size_t MOST_ACTIONS = 24;
  const std::vector<ActionKey>& Keys() const { return m_keys; }
  const ActionKey* FindKey(std::string_view id) const;
  //! \return false: there are too many, or it is not one
  bool AddKey(const ActionKey& key);
  bool RemoveKey(std::string_view id);

private:
  Phone* Get(const PhoneId& id);
  //! That name, with a number after it if another phone has it already: two phones of the same make are told apart
  std::string OwnName(const std::string& name, const PhoneId& id) const;

  bool m_hasKey{false};
  KeyPair m_own;
  std::vector<Phone> m_phones;
  std::vector<ActionKey> m_keys;
};

/*!
 * \brief The text of CPhones as the two files that it is kept in: the phones, with the key of this side, and the keys for
 *        home automation, which who answers the phones while Kodi does not has no use for (rescue/Rescue.cpp) and is not
 *        given. One after the other they are the whole text again.
 */
std::pair<std::string_view, std::string_view> InTwo(std::string_view text);

} // namespace HADESWEB
