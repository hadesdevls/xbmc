/*
 *  Copyright (C) 2026 LibreELEC Hades
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>

namespace KODI::GUILIB
{
/*!
 * \brief The place of a bar that is nearest to a percentage, itself in percent
 *
 * A whole percent of a film of two hours is 72 seconds, and 17 pixels of the bar of the player, which jumped them at
 * once. With a fraction the bar goes on pixel by pixel. A place between two pixels would only draw it again with
 * nothing to see, so there are as many places as the bar has pixels (and never fewer than whole percents).
 * \param percent any value; it is kept from 0 to 100
 * \param length the length of the bar in the pixels of the skin
 */
inline float BarPlace(float percent, float length)
{
  if (!(percent > 0.0f))
    return 0.0f;
  if (percent >= 100.0f)
    return 100.0f;
  const float places = std::max(std::floor(length), 100.0f);
  return std::round(percent * places / 100.0f) * 100.0f / places;
}
} // namespace KODI::GUILIB
