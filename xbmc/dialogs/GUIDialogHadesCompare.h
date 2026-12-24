/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogHadesOverlay.h"

#include <chrono>
#include <string>

class CAction;

/*!
 * \brief Two picture profiles compared over the video (settings/HadesProfileCompare.h)
 *
 * It starts in the video settings of the player, beside the picture profile of the video. While it is on, a small
 * window says the names of the two and which one is on, OK goes from one to the other and Back asks which one stays;
 * the other keys do what they always do. The video keeps the profile that it had unless one of the two is kept in
 * that question: the comparison ends by itself, as it was, when the video is paused, stopped or changed, is no
 * longer in the whole screen or its display goes to sleep.
 */
class CGUIDialogHadesCompare : public CGUIDialogHadesOverlay
{
public:
  CGUIDialogHadesCompare();

  //! There are two profiles to compare, or a profile and none, for the video in the whole screen
  static bool Offered();
  //! Asks for the two where there are more, and starts. \return false where nothing started
  static bool Ask();
  //! A key while the comparison is on (CApplication::OnAction()). \return true where it was of the comparison
  static bool OnPlayerAction(const CAction& action);

  bool OnAction(const CAction& /*action*/) override { return false; }
  void UpdateVisibility() override;

private:
  static void Finish();

  // (the application thread)
  static std::string m_names[2];
  static bool m_on; //!< one began and its end was not seen yet
  static bool m_asking; //!< the question of its end is on the screen
  static bool m_quiet; //!< it ended as the person said: nothing to tell
  static bool m_live; //!< the video was seen playing since it began
  static unsigned int m_video;
  static std::chrono::steady_clock::time_point m_began;
};
