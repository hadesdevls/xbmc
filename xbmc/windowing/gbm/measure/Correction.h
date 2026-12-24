/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Colour.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: what a calibration makes: a table of greys and a 3D LUT, as the display takes them
 *        (DisplayLut.h): the 3D LUT first, and the table of greys last.
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

//! The line by which a .cube says that its values go from 0 to 255 (dvbridge_lut.h:
//! DVBRIDGE_LUT_FULL_RANGE)
constexpr std::string_view FULL_RANGE = "# LibreELEC Hades: full range";

namespace TEXT
{
inline void Number(std::string& out, double value, int decimals, char after)
{
  std::array<char, 40> number{};
  const auto end = std::to_chars(number.data(), number.data() + number.size(), value,
                                 std::chars_format::fixed, decimals);
  out.append(number.data(), end.ptr);
  out += after;
}
inline std::string Head(std::string_view title)
{
  std::string out = "TITLE \"";
  for (const char c : title.substr(0, 100))
    out += c == '"' || static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  return out.append("\"\n").append(FULL_RANGE).append("\n");
}
} // namespace TEXT

//! A curve for each of red, green and blue
struct Greys
{
  static constexpr size_t POINTS = 1024;
  std::vector<Vec> at; //!< none: it does nothing

  Vec operator()(const Vec& signal) const
  {
    if (at.size() < 2)
      return signal;
    Vec out{};
    for (size_t c = 0; c < 3; ++c)
    {
      const double place = std::clamp(signal[c], 0.0, 1.0) * static_cast<double>(at.size() - 1);
      const size_t i = std::min(static_cast<size_t>(place), at.size() - 2);
      out[c] = at[i][c] + (at[i + 1][c] - at[i][c]) * (place - static_cast<double>(i));
    }
    return out;
  }

  //! As a .cube with a 1D LUT alone
  std::string Text(std::string_view title) const
  {
    std::string out = TEXT::Head(title) + "LUT_1D_SIZE " + std::to_string(at.size()) + '\n';
    for (const Vec& one : at)
      for (size_t c = 0; c < 3; ++c)
        TEXT::Number(out, one[c], 7, c < 2 ? ' ' : '\n');
    return out;
  }
};

//! A 3D LUT, red the fastest
struct Cube
{
  int side = 0; //!< 0: it does nothing
  std::vector<std::array<float, 3>> at;

  //! (tetrahedral, as the bridge and Kodi's shaders draw it: the greys of a grid of greys stay
  //! greys)
  Vec operator()(const Vec& signal) const
  {
    if (side < 2)
      return signal;
    std::array<size_t, 3> low{};
    Vec part{};
    const auto n = static_cast<size_t>(side);
    for (size_t c = 0; c < 3; ++c)
    {
      const double place = std::clamp(signal[c], 0.0, 1.0) * static_cast<double>(n - 1);
      low[c] = std::min(static_cast<size_t>(place), n - 2);
      part[c] = place - static_cast<double>(low[c]);
    }
    std::array<size_t, 3> order{0, 1, 2};
    std::ranges::sort(order, [&part](size_t a, size_t b) { return part[a] > part[b]; });
    const std::array<size_t, 3> step{1, n, n * n};
    size_t here = low[0] + n * (low[1] + n * low[2]);
    Vec out{};
    double before = 1.0;
    for (size_t i = 0; i <= 3; ++i)
    {
      const double next = i < 3 ? part[order[i]] : 0.0;
      for (size_t c = 0; c < 3; ++c)
        out[c] += (before - next) * static_cast<double>(at[here][c]);
      if (i < 3)
        here += step[order[i]];
      before = next;
    }
    return out;
  }

  std::string Text(std::string_view title) const
  {
    std::string out = TEXT::Head(title) + "LUT_3D_SIZE " + std::to_string(side) + '\n';
    out.reserve(out.size() + at.size() * 27);
    for (const auto& one : at)
      for (size_t c = 0; c < 3; ++c)
        TEXT::Number(out, static_cast<double>(one[c]), 6, c < 2 ? ' ' : '\n');
    return out;
  }
};

struct Correction
{
  Greys greys;
  Cube cube;
  Vec operator()(const Vec& signal) const { return greys(cube(signal)); }
};

} // namespace KODI::WINDOWING::GBM::MEASURE
