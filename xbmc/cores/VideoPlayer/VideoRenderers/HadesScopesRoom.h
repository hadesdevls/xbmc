/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace HADES_SCOPES
{

//! How a frame of the film was drawn
enum class FilmFrame
{
  DIRECT, //!< as it goes out, with no picture of it
  PICTURE, //!< as a picture first, with nothing over it
  COVERED //!< with the menus or subtitles over it: a picture too
};

//! The last times of a kind
class LastTimes
{
public:
  void Take(double time)
  {
    m_last[m_next] = time;
    m_next = (m_next + 1) % m_last.size();
    m_known = std::min(m_known + 1, m_last.size());
  }
  bool Known() const { return m_known > 0; }
  //! The longest of them but one, as a single one says little; less than 0 where there is none
  double High() const
  {
    double most = -1.0, next = -1.0;
    for (size_t i = 0; i < m_known; ++i)
      if (m_last[i] > most)
        next = std::exchange(most, m_last[i]);
      else
        next = std::max(next, m_last[i]);
    return m_known > 3 ? next : most;
  }

private:
  std::array<double, 8> m_last{};
  size_t m_known = 0;
  size_t m_next = 0;
};

/*!
 * \brief What the frames of the film take of the GPU, in milliseconds, for who works beside them (Cadence)
 *
 * It is known before anybody looks (the timers of native Dolby Vision and of the conversion bridge), and it depends on
 * how a frame is drawn: one with the menus over it takes much more. What counts is how they are drawn now.
 */
class FilmRoom
{
public:
  //! What a frame of the film took. \param ahead it is presented a frame ahead
  void Frame(double ms, FilmFrame how, bool ahead)
  {
    auto& times = m_times[static_cast<size_t>(how)];
    // (menus that come back: what they took a while ago says little)
    if (how != m_how && how == FilmFrame::COVERED)
      times = {};
    times.Take(ms);
    m_how = how;
    m_ahead = ahead;
  }
  //! Another way out, or another film: what the frames take is not known yet
  void Another() { *this = {}; }

  //! Less than 0: not known
  double Film() const { return m_times[static_cast<size_t>(m_how)].High(); }
  bool Ahead() const { return m_ahead; }

private:
  std::array<LastTimes, 3> m_times; //!< (FilmFrame)
  FilmFrame m_how = FilmFrame::DIRECT;
  bool m_ahead = false;
};

} // namespace HADES_SCOPES
