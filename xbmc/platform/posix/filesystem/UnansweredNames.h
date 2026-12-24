/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <map>
#include <mutex>
#include <string>

namespace XFILE
{

/*!
 * \brief Hades: The names of servers that the network left without an answer
 *
 * While the name server does not answer (the router is off, or the line is down), each look for the
 * address of a name waits some 10 s, and a film that opens asks for its server's several times. A
 * name that waited in vain is not asked for again for a minute. libsmbclient then gets the name as
 * it is, and looks for it in its own ways, as it does with any name that has no address.
 *
 * A name that the network says it does not know is not kept: that answer comes at once, and may be
 * another one as soon as the server is on.
 */
class CUnansweredNames
{
public:
  using Clock = std::chrono::steady_clock;

  //! \return true while the name is not to be asked for again
  bool Has(const std::string& name, Clock::time_point now)
  {
    std::lock_guard lock(m_section);
    const auto it = m_until.find(name);
    if (it == m_until.end())
      return false;
    if (now < it->second)
      return true;
    m_until.erase(it);
    return false;
  }

  //! A look for the name has ended
  void Ended(const std::string& name, bool found, Clock::time_point from, Clock::time_point to)
  {
    std::lock_guard lock(m_section);
    if (!found && to - from >= WAITED)
      m_until[name] = to + LEFT;
    else
      m_until.erase(name);
  }

private:
  static constexpr std::chrono::seconds WAITED{3}; //!< (glibc's first wait is of 5 s)
  static constexpr std::chrono::seconds LEFT{60};

  std::mutex m_section;
  std::map<std::string, Clock::time_point> m_until;
};

} // namespace XFILE
