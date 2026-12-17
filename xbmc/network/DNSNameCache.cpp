/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DNSNameCache.h"

#include "network/Network.h"
#include "utils/log.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

#if !defined(TARGET_WINDOWS) && defined(HAS_FILESYSTEM_SMB)
#include "ServiceBroker.h"

#include "platform/posix/filesystem/SMBWSDiscovery.h"
#endif

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>

#if defined(TARGET_FREEBSD)
#include <sys/socket.h>
#endif

namespace
{
bool IsUnusableIPv4Address(uint32_t address)
{
  address = ntohl(address);
  return address == INADDR_ANY || (address >> 24) == 127;
}

/*!
 * \brief Check whether an address can never be used to reach a remote host
 *
 * Resolvers do hand out loopback addresses for names that belong to another machine, e.g. an
 * AAAA record of ::1 for a host whose A record is its real address. RFC 6724 destination
 * address sorting puts such an address first, so the first result of a lookup cannot be
 * trusted to be reachable.
 */
bool IsUnusableForRemoteHost(const addrinfo* info)
{
  switch (info->ai_family)
  {
    case AF_INET:
    {
      return IsUnusableIPv4Address(
          reinterpret_cast<const sockaddr_in*>(info->ai_addr)->sin_addr.s_addr);
    }
    case AF_INET6:
    {
      const in6_addr& address = reinterpret_cast<const sockaddr_in6*>(info->ai_addr)->sin6_addr;
      if (IN6_IS_ADDR_V4MAPPED(&address))
      {
        uint32_t address4;
        std::memcpy(&address4, &address.s6_addr[12], sizeof(address4));
        return IsUnusableIPv4Address(address4);
      }
      return IN6_IS_ADDR_UNSPECIFIED(&address) || IN6_IS_ADDR_LOOPBACK(&address) ||
             IN6_IS_ADDR_LINKLOCAL(&address);
    }
    default:
      return true;
  }
}

/*!
 * \brief How long the lookup of both families is waited for once the IPv4 one is answered: the
 * resolution delay of RFC 8305 (Happy Eyeballs version 2), section 3
 */
constexpr std::chrono::milliseconds RESOLUTION_DELAY{50};

struct AddrInfoDeleter
{
  void operator()(addrinfo* info) const { freeaddrinfo(info); }
};
using AddrInfoPtr = std::unique_ptr<addrinfo, AddrInfoDeleter>;

struct Query
{
  std::string node;
  std::optional<std::string> service;
  int flags;
  int socktype;
  int protocol;
};

int Resolve(const Query& query, int family, AddrInfoPtr& result)
{
  addrinfo hints{};
  hints.ai_flags = query.flags;
  hints.ai_family = family;
  hints.ai_socktype = query.socktype;
  hints.ai_protocol = query.protocol;

  addrinfo* res = nullptr;
  const int error = getaddrinfo(query.node.c_str(),
                                query.service ? query.service->c_str() : nullptr, &hints, &res);
  result.reset(error == 0 ? res : nullptr);
  return error;
}

/*!
 * \brief The lookup of both families, on a thread of its own that may outlive its caller
 */
struct BothFamiliesLookup
{
  std::mutex mutex;
  std::condition_variable answered;
  bool finished{false};
  int error{EAI_FAIL};
  AddrInfoPtr addresses;
};
} // unnamed namespace

int KODI::NETWORK::GetAddrInfo(const char* node,
                               const char* service,
                               const addrinfo* hints,
                               addrinfo** res)
{
  if (!node || !hints || hints->ai_family != AF_UNSPEC)
    return getaddrinfo(node, service, hints, res);

  const Query query{node, service ? std::optional<std::string>(service) : std::nullopt,
                    hints->ai_flags, hints->ai_socktype, hints->ai_protocol};
  const auto both = std::make_shared<BothFamiliesLookup>();
  try
  {
    std::thread(
        [both, query]
        {
          AddrInfoPtr addresses;
          const int error = Resolve(query, AF_UNSPEC, addresses);
          std::unique_lock lock(both->mutex);
          both->error = error;
          both->addresses = std::move(addresses);
          both->finished = true;
          both->answered.notify_all();
        })
        .detach();
  }
  catch (const std::system_error& error)
  {
    CLog::Log(LOGWARNING, "DNS: no thread for the lookup of '{}' ({}): looked up as before", node,
              error.what());
    return getaddrinfo(node, service, hints, res);
  }

  AddrInfoPtr ipv4;
  Resolve(query, AF_INET, ipv4);

  std::unique_lock lock(both->mutex);
  if (ipv4)
    both->answered.wait_for(lock, RESOLUTION_DELAY, [&both] { return both->finished; });
  else
    both->answered.wait(lock, [&both] { return both->finished; });

  if (both->finished && both->error == 0)
  {
    *res = both->addresses.release();
    return 0;
  }
  if (ipv4)
  {
    if (!both->finished)
      CLog::Log(LOGINFO,
                "DNS: '{}' has its IPv4 address, and no answer for IPv6 {} ms after it: the "
                "resolver may not answer IPv6 queries (AAAA). The IPv4 address is used",
                node, RESOLUTION_DELAY.count());
    *res = ipv4.release();
    return 0;
  }
  return both->error;
}

