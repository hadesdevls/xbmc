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

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: when the output is turned off and on again for flips that do not come
 *        (CWinSystemGbmGLESContext::FlipStalled())
 *
 * Stalls each within WINDOW of the one before are one failure that goes on; it ends once flips
 * have come for WINDOW. From its second stall the output is turned off and on again, and again
 * while the flips still do not come: FIRST_WAIT after that, then twice as long each time, up to
 * MAX_WAIT. Whether turning it on worked is not known from the driver: nvidia-drm takes a modeset
 * that it then fails to apply ("Failed to apply atomic modeset", the commit returning 0), and
 * neither the state of the kernel nor Kodi's cache says so. Only the flips do.
 *
 * Before, a reset was made at most once a minute and three times while Kodi ran: in the test of
 * 2026-10-14 the first one did not bring the display back, and the next could only come a minute
 * later, with no picture meanwhile.
 *
 * This class only decides.
 */
class CFlipStallRecovery
{
public:
  using Clock = std::chrono::steady_clock;

  //! The flip of the frame before did not come in time: whether to turn the output off and on now
  bool Stalled(Clock::time_point now)
  {
    if (!m_stalls || now - m_last >= WINDOW)
    {
      m_stalls = 0;
      m_resetsHere = 0;
      m_wait = FIRST_WAIT;
    }
    ++m_stalls;
    ++m_seen;
    m_last = now;
    if (m_stalls < 2 || (m_resetsHere && now - m_lastReset < m_wait))
      return false;
    if (m_resetsHere)
      m_wait = std::min<Clock::duration>(2 * m_wait, MAX_WAIT);
    m_lastReset = now;
    ++m_resetsHere;
    ++m_resets;
    return true;
  }

  //! A flip came in time: true when that ends a failure (none stalled for WINDOW)
  bool Came(Clock::time_point now)
  {
    if (!m_stalls || now - m_last < WINDOW)
      return false;
    m_stalls = 0;
    m_resetsHere = 0;
    m_wait = FIRST_WAIT;
    return true;
  }

  unsigned int Stalls() const { return m_stalls; } //!< in a row
  unsigned int Seen() const { return m_seen; } //!< since Kodi started
  unsigned int Resets() const { return m_resets; } //!< since Kodi started
  unsigned int ResetsHere() const { return m_resetsHere; } //!< in this failure
  //! How long after the last reset the next one may come
  Clock::duration Wait() const { return m_wait; }

  static constexpr auto WINDOW = std::chrono::seconds(10);
  static constexpr auto FIRST_WAIT = std::chrono::seconds(1);
  static constexpr auto MAX_WAIT = std::chrono::seconds(64);

private:
  unsigned int m_stalls = 0;
  unsigned int m_seen = 0;
  unsigned int m_resets = 0;
  unsigned int m_resetsHere = 0;
  Clock::time_point m_last{};
  Clock::time_point m_lastReset{};
  Clock::duration m_wait = FIRST_WAIT;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
