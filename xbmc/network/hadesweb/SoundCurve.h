/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEPeqDesign.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

//! Hades: how much the filters of the equalizer turn each note up or down, for its drawing
namespace HADESWEB
{

inline double CurveDb(const AE::PEQ::Path& path, double hertz, double sampleRate)
{
  const std::complex<double> z = std::polar(1.0, -2.0 * std::numbers::pi * hertz / sampleRate);
  double power = path.gain * path.gain;
  for (const AE::PEQ::Biquad& s : path.sections)
    power *= std::norm(s.b0 + s.b1 * z + s.b2 * z * z) / std::norm(1.0 + s.a1 * z + s.a2 * z * z);
  return 10.0 * std::log10(std::max(power, 1e-12));
}

//! The notes of the drawing: CURVE_POINTS from 20 Hz to 20 kHz, each as much higher than the one before
constexpr int CURVE_POINTS = 97;
inline double CurveHertz(int i)
{
  return 20.0 * std::pow(1000.0, static_cast<double>(i) / (CURVE_POINTS - 1));
}

} // namespace HADESWEB
