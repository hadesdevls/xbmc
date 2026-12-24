/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>

namespace KODI::DISCPIP
{
/*!
 * \brief Hades: whether the machine can show the window of a disc and the film at once. Where it
 *        cannot, the window goes, never the film.
 *
 * It looks at the last SPAN seconds of steady playback, while the window has pictures: from SETTLE
 * after the first one that comes when it begins, after a seek or after a pause between two parts of
 * the commentary. All times are in seconds of any clock that does not stop.
 */
class CCope
{
public:
  static constexpr double SPAN{10.0};
  static constexpr double SETTLE{5.0};
  static constexpr double APART{1.0}; //!< between two pictures: the window was not there
  static constexpr size_t PICTURES{48}; //!< of the window in SPAN, from which it is judged
  static constexpr int FILM_PICTURES{24}; //!< of the film left out in SPAN: too many

  enum class Verdict
  {
    COPES,
    WINDOW_LATE, //!< more than half of the pictures of the window come too late to be shown
    FILM_DROPS, //!< the film loses pictures while there is a window
  };

  //! What is asked of the film. The counts are since any moment
  struct Film
  {
    int dropped{0}; //!< its pictures left out before they were shown
    int skipped{0}; //!< those that were ready and that the display did not get in time
    double fps{0.0}; //!< at the speed at which it plays
    bool interlaced{false};
    double displayFps{0.0};
    bool covered{false}; //!< the interface is over the video: what is lost then is by it
  };

  //! It begins, or begins again
  void Begin()
  {
    m_last.reset();
    m_pictures.clear();
    m_film.clear();
  }

  //! A picture of the window was ready in time, or not
  void Picture(double now, bool late)
  {
    if (!m_last || now - *m_last > APART)
    {
      Begin();
      m_from = now + SETTLE;
    }
    m_last = now;
    if (now >= m_from)
      m_pictures.push_back({now, late});
  }

  /*!
   * \brief Whether the display has a refresh for each picture of the film. Where it has not, some
   *        are skipped all the time, and that says nothing of the machine
   */
  static bool EveryPictureFits(const Film& film)
  {
    return film.fps > 0.0 && film.fps * (film.interlaced ? 2.0 : 1.0) <= film.displayFps * 1.01;
  }

  Verdict Look(double now, const Film& film)
  {
    const int dropped{Since(m_dropped, film.dropped)};
    const int skipped{Since(m_skipped, film.skipped)};
    const int lost{film.covered ? 0 : dropped + (EveryPictureFits(film) ? skipped : 0)};

    while (!m_pictures.empty() && m_pictures.front().time < now - SPAN)
      m_pictures.pop_front();
    if (m_pictures.size() >= PICTURES &&
        2 * static_cast<size_t>(std::ranges::count_if(m_pictures, &Shown::late)) >
            m_pictures.size())
      return Verdict::WINDOW_LATE;

    if (!m_last || now < m_from || now - *m_last > APART)
      return Verdict::COPES;
    if (lost > 0)
      m_film.push_back({now, lost});
    while (!m_film.empty() && m_film.front().time < now - SPAN)
      m_film.pop_front();
    int all{0};
    for (const Lost& some : m_film)
      all += some.count;
    return all >= FILM_PICTURES ? Verdict::FILM_DROPS : Verdict::COPES;
  }

private:
  struct Shown
  {
    double time;
    bool late;
  };
  struct Lost
  {
    double time;
    int count;
  };

  //! What a count has more than the last time (one that is less has begun again)
  static int Since(std::optional<int>& last, int count)
  {
    const int before{std::exchange(last, count).value_or(count)};
    return std::max(0, count - before);
  }

  std::optional<double> m_last; //!< the last picture of the window
  double m_from{0.0};
  std::deque<Shown> m_pictures;
  std::deque<Lost> m_film;
  std::optional<int> m_dropped;
  std::optional<int> m_skipped;
};
} // namespace KODI::DISCPIP
