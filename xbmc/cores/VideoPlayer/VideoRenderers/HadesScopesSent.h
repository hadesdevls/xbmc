/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesScopes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

/*!
 * \file
 * \brief The signal of native Dolby Vision as it is sent, read by the video analyser: 12-bit YCbCr 4:2:2 and how it is
 *        decoded to the picture of PQ BT.2020 that it stands for. Nothing of GL and nothing of Kodi is here: a host test
 *        runs it, and the shaders (HadesScopesGL.cpp, READ) are held to it.
 */
namespace HADES_SCOPES
{

//! How the codes are read (dvbridge_render_sent(), whose terms these are)
struct SentFormat
{
  std::array<float, 9> toRgb{}; //!< codes / 4096 - offset -> R'G'B' of PQ BT.2020, or T' where it is not affine
  std::array<float, 3> offset{};
  std::array<float, 9> lms{}; //!< (not affine) the linear light of T' -> that of BT.2020
  bool affine = true;
  std::array<int, 3> black{};
  std::array<int, 4> active{}; //!< x0, y0, x1, y1 on the raster: black outside
  unsigned int lift = 0; //!< what the packer does to the luma after these codes; 0: nothing, or done already
  std::array<unsigned int, 3> brighter{};

  bool operator==(const SentFormat&) const = default;
};

//! The luma code after more brightness and with the black lifted (dvbridge_brighter_code(), dvbridge_black_lift_code())
inline unsigned int SentLuma(const SentFormat& f, unsigned int y)
{
  const auto [knee, from, to] = f.brighter;
  if (to > from && from > knee && y > knee)
  {
    if (y >= from)
      y = std::max(y, to);
    else
    {
      const unsigned int d = from - knee, u = y - knee, q = 16u * u * (to - from) / d;
      y += (q * u + 8u * d) / (16u * d);
    }
  }
  const auto black = static_cast<unsigned int>(std::max(f.black[0], 0));
  if (f.lift == 0 || y <= black)
    return y;
  const unsigned int d = y - black, span = 4u * f.lift, r = span - std::min(d, span);
  const unsigned int up = (r * r + 8u * f.lift) / (16u * f.lift);
  return y + (d < 4u ? (up * d + 2u) / 4u : up);
}

//! The codes that a pixel of the transport carries: its luma, and the chroma of its place (Cb of an even one, Cr)
inline std::array<int, 2> SentPixel(int r, int g, int b)
{
  return {g << 4 | (b & 15), r << 4 | b >> 4};
}

//! The R'G'B' codes (0-1023, full range) of a pixel of these codes (the chroma between two of them at an odd pixel)
inline std::array<int, 3> RgbCodesOfSent(const SentFormat& f, unsigned int luma, float cb, float cr)
{
  constexpr float M1 = 2610.0f / 16384.0f, M2 = 2523.0f / 4096.0f * 128.0f;
  constexpr float C1 = 3424.0f / 4096.0f, C2 = 2413.0f / 4096.0f * 32.0f, C3 = 2392.0f / 4096.0f * 32.0f;
  const std::array<float, 3> c{static_cast<float>(SentLuma(f, luma)) / 4096.0f - f.offset[0], cb / 4096.0f - f.offset[1],
                               cr / 4096.0f - f.offset[2]};
  const auto by = [](const std::array<float, 9>& m, const std::array<float, 3>& v)
  {
    std::array<float, 3> o{};
    for (size_t i = 0; i < 3; ++i)
      o[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
    return o;
  };
  std::array<float, 3> v = by(f.toRgb, c);
  if (!f.affine)
  {
    for (float& t : v)
    {
      const float e = std::pow(std::clamp(t, 0.0f, 1.0f), 1.0f / M2);
      t = std::pow(std::max(e - C1, 0.0f) / std::max(C2 - C3 * e, 1e-6f), 1.0f / M1);
    }
    v = by(f.lms, v);
    for (float& t : v)
    {
      const float p = std::pow(std::max(t, 0.0f), M1);
      t = t > 0.0f ? std::pow((C1 + C2 * p) / (1.0f + C3 * p), M2) : 0.0f;
    }
  }
  std::array<int, 3> out{};
  for (size_t i = 0; i < 3; ++i)
    out[i] = static_cast<int>(std::floor(std::clamp(v[i], 0.0f, 1.0f) * 1023.0f + 0.5f));
  return out;
}

//! Which sample of `from` stands for number `at` of `of` samples spread over them evenly
inline int NearestOf(int at, int of, int from)
{
  return static_cast<int>((2 * static_cast<int64_t>(at) + 1) * from / (2 * static_cast<int64_t>(of)));
}

} // namespace HADES_SCOPES
