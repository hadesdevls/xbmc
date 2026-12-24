/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogHadesOverlay.h"
#include "utils/StartBadges.h"

#include <cstdint>
#include <optional>

/*!
 * \brief The badges of a video that starts (utils/StartBadges.h, videoscreen.hadesstartbadges, off by default)
 *
 * They come and go by themselves (UpdateVisibility(), as the seek bar does), take no key, and make way for anything
 * else over the video. Their words are the properties hades.badges.* of the dialog.
 */
class CGUIDialogHadesBadges : public CGUIDialogHadesOverlay
{
public:
  CGUIDialogHadesBadges();

  //! What goes out, each time the window system looks at it (PublishPlaybackSummary()); the application thread
  static void Update(std::optional<unsigned int> video,
                     bool ready,
                     const KODI::UTILS::START_BADGES::Badges& badges);

  bool OnAction(const CAction& /*action*/) override { return false; }
  void UpdateVisibility() override;

private:
  static KODI::UTILS::START_BADGES::CShow m_show;
  KODI::UTILS::START_BADGES::Badges m_words;
};
