/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <mutex>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: when the output refreshed last, for the player to start its clock in step with it
 *        (RENDERQUEUE::ClockBackBy())
 *
 * The main thread tells each refresh that it knows the time of: the last vblank where the driver
 * has vblanks, else the flip of a frame (nvidia-drm has none with its defaults): the return of a
 * commit that waits for its flip, or the out-fence of one that does not. A change of mode starts
 * the refreshes at another point: nothing before it counts. The player reads it from its thread.
 */
class CRefreshGrid
{
public:
  struct Refresh
  {
    int64_t ns; //!< CLOCK_MONOTONIC
    int64_t period; //!< ns
  };

  //! The clock of the display and the one of the system drift apart, by less than 0.1 ms a second
  static constexpr int64_t MAX_AGE = 10'000'000'000;

  void Refreshed(int64_t ns, int64_t period)
  {
    if (ns <= 0 || period <= 0)
      return;
    std::unique_lock lock(m_section);
    // (the fence of an older flip read late; the same refresh again, a little before, is its own time, where the one
    // known is that of the thread that waited for it)
    if (m_last && m_last->period == period && ns < m_last->ns - period / 2)
      return;
    m_last = Refresh{ns, period};
  }

  void Lost()
  {
    std::unique_lock lock(m_section);
    m_last.reset();
  }

  std::optional<Refresh> Last(int64_t now) const
  {
    std::unique_lock lock(m_section);
    if (!m_last || m_last->ns > now || now - m_last->ns > MAX_AGE)
      return std::nullopt;
    return m_last;
  }

private:
  mutable std::mutex m_section;
  std::optional<Refresh> m_last;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
