/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmStore.h"
#include "AEPeqControl.h"

#include <string>
#include <vector>

namespace AE::PEQ
{
#if defined(TARGET_LINUX)
// The filters of one user, in files of the profile folder (AEPcmStore.h). They hold
// the text of the filters. None of these functions belongs in the audio thread.
using Saved = SOUND::Saved<Equalizer>;
using SOUND::OwnFile;
[[nodiscard]] Saved LoadChoice(const std::string& file);
[[nodiscard]] bool SaveChoice(const std::string& file, const Choice& choice);
using CSaveNewest = SOUND::SaveNewest<Equalizer>;
[[nodiscard]] Control::Own LoadOwn(const std::string& file, std::vector<std::string>& damaged);
#endif
} // namespace AE::PEQ
