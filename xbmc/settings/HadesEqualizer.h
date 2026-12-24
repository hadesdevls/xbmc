/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEPeqControl.h"
#include "settings/lib/ISettingCallback.h"

#include <optional>
#include <string>

namespace AE::PEQ
{
inline constexpr auto SETTING = "audiooutput.hadesequalizer";
void ShowEqualizer();

// Once the profile of a user is loaded: what this one chose last time. It is
// read once, and not again for each sound.
void EnterProfile();

// Before a user signs out or another profile loads. The filters of this one
// stop, and what a dialog or a file still being read brings later is refused.
void LeaveProfile();

/*!
 * For whoever changes it elsewhere than on the TV ("Hades in your browser"), of the user that is signed in; the
 * application thread. What is chosen is heard at once, and kept as the dialog keeps it.
 */
std::optional<Control::State> StateNow(); //!< nothing: there is no user, or no engine for it
bool Choose(Choice choice); //!< for whichever plays: the output's own, or the general one
/*!
 * The output with this name gets one of its own, a copy of what it plays if no other is given, or goes back to the
 * general one. False, and nothing changes, if the sound goes to another output by now.
 */
bool ChooseOwn(const std::string& name, std::optional<Choice> choice = {});
bool ChooseGeneral(const std::string& name);
bool Undo();

class CEqualizerSettings final : public ISettingCallback
{
public:
  static CEqualizerSettings& GetInstance();
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
};
} // namespace AE::PEQ
