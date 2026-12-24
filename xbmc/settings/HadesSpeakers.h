/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AESpeakers.h"

#include <optional>
#include <string>
#include <vector>

namespace AE::SPEAKERS
{
/*!
 * As those of HadesEqualizer.h, without the menu. What is said of the speakers is always of one output, the one with
 * this name: false, and nothing changes, if the sound goes to another one by now.
 */
std::optional<Control::State> StateNow();
/*!
 * Further: one more step of the same change, such as a level that follows a finger. Undo() goes back to before the
 * first one.
 */
bool Choose(const std::string& name, Choice choice, bool further = false);
bool Undo(const std::string& name);
std::vector<AEChannel>
Present(); //!< the speakers that the user has, by the settings, and those in use
} // namespace AE::SPEAKERS
