/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"

#include <string>

/*!
 * \brief Something small of Hades over the video, in every skin: its window is the skin's own file if it has one, else
 *        that of system/hades, in the coordinates of 1080p
 */
class CGUIDialogHadesOverlay : public CGUIDialog
{
public:
  //! \param fallback the window of system/hades (special://xbmc/system/hades/...)
  CGUIDialogHadesOverlay(int id, const std::string& xmlFile, std::string fallback);

  //! The video plays in its own window, and nothing else is over it: no dialog, controls or player information
  static bool VideoIsFree();

protected:
  bool LoadXML(const std::string& strPath, const std::string& strLowerPath) override;

private:
  std::string m_fallback;
};
