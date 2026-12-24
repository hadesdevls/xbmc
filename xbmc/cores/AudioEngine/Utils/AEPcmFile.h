/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AE::SOUND
{
// Sixteen digits for a text (FNV-1a). It finds a file that was cut short, and it
// names one without saying what it is of: the name that PulseAudio gives to a pair
// of headphones has their Bluetooth address.
[[nodiscard]] std::string Digits(std::string_view text);

#if defined(TARGET_LINUX)
// What one user chose for the sound, in the files of the profile folder. Each starts
// with a title that says what it is and the digits of all that follows them. None of
// these functions belongs in the audio thread.
struct Stored
{
  std::optional<std::string> text; // What follows the digits.
  bool damaged{false}; // There is a file, and nothing in it can be trusted.
};
[[nodiscard]] Stored LoadFile(const std::string& file, std::string_view title, size_t maxBytes);

// All of it or nothing: until the new file is on the disk, the last one stays. No text
// means no file. One that is damaged is kept with another name.
[[nodiscard]] bool SaveFile(const std::string& file,
                            std::string_view title,
                            const std::optional<std::string>& text,
                            bool damaged);

// An output that has its own has another file beside that one, by its key. No key: the
// same file.
[[nodiscard]] std::string OwnFile(const std::string& file, const std::string& key);
// The key and the file of each one that there is.
[[nodiscard]] std::map<std::string, std::string> OwnFiles(const std::string& file);
#endif
} // namespace AE::SOUND
