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

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
namespace
{
constexpr const char* STATE_FILE = "/run/hades-bootnext";
// (a fixed command: nothing in it comes from outside)
constexpr const char* SET_WINDOWS = "/bin/sh /usr/lib/libreelec/hades-bootnext windows 2>&1";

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

bool SetWindowsForNextStart()
{
  // The helper looks the entry of Windows up again in the firmware: that, and not what was read at the start, counts.
  std::string output;
  int status = -1;
  if (FILE* p = popen(SET_WINDOWS, "r"))
  {
    char buffer[256];
    while (output.size() < 4096 && fgets(buffer, sizeof(buffer), p))
      output += buffer;
    const int rc = pclose(p);
    if (rc != -1 && WIFEXITED(rc))
      status = WEXITSTATUS(rc);
    else if (rc != -1)
      status = 128;
  }
  else
  {
    CLog::Log(LOGERROR, "Hades boot: 'Restart into Windows' not done: hades-bootnext could not be "
                        "started; the PC is not "
                        "restarted");
    return false;
  }
  const SetResult result = ParseSetResult(output, status);
  if (result.done)
    CLog::Log(LOGINFO,
              "Hades boot: 'Restart into Windows': BootNext={} set, and the firmware gives it "
              "back; the PC restarts "
              "into Windows once, and goes by its boot order after that",
              result.bootNext);
  else
    CLog::Log(LOGWARNING,
              "Hades boot: 'Restart into Windows' not done ({}); the PC is not restarted",
              result.error);
  return result.done;
}
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
