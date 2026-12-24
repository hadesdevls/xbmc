/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesOverlay.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "utils/FileUtils.h"

#include <algorithm>
#include <utility>

CGUIDialogHadesOverlay::CGUIDialogHadesOverlay(int id,
                                               const std::string& xmlFile,
                                               std::string fallback)
  : CGUIDialog(id, xmlFile, DialogModalityType::MODELESS),
    m_fallback(std::move(fallback))
{
  m_loadType = KEEP_IN_MEMORY;
}

bool CGUIDialogHadesOverlay::VideoIsFree()
{
  const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int OVER[] = {WINDOW_DIALOG_VIDEO_OSD,       WINDOW_DIALOG_SEEK_BAR,
                          WINDOW_DIALOG_FULLSCREEN_INFO, WINDOW_DIALOG_PLAYER_PROCESS_INFO,
                          WINDOW_DIALOG_HADES_SCOPES,    WINDOW_DIALOG_HADES_PLAYER_INFO,
                          WINDOW_DIALOG_HADES_COMPARE,   WINDOW_DIALOG_HADES_METER};
  return windows.GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO && !windows.HasModalDialog(true) &&
         std::ranges::none_of(OVER, [&windows](int id) { return windows.IsWindowActive(id); });
}

bool CGUIDialogHadesOverlay::LoadXML(const std::string& strPath, const std::string& strLowerPath)
{
  if (CFileUtils::Exists(strPath) || (!strLowerPath.empty() && CFileUtils::Exists(strLowerPath)))
    return CGUIDialog::LoadXML(strPath, strLowerPath);
  RESOLUTION_INFO res;
  ADDON::CSkinInfo::TranslateResolution("1080i", res);
  SetCoordsRes(res);
  const std::string path = CSpecialProtocol::TranslatePath(m_fallback);
  return CGUIDialog::LoadXML(path, path);
}
