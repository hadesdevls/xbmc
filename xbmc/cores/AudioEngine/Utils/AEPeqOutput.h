/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqControl.h"
#include "utils/DisplayIdentity.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace AE::PEQ
{
// Sixteen digits for a text (FNV-1a). It finds a file that was cut short, and it
// names one without saying what it is of: the name that PulseAudio gives to a pair
// of headphones has their Bluetooth address.
inline std::string Digits(std::string_view text)
{
  uint64_t sum = 0xcbf29ce484222325;
  for (const char c : text)
    sum = (sum ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  std::array<char, 17> digits;
  std::snprintf(digits.data(), digits.size(), "%016llx", static_cast<unsigned long long>(sum));
  return digits.data();
}

// Which output it is, for the filters that only this one plays:
// - The display or receiver on an HDMI output, by what it says of itself. The same
//   television can be on another connector tomorrow, and the number that ALSA gives
//   to a connector can change by itself.
// - Where the device is only "the default one" (Bluetooth), the one that plays.
// - Any other output, by its device: a USB sound card, the analog output.
// Two displays of the same model are one, and so are the headphones and the
// speakers of the same jack: nothing tells them apart.
inline Place PlaceOf(const std::string& device, // "ALSA:hdmi:CARD=NVidia,DEV=0"
                     const std::string& title, // As the settings show it.
                     const KODI::UTILS::DisplayIdentity& display,
                     const std::string& playing = {}, // IAESink::GetPlayedOutput()
                     const std::string& playingTitle = {})
{
  if (device.empty())
    return {};
  if (display.Known())
  {
    const auto model = KODI::UTILS::DISPLAY_IDENTITY::Trimmed(display.model);
    return {Digits("display:" + std::to_string(display.maker) + ':' +
                   std::to_string(display.product) + ':' + model),
            !model.empty() ? model : !title.empty() ? title : device};
  }
  if (!playing.empty())
    return {Digits(device.substr(0, device.find(':') + 1) + playing),
            playingTitle.empty() ? playing : playingTitle};
  return {Digits(device), title.empty() ? device : title};
}
} // namespace AE::PEQ
