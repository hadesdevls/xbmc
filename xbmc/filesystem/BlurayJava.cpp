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
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIUtils.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <libbluray/bluray.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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

uint64_t BDLiveKeptBytes()
{
  struct stat st;
  if (stat(std::string(BDLIVE_KEPT_FILE).c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    return 0;
  // the file is sparse: what it takes is its blocks, not its length
  return static_cast<uint64_t>(st.st_blocks) * 512;
}

namespace
{
struct ClearResult
{
  int status = -1; //!< the exit status of the program; -1 when it could not be run or did not exit
  std::string said; //!< what it wrote on its standard error
};

//! BDLIVE_KEPT_PROGRAM clear, with what it says (its own environment, not Kodi's)
ClearResult RunClear()
{
  ClearResult result;
  const std::string program(BDLIVE_KEPT_PROGRAM);
  int err[2] = {-1, -1};
  if (pipe2(err, O_CLOEXEC) != 0)
    return result;
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, err[1], 2);
  std::string arg0 = program;
  std::string arg1 = "clear";
  char* argv[] = {arg0.data(), arg1.data(), nullptr};
  char path[] = "PATH=/usr/bin:/usr/sbin";
  char locale[] = "LC_ALL=C";
  char* envp[] = {path, locale, nullptr};
  pid_t pid = -1;
  const int spawned = posix_spawn(&pid, program.c_str(), &actions, nullptr, argv, envp);
  posix_spawn_file_actions_destroy(&actions);
  close(err[1]);
  if (spawned != 0)
  {
    close(err[0]);
    result.said = program + " cannot be run: " + strerror(spawned);
    return result;
  }
  char buffer[512];
  ssize_t n;
  while ((n = read(err[0], buffer, sizeof(buffer))) != 0)
  {
    if (n < 0)
    {
      if (errno == EINTR)
        continue;
      break;
    }
    if (result.said.size() < 4096)
      result.said.append(buffer, static_cast<size_t>(n));
  }
  close(err[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0)
  {
    if (errno != EINTR)
      return result;
  }
  if (WIFEXITED(status))
    result.status = WEXITSTATUS(status);
  StringUtils::Trim(result.said);
  return result;
}
} // namespace

void ClearBDLiveKept()
{
  const std::string heading = CGUIUtils::GetHadesString(65700, 65700);
  const uint64_t bytes = BDLiveKeptBytes();
  if (bytes == 0)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{heading},
                                               CVariant{CGUIUtils::GetHadesString(65702, 65702)});
    return;
  }
  std::string question = CGUIUtils::GetHadesString(65703, 65703);
  StringUtils::Replace(question, "{0}", StringUtils::SizeToString(static_cast<int64_t>(bytes)));
  if (KODI::MESSAGING::HELPERS::ShowYesNoDialogText(CVariant{heading}, CVariant{question}) !=
      KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
    return;

  // (unmounting a file system that was just written may take a moment: the interface goes on)
  auto result = std::make_shared<ClearResult>();
  CGUIDialogBusy::WaitDetached([result](const std::atomic<bool>&) { *result = RunClear(); }, 500,
                               false);
  if (result->status == 0)
  {
    CLog::Log(LOGINFO, "Blu-ray: what discs with BD-Live kept ({} bytes on /storage) is deleted",
              bytes);
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, heading,
                                          CGUIUtils::GetHadesString(65705, 65705));
  }
  else if (result->status == 2)
  {
    CLog::Log(LOGINFO, "Blu-ray: what discs with BD-Live keep is not deleted: {}", result->said);
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{heading},
                                               CVariant{CGUIUtils::GetHadesString(65704, 65704)});
  }
  else
  {
    CLog::Log(LOGERROR, "Blu-ray: what discs with BD-Live keep could not be deleted ({}): {}",
              result->status < 0 ? std::string("the program did not end")
                                 : "exit status " + std::to_string(result->status),
              result->said);
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, heading,
                                          CGUIUtils::GetHadesString(65706, 65706));
  }
}

} // namespace BLURAYJAVA
} // namespace KODI
