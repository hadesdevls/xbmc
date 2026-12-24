/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogHadesOverlay.h"
#include "utils/MiniInfo.h"

#include <string>

/*!
 * \brief The line of the player information that stays over a video (utils/MiniInfo.h,
 *        videoscreen.hadesminiline, off by default)
 *
 * It comes and goes by itself (UpdateVisibility()), takes no key, and makes way for anything else
 * over the video. Its words are the property hades.mini.text of the dialog, and hades.mini.right
 * says that they end at its corner. The application thread only.
 */
class CGUIDialogHadesMiniInfo : public CGUIDialogHadesOverlay
{
public:
  CGUIDialogHadesMiniInfo();

  //! The corner that is set, as it was last looked at (Update())
  static KODI::UTILS::MINI_INFO::Corner Corner() { return m_corner; }

  //! Twice a second; video: the number of the one that plays, 0: none
  static void Update(double now, unsigned int video, const KODI::UTILS::MINI_INFO::Parts& parts);
  //! Where the picture ends, as parts of the screen
  static void Inset(const KODI::UTILS::MINI_INFO::Bars& bars);
  //! It is over the picture that is being drawn
  static bool Shown() { return m_shown; }
  //! The picture was drawn simpler with it: it goes, for this video
  static void GiveWay();
  static bool GaveWay()
  {
    return m_corner != KODI::UTILS::MINI_INFO::Corner::OFF && m_line.GaveWay();
  }

  bool OnAction(const CAction& /*action*/) override { return false; }
  void UpdateVisibility() override;

private:
  static KODI::UTILS::MINI_INFO::CLine m_line;
  static KODI::UTILS::MINI_INFO::Corner m_corner;
  static bool m_shown;
  std::string m_words;
};
