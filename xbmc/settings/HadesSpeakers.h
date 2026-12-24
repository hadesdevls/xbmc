/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AESpeakers.h"

#include <functional>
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
/*!
 * The test sound (AESpeakerTest.h) in the one that is wanted, asked for each 20 ms, until it is none. On a thread of its
 * own: it takes as long as it sounds. It goes through all that the user has on, as films do.
 */
void PlayTest(const std::vector<AEChannel>& speakers,
              bool louder,
              const std::function<std::optional<AEChannel>()>& wanted);
} // namespace AE::SPEAKERS
