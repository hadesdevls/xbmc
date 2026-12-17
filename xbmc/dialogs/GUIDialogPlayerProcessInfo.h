/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"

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

protected:
  void OnWindowLoaded() override;

private:
  //! Hades: the skin's dialog shows the player information of Hades (CGUIDialogHadesPlayerInfo)
  bool m_showsHades = false;
};
