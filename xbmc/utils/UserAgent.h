/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>

/*!
 * \brief The user agent that Kodi gives a server: in full, or minimal where the user chose it
 *
 * Kodi's user agent (CSysInfo::GetUserAgent()) goes to every server that a request of Kodi goes to
 * without a user agent of its own (CCurlFile, FFmpeg's HTTP, the RSS reader, the add-on
 * repositories), and to every add-on that asks for it (xbmc.getUserAgent(),
 * kodi::network::GetUserAgent()). It says the name and the version of Kodi and the platform, then
 * the name and the version of the system, the bitness of Kodi and the exact version of the build,
 * with the date and the commit of its source:
 * "Kodi/22.0 (X11; Linux x86_64) LibreELEC/13.0 App_Bitness/64 Version/22.0-(...)-Git:(...)".
 *
 * Where the user chose it (network.hadesminimaluseragent, off by default), it is its first part
 * alone, "Kodi/22.0 (X11; Linux x86_64)": what a server reads to know that it is Kodi, which
 * version and on which platform, as before, without the system or the build. Off, the user agent
 * is the one Kodi has always given, byte for byte.
 */
namespace KODI::UTILS::USER_AGENT
{
//! The user agent up to the end of its platform: its name and version, then the platform in
//! brackets ("Kodi/22.0 (X11; Linux x86_64)"). A user agent not written so is given as it is.
inline std::string Minimal(std::string_view full)
{
  const std::size_t open = full.find(" (");
  if (open == std::string_view::npos || full.find(' ') != open)
    return std::string{full};
  const std::size_t close = full.find(')', open);
  if (close == std::string_view::npos)
    return std::string{full};
  return std::string{full.substr(0, close + 1)};
}

//! The user agent that Kodi gives: the full one, or its minimal form where the user chose it
inline std::string Choose(std::string full, bool minimal)
{
  if (minimal)
    return Minimal(full);
  return full;
}
} // namespace KODI::UTILS::USER_AGENT
