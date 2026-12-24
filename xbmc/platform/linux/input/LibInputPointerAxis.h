/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>

/*!
 * \brief One axis of the pointer that a relative device (a mouse) moves
 *
 * libinput gives the motion of each report of a mouse in pixels with their fraction (accelerated,
 * and normalised to a mouse of 1000 dpi), and the pointer is at a whole pixel. The fraction of
 * each report was dropped (the motion was cast to int): a mouse reports up to 1000 times a second
 * and more, and at a slow speed each report is less than a pixel, so a slow or precise movement
 * moved the pointer less than it should, or not at all, and a faster one lost up to a pixel a
 * report. Here the fraction that does not make a pixel yet is carried to the next report: the
 * pointer is at the whole pixel of where the reports add up to, as on a desktop.
 */
class CPointerAxis
{
public:
  /*!
   * \brief Moves a position on this axis by the motion of one report
   * \param position Where the pointer is, in [0, limit]
   * \param delta The motion that libinput gives for the report, in pixels
   * \param limit The last position the pointer can take (the width or height of the screen, as
   * the pointer of Kodi has always been kept to)
   * \return The new position, in [0, limit]
   */
  int Move(int position, double delta, int limit)
  {
    if (!std::isfinite(delta))
      delta = 0.0;

    const double target = static_cast<double>(position) + m_fraction + delta;
    // (against an edge the pointer stops there, and nothing is kept of what went past it)
    if (target <= 0.0 || limit <= 0)
    {
      m_fraction = 0.0;
      return 0;
    }
    if (target >= static_cast<double>(limit))
    {
      m_fraction = 0.0;
      return limit;
    }

    const double whole = std::floor(target);
    m_fraction = target - whole;
    return static_cast<int>(whole);
  }

  //! The pointer was put somewhere else (an absolute position): nothing is carried from before
  void Reset() { m_fraction = 0.0; }

  //! What is carried to the next report, in [0, 1)
  double Fraction() const { return m_fraction; }

private:
  double m_fraction{0.0};
};
