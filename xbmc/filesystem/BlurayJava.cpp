/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BlurayJava.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIUtils.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>

#include <libbluray/bluray.h>

namespace KODI
{
namespace BLURAYJAVA
{
namespace
{
std::string LibblurayVersion()
{
  int major = 0;
  int minor = 0;
  int micro = 0;
  bd_get_version(&major, &minor, &micro);
  return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(micro);
}

bool IsFile(std::string_view path)
{
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(path), ec);
}

bool IsSocket(std::string_view path)
{
  std::error_code ec;
  return std::filesystem::is_socket(std::filesystem::path(path), ec);
}

//! JAVA_VERSION of a runtime's "release" file, which every JDK and JRE since 8 has
std::string ReleaseJavaVersion(std::string_view runtime)
{
  std::ifstream release(std::string(runtime) + "/release");
  std::string line;
  while (std::getline(release, line))
  {
    constexpr std::string_view key = "JAVA_VERSION=";
    if (line.compare(0, key.size(), key) != 0)
      continue;
    std::string value = line.substr(key.size());
    StringUtils::Trim(value);
    StringUtils::Trim(value, "\"");
    return value.size() < 32 ? value : std::string();
  }
  return {};
}

BdjFacts GatherBdjFacts(bool bdjHandled, std::string_view version)
{
  BdjFacts facts;
  facts.bdjHandled = bdjHandled;
  facts.programPresent = IsFile(SERVICE_PROGRAM);
  facts.runtimePresent = IsFile(std::string(SERVICE_RUNTIME) + "/release");
  facts.jarPresent = IsFile(JarPath(version, false)) && IsFile(JarPath(version, true));
  // Read only: libbluray reads the same variable with getenv() on its own.
  const char* socket = std::getenv(std::string(SERVICE_SOCKET_ENV).c_str());
  facts.socketPath = socket && *socket ? std::string(socket) : std::string(SERVICE_SOCKET);
  facts.socketPresent = IsSocket(facts.socketPath);
  if (facts.runtimePresent)
    facts.javaVersion = ReleaseJavaVersion(SERVICE_RUNTIME);
  const auto settings = CServiceBroker::GetSettingsComponent()
                            ? CServiceBroker::GetSettingsComponent()->GetSettings()
                            : nullptr;
  facts.bdLive = settings && settings->GetBool(std::string(BDLIVE_SETTING));
  return facts;
}

//! Once in each run of Kodi: the add-on of the Java runtime that the menus needed is not used
void SayAddonNotUsed()
{
  static std::once_flag once;
  std::call_once(once,
                 []
                 {
                   ADDON::AddonPtr addon;
                   if (!CServiceBroker::GetAddonMgr().GetAddon(std::string(JRE_ADDON_ID), addon,
                                                               ADDON::OnlyEnabled::CHOICE_NO) ||
                       !addon)
                     return;
                   CLog::Log(LOGINFO,
                             "Blu-ray Java menus: the add-on {} (\"JRE for BD-J menus\", in {}) "
                             "is installed and is not used: the menus run in the Java runtime of "
                             "the BD-J service, which comes with the system. It can be "
                             "uninstalled.",
                             JRE_ADDON_ID, CSpecialProtocol::TranslatePath(addon->Path()));
                 });
}
} // namespace

BdjReport ReportBdj(bool bdjHandled, std::string_view where)
{
  BdjReport report;
  report.version = LibblurayVersion();
  report.facts = GatherBdjFacts(bdjHandled, report.version);
  report.state = DecideBdj(report.facts);
  CLog::Log(report.state == BdjState::READY ? LOGINFO : LOGWARNING, "{} - {}", where,
            DescribeBdj(report.state, report.facts, report.version));
  SayAddonNotUsed();
  return report;
}

std::string BdjUserText(const BdjReport& report)
{
  const BdjMessageIds ids = BdjMessage(report.state);
  if (ids.core == 0)
    return {};
  std::string text = CGUIUtils::GetHadesString(ids.core, ids.estuary);
  if (report.state == BdjState::NO_JAR)
    StringUtils::Replace(text, "{0}", report.version);
  return text;
}

void NotifyBdj(const BdjReport& report)
{
  const std::string text = BdjUserText(report);
  if (text.empty())
    return;
  // #29803: "BD-J menu error", Kodi's own heading for this, translated by Kodi
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Warning,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(29803), text, 12000);
}

void ReportBdjError(const BdjReport& opened, std::string_view where)
{
  BdjReport report = opened;
  if (report.state == BdjState::READY)
    report.state = BdjState::START_FAILED;
  CLog::Log(LOGWARNING, "{} - {}", where, DescribeBdj(report.state, report.facts, report.version));
  NotifyBdj(report);
}

} // namespace BLURAYJAVA
} // namespace KODI
