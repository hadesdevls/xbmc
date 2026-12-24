/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesBootState.h"

#include <vector>

namespace KODI::PLATFORM::LINUX::HADESBOOT
{
/*!
 * \brief "Restart into Windows" of the power menu (System.CanRebootToWindows, builtin RebootToWindows).
 *
 * On a PC with Windows and Hades, Windows comes first in the boot order of the firmware, and Hades is started for one
 * start: from the boot menu of the firmware, or by "Restart into LibreELEC Hades" of the installer for Windows, which
 * sets BootNext. "Reboot" comes back to this system (KeepThisStartForReboot), and on a PC where Hades comes first, or
 * where the firmware puts a USB drive first, a restart comes back to it anyway: this entry is the way to Windows. It
 * starts Windows at the next start, and only at that one: it sets BootNext, a variable of the firmware that the
 * firmware deletes when it uses it, to the entry of Windows that the firmware already has. No boot entry is made,
 * changed or deleted, and the boot order stays as it is. The work with the firmware is done by
 * /usr/lib/libreelec/hades-bootnext (also used by the system for the restarts that finish an update).
 */

//! The firmware has an entry of Windows that BootNext can name. Read once from /run/hades-bootnext, which
//! hades-bootnext.service writes before Kodi starts (while that file is not there, asked again every 10 s).
bool CanRebootToWindows();

//! Sets the next start, and only that one, to Windows; true when the firmware gave the value back. The PC is not
//! restarted here. Says what happened in kodi.log.
bool SetWindowsForNextStart();

/*!
 * \brief The other systems of the PC that "Restart into another system" of the power menu offers
 *        (System.CanRebootToOtherSystem, builtin RebootToOtherSystem): empty where there is none, or while the file of
 *        CanRebootToWindows is not there. What it says is that of the start: once it is not empty, it does not change.
 *
 * They start once, as Windows does. But sealed (security/hades/seal.c), the kernel lets no program choose one, so that
 * what the PC starts is never up to an add-on: each is allowed once by a person at the PC, at a start of this system
 * and before the seal.
 */
const std::vector<OtherSystem>& OtherSystems();

/*!
 * \brief Makes the next start ready for one of them: sets it to that system, and only that start, where that is
 *        allowed; if not, leaves the request that the next start of this system makes to the person at the PC, who then
 *        goes on to that system with a yes. True when done, and then the PC is to be restarted, which is not done here.
 *        Says what happened in kodi.log.
 */
bool PrepareOtherSystem(const OtherSystem& system);

/*!
 * \brief "Reboot" comes back to this system (CPowerManager::Reboot, before the restart).
 *
 * Where this start was one start of Hades (from the boot menu of the firmware, or by BootNext) and the boot order
 * starts Windows first, a plain restart would end in Windows. Like the restarts that the system makes itself, "Reboot"
 * sets BootNext to the entry that this start came from (BootCurrent). Nothing is written when a plain restart starts
 * this system already, when the next start was chosen already in this start (Windows or another system), when the
 * firmware does not say which entry this start came from, or on a start by BIOS. Says in kodi.log where the restart
 * goes. It never stops the restart.
 *
 * asksAtStart: "Ask which system when Hades starts" is on. A restart that comes back to this system leaves a note then,
 * and the start that finds it does not ask (AskAtThisStart). None is left on the way to another system.
 */
void KeepThisStartForReboot(bool asksAtStart = false);

/*!
 * \brief Whether Kodi, now that its interface is up, asks which system to use ("Ask which system when Hades starts").
 *
 * True at most once in each start of the PC, and never after a restart that was asked from this system. A PC that wakes
 * up from suspend does not start Kodi, so it does not ask either. The note of KeepThisStartForReboot is used up here,
 * whether the setting is on or not. Says what it decided in kodi.log.
 */
bool AskAtThisStart(bool on);
} // namespace KODI::PLATFORM::LINUX::HADESBOOT
