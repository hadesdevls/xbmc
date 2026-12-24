/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesMiniInfo.h"

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>

using namespace KODI::UTILS::MINI_INFO;

CLine CGUIDialogHadesMiniInfo::m_line;
Corner CGUIDialogHadesMiniInfo::m_corner = Corner::OFF;
bool CGUIDialogHadesMiniInfo::m_shown = false;

namespace
{
// in the coordinates of 1080p: the height of the line, and how far it stays from the edges of the
// picture
constexpr float LINE = 40.0f;
constexpr float MARGIN = 40.0f;
} // namespace

CGUIDialogHadesMiniInfo::CGUIDialogHadesMiniInfo()
  : CGUIDialogHadesOverlay(WINDOW_DIALOG_HADES_MINI_INFO,
                           "DialogHadesMiniInfo.xml",
                           "special://xbmc/system/hades/overlays/DialogHadesMiniInfo.xml")
{
}

void CGUIDialogHadesMiniInfo::Update(double now, unsigned int video, const Parts& parts)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  m_corner = static_cast<enum Corner>(
      settings ? std::clamp(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMINILINE), 0, 4)
               : 0);
  m_line.Look(now, m_corner == Corner::OFF ? 0 : video, parts);
}

void CGUIDialogHadesMiniInfo::Inset(const Bars& bars)
{
  m_line.Inset(bars);
}

void CGUIDialogHadesMiniInfo::GiveWay()
{
  if (m_line.GiveWay())
    CLog::Log(LOGINFO, "Player information: the line over the video goes for the rest of this one: "
                       "the graphics card draws the picture simpler with something over it");
}

void CGUIDialogHadesMiniInfo::UpdateVisibility()
{
  if (m_corner == Corner::OFF || !m_line.Shows() || !VideoIsFree() ||
      CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_DIALOG_HADES_BADGES))
  {
    m_shown = false;
    if (IsDialogRunning())
      Close();
    return;
  }
  if (m_line.Text() != m_words)
  {
    m_words = m_line.Text();
    SetProperty("hades.mini.text", m_words);
  }
  // (a skin may have a window of its own for it, in other coordinates)
  const float width = static_cast<float>(m_coordsRes.iWidth);
  const float height = static_cast<float>(m_coordsRes.iHeight);
  const float scale = height / 1080.0f;
  const auto place = m_line.Place(m_corner, width, height, LINE * scale, MARGIN * scale);
  if (place[0] != GetXPosition() || place[1] != GetYPosition())
  {
    SetProperty("hades.mini.right", IsRight(m_corner) ? "yes" : "");
    SetPosition(place[0], place[1]);
    SetInvalid();
  }
  m_shown = true;
  Open();
}
