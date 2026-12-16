/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesPlayerInfo.h"

#include "GUIDialogPlayerProcessInfo.h"
#include "addons/Skin.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "utils/FileUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"

CGUIDialogHadesPlayerInfo::CGUIDialogHadesPlayerInfo()
  : CGUIDialog(WINDOW_DIALOG_HADES_PLAYER_INFO, "DialogHadesPlayerInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogHadesPlayerInfo::~CGUIDialogHadesPlayerInfo() = default;

bool CGUIDialogHadesPlayerInfo::OnAction(const CAction& action)
{
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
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

void CGUIDialogHadesPlayerInfo::OnWindowLoaded()
{
  CGUIDialog::OnWindowLoaded();
  if (m_windowXMLRootElement)
  {
    TiXmlPrinter printer;
    m_windowXMLRootElement->Accept(&printer);
    CGUIDialogPlayerProcessInfo::ReadTemperaturesAhead(printer.CStr());
  }
}
