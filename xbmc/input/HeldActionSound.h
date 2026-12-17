/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

namespace KODI
{
namespace INPUT
{

/*!
 * \brief Hades: what a key can change that one sees in the menus
 *
 * The window or dialog on top, the control that has the focus in it, and, for a list, its selected
 * item (a held key moves a list only by moving its selection); for any other control, what it shows
 * (the value of a slider, the label of a spin control, a radio button's state).
 */
struct GuiFocusState
{
  int window = -1; //!< the window or dialog on top
  const void* control = nullptr; //!< the control that has the focus in it
  int controlId = -1; //!< its id
  int item = -1; //!< a list: its selected item
  std::string text; //!< any other control: what it shows

  bool operator==(const GuiFocusState&) const = default;
};

/*!
 * \brief Hades: whether a repeat of a held key plays its sound
 *
 * A held key repeats its action many times a second. A list still takes the repeats when it is at its
 * end, and while the hold has not yet added up to the next step, so Kodi played the click of every
 * repeat it took (CInputManager::ExecuteInputAction()) even when nothing moved. A repeat now plays it
 * only when it was taken and changed what one sees. The first press of a key is not a repeat and
 * keeps its sound, played before the action as in Kodi.
 */
inline bool HeldActionPlaysSound(bool handled,
                                 const GuiFocusState& before,
                                 const GuiFocusState& after)
{
  return handled && !(before == after);
}

} // namespace INPUT
} // namespace KODI
