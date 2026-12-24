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

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
/*!
 * \brief What the UEFI firmware of the PC starts, as /usr/lib/libreelec/hades-bootnext says it ("key=value", one per
 *        line). hades-bootnext.service leaves it in /run/hades-bootnext at every start of the system, before Kodi.
 *
 * Entries are named by their number, four hexadecimal digits ("0003" is Boot0003). "next" is what a plain restart
 * starts (a BootNext that is set, or the first active entry of the boot order); "windows" the entry of Windows
 * (Windows Boot Manager, \EFI\Microsoft\Boot\bootmgfw.efi), empty when there is none.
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
};

BootState ParseBootState(std::string_view text);

//! "Restart into Windows" is offered: a start by UEFI, an entry of Windows, and variables that can be written.
bool OffersWindows(const BootState& state);

//! One line for kodi.log: whether the entry of the power menu is shown, why, and what a plain restart starts.
std::string Describe(const BootState& state);

//! What "hades-bootnext windows" answered.
struct SetResult
{
  bool done{false};
  std::string bootNext; //!< the entry it set, four hexadecimal digits
  std::string
      error; //!< its reason when it did not ("no-windows-entry", "read-only", "not-written"...)
};

/*!
 * \brief Done when the helper said "bootnext=<entry>" (it says it only after the firmware gave the value back) and no
 *        error, and did not end with a failure. exitStatus -1: not known (the status of the process was lost), which
 *        does not count against it; anything else but 0 does.
 */
SetResult ParseSetResult(std::string_view output, int exitStatus);

//! What "hades-bootnext again --keep-chosen" answered before "Reboot".
struct KeepResult
{
  enum class Outcome
  {
    SET, //!< BootNext = this start: the restart comes back to this system
    ALREADY, //!< a plain restart starts this system already: nothing written
    CHOSEN, //!< the next start was chosen already ("Restart into Windows"): left as it is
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

//! Four hexadecimal digits in capitals, as the helper writes the number of an entry.
bool IsEntryNumber(std::string_view value);
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
