/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebOrigin.h"

#include "ServiceBroker.h"
#include "network/Network.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

#include <chrono>
#include <mutex>

#if defined(TARGET_LINUX)
#include <resolv.h>
#endif

namespace KODI::NETWORK
{
namespace
{
constexpr auto SAID_EACH = std::chrono::minutes(1);

//! This PC as others may call it: its name, and with the domain of the network
std::vector<std::string> OwnNames()
{
  std::string name;
  if (!CServiceBroker::GetNetwork().GetHostName(name) || name.empty())
    return {};
  std::vector<std::string> names{ORIGIN::Lower(name)};
#if defined(TARGET_LINUX)
  struct __res_state network = {};
  if (res_ninit(&network) == 0)
  {
    for (int i = 0; i < MAXDNSRCH && network.dnsrch[i]; ++i)
      names.push_back(names.front() + "." + ORIGIN::Lower(network.dnsrch[i]));
    res_nclose(&network);
  }
#endif
  return names;
}

//! (what a page says is of whoever made the page)
std::string Clean(std::string_view said)
{
  std::string clean(said.substr(0, 100));
  for (char& c : clean)
    if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
        std::string_view("-._:/[]").find(c) == std::string_view::npos)
      c = '?';
  return clean;
}

void SayRefused(const ORIGIN::Asks& asks)
{
  static std::mutex mutex;
  static std::chrono::steady_clock::time_point next;
  static unsigned int since = 0;
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(mutex);
  ++since;
  if (now < next)
    return;
  next = now + SAID_EACH;
  const std::string page = asks.origin ? Clean(*asks.origin) : "http://" + Clean(asks.host);
  CLog::Log(LOGWARNING, "Remote control: refused what the origin \"{}\" asked of \"{}\" ({} refused since this was last said). If it is "
                        "yours, <jsonrpc><alloworigin>{}</alloworigin></jsonrpc> in advancedsettings.xml lets it in{}",
            page, Clean(asks.host), since, page, page == "null" ? " (and every page that does not say which it is)" : "");
  since = 0;
}
} // namespace

bool MayAsk(const ORIGIN::Asks& asks)
{
  if (!asks.origin && !asks.browser)
    return true;
  const std::vector<std::string>& allowed = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_jsonAllowOrigins;
  // (what this PC is called is looked for only where it matters)
  if (ORIGIN::MayAsk(asks, {}, allowed) || ORIGIN::MayAsk(asks, OwnNames(), allowed))
    return true;
  SayRefused(asks);
  return false;
}

} // namespace KODI::NETWORK
