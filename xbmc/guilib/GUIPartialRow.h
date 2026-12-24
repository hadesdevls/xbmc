/*
 *  Copyright (C) 2026 LibreELEC Hades
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>

namespace KODI::GUILIB
{
/*!
 * \brief How much is seen of a row of a list, from 0 to 1, when only a part of the row fits
 *
 * A list whose rows and headings differ in height ends anywhere in a row, often through its text. Such a row is gone
 * before the edge reaches the text, and comes back with the text whole. A row taller than the list is never whole: it
 * is seen as it is.
 * \param pos where the row begins, from the beginning of the list
 * \param size how long the row is
 * \param from the part of the list in view begins here
 * \param length and is so long
 */
inline float PartialRowAlpha(float pos, float size, float from, float length)
{
  constexpr float GONE = 0.66f; // the part in view with which nothing is seen of the row
  constexpr float SEEN = 0.80f; // and all of it: the text is in the middle of the row
  if (!(size > 0.0f) || size > length)
    return 1.0f;
  const float part = (std::min(pos + size, from + length) - std::max(pos, from)) / size;
  return std::clamp((part - GONE) / (SEEN - GONE), 0.0f, 1.0f);
}
} // namespace KODI::GUILIB
