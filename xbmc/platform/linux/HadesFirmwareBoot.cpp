/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesFirmwareBoot.h"

#include "HadesBootState.h"
#include "utils/log.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
namespace
{
constexpr const char* STATE_FILE = "/run/hades-bootnext";
constexpr const char* HELPER = "/usr/lib/libreelec/hades-bootnext";
// (fixed commands: nothing in them comes from outside)
constexpr const char* SET_WINDOWS = "/bin/sh /usr/lib/libreelec/hades-bootnext windows 2>&1";
constexpr const char* KEEP_THIS_START =
    "/bin/sh /usr/lib/libreelec/hades-bootnext again --keep-chosen 2>&1";

std::mutex g_lock;
bool g_read{false};
bool g_offers{false};
bool g_saidMissing{false};
std::chrono::steady_clock::time_point g_lastTry{};
} // namespace

bool CanRebootToWindows()
{
  std::lock_guard<std::mutex> lock(g_lock);
  if (g_read)
    return g_offers;
  // (asked for every frame while the power menu is open: the file is looked for at most every 10 s)
  const auto now = std::chrono::steady_clock::now();
  if (g_lastTry != std::chrono::steady_clock::time_point{} &&
      now - g_lastTry < std::chrono::seconds(10))
    return false;
  g_lastTry = now;
  std::ifstream file(STATE_FILE);
  if (!file)
  {
    if (!g_saidMissing)
      CLog::Log(LOGINFO,
                "Hades boot: no {} (hades-bootnext.service has not written it): 'Restart into "
                "Windows' is not "
                "shown for now",
                STATE_FILE);
    g_saidMissing = true;
    return false;
  }
  std::string text;
  text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  if (text.size() > 8192)
    text.resize(8192);
  const BootState state = ParseBootState(text);
  g_read = true;
  g_offers = OffersWindows(state);
  CLog::Log(LOGINFO, "Hades boot: {}", Describe(state));
  return g_offers;
}

namespace
{
// Runs one of the fixed commands above; what it says goes to output. The exit status, -1 when it is not known, and
// -2 when the command could not be started.
int Run(const char* command, std::string& output)
{
  FILE* p = popen(command, "r");
  if (!p)
    return -2;
  char buffer[256];
  while (output.size() < 4096 && fgets(buffer, sizeof(buffer), p))
    output += buffer;
  const int rc = pclose(p);
  if (rc == -1)
    return -1;
  return WIFEXITED(rc) ? WEXITSTATUS(rc) : 128;
}
} // namespace

bool SetWindowsForNextStart()
{
  // The helper looks the entry of Windows up again in the firmware: that, and not what was read at the start, counts.
  std::string output;
  const int status = Run(SET_WINDOWS, output);
  if (status == -2)
  {
    CLog::Log(LOGERROR, "Hades boot: 'Restart into Windows' not done: hades-bootnext could not be "
                        "started; the PC is not restarted");
    return false;
  }
  const SetResult result = ParseSetResult(output, status);
  if (result.done)
    CLog::Log(
        LOGINFO,
        "Hades boot: 'Restart into Windows': BootNext={} set, and the firmware gives it back; "
        "the PC restarts into Windows once, and goes by its boot order after that",
        result.bootNext);
  else
    CLog::Log(LOGWARNING,
              "Hades boot: 'Restart into Windows' not done ({}); the PC is not restarted",
              result.error);
  return result.done;
}

void KeepThisStartForReboot()
{
  if (access(HELPER, R_OK) != 0)
  {
    CLog::Log(LOGINFO, "Hades boot: no {}: 'Reboot' goes by the boot order of the firmware",
              HELPER);
    return;
  }
  std::string output;
  const int status = Run(KEEP_THIS_START, output);
  const KeepResult result = ParseKeepResult(output, status == -2 ? 127 : status);
  CLog::Log(result.outcome == KeepResult::Outcome::FAILED ? LOGWARNING : LOGINFO, "Hades boot: {}",
            Describe(result));
}
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
