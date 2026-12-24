/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqDesign.h"

#include <atomic>
#include <string>

namespace AE::PEQ
{
// A file as the user accepted it. The text stays with its filters, because each
// output needs them made for its own rate and speakers.
struct Filters
{
  std::string text;
  Profile profile;
  double loweredDb; // What the volume goes down where the preamp is not enough.
};

enum class InputError
{
  TOO_LARGE,
  UNREADABLE,
  CANCELLED
};

using ImportResult = std::variant<InputError, Failure, Filters>;

[[nodiscard]] ImportResult Import(std::string text);

#if defined(TARGET_LINUX)
// All that a file holds. Not for the audio or the GUI thread. The path is absolute, on
// a local disk, without links.
[[nodiscard]] std::variant<InputError, std::string> ReadLocal(const std::string& path,
                                                              size_t maxBytes,
                                                              const std::atomic<bool>& stop);

// The same for filters. Only the text is kept.
[[nodiscard]] ImportResult LoadLocal(const std::string& path, const std::atomic<bool>& stop);
#endif
} // namespace AE::PEQ
