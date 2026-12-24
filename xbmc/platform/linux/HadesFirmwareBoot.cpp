/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesFirmwareBoot.h"

#include "utils/log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
namespace
{
constexpr const char* STATE_FILE = "/run/hades-bootnext";
constexpr const char* HELPER = "/usr/lib/libreelec/hades-bootnext";
// (there from the first time that Kodi starts until the PC is turned off or restarted: /run is in memory)
constexpr const char* STARTED_FILE = "/run/hades-kodi-started";
// (left by a restart that comes back to this system, and used up by the start after it)
constexpr const char* RESTARTED_FILE = "/storage/.cache/hades-restarted";
// (fixed commands: nothing in them comes from outside)
constexpr const char* SET_WINDOWS = "/bin/sh /usr/lib/libreelec/hades-bootnext windows 2>&1";
constexpr const char* KEEP_THIS_START =
    "/bin/sh /usr/lib/libreelec/hades-bootnext again --keep-chosen 2>&1";

std::mutex g_lock;
bool g_read{false};
BootState g_state; // (not changed any more once it is read)
bool g_saidMissing{false};
std::chrono::steady_clock::time_point g_lastTry{};
std::atomic<bool> g_leaving{false}; // (the next start was prepared for another system)

// What the firmware said at the start of the system; nothing offered while it is not known. With g_lock held.
const BootState& State()
{
  if (g_read)
    return g_state;
  // (asked for every frame while the power menu is open: the file is looked for at most every 10 s)
  const auto now = std::chrono::steady_clock::now();
  if (g_lastTry != std::chrono::steady_clock::time_point{} &&
      now - g_lastTry < std::chrono::seconds(10))
    return g_state;
  g_lastTry = now;
  std::ifstream file(STATE_FILE);
  if (!file)
  {
    if (!g_saidMissing)
      CLog::Log(LOGINFO,
                "Hades boot: no {} (hades-bootnext.service has not written it): 'Restart into "
                "Windows' is not shown for now, nor any other system",
                STATE_FILE);
    g_saidMissing = true;
    return g_state;
  }
  std::string text;
  text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  // (a line of about 200 characters for each other system: far more than a firmware has entries for)
  if (text.size() > 65536)
    text.resize(65536);
  g_state = ParseBootState(text);
  g_read = true;
  CLog::Log(LOGINFO, "Hades boot: {}", Describe(g_state));
  CLog::Log(LOGINFO, "Hades boot: {}", DescribeOthers(g_state));
  return g_state;
}

// Runs one of the fixed commands above, or that of PrepareOtherSystem; what it says goes to output. The exit status, -1
// when it is not known, and -2 when the command could not be started.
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

bool CanRebootToWindows()
{
  std::lock_guard<std::mutex> lock(g_lock);
  return OffersWindows(State());
}

const std::vector<OtherSystem>& OtherSystems()
{
  static const std::vector<OtherSystem> none;
  std::lock_guard<std::mutex> lock(g_lock);
  const BootState& state = State();
  return OffersOthers(state) ? state.others : none;
}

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
  if (result.done)
    g_leaving = true;
  return result.done;
}

bool PrepareOtherSystem(const OtherSystem& system)
{
  // (the number and the SHA-256 are checked digit by digit: nothing else reaches the command, not the name either)
  const std::string arguments = ArgumentsForOther(system);
  SetResult result;
  if (arguments.empty())
    result.error = "not an entry of the firmware";
  else
  {
    // The helper looks the entry up again in the firmware, and takes it only as it was.
    std::string output;
    const int status =
        Run(("/bin/sh " + std::string(HELPER) + " " + arguments + " 2>&1").c_str(), output);
    result = ParseOtherResult(output, status == -2 ? 127 : status, system);
  }
  if (!result.done)
    CLog::Log(LOGWARNING,
              "Hades boot: restart into Boot{} \"{}\" not done ({}); the PC is not restarted",
              system.number, system.name, result.error);
  else if (system.allowed)
    CLog::Log(LOGINFO,
              "Hades boot: BootNext={} \"{}\" set, and the firmware gives it back; the PC restarts "
              "into it once, and goes by its boot order after that",
              system.number, system.name);
  else
    CLog::Log(LOGINFO,
              "Hades boot: the next start of this system asks at the PC whether it may start "
              "Boot{} \"{}\", and goes on to it with a yes",
              system.number, system.name);
  if (result.done)
    g_leaving = true;
  return result.done;
}

void KeepThisStartForReboot(bool asksAtStart)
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
  // (a system that a person has to allow first is a restart that comes back to this one too, and then goes on)
  if (asksAtStart && ComesBack(result) && !g_leaving)
  {
    const int fd = open(RESTARTED_FILE, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
      CLog::Log(LOGINFO, "Hades boot: no note of this restart could be left: the next start asks");
    else
      close(fd);
  }
}

bool AskAtThisStart(bool on)
{
  // (a file that cannot be made counts as there: the question is left out rather than asked at every start of Kodi)
  const int fd = open(STARTED_FILE, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd >= 0)
    close(fd);
  const bool restarted = unlink(RESTARTED_FILE) == 0;
  std::lock_guard<std::mutex> lock(g_lock);
  // (the firmware is looked at only where the answer counts)
  const StartQuestion question = AskAtStart(on, fd >= 0, restarted, on ? State() : g_state);
  if (question != StartQuestion::OFF)
    CLog::Log(LOGINFO, "Hades boot: {}", Describe(question));
  return question == StartQuestion::ASK;
}
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
