/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ActiveAEFollowDisplay.h"
#include "utils/DisplayIdentity.h"

#include <optional>
#include <string>

/*!
 * Hades: the output that "Multichannel PCM whatever the display declares"
 * (audiooutput.hadesbeyondeld, issue #41; cores/AudioEngine/Utils/AEChannelsBeyondEld.h) is kept
 * for: the audio output in use when it was turned on, and the display that output had then
 * (audiooutput.hadesbeyondeldoutput, hidden). It is for that output alone: another output, or the
 * same output with another display, keeps the limits of its display, so that a TV plugged in later
 * is not sent channels it may not take.
 */
namespace ActiveAE::INTERNAL
{
struct BeyondEldOutput
{
  //! "driver:name"
  std::string device;
  //! its display then; maker 0, not known (the output named no display)
  KODI::UTILS::DisplayIdentity identity;
};

//! The text kept in the setting: as RememberedText() where the display is known, else "@" and the
//! device
inline std::string BeyondEldText(const BeyondEldOutput& output)
{
  if (output.identity.Known())
  {
    RememberedDisplay remembered{output.device, output.identity};
    remembered.identity.output.clear();
    return RememberedText(remembered);
  }
  return '@' + output.device;
}

//! The output from its text (BeyondEldText()); none for an empty text or one that is not of that
//! form
inline std::optional<BeyondEldOutput> ParseBeyondEld(const std::string& text)
{
  if (text.size() > 1 && text.front() == '@')
    return BeyondEldOutput{text.substr(1), {}};
  const std::optional<RememberedDisplay> remembered = ParseRemembered(text);
  if (!remembered)
    return std::nullopt;
  return BeyondEldOutput{remembered->device, remembered->identity};
}

//! Why the setting does or does not apply to the output in use (for the log)
enum class BeyondEldWhy
{
  OFF, //!< the setting is off
  APPLIES,
  NO_OUTPUT, //!< no output in use names a device ("Default" of no driver)
  OTHER_OUTPUT, //!< it was turned on for another output
  OTHER_DISPLAY, //!< the output in use has another display than the one it had then
};

/*!
 * \brief Whether the setting applies to the output in use
 * \param kept the output it was turned on for
 * \param device the output in use, "driver:name"
 * \param now the display of that output now; maker 0 when it names none at this moment (as during
 *        a change of display mode): the same output is taken as the same then
 */
inline BeyondEldWhy BeyondEldApplies(const BeyondEldOutput& kept,
                                     const std::string& device,
                                     const KODI::UTILS::DisplayIdentity& now)
{
  if (device.empty() || device.front() == ':' || device.back() == ':')
    return BeyondEldWhy::NO_OUTPUT;
  if (kept.device != device)
    return BeyondEldWhy::OTHER_OUTPUT;
  if (kept.identity.Known() && now.Known() && !KODI::UTILS::SameDisplay(kept.identity, now))
    return BeyondEldWhy::OTHER_DISPLAY;
  return BeyondEldWhy::APPLIES;
}
} // namespace ActiveAE::INTERNAL
