/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayerInfoRefresh.h"
#include "guilib/GUIDialog.h"

#include <functional>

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

  //! Hades: the window that shows the pages of Hades: this one where the skin has them in it, else
  //! CGUIDialogHadesPlayerInfo
  static int WindowOfHades();
  //! Hades: this one, also where videoscreen.hadesplayerinfofirst puts the pages of Hades before
  //! it: the second press of the player information, over them
  void OpenAfterHades();

  //! Hades: request System.CPUTemperature and System.GPUTemperature where used after resolving
  //! includes, so that they are read in the background while the dialog loads
  //! (ahead, in the idle menus: CWindowPreload) and its first open over a video shows them at once
  static void ReadTemperaturesAhead(const TiXmlElement& root);

  //! Hades: whether something of a group, shown, moves by itself (a text or a list on its way to another
  //! place, an image that fades, a focus that pulses, a list of items), so that the panel is processed in
  //! every frame while it does (CPlayerInfoRefresh)
  static bool Moves(const CGUIControlGroup& group);
  //! Hades: whether a control of a group, shown, animates or is about to (CPlayerInfoRefresh::Animates()), so that the
  //! panel is processed in every frame while it does: the animations of a skin's own panel run as before
  static bool Animates(const CGUIControlGroup& group);
  //! Hades: opens one of the two dialogs of the player information (its base class's setup of the window)
  //! with its values published before, so that its first frame has them in it
  static bool OpenWithValues(const std::function<bool()>& open);

protected:
  bool Load(TiXmlElement* root) override;
  //! Hades: the pages of Hades in its place, where the skin does not have them in it and
  //! videoscreen.hadesplayerinfofirst asks for them first, for a video
  void Open_Internal(bool bProcessRenderLoop,
                     const std::string& param = "",
                     const std::atomic<bool>* abandoned = nullptr) override;
  //! Hades: at most four times a second while nothing is asked of it and nothing of it moves
  //! (CPlayerInfoRefresh)
  bool ProcessDue(unsigned int currentTime) override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  bool OnMessage(CGUIMessage& message) override;

private:
  CPlayerInfoRefresh m_refresh;
  bool m_moves = false;
  //! Hades: the skin's dialog shows the player information of Hades (CGUIDialogHadesPlayerInfo)
  bool m_showsHades = false;
  //! Hades: opened by OpenAfterHades(): the next press closes it
  bool m_afterHades = false;
};
