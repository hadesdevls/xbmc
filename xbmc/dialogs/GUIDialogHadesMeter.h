/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItemList.h"
#include "dialogs/GUIDialogHadesOverlay.h"
#include "windowing/gbm/measure/GuideWords.h"

#include <string>
#include <vector>

/*!
 * \brief The guide that calibrates a display with a colour meter (windowing/gbm/measure), in every skin: it draws what the
 *        guide says at each step (KODI::WINDOWING::GBM::MEASURE::Sheet), and tells it what was chosen
 *
 * The guide goes on without it: what is under it changes by itself, and a phone may have pressed something.
 */
class CGUIDialogHadesMeter : public CGUIDialogHadesOverlay
{
public:
  CGUIDialogHadesMeter();

  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction& action) override;
  void FrameMove() override;

protected:
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;

private:
  using Sheet = KODI::WINDOWING::GBM::MEASURE::Sheet;

  void Show();
  void ShowChoices(const Sheet& sheet, bool another);
  void ShowNumbers(const Sheet& sheet);
  int List() const; //!< the one where the choices of this step are
  void Focus();
  void Choose(int row);

  Sheet m_sheet;
  bool m_shown = false; //!< m_sheet is what the window has
  std::vector<std::string> m_rows; //!< ... of its list
  int m_row = -1; //!< the one that is to have the focus; -1: it has it
  CFileItemList m_choices;
  CFileItemList m_numbers;
};
