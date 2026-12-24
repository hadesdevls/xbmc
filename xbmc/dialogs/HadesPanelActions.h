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
 * Each is also a built-in function, for a key of a keymap: PlayerControl(HadesRemedy),
 * PlayerControl(HadesMiniLine), PlayerControl(HadesSharePlayback) and PlayerControl(HadesScopesPanel). The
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
  //! The corner of the line over the video, or none, from a list
  static void MiniLine();
  //! The playback as text, in a file and in a QR code that the page shows (hades.share.*); from a
  //! key, with the player information closed, it opens first
  static void Share();
  //! The video analyser over the video. Where its expert setting is off, as it comes, it asks whether to turn it on. The
  //! player information, which is over the same place, closes
  static void Analyser();

  //! A report as text, in a file of its own where those of LibreELEC Hades go
  //! (hades-<what>-<date>.txt). \return its path; empty where it could not be written (said in the log)
  static std::string SaveReport(const std::string& what, const std::string& text);

  //! The values of the page were published: a Share() that waited for them goes on
  static void Published();
  //! The page closed: the code goes with it
  static void Closed();
};
