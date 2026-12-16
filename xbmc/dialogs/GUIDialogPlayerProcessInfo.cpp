/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogPlayerProcessInfo.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "utils/XBMCTinyXML.h"

CGUIDialogPlayerProcessInfo::CGUIDialogPlayerProcessInfo(void)
    : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "DialogPlayerProcessInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

bool CGUIDialogPlayerProcessInfo::OnAction(const CAction &action)
{
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    // Hades: a skin whose player information does not show that of Hades (its overview and Dolby
    // Vision pages, which Estuary has) goes on to Hades' own dialog with the second press, for a video
    const auto& components = CServiceBroker::GetAppComponents();
    const auto player = components.GetComponent<CApplicationPlayer>();
    if (!m_showsHades && player && player->IsPlayingVideo())
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_DIALOG_HADES_PLAYER_INFO);
    return true;
  }
  return CGUIDialog::OnAction(action);
}

void CGUIDialogPlayerProcessInfo::OnWindowLoaded()
{
  CGUIDialog::OnWindowLoaded();
  // Hades: whether the skin's dialog shows the player information of Hades, which is read from the
  // properties hades.* of the Home window (Estuary's, through Window(Home).Property(hades.…))
  m_showsHades = false;
  if (m_windowXMLRootElement)
  {
    TiXmlPrinter printer;
    m_windowXMLRootElement->Accept(&printer);
    m_showsHades = std::string_view(printer.CStr()).find("Property(hades.") != std::string_view::npos;
  }
}
