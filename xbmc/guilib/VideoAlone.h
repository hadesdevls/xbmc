/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>

namespace KODI::GUILIB
{

/*!
 * \brief Hades: the video is alone on the screen: no window, dialog, notification or control is drawn over it, whatever
 *        is open, and the notifications wait
 *
 * For a colour meter that reads the screen (windowing/gbm/measure): a clock or a notice over the colour that it reads
 * would be in the reading. They are all where they were, and are drawn again as soon as it is not alone.
 */
class CVideoAlone
{
public:
  static bool Is() { return s_alone.load(std::memory_order_relaxed); }
  static void Set(bool alone) { s_alone.store(alone, std::memory_order_relaxed); }

private:
  static inline std::atomic<bool> s_alone{false};
};

} // namespace KODI::GUILIB
