/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
/*!
 * \brief Another system of the PC (SteamOS, a Linux distribution): "other=<entry>|<SHA-256>|<yes, ask or no>|<name>".
 *
 * The SHA-256 is that of the entry as the helper saw it: it takes the number back only with it, so an entry that has
 * changed since is never started for the one that was chosen.
 */
struct OtherSystem
{
  std::string number;
  std::string sum; //!< 64 hexadecimal digits
  bool allowed{false}; //!< the next start can be set to it now ("yes"); if not, a person at the PC allows it first
  std::string name; //!< for people: none is empty, and no two are the same
};

/*!
 * \brief What the UEFI firmware of the PC starts, as /usr/lib/libreelec/hades-bootnext says it ("key=value", one per
 *        line). hades-bootnext.service leaves it in /run/hades-bootnext at every start of the system, before Kodi.
 *
 * Entries are named by their number, four hexadecimal digits ("0003" is Boot0003). "next" is what a plain restart
 * starts (a BootNext that is set, or the first active entry of the boot order); "windows" the entry of Windows
 * (Windows Boot Manager, \EFI\Microsoft\Boot\bootmgfw.efi), empty when there is none; "other", once for each, an entry
 * of another system of the PC (OtherSystem).
 */
struct BootState
{
  bool known{false}; //!< the text said anything at all
  bool uefi{false};
  bool writable{false}; //!< the variables of the firmware can be written
  std::string current;
  std::string currentName;
  std::string order;
  std::string next;
  std::string nextName;
  std::string windows;
  std::string windowsName;
  std::vector<OtherSystem> others; //!< the ones that are "yes" or "ask", in the boot order
};

BootState ParseBootState(std::string_view text);

//! "Restart into Windows" is offered: a start by UEFI, an entry of Windows, and variables that can be written.
bool OffersWindows(const BootState& state);

//! "Restart into another system" is offered: the same, with an entry of another system.
bool OffersOthers(const BootState& state);

//! One line for kodi.log: whether the entry of the power menu is shown, why, and what a plain restart starts.
std::string Describe(const BootState& state);

//! One line for kodi.log: the other systems that the power menu offers, and which of them have to be allowed first.
std::string DescribeOthers(const BootState& state);

//! What the helper answered to "windows", or to the words for another system.
struct SetResult
{
  bool done{false};
  std::string bootNext; //!< the entry it set, or left the request for: four hexadecimal digits
  std::string
      error; //!< its reason when it did not ("no-windows-entry", "read-only", "not-written"...)
};

/*!
 * \brief Done when the helper said "bootnext=<entry>" (it says it only after the firmware gave the value back) and no
 *        error, and did not end with a failure. exitStatus -1: not known (the status of the process was lost), which
 *        does not count against it; anything else but 0 does.
 */
SetResult ParseSetResult(std::string_view output, int exitStatus);

/*!
 * \brief The words of the helper for another system: "other <entry> <SHA-256>" sets the next start to it, where that is
 *        allowed; "allow <entry> <SHA-256>" has the next start of this system ask a person at the PC for it. Empty, and
 *        then nothing is to be run, unless both are exactly as the helper writes them.
 */
std::string ArgumentsForOther(const OtherSystem& system);

//! What the helper answered to them: as ParseSetResult, with "request=<entry>" for "allow", and only for that entry.
SetResult ParseOtherResult(std::string_view output, int exitStatus, const OtherSystem& system);

//! What "hades-bootnext again --keep-chosen" answered before "Reboot".
struct KeepResult
{
  enum class Outcome
  {
    SET, //!< BootNext = this start: the restart comes back to this system
    ALREADY, //!< a plain restart starts this system already: nothing written
    CHOSEN, //!< the next start was chosen already (Windows or another system): left as it is
    NO_CURRENT, //!< the firmware does not say which entry this start came from, or the PC started by BIOS
    FAILED, //!< the firmware did not take it, or no answer
  };
  Outcome outcome{Outcome::FAILED};
  std::string entry; //!< the entry of BootNext: set, or kept
  std::string error;
};

KeepResult ParseKeepResult(std::string_view output, int exitStatus);

//! One line for kodi.log: where the restart goes.
std::string Describe(const KeepResult& result);

/*!
 * \brief "Ask which system when Hades starts" (powermanagement.hadesasksystem, off by default): whether this start of
 *        Kodi asks, and why not when it does not.
 */
enum class StartQuestion
{
  ASK,
  OFF, //!< the setting is off
  NOT_FIRST, //!< Kodi started already in this start of the PC: it was restarted, not the PC
  RESTARTED, //!< the PC comes from a restart that was asked from this system, to come back to it
  NO_OTHER, //!< there is no other system that the next start can be set to
};

StartQuestion AskAtStart(bool on, bool first, bool restarted, const BootState& state);

//! One line for kodi.log: what the start did about the question.
std::string Describe(StartQuestion question);

//! "Reboot" comes back to this system, by what the helper answered: the start that follows does not ask.
bool ComesBack(const KeepResult& result);

//! Four hexadecimal digits in capitals, as the helper writes the number of an entry.
bool IsEntryNumber(std::string_view value);

//! 64 hexadecimal digits in small letters, as the helper writes the SHA-256 of an entry.
bool IsEntrySum(std::string_view value);
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
