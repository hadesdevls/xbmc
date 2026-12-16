/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief The 12-bit PQ level (SMPTE ST 2084) of a luminance in cd/m2, the unit in which the Dolby
 *        block of an EDID gives the peak of a display (a version 2 block) and the content mapping
 *        v4.0 of the bridge is decided against it (dvbridge_set_cm40())
 */
inline unsigned int NitsToPqLevel(double nits)
{
  const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096,
               c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
  const double y = std::pow(std::clamp(nits, 0.0, 10000.0) / 10000.0, m1);
  return static_cast<unsigned int>(std::lround(4095 * std::pow((c1 + c2 * y) / (1 + c3 * y), m2)));
}

/*!
 * \brief The peak that the content mapping v4.0 is decided against
 * \param declaredPq the peak that the display's Dolby block declares, as a 12-bit PQ level (0: it
 *        declares none)
 * \param manual the peak is set by hand (videoscreen.hadesdvcm40manual), for a TV whose block
 *        declares a wrong one
 * \param manualNits that peak, cd/m2, taken within what the setting allows
 */
inline unsigned int Cm40Peak(unsigned int declaredPq, bool manual, int manualNits)
{
  return manual ? NitsToPqLevel(std::clamp(manualNits, 40, 4000)) : declaredPq;
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
