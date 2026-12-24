/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayerInfoRefresh.h"
#include "guilib/GUIDialog.h"

/*!
 * \brief The player information of Hades (its overview page and its Dolby Vision page), in any skin
 *
 * Estuary shows these pages in its own DialogPlayerProcessInfo.xml. For another skin they are a
 * dialog of their own, "hadesplayerinfo": the skin's DialogHadesPlayerInfo.xml if it has one, else
 * the one in system/hades, made from Estuary's pages (tools/hades-playerinfo/make-playerinfo.py),
 * whose variables and maps every skin is given (system/hades/HadesIncludes.xml). Its values are
 * the properties hades.* of the Home window, which the window system publishes while it is shown
 * (CWinSystemGbmGLESContext::PublishPlayerInfo(), PublishDVInfo()).
 *
 * It opens with ActivateWindow(hadesplayerinfo), and with the action that opens the skin's player
 * process information when that is already shown and does not show these pages itself (in Estuary
 * nothing changes). The same action closes it.
 */
class CGUIDialogHadesPlayerInfo : public CGUIDialog
{
public:
  CGUIDialogHadesPlayerInfo();
  ~CGUIDialogHadesPlayerInfo() override;

  bool OnAction(const CAction& action) override;

  //! The dialog that system/hades has, used where the skin has none
  static constexpr const char* FALLBACK_XML = "special://xbmc/system/hades/DialogHadesPlayerInfo.xml";

protected:
  bool LoadXML(const std::string& strPath, const std::string& strLowerPath) override;
  //! its temperatures read ahead (CGUIDialogPlayerProcessInfo::ReadTemperaturesAhead())
  bool Load(TiXmlElement* root) override;
  //! Hades: at most four times a second while nothing is asked of it and nothing of it moves
  //! (CPlayerInfoRefresh)
  bool ProcessDue(unsigned int currentTime) override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  bool OnMessage(CGUIMessage& message) override;

private:
  CPlayerInfoRefresh m_refresh;
  bool m_moves = false;
};
