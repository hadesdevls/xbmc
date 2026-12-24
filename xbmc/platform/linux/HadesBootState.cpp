/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesBootState.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
namespace
{
// a value is kept as it is, cut at 120 characters (a name of the firmware can be anything)
std::string Value(std::string_view v)
{
  if (!v.empty() && v.back() == '\r')
    v.remove_suffix(1);
  return std::string(v.substr(0, 120));
}

template<typename F>
void Lines(std::string_view text, F&& each)
{
  while (!text.empty())
  {
    const size_t end = text.find('\n');
    const std::string_view line = text.substr(0, end);
    const size_t eq = line.find('=');
    if (eq != std::string_view::npos && eq > 0)
      each(line.substr(0, eq), line.substr(eq + 1));
    if (end == std::string_view::npos)
      break;
    text.remove_prefix(end + 1);
  }
}

std::string Entry(const std::string& number, const std::string& name)
{
  if (number.empty())
    return "none";
  return "Boot" + number + (name.empty() ? "" : " \"" + name + "\"");
}

// "<entry>|<SHA-256>|<state>|<name>": nothing when a part is not as the helper writes it, or it is not to be offered
std::optional<OtherSystem> Other(std::string_view value)
{
  std::array<std::string_view, 3> parts;
  for (std::string_view& part : parts)
  {
    const size_t end = value.find('|');
    if (end == std::string_view::npos)
      return std::nullopt;
    part = value.substr(0, end);
    value.remove_prefix(end + 1);
  }
  const auto& [number, sum, state] = parts;
  OtherSystem s{std::string(number), std::string(sum), state == "yes", Value(value)};
  if (!IsEntryNumber(number) || !IsEntrySum(sum) || (state != "yes" && state != "ask") ||
      s.name.empty())
    return std::nullopt;
  // (a name of the firmware is never markup of a label)
  std::replace(s.name.begin(), s.name.end(), '[', '(');
  std::replace(s.name.begin(), s.name.end(), ']', ')');
  return s;
}

// the answer of the helper, with the entry on the line of that key
SetResult Answer(std::string_view output, int exitStatus, std::string_view entry)
{
  SetResult r;
  Lines(output,
        [&r, entry](std::string_view key, std::string_view value)
        {
          if (key == entry)
            r.bootNext = Value(value);
          else if (key == "error")
            r.error = Value(value);
        });
  r.done = IsEntryNumber(r.bootNext) && r.error.empty() && (exitStatus == 0 || exitStatus == -1);
  if (!r.done && r.error.empty())
    r.error = exitStatus > 0 ? "exit " + std::to_string(exitStatus) : "no answer";
  return r;
}
} // namespace

bool IsEntryNumber(std::string_view value)
{
  if (value.size() != 4)
    return false;
  for (const char c : value)
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
      return false;
  return true;
}

