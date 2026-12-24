/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqControl.h"

#include <string>
#include <vector>

namespace AE::PEQ
{
#if defined(TARGET_LINUX)
// The choice of one user, in one file of the profile folder. It holds the text
// of the filters, so that the original file and its USB drive can go away.
// Neither function belongs in the audio thread.
struct Saved
{
  Choice choice;
  bool damaged{false}; // There is a file, and nothing in it can be trusted.
};
[[nodiscard]] Saved LoadChoice(const std::string& file);

// All of it or nothing: until the new file is on the disk, the last one stays.
// A damaged one is kept with another name. No filters means no file.
[[nodiscard]] bool SaveChoice(const std::string& file, const Choice& choice);

// An output that has its own has another file beside that one, by its key. No key:
// the same file.
[[nodiscard]] std::string OwnFile(const std::string& file, const std::string& key);
// All of them. The files that cannot be trusted are named, and left out.
[[nodiscard]] Control::Own LoadOwn(const std::string& file, std::vector<std::string>& damaged);
#endif
} // namespace AE::PEQ
