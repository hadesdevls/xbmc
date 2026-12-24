/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

class TiXmlElement;

/*!
 * \file
 * \brief Hades: the safe picture in Kodi (HadesSafeSignal.h): put, taken away and kept with the settings of the profile,
 *        and the signal that somebody saw last
 *
 * Everything but AtLoad() is of the application thread. A change of these settings asks about itself, with what calls
 * this: here nothing asks.
 */
namespace KODI::SETTINGS::SAFE_SIGNAL
{

/*!
 * \brief The settings of a file as it was read, before Kodi takes them: with the safe values, where who looks after Kodi
 *        while it does not run was asked for them (ASKED)
 * \return they are others: they have to be saved
 */
bool AtLoad(TiXmlElement* settings, const std::string& file);

//! ... which it says with this file, that is of one start of Kodi
constexpr const char* ASKED = "/run/hades-rescue/safe";

//! The safe picture is there, and what it had before is kept
bool On();
//! It is put (again). \return how many settings are others now, -1 if what they had could not be kept: nothing changes
int Put();
//! What they had before is put, but for one that somebody changed since; it is still kept
void PutBack();
//! What they had is not kept any longer: the picture that there is now stays
void Forget();

//! The settings of the signal that there is now, in one text: another one is another signal
std::string Signal();
//! ... which is one that somebody sees
void Seen();
//! When somebody saw a signal that is not the one of now, in seconds since 1970; nothing: none is known
std::optional<int64_t> SeenAnother();
//! ... which is put. \return whether there was one
bool PutSeen();

} // namespace KODI::SETTINGS::SAFE_SIGNAL
