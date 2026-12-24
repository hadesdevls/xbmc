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
#include <functional>

namespace HADES_SCOPES
{

//! How a frame of the film was drawn
enum class FilmFrame
{
  DIRECT, //!< as it goes out, with no picture of it
  PICTURE, //!< as a picture first, with nothing over it
  COVERED //!< with the menus or subtitles over it: a picture too
};

/*!
 * \brief Whether there is time for a pass beside the film, before it is started (times in milliseconds of the GPU)
 *
 * Cadence finds that a pass was too much once a frame came late. Somebody who looks from a phone is not to cost the film
 * even that one: what its frames take is known already (the timers of native Dolby Vision and of the conversion bridge),
 * so a pass that would not fit beside them is not started. A pass can cost more than itself: native Dolby Vision packs a
 * frame as it draws it, and one that is measured has to be made as a picture first, as one with the menus over it is.
 */
class FilmRoom
{
public:
  static constexpr double FREE = 0.9; //!< of a refresh period, that a frame with a pass may take
  static constexpr double FREE_AHEAD = 1.3; //!< ... presented a frame ahead, which has two for one that is slow
  static constexpr double TRIED = 0.25; //!< a film that takes less: a picture is made of it to see what it takes
  static constexpr double PASS_UNKNOWN = 0.15; //!< a pass, before one came back
  static constexpr double PASS_ALONE = 0.5; //!< one that takes more is not started where the film is not timed
  static constexpr int COVERED_FOR = 48; //!< frames after the last with something over it, that it still counts

  //! What a frame of the film took. \param ahead it is presented a frame ahead
  void Frame(double ms, FilmFrame how, bool ahead)
  {
    (how == FilmFrame::DIRECT ? m_direct : how == FilmFrame::PICTURE ? m_picture : m_covered).Take(ms);
    if (how == FilmFrame::COVERED)
      m_uncovered = 0;
    else if (m_covered.known && ++m_uncovered >= COVERED_FOR)
      m_covered = {};
    m_ahead = ahead;
  }
  void Pass(double ms) { m_pass.Take(ms); }
  //! Another way out, or another film: what the frames take is not known yet
  void Another()
  {
    m_direct = m_picture = m_covered = {};
    m_ahead = false;
  }

  //! \param makesPicture a frame that is measured is a picture first; \param apart ... made for it, and the pass runs in
  //! the frame after it; \param timed the frames of the film are: nothing is started before one of them was
  bool Fits(double periodMs, bool makesPicture, bool apart, bool timed) const
  {
    const double room = periodMs * (m_ahead ? FREE_AHEAD : FREE);
    const double pass = m_pass.known ? m_pass.High() : PASS_UNKNOWN * periodMs;
    const Times& film = m_direct.known ? m_direct : m_picture.known ? m_picture : m_covered;
    if (!film.known)
      return !timed && pass <= PASS_ALONE * periodMs;
    if (!makesPicture)
      return film.High() + pass <= room;
    if (!apart)
      return std::max({film.High(), m_picture.High(), m_covered.High()}) + pass <= room;
    if (film.High() + pass > room)
      return false;
    if (m_picture.known)
      return m_picture.High() <= room;
    return film.High() <= TRIED * periodMs || (m_covered.known && m_covered.High() <= room);
  }

private:
  //! The last times of a kind
  struct Times
  {
    std::array<double, 8> last{};
    size_t known = 0;
    size_t next = 0;
    void Take(double ms)
    {
      last[next] = ms;
      next = (next + 1) % last.size();
      known = std::min(known + 1, last.size());
    }
    //! The longest of them but one, as a single one says little; 0 where there is none
    double High() const
    {
      auto sorted = last;
      std::sort(sorted.begin(), sorted.begin() + known, std::greater<>());
      return sorted[known > 3 ? 1 : 0];
    }
  };
  Times m_direct, m_picture, m_covered, m_pass;
  int m_uncovered = 0;
  bool m_ahead = false;
};

} // namespace HADES_SCOPES
