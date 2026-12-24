/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmFile.h"
#include "AEPeqControl.h"
#include "utils/DisplayIdentity.h"

#include <string>

namespace AE::PEQ
{
using SOUND::Digits;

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
            !model.empty()   ? model
            : !title.empty() ? title
                             : device};
  }
  if (!playing.empty())
    return {Digits(device.substr(0, device.find(':') + 1) + playing),
            playingTitle.empty() ? playing : playingTitle};
  return {Digits(device), title.empty() ? device : title};
}
} // namespace AE::PEQ
