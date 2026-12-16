/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"

#include <string_view>

class CGUIDialogPlayerProcessInfo : public CGUIDialog
{
public:
  CGUIDialogPlayerProcessInfo(void);
  ~CGUIDialogPlayerProcessInfo(void) override;

  bool OnAction(const CAction &action) override;
  //! Hades: Kodi's own dialog (DialogPlayerProcessInfoKodi.xml of the skin) where the setting
  //! videoscreen.hadeskodiplayerinfo asks for it and the skin has it, the skin's
  //! DialogPlayerProcessInfo.xml otherwise; a change of the file loads it again
  void AllocResources(bool forceLoad = false) override;

  //! Hades: the temperatures that the skin file \a xml of a dialog shows (System.CPUTemperature,
  //! System.GPUTemperature) asked for once, so that they are read in the background while it loads
  //! (ahead, in the idle menus: CWindowPreload) and its first open over a video shows them at once
  static void ReadTemperaturesAhead(std::string_view xml);

protected:
  void OnWindowLoaded() override;

private:
  //! Hades: the skin's dialog shows the player information of Hades (CGUIDialogHadesPlayerInfo)
  bool m_showsHades = false;
};
