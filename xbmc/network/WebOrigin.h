/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <arpa/inet.h>

/*!
 * \file
 * \brief Hades: who may use the remote control of Kodi (JSON-RPC) from a browser.
 *
 * Any page that is open in a browser of the house can make it send something to an address of the house. The browser says
 * then of which page it is (Origin), and no page can change that. A program, which is what most remote controls are, says
 * nothing of the kind: it is not a page, and is let in as ever.
 *
 * What a page of this Kodi asks for (the web interface) has the same name in Origin as in Host. That is not enough where
 * Kodi asks for no password: a page can make its own name be the address of this PC for a while, and have both the same.
 * So the name has to be one that no page of the Internet can have.
 */
namespace KODI::NETWORK::ORIGIN
{

inline std::string Lower(std::string_view text)
{
  std::string lower(text);
  std::ranges::transform(lower, lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
  return lower;
}

//! The name or the address in "name:port", in lower case; "" where it is nothing of the kind
inline std::string HostOf(std::string_view authority)
{
  std::string host = Lower(authority);
  const size_t port = host.starts_with('[') ? host.find(']') + 1 : std::min(host.find(':'), host.size());
  if (!port || (port < host.size() && (host[port] != ':' || host.find_first_not_of("0123456789", port + 1) != std::string::npos)))
    return "";
  host.resize(port);
  if (host.ends_with('.'))
    host.pop_back();
  if (!host.starts_with('[') && host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_.") != std::string::npos)
    return "";
  return host;
}

inline bool IsAddress(const std::string& host)
{
  std::array<unsigned char, sizeof(in6_addr)> address{};
  if (host.starts_with('['))
    return inet_pton(AF_INET6, host.substr(1, host.size() - 2).c_str(), address.data()) == 1;
  return inet_pton(AF_INET, host.c_str(), address.data()) == 1;
}

/*!
 * \brief Whether no page of the Internet can have this name.
 * \param own the names of this PC, in lower case
 */
inline bool IsOfTheHouse(const std::string& host, const std::vector<std::string>& own)
{
  if (host.empty())
    return false;
  if (IsAddress(host) || std::ranges::find(own, host) != own.end())
    return true;
  if (host.find('.') == std::string::npos)
    return !host.starts_with('[');
  // (those kept for this, and those that routers give and the Internet does not have)
  constexpr std::array<std::string_view, 10> ENDS{".local", ".localhost", ".lan", ".home", ".home.arpa",
                                                  ".internal", ".intranet", ".private", ".corp", ".localdomain"};
  return std::ranges::any_of(ENDS, [&host](std::string_view end) { return host.ends_with(end); });
}

struct Asks
{
  std::optional<std::string> origin; //!< as the browser says it, if it does
  std::string host; //!< to which name it was sent
  std::string forwarded; //!< ... to begin with, as says what is in front of Kodi, if anything is
  bool browser{false}; //!< it is one, for what else it says
  bool password{false}; //!< it gave the one that Kodi asks for
};

//! (whoever writes one down may end it with a "/", which browsers do not)
inline std::string Bare(std::string origin)
{
  origin.erase(origin.find_last_not_of('/') + 1);
  return origin;
}

//! "https://name:port" of an address of a page
inline std::string OriginOf(std::string_view url)
{
  const size_t name = url.find("://");
  return std::string(name == std::string_view::npos ? url : url.substr(0, url.find('/', name + 3)));
}

/*!
 * \brief Whether it is asked for by a program, or by a page that may.
 * \param allowed the pages that whoever has this Kodi lets in, as "https://name:port"
 */
inline bool MayAsk(const Asks& asks, const std::vector<std::string>& own, const std::vector<std::string>& allowed)
{
  const auto hostOf = [](std::string_view origin)
  {
    const size_t name = origin.find("://");
    return name == std::string_view::npos ? std::string() : HostOf(origin.substr(name + 3));
  };
  const std::string host = HostOf(asks.host);
  const bool ours = asks.password || IsOfTheHouse(host, own);
  if (!asks.origin)
  {
    // (a page that has its own name be this address needs to say nothing to read)
    return !asks.browser || ours ||
           (!host.empty() && std::ranges::any_of(allowed, [&](const std::string& one) { return hostOf(one) == host; }));
  }
  const std::string origin = Lower(*asks.origin);
  if (std::ranges::any_of(allowed, [&origin](const std::string& one) { return Bare(Lower(one)) == Bare(origin); }))
    return true;
  // ("null": a page that does not say which it is. And one that somebody has as a file)
  const size_t scheme = origin.find("://");
  if (!scheme || scheme == std::string::npos || origin.starts_with("file:"))
    return false;
  // (of an extension of the browser or of a program that is a page inside: no page has one of those)
  if (!origin.starts_with("http://") && !origin.starts_with("https://"))
    return true;
  const std::string page = hostOf(origin);
  // (a program again: of the same phone or PC that the browser is in)
  if (page == "localhost")
    return ours;
  // (with no password, what a page says of who is in front of Kodi may be of the page)
  return ours && !page.empty() && (page == host || (asks.password && page == HostOf(asks.forwarded)));
}

} // namespace KODI::NETWORK::ORIGIN

namespace KODI::NETWORK
{

//! Hades: ... with the names of this PC and the pages of advancedsettings.xml. What is refused is in the log.
bool MayAsk(const ORIGIN::Asks& asks);

} // namespace KODI::NETWORK
