/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogHadesOverlay.h"

#include <cstdint>
#include <string>

/*!
 * \brief Letting a phone in ("Hades in your browser", CHadesWeb), in every skin: the code that its camera reads and the
 *        address; then the number that both show and what that phone may do; and what came of it
 *
 * Only the remote control of the TV answers it (HADESWEB::Place::TV). Closing it, however it is closed, is a no.
 */
class CGUIDialogHadesPhone : public CGUIDialogHadesOverlay
{
public:
  CGUIDialogHadesPhone();

  bool OnMessage(CGUIMessage& message) override;
  void FrameMove() override;

  //! The phones that were let in: what each one may do, its name, and taking it off
  static void ShowPhones();

protected:
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;

private:
  void Begin();
  void LookAtTheNetwork();
  void Show();
  void Focus(int control);
  void RemoveCode();

  int m_serial{-1};
  int64_t m_left{-1};
  int64_t m_looked{0}; //!< when the network was looked at last, on CHadesWeb::Clock()
  std::string m_address; //!< of this PC, as the code has it
  std::string m_code; //!< the picture with it
};
