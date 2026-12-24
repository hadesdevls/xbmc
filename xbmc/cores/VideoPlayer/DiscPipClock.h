/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <algorithm>
#include <optional>

namespace KODI::DISCPIP
{
/*!
 * \brief Hades: the clock of a commentary that does not go with the film: it begins when it is
 *        turned on, wherever the film is.
 *
 * It is that of the player less a moment, so that its pictures and its sound are shown with those
 * of the film as any others are. It stands when the film does. Where the player's clock goes
 * elsewhere (a seek), or its pictures are not wanted for a while (another speed, a pause that the
 * disc's program asks for), it stays where it was, and goes on from there.
 */
class COwnClock
{
public:
  //! From it begins, or goes on, to its first picture: what the window wants to have one ready
  static constexpr double LEAD{0.6 * DVD_TIME_BASE};
  //! The player's clock does not move this much between two looks: it is elsewhere
  static constexpr double JUMP{1.0 * DVD_TIME_BASE};
  //! ... nor back, but for what it is corrected by to be in step with the sound
  static constexpr double BACK{0.25 * DVD_TIME_BASE};

  //! From a moment of the commentary, as soon as Look() can
  void Start(double path = 0.0)
  {
    m_path = path;
    m_base.reset();
  }

  //! It stays where it is until Look() makes it go on
  void Stand() { m_base.reset(); }

  /*!
   * \brief Now and then
   * \param now the player's clock
   * \param goes whether the film plays, and the commentary is wanted
   * \param ready whether there is something to show from Path() on
   * \return false: the player's clock is elsewhere. It stands, and what was to be shown is void
   */
  bool Look(double now, bool goes, bool ready)
  {
    if (!m_base)
    {
      if (goes && ready)
      {
        m_base = now + LEAD - m_path;
        m_last = now;
      }
      return true;
    }
    if (now < m_last - BACK || now > m_last + JUMP)
    {
      m_base.reset();
      return false;
    }
    m_last = now;
    m_path = std::max(m_path, now - *m_base);
    return true;
  }

  bool Goes() const { return m_base.has_value(); }
  //! Where it is, from its beginning
  double Path() const { return m_path; }
  //! When a moment of it is, on the player's clock (while it goes)
  double Player(double path) const { return m_base.value_or(0.0) + path; }

private:
  std::optional<double> m_base; //!< when its beginning was, or would have been
  double m_path{0.0};
  double m_last{0.0};
};
} // namespace KODI::DISCPIP