std::string KODI::NETWORK::SelectDNSAddress(const addrinfo* results)
{
  // take the first address that can reach a remote host, but keep an unreachable one as a
  // fallback so that a name which only resolves to loopback, e.g. "localhost", still works
  std::string fallback;
  for (const addrinfo* info = results; info; info = info->ai_next)
  {
    std::string address = CNetworkBase::GetIpStr(info->ai_addr);
    if (address.empty())
      continue;

    if (IsUnusableForRemoteHost(info))
    {
      if (fallback.empty())
        fallback = std::move(address);
      continue;
    }

    return address;
  }

  return fallback;
}

bool CDNSNameCache::Lookup(const std::string& strHostName, std::string& strIpAddress)
{
  if (strHostName.empty() && strIpAddress.empty())
    return false;

  // first see if this is already an ip address
  in_addr addr4;
  in6_addr addr6;
  strIpAddress.clear();

  if (inet_pton(AF_INET, strHostName.c_str(), &addr4) ||
      inet_pton(AF_INET6, strHostName.c_str(), &addr6))
  {
    strIpAddress = strHostName;
    return true;
  }

  // check if there's a custom entry or if it's already cached
  if (GetCached(strHostName, strIpAddress))
    return true;

  // perform dns lookup
  addrinfo hints{};
  addrinfo* res;

  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags |= AI_CANONNAME;

  if (KODI::NETWORK::GetAddrInfo(strHostName.c_str(), nullptr, &hints, &res) == 0)
  {
    strIpAddress = KODI::NETWORK::SelectDNSAddress(res);
    freeaddrinfo(res);

    if (!strIpAddress.empty())
    {
      Add(strHostName, strIpAddress);
      return true;
    }
  }

  CLog::Log(LOGERROR, "Unable to lookup host: '{}'", strHostName);
  return false;
}

bool CDNSNameCache::GetCached(const std::string& strHostName, std::string& strIpAddress) const
{
  std::lock_guard lock(m_critical);

  if (auto iter = m_hostToIp.find(strHostName); iter != m_hostToIp.end())
  {
    if (!iter->second.m_expirationTime ||
        iter->second.m_expirationTime > std::chrono::steady_clock::now())
    {
      strIpAddress = iter->second.m_ip;
      return true;
    }
    else
      m_hostToIp.erase(iter);
  }

#if !defined(TARGET_WINDOWS) && defined(HAS_FILESYSTEM_SMB)
  if (WSDiscovery::CWSDiscoveryPosix::IsInitialized())
  {
    WSDiscovery::CWSDiscoveryPosix& WSInstance =
        dynamic_cast<WSDiscovery::CWSDiscoveryPosix&>(CServiceBroker::GetWSDiscovery());
    if (WSInstance.GetCached(strHostName, strIpAddress))
      return true;
  }
  else
    CLog::Log(LOGDEBUG, LOGWSDISCOVERY,
              "CDNSNameCache::GetCached: CWSDiscoveryPosix not initialized");
#endif

  // not cached
  return false;
}

void CDNSNameCache::Add(const std::string& strHostName, const std::string& strIpAddress)
{
  std::lock_guard lock(m_critical);
  m_hostToIp.emplace(std::piecewise_construct, std::forward_as_tuple(strHostName),
                     std::forward_as_tuple(strIpAddress, std::chrono::steady_clock::now() + TTL));
}

void CDNSNameCache::AddPermanent(const std::string& strHostName, const std::string& strIpAddress)
{
  std::lock_guard lock(m_critical);
  m_hostToIp.emplace(std::piecewise_construct, std::forward_as_tuple(strHostName),
                     std::forward_as_tuple(strIpAddress, std::nullopt));
}

CDNSNameCache::CacheEntry::CacheEntry(
    std::string ip, std::optional<std::chrono::steady_clock::time_point> expirationTime)
  : m_ip(std::move(ip)), m_expirationTime(expirationTime)
{
}
