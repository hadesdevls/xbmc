/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Colour.h"
#include "Curve.h"

#include <array>
#include <functional>
#include <vector>

/*!
 * \file
 * \brief Hades: what a display was asked for and what it should show; and what one does show,
 *        learnt from some readings.
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

//! How a signal is to become light
enum class Transfer
{
  GAMMA_22,
  GAMMA_24,
  BT1886, //!< 2.4 with the black of the display, whose shadows stay open
  PQ, //!< HDR10: cd/m2, up to what the display reaches
};

/*!
 * \brief What each signal should be on the display: its gamut and its transfer, between its own
 *        black and the most light that it gives in the right white
 */
class CTarget
{
public:
  //! \param light in PQ, how much of the light that a signal says there is to be
  CTarget(
      Transfer transfer, const Gamut& gamut, double white, const Vec& black, double light = 1.0);

  Vec Xyz(const Vec& signal) const;
  //! The first signal of a grey that is as bright as its white (1 but in PQ)
  double Top() const { return m_top; }
  double White() const { return m_white; }
  Transfer Kind() const { return m_transfer; }

private:
  double Share(double signal) const; //!< of its white's light

  Transfer m_transfer;
  Mat m_rgb;
  double m_white;
  double m_light;
  Vec m_black;
  double m_top{1.0};
  double m_a{0.0}, m_b{0.0}; //!< BT.1886's
};

//! The standard deviation of a reading: of its X, Y and Z
struct Noise
{
  double floor = 0.0; //!< cd/m2, in the dark
  double share = 0.0; //!< of the light
  double Of(double light) const { return std::hypot(floor, share * light); }
};

//! One reading: what went out and what came back
struct Sample
{
  Vec signal{};
  Vec xyz{};
};

/*!
 * \brief A display, learnt from readings of some colours: what it shows for any other.
 *
 * First what every display does, whatever it is: light of three primaries, each by its own curve,
 * over its black. A display with a white pixel, or one that gives a mix less light than its parts,
 * is not a sum: a mix of two or three has light of its own (the products and the least of the three
 * curves). What is left, some hundredths, is learnt as a smooth function of the signal (a Gaussian
 * process with a Matern kernel of 5/2; Rasmussen and Williams, "Gaussian Processes for Machine
 * Learning", 2006, chapters 2, 4 and 5), that knows how much noise each reading has, and does not
 * learn it. Whether a display needs the second part is asked of the readings themselves: each one
 * is guessed from all the others.
 */
class CDisplayModel
{
public:
  /*!
   * \param samples with black, and with each primary alone at three lights at least, top among them
   * \param top the largest signal of any of them
   * \return false: they do not say enough
   */
  bool Fit(const std::vector<Sample>& samples, const Noise& noise, double top);

  //! What it shows, in ICtCp (ItpOf()); with how it changes with each signal
  Vec Itp(const Vec& signal, Mat* change = nullptr) const;

  /*!
   * \brief The signal, each from 0 to top, whose light is the nearest to this one (in ICtCp)
   * \param near that of a colour beside it: another place to look from, for one that the display
   *             does not have
   */
  Vec SignalFor(const Vec& xyz, const Vec* near = nullptr) const;

  //! How far each reading is from what the others say, on average (BT.2124)
  double Guess() const { return m_guess; }

  //! ... and each of them, in their order
  const std::vector<double>& Apart() const { return m_apart; }

private:
  struct Base
  {
    std::array<CCurve, 3> curve;
    std::vector<Vec> light; //!< XYZ of each of its features
    Vec black{};
    double reference{100.0}; //!< cd/m2 by which its curves are made even
    bool mixes{false};
  };
  static constexpr size_t FEATURES = 11;
  static bool FitBase(const std::vector<Sample>& samples, const Noise& noise, double top,
                      bool mixes, Base& out);
  static Vec BaseXyz(const Base& base, const Vec& signal);
  static size_t Features(const Base& base, const Vec& signal, std::array<double, FEATURES>& out);
  static double Even(double share, double reference);
  static double Share(double even, double reference);
  Vec Start(const Vec& xyz) const;
  double Search(const Vec& itp, Vec& at) const;
  double Learn(const std::vector<Sample>& samples, const Noise& noise);

  Base m_base;
  double m_top{1.0};
  double m_length{1.0};
  std::vector<Vec> m_at;
  std::vector<Vec> m_weight;
  std::vector<double> m_apart;
  double m_guess{0.0};
};

} // namespace KODI::WINDOWING::GBM::MEASURE
