/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rescue/Key.h"

#include <optional>

/*!
 * \file
 * \brief Hades: what the TV says of a phone that came in with a key made on another computer (rescue/Key.h), and how it
 *        is taken away. All on the application thread.
 *
 * Nothing of it goes through Kodi: it is there for a Kodi that shows nothing. But whoever sees the TV again is told, with
 * "Hades in your browser" turned off too.
 */
namespace HADESWEB::KEY
{

//! Says it from now on, if there is a key: that it waits for a phone, and who came with it
void Watch();
void StopWatch();

//! The key, or the phone that came with it; nothing: there is none
std::optional<Lock> Now();
//! Neither the key nor its phone gets in any more
void Remove();

} // namespace HADESWEB::KEY
