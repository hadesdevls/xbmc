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
#include <string>
#include <string_view>
#include <vector>

namespace HADESWEB
{

using PhoneId = std::array<uint8_t, 16>;

//! Hades: when what a phone is allowed ends by itself. This is the only place that says it.
inline constexpr int64_t GUEST_LASTS = 24 * 60 * 60; //!< from when it was let in: until the next day
inline constexpr int64_t UNUSED_LASTS = 90 * 24 * 60 * 60; //!< the others, from when it was last used

//! A clock that says a time before this one was not set yet: nothing ends by it, and nothing is noted
inline constexpr int64_t CLOCK_IS_SET = 1767225600; // 2026-01-01

struct Phone
{
  PhoneId id{}; //!< made of its key (IdOf())
  Key pub{};
  Level level{Level::GUEST};
  int64_t since{0}; //!< when it was let in, in seconds since 1970; 0: not known
  int64_t used{0}; //!< when it was last used
  std::string name;
};

PhoneId IdOf(const Key& pub);

//! A name that a phone gives itself, as the TV can show it: one short line, with nothing that Kodi's labels or the
//! writing from right to left would take for more than letters
std::string CleanName(std::string_view name);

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

  //! \return false: the text is not one that Text() made; there are no phones and no key then
  bool Read(std::string_view text);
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

private:
  Phone* Get(const PhoneId& id);

  bool m_hasKey{false};
  KeyPair m_own;
  std::vector<Phone> m_phones;
};

} // namespace HADESWEB
