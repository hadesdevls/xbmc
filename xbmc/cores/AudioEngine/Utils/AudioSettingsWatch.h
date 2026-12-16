/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the one listener of the process for the audio settings that a playing stream follows
// (AudioSettingsLive.h).
//
// The settings manager calls its callbacks from the thread that changed the setting, after it has
// let go of its lock, and UnregisterCallback() does not wait for a call that is in progress
// (CSettingsManager::OnSettingChanged()). An object that lives as long as a playback
// (CVideoPlayerAudio) could then be called after it was destroyed, when a setting changes from
// another thread (JSON-RPC, an add-on) just as the playback ends. So no player is a callback: this
// object is, it is never destroyed, and it only counts; each player compares the counts with what
// it saw, on its own thread.

#include "cores/AudioEngine/Utils/AudioSettingsLive.h"
#include "settings/Settings.h"
#include "settings/SettingsContainer.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/Setting.h"

#include <memory>

namespace LIVEAUDIO::SETTINGS
{

class CWatch : public ISettingCallback
{
public:
  //! The one of the process. It is never destroyed: a settings manager keeps a pointer to it
  static CWatch& Get()
  {
    static CWatch* const watch = new CWatch();
    return *watch;
  }

  //! The settings it listens to. Each player registers it again (RegisterCallback() keeps a set:
  //! that changes nothing, and registers it with a manager that was cleared and loaded again)
  static SettingsContainer Settings()
  {
    return {CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_CONFIG,
            CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH,
            CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK,
            CSettings::SETTING_AUDIOOUTPUT_HADESDRC};
  }

  //! The counts as they are now
  SGenerations Now() const { return m_counts.Now(); }

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override
  {
    if (setting)
      m_counts.Changed(setting->GetId() == CSettings::SETTING_AUDIOOUTPUT_HADESDRC);
  }

private:
  CWatch() = default;

  CCounts m_counts;
};

} // namespace LIVEAUDIO::SETTINGS