bool IsEntrySum(std::string_view value)
{
  return value.size() == 64 &&
         std::all_of(value.begin(), value.end(),
                     [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

BootState ParseBootState(std::string_view text)
{
  BootState s;
  Lines(text,
        [&s](std::string_view key, std::string_view value)
        {
          const std::string v = Value(value);
          s.known = true;
          if (key == "uefi")
            s.uefi = v == "yes";
          else if (key == "writable")
            s.writable = v == "yes";
          else if (key == "current")
            s.current = v;
          else if (key == "current_name")
            s.currentName = v;
          else if (key == "order")
            s.order = v;
          else if (key == "next")
            s.next = v;
          else if (key == "next_name")
            s.nextName = v;
          else if (key == "windows")
            s.windows = v;
          else if (key == "windows_name")
            s.windowsName = v;
          else if (key == "other")
          {
            if (auto other = Other(value))
              s.others.push_back(std::move(*other));
          }
        });
  return s;
}

bool OffersWindows(const BootState& state)
{
  return state.uefi && state.writable && IsEntryNumber(state.windows);
}

bool OffersOthers(const BootState& state)
{
  return state.uefi && state.writable && !state.others.empty();
}

std::string Describe(const BootState& state)
{
  if (!state.known)
    return "the firmware was not asked (no answer from hades-bootnext): 'Restart into Windows' is "
           "not shown";
  if (!state.uefi)
    return "this PC did not start by UEFI, or its firmware gives no boot order: 'Restart into "
           "Windows' is not shown";
  const std::string where = "this start came from " + Entry(state.current, state.currentName) +
                            "; the firmware starts " + Entry(state.next, state.nextName) +
                            " next when nothing chooses another" + "; the boot order is " +
                            (state.order.empty() ? "empty" : state.order);
  if (!IsEntryNumber(state.windows))
    return "no entry of Windows in the boot order of the firmware: 'Restart into Windows' is not "
           "shown; " +
           where;
  if (!state.writable)
    return "Windows is " + Entry(state.windows, state.windowsName) +
           ", but the variables of the firmware cannot be written: 'Restart into Windows' is not "
           "shown; " +
           where;
  return "Windows is " + Entry(state.windows, state.windowsName) +
         ": 'Restart into Windows' is shown" +
         (state.next == state.windows ? " (Windows comes first in the boot order)" : "") + "; " +
         where;
}

std::string DescribeOthers(const BootState& state)
{
  if (!OffersOthers(state))
    return "no entry of another system that the next start can be set to: 'Restart into another "
           "system' is not shown";
  std::string said;
  for (const OtherSystem& other : state.others)
    said += (said.empty() ? "" : ", ") + Entry(other.number, other.name) +
            (other.allowed ? "" : " (allowed at the PC first)");
  return "'Restart into another system' is shown: " + said;
}

SetResult ParseSetResult(std::string_view output, int exitStatus)
{
  return Answer(output, exitStatus, "bootnext");
}

std::string ArgumentsForOther(const OtherSystem& system)
{
  if (!IsEntryNumber(system.number) || !IsEntrySum(system.sum))
    return "";
  return (system.allowed ? "other " : "allow ") + system.number + " " + system.sum;
}

SetResult ParseOtherResult(std::string_view output, int exitStatus, const OtherSystem& system)
{
  SetResult r = Answer(output, exitStatus, system.allowed ? "bootnext" : "request");
  if (r.done && r.bootNext != system.number)
  {
    r.done = false;
    r.error = "answered for Boot" + r.bootNext;
  }
  return r;
}

KeepResult ParseKeepResult(std::string_view output, int exitStatus)
{
  KeepResult r;
  std::string bootNext, kept;
  Lines(output,
        [&](std::string_view key, std::string_view value)
        {
          if (key == "bootnext")
            bootNext = Value(value);
          else if (key == "kept")
            kept = Value(value);
          else if (key == "error")
            r.error = Value(value);
        });
  const bool ended = exitStatus == 0 || exitStatus == -1;
  if (r.error == "no-current-entry")
    r.outcome = KeepResult::Outcome::NO_CURRENT;
  else if (!r.error.empty() || !ended)
    r.outcome = KeepResult::Outcome::FAILED;
  else if (IsEntryNumber(bootNext))
  {
    r.outcome = KeepResult::Outcome::SET;
    r.entry = bootNext;
  }
  else if (bootNext == "none" && IsEntryNumber(kept))
  {
    r.outcome = KeepResult::Outcome::CHOSEN;
    r.entry = kept;
  }
  else if (bootNext == "none" && kept.empty())
    r.outcome = KeepResult::Outcome::ALREADY;
  if (r.outcome == KeepResult::Outcome::FAILED && r.error.empty())
    r.error = exitStatus > 0 ? "exit " + std::to_string(exitStatus) : "no answer";
  return r;
}

std::string Describe(const KeepResult& result)
{
  switch (result.outcome)
  {
    case KeepResult::Outcome::SET:
      return "'Reboot' comes back to this system: BootNext=" + result.entry +
             " (a plain restart would start another entry)";
    case KeepResult::Outcome::ALREADY:
      return "'Reboot': a plain restart starts this system already; nothing written";
    case KeepResult::Outcome::CHOSEN:
      return "'Reboot': the next start was chosen already (BootNext=" + result.entry +
             "), left as it is";
    case KeepResult::Outcome::NO_CURRENT:
      return "'Reboot' goes by the boot order of the firmware: it does not say which entry this "
             "start came from, or the PC started by BIOS; nothing written";
    default:
      return "'Reboot' goes by the boot order of the firmware: BootNext could not be set (" +
             result.error + ")";
  }
}

StartQuestion AskAtStart(bool on, bool first, bool restarted, const BootState& state)
{
  if (!on)
    return StartQuestion::OFF;
  if (!first)
    return StartQuestion::NOT_FIRST;
  if (restarted)
    return StartQuestion::RESTARTED;
  return OffersWindows(state) || OffersOthers(state) ? StartQuestion::ASK : StartQuestion::NO_OTHER;
}

std::string Describe(StartQuestion question)
{
  switch (question)
  {
    case StartQuestion::ASK:
      return "which system to use is asked at this start";
    case StartQuestion::OFF:
      return "which system to use is not asked at the start: the setting is off";
    case StartQuestion::NOT_FIRST:
      return "which system to use is not asked again: only Kodi was restarted";
    case StartQuestion::RESTARTED:
      return "which system to use is not asked: this start was asked from this system";
    default:
      return "which system to use is not asked: there is no other that the next start can be set to";
  }
}

bool ComesBack(const KeepResult& result)
{
  return result.outcome == KeepResult::Outcome::SET ||
         result.outcome == KeepResult::Outcome::ALREADY;
}
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
