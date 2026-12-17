/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <utility>

namespace KODI::VIDEOPLAYER
{

/*!
 * \brief Hades: when the window of a stream's bitrate "now" starts again
 *
 * The bitrate that the player information shows as "now" (BitstreamStats: the bytes of the packets
 * that the stream player handed to its decoder, over a window of at least two seconds of the wall
 * clock) counted a pause, a seek or a wait for data as part of its window: the first value after a
 * pause of a minute was the bytes of two seconds spread over a minute and two seconds, a thirtieth
 * of the stream's bitrate, shown for two seconds as if the stream had dropped to it. A packet that
 * comes after a gap of more than a second (and more than ten periods of the stream, so that a
 * stream of a picture a second is never cut up) starts the window again: the value shown until the
 * new window is complete is the one from before the gap. Pure: a host test runs it
 * (live_bitrate_test.cpp).
 */
class CLiveBitrateGap
{
public:
  using Clock = std::chrono::steady_clock;
  static constexpr double MIN_GAP_S = 1.0;
  static constexpr double GAP_PERIODS = 10.0;

  /*!
   * \brief A packet is counted
   * \param now when
   * \param periodS the period of the stream's packets in seconds, where it is known (0: not)
   * \return true where the window starts again before this packet is counted
   */
  bool Restart(Clock::time_point now, double periodS = 0.0)
  {
    const Clock::time_point last = std::exchange(m_last, now);
    if (last == Clock::time_point{})
      return false;
    const double gap = std::chrono::duration<double>(now - last).count();
    return gap > std::max(MIN_GAP_S, GAP_PERIODS * periodS);
  }

private:
  Clock::time_point m_last{};
};

} // namespace KODI::VIDEOPLAYER
