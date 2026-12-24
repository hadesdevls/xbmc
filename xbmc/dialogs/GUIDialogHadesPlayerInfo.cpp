/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesPlayerInfo.h"

#include "GUIDialogPlayerProcessInfo.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"
#ifdef HAVE_DVBRIDGE
#include "dialogs/HadesPanelActions.h"
#endif

CGUIDialogHadesPlayerInfo::CGUIDialogHadesPlayerInfo()
  : CGUIDialog(WINDOW_DIALOG_HADES_PLAYER_INFO, "DialogHadesPlayerInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogHadesPlayerInfo::~CGUIDialogHadesPlayerInfo() = default;

bool CGUIDialogHadesPlayerInfo::OnAction(const CAction& action)
{
  // Hades: answered in the next frame (CPlayerInfoRefresh)
  m_refresh.Now();
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    // (where these pages came first, the skin's own are the second press)
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    auto* own = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogPlayerProcessInfo>(
        WINDOW_DIALOG_PLAYER_PROCESS_INFO);
    if (own && settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPLAYERINFOFIRST))
      own->OpenAfterHades();
    return true;
  }
  return CGUIDialog::OnAction(action);
}

bool CGUIDialogHadesPlayerInfo::LoadXML(const std::string& strPath, const std::string& strLowerPath)
{
  // The skin's own dialog, if it has one; else the one of system/hades, in Estuary's coordinates
  // (1920x1080), as a script window falls back to its own skin folder (WindowXML)
  if (CFileUtils::Exists(strPath) || (!strLowerPath.empty() && CFileUtils::Exists(strLowerPath)))
    return CGUIDialog::LoadXML(strPath, strLowerPath);
  RESOLUTION_INFO res;
  ADDON::CSkinInfo::TranslateResolution("1080i", res);
  SetCoordsRes(res);
  const std::string path = CSpecialProtocol::TranslatePath(FALLBACK_XML);
  CLog::Log(LOGINFO, "Hades: the skin has no {}: the dialog of system/hades ({})",
            GetProperty("xmlfile").asString(), path);
  return CGUIDialog::LoadXML(path, path);
}

bool CGUIDialogHadesPlayerInfo::Load(TiXmlElement* root)
{
  if (!CGUIDialog::Load(root))
    return false;
  CGUIDialogPlayerProcessInfo::ReadTemperaturesAhead(*root);
  return true;
}

bool CGUIDialogHadesPlayerInfo::ProcessDue(unsigned int currentTime)
{
  return m_refresh.Due(currentTime, m_moves || m_closing || IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
                                        IsAnimating(ANIM_TYPE_WINDOW_CLOSE) ||
                                        CGUIDialogPlayerProcessInfo::Animates(*this));
}

void CGUIDialogHadesPlayerInfo::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  const unsigned int processed = m_refresh.Processed();
  CGUIDialog::DoProcess(currentTime, dirtyregions);
  // (what moves by itself is known once its controls were processed: their texts are those shown)
  if (m_refresh.Processed() != processed)
    m_moves = CGUIDialogPlayerProcessInfo::Moves(*this);
}

bool CGUIDialogHadesPlayerInfo::OnMessage(CGUIMessage& message)
{
  // (a key, the focus, the window opening: the panel answers in the next frame)
  m_refresh.Now();
  if (message.GetMessage() == GUI_MSG_WINDOW_INIT)
  {
    m_refresh.Reset();
    m_moves = false;
    // (the page it opens on, for its onload, as CGUIDialogPlayerProcessInfo::OnMessage() says)
    if (CGUIWindow* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME))
      home->SetProperty(
          "hades.info.open",
          StringUtils::EqualsNoCase(message.GetStringParam(0), "dolbyvision") ? "dolbyvision"
          : StringUtils::EqualsNoCase(message.GetStringParam(0), "playback")  ? "playback"
                                                                              : "");
    return CGUIDialogPlayerProcessInfo::OpenWithValues(
        [this, &message] { return CGUIDialog::OnMessage(message); });
  }
  else if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT)
  {
#ifdef HAVE_DVBRIDGE
    CHadesPanelActions::Closed();
#endif
    if (m_refresh.Frames() > 0)
      CLog::Log(LOGDEBUG,
                "Hades: the player information was processed in {} of the {} frames it was "
                "shown in (at most four times a second while nothing moved)",
                m_refresh.Processed(), m_refresh.Frames());
  }
  return CGUIDialog::OnMessage(message);
}
