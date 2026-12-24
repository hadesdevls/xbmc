/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AERoomDesign.h"

#include <optional>
#include <string>

namespace AE::ROOM
{
/*!
 * As those of HadesEqualizer.h, without the menu. A correction is always of one output, the one with this name: false,
 * and nothing changes, if the sound goes to another one by now. LoadRoom() reads one; a choice without one takes it away.
 * It is heard a moment later, when it is ready.
 */
std::optional<Control::State> StateNow();
bool Choose(const std::string& name, Choice choice);
bool Undo(const std::string& name);
} // namespace AE::ROOM
