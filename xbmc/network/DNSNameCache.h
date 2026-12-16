/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <chrono>
#include <optional>
#include <string>
#include <unordered_map>

struct addrinfo;

namespace KODI::NETWORK
{
std::string SelectDNSAddress(const addrinfo* results);

/*!
 * \brief getaddrinfo(), without waiting for a resolver that never answers one of the two families
 *
 * A lookup of both families (AF_UNSPEC) sends the queries for IPv4 (A) and IPv6 (AAAA) together
 * and returns when both are answered. A resolver that never answers AAAA queries (some routers
 * do) leaves it waiting for its timeout once per attempt: glibc sends the two queries three times,
 * 15 s with one nameserver, and then returns the IPv4 address that came at once. For such a
 * lookup the IPv4 one runs beside it, as libcurl and RFC 8305 do: once it is answered, the lookup
 * of both families has 50 ms more (the resolution delay of RFC 8305), and whenever it answers by
 * then its answer is returned, as getaddrinfo() returns it (both families in the order of RFC
 * 6724). Otherwise the IPv4 answer is returned. A name without an IPv4 address waits for both,
 * as before. Any other lookup is getaddrinfo() itself.
 *
 * \return 0 and the addresses in \p res (freed with freeaddrinfo()), or the error of getaddrinfo()
 */
int GetAddrInfo(const char* node, const char* service, const addrinfo* hints, addrinfo** res);
} // namespace KODI::NETWORK

class CDNSNameCache final
{
public:
  /*!
   * \brief Add the IP for a hostname to the cache. From the time of adding it stays in the cache for \ref TTL
   *
   * \param strHostName The hostname
   * \param strIpAddress The IP for that hostname. Can be IPv4 or IPv6
   */
  void Add(const std::string& strHostName, const std::string& strIpAddress);
  /*!
   * \brief Add the IP for a hostname to the cache indefinitely
   *
   * \param strHostName The hostname
   * \param strIpAddress The IP for that hostname. Can be IPv4 or IPv6
   */
  void AddPermanent(const std::string& strHostName, const std::string& strIpAddress);
  /*!
   * \brief Get an IP for a hostname from the cache
   *
   * \param strHostName The hostname to look up
   * \param[out] strIpAddress Contains the IP for the hostname if the info is in the cache, otherwise unchanged
   *
   * \return true if the IP is cached
   */
  bool GetCached(const std::string& strHostName, std::string& strIpAddress) const;
  /*!
   * \brief Get the IP for the hostname from the cache or query it form the DNS
   *
   * If a successful DNS query was performed the result is added to the cache for the duration of \ref TTL
   *
   * \param strHostName The hostname to look up
   * \param[out] strIpAddress Contains the IP for the hostname if the info can be provided, otherwise unchanged
   *
   * \return true if the IP is cached or the DNS query was successful
   */
  bool Lookup(const std::string& strHostName, std::string& strIpAddress);

private:
  static constexpr std::chrono::seconds TTL{60};

  struct CacheEntry
  {
    CacheEntry(std::string ip, std::optional<std::chrono::steady_clock::time_point> expirationTime);

    std::string m_ip;
    std::optional<std::chrono::steady_clock::time_point> m_expirationTime;
  };

  mutable CCriticalSection m_critical;
  mutable std::unordered_map<std::string, CacheEntry> m_hostToIp;
};
