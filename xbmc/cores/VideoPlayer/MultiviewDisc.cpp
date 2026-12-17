/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MultiviewDisc.h"

#include "MultiviewChoice.h"
#include "ServiceBroker.h"
#include "guilib/StereoscopicsManager.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "windowing/WinSystem.h"

extern "C"
{
#include <libavcodec/avcodec.h>
}

bool KODI::MULTIVIEW::DiscSecondViewWanted(const char** why)
{
  if (why)
    *why = nullptr;

  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
  {
    if (why)
      *why = "there are no settings";
    return false;
  }

  const int setting = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DMVC);
  CWinSystemBase* const winSystem = CServiceBroker::GetWinSystem();

  Player player;
  // (Hades: a display that shows two pictures side by side, AR glasses in 3D, shows 3D too)
  player.allowed = Allowed(setting, winSystem && (winSystem->HasStereoDisplay() ||
                                                  winSystem->ShowsTwoPictures()));
  player.decoder = avcodec_find_decoder_by_name(DECODER_NAME) != nullptr;
  player.mono = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE) ==
                STEREOSCOPIC_PLAYBACK_MODE_MONO;

  if (why && !DiscWanted(player))
    *why = !player.allowed && setting == SETTING_AUTOMATIC
               ? "the setting for the two views is on automatic, and the display does not say "
                 "that it takes 3D nor shows two pictures side by side"
           : !player.allowed ? "the setting for the two views is off"
           : !player.decoder ? "this build has no decoder for the two views"
                             : "stereoscopic videos are set to be played as 2D";
  return DiscWanted(player);
}

bool KODI::MULTIVIEW::DiscSimulate3DDisplay()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetBool(SIMULATE_3D_SETTING);
}
