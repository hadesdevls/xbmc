/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdio>
#include <string_view>

namespace KODI::UTILS::CONNECTION
{

//! Where the video that plays is read from
enum class Origin
{
  UNKNOWN, //!< it cannot be told from its address
  DEVICE, //!< a disk or a disc of this device
  HOME, //!< a server of the home network
  INTERNET
};

/*!
 * \brief Where an address points, from what it says: nothing is asked of the network
 *
 * A host of this device (127.0.0.1) is a server that an add-on runs here to pass on a video that it
 * reads from elsewhere: where is not known. A public name can point to a server of the home as
 * well; it is reached as the Internet is, and is told so.
 * \param protocol of the address, in lower case; empty for a plain path
 * \param host its host, without port nor brackets, in lower case
 */
inline Origin OriginOf(std::string_view protocol, std::string_view host)
{
  constexpr std::array DEVICE{"", "file", "dvd", "udf", "iso9660", "cdda"};
  constexpr std::array HOME{"smb", "nfs", "upnp", "zeroconf"};
  constexpr std::array ANYWHERE{"http", "https", "ftp",  "ftps", "sftp", "ssh", "dav",
                                "davs", "rtsp",  "rtmp", "rtp",  "mms",  "tcp", "rtmps"};
  const auto in = [](std::string_view what, const auto& list)
  {
    for (const std::string_view one : list)
      if (one == what)
        return true;
    return false;
  };
  if (in(protocol, DEVICE))
    return Origin::DEVICE;
  if (in(protocol, HOME))
    return Origin::HOME;
  if (!in(protocol, ANYWHERE) || host.empty())
    return Origin::UNKNOWN;
  if (host == "localhost" || host.starts_with("127.") || host == "::1")
    return Origin::UNKNOWN;
  if (host.find(':') != std::string_view::npos) // IPv6: the addresses of a link and of a site
    return host.starts_with("fe80:") || host.starts_with("fc") || host.starts_with("fd")
               ? Origin::HOME
               : Origin::INTERNET;
  if (host.find('.') == std::string_view::npos)
    return Origin::HOME;
  for (const std::string_view suffix :
       {".local", ".lan", ".home", ".home.arpa", ".internal", ".localdomain"})
    if (host.ends_with(suffix))
      return Origin::HOME;
  unsigned int a = 0, b = 0, c = 0, d = 0;
  char more = 0;
  std::array<char, 16> text{};
  if (host.size() < text.size())
  {
    host.copy(text.data(), host.size());
    if (std::sscanf(text.data(), "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &more) == 4 &&
        (a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) ||
         (a == 169 && b == 254)))
      return Origin::HOME;
  }
  return Origin::INTERNET;
}

} // namespace KODI::UTILS::CONNECTION
