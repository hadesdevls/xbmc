/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/lib/ISettingCallback.h"

#include <string>

// The menu of what the user can do to decoded sound: the equalizer, the correction of the
// room and the speakers. None of them is a setting. They are files of the profile, and
// resetting the settings leaves them as they are.
namespace AE::SOUND
{
inline constexpr auto SETTING = "audiooutput.hadesequalizer";
void ShowPcmSound();
// What the setting shows beside its name: whether any of it is on.
std::string PcmSoundState();
// Which of them the sound goes through now, for the player information
struct PcmSoundOn
{
  bool equalizer{false};
  bool room{false};
  bool speakers{false};
};
PcmSoundOn PcmSoundNow();

// Once the profile of a user is loaded: what this one chose last time. It is
// read once, and not again for each sound.
void EnterProfile();

// Before a user signs out or another profile loads. What this one chose stops, and
// what a dialog or a file still being read brings later is refused.
void LeaveProfile();

class CPcmSoundSettings final : public ISettingCallback
{
public:
  static CPcmSoundSettings& GetInstance();
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
};
} // namespace AE::SOUND
