/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/XBMC_vkeys.h"

#include <cstdint>

namespace KODI::KEYBOARD
{
/*!
 * \brief Whether a key pressed with Shift alone keeps Shift (CKeyboardStat::TranslateKey())
 *
 * Kodi ignores Shift for a key whose shifted value is a character of its own (Shift+8 is the
 * asterisk, seen as <asterisk> and not <asterisk mod="shift">), but for the letters (Shift+A to Z
 * moves in lists) and the function keys, which have no shifted value. (Hades) Print Screen has
 * none either, and the keymap of Hades gives Shift+Print Screen an action of its own
 * (<printscreen mod="shift">TakeScreenshot(video)</printscreen>: the frame of the video alone),
 * which Shift ignored could never reach (issue #30): it keeps Shift too.
 */
constexpr bool ShiftKept(uint32_t unicode, uint32_t vkey)
{
  return (unicode >= 'A' && unicode <= 'Z') || (unicode >= 'a' && unicode <= 'z') ||
         (vkey >= XBMCVK_F1 && vkey <= XBMCVK_F24) || vkey == XBMCVK_PRINTSCREEN;
}
} // namespace KODI::KEYBOARD
