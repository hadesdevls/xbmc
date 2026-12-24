/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace AE::PEQ
{
// Called before retiring a local profile. A failed login does not restore
// permission to process samples or accept a pending import for that user.
void LeaveProfile();
} // namespace AE::PEQ
