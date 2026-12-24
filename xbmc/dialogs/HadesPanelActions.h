/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/PlaybackRemedy.h"

#include <string>

/*!
 * \brief What the buttons of the player information do over the video, without leaving it
 *
 * Each is also a built-in function, for a key of a keymap: PlayerControl(HadesRemedy). The
 * application thread only.
 */
class CHadesPanelActions
{
public:
  //! The name of the setting that is the remedy and what it is set to, for the button; an empty
  //! name where it cannot be changed now, or where the level of settings that is chosen does not
  //! show it
  struct Labels
  {
    std::string name;
    std::string value;
  };
  static Labels LabelsOf(const KODI::UTILS::REMEDY::Remedy& remedy);

  //! The remedy that the overview says (hades.fix.*), in a dialog
  static void Remedy();
};
