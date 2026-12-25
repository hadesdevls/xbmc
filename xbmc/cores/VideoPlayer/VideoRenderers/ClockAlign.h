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

namespace KODI::RENDERQUEUE
{

/*!
 * \brief Hades: how far back the player's clock is set as a video starts, goes on after a seek or
 *        resumes, so that its pictures come due with the refreshes of the output
 *
 * Kodi starts the clock when the first picture and the first sound are ready, at any point between
 * two refreshes. With the clock sync on, the render manager measures that offset over 31 refreshes
 * (CVsyncPhase) and only then moves the clock that the sound follows by it: up to half a refresh
 * period, 21 ms at 23.976 Hz. The sound, placed where the clock was, is off by that much from then
 * on. Decoded sound is resampled into place; a bitstream cannot be, and past 20 ms (27 the other
 * way) the clock jumps a whole picture (CDVDClock::ErrorAdjust()): a picture is lost in the first
 * seconds, and the sound of each start sits at another distance from its picture.
 *
 * With the time of a refresh known before the clock starts, the offset is taken out there: the
 * clock is set back by less than one refresh period, once, before any sound is placed.
 *
 * All in the unit of the player's clock (microseconds).
 * \param clock what the clock would be set to now
 * \param sinceRefresh how long ago a refresh of the output was
 * \param latency the display latency that the pictures are chosen with
 * \param pts the time of any picture of the video (they are whole refresh periods apart)
 * \param offset the offset that the clock sync holds now (0 where it starts again)
 * \param period the refresh period
 * \return how far to set the clock back: 0 to less than period
 */
inline double ClockBackBy(
    double clock, double sinceRefresh, double latency, double pts, double offset, double period)
{
  // the render manager chooses a picture this long after the refresh of the one before
  constexpr double CHOSEN_AFTER = 1000.0;
  // a clock that is in step already is not set back by nearly a whole period
  constexpr double IN_STEP = 2000.0;

  if (!(period > 0.0))
    return 0.0;
  const double phase = clock - sinceRefresh + CHOSEN_AFTER + latency - pts - offset;
  if (!std::isfinite(phase))
    return 0.0;
  const double back = phase - period * std::floor(phase / period);
  return back >= period - std::min(IN_STEP, period / 4) ? 0.0 : back;
}

} // namespace KODI::RENDERQUEUE
