/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesBadges.h"

#include "ServiceBroker.h"
#include "guilib/WindowIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/TimeUtils.h"
#include "utils/Variant.h"

using namespace KODI::UTILS::START_BADGES;

CShow CGUIDialogHadesBadges::m_show;

CGUIDialogHadesBadges::CGUIDialogHadesBadges()
  : CGUIDialogHadesOverlay(WINDOW_DIALOG_HADES_BADGES,
                           "DialogHadesBadges.xml",
                           "special://xbmc/system/hades/overlays/DialogHadesBadges.xml")
{
}

void CGUIDialogHadesBadges::Update(std::optional<unsigned int> video,
                                   bool ready,
                                   const Badges& badges)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  m_show.Update(CTimeUtils::GetFrameTime(),
                settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESSTARTBADGES),
                video, ready, badges);
}

void CGUIDialogHadesBadges::UpdateVisibility()
{
  if (!m_show.Visible(CTimeUtils::GetFrameTime(), VideoIsFree()))
  {
    if (IsDialogRunning())
      Close();
    return;
  }
  if (const Badges& words = m_show.Shown(); words != m_words)
  {
    m_words = words;
    SetProperty("hades.badges.picture", words.picture.name);
    SetProperty("hades.badges.picturedetail", words.picture.detail);
    SetProperty("hades.badges.sound", words.sound.name);
    SetProperty("hades.badges.sounddetail", words.sound.detail);
  }
  Open();
}
