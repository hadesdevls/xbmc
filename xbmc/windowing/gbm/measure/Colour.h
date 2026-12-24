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
#include <cmath>
#include <cstddef>

/*!
 * \file
 * \brief Hades: colour, for a calibration with a meter: light (CIE 1931 XYZ, in cd/m2), signal, and
 *        how far two colours are from each other to the eye.
 *
 * The sources of the numbers: Recommendation ITU-R BT.2100 (PQ and ICtCp), BT.2124 (the difference
 * of two colours in ICtCp), BT.1886 (the transfer of a display with some light in its black),
 * BT.709 and BT.2020; and for CIEDE2000, ISO/CIE 11664-6. Pure logic: a host test runs it
 * (tools/regress of LibreELEC, hades-meter).
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

using Vec = std::array<double, 3>;
using Mat = std::array<Vec, 3>; //!< row by row

inline Vec operator+(const Vec& a, const Vec& b)
{
  return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}
inline Vec operator-(const Vec& a, const Vec& b)
{
  return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}
inline Vec operator*(const Vec& a, double by)
{
  return {a[0] * by, a[1] * by, a[2] * by};
}
inline double Dot(const Vec& a, const Vec& b)
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
inline Vec operator*(const Mat& m, const Vec& v)
{
  return {Dot(m[0], v), Dot(m[1], v), Dot(m[2], v)};
}
inline Mat operator*(const Mat& a, const Mat& b)
{
  Mat out{};
  for (size_t r = 0; r < 3; ++r)
    for (size_t c = 0; c < 3; ++c)
      out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
  return out;
}
inline Mat Columns(const Vec& a, const Vec& b, const Vec& c)
{
  return {{{a[0], b[0], c[0]}, {a[1], b[1], c[1]}, {a[2], b[2], c[2]}}};
}
inline double Determinant(const Mat& m)
{
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
      m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}
//! (of a matrix whose determinant the caller looked at)
inline Mat Inverse(const Mat& m)
{
  const double d = 1.0 / Determinant(m);
  Mat out{};
  for (size_t r = 0; r < 3; ++r)
    for (size_t c = 0; c < 3; ++c)
    {
      const size_t a = (c + 1) % 3, b = (c + 2) % 3, e = (r + 1) % 3, f = (r + 2) % 3;
      out[r][c] = (m[a][e] * m[b][f] - m[a][f] * m[b][e]) * d;
    }
  return out;
}
inline bool Finite(const Vec& v)
{
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

//! CIE 1931 chromaticity
struct Xy
{
  double x = 0.3127;
  double y = 0.3290;
};
constexpr Xy D65{0.3127, 0.3290};

inline Vec FromXy(const Xy& at, double light)
{
  return {at.x / at.y * light, light, (1.0 - at.x - at.y) / at.y * light};
}
inline Xy XyOf(const Vec& xyz)
{
  const double sum = xyz[0] + xyz[1] + xyz[2];
  return sum > 0.0 ? Xy{xyz[0] / sum, xyz[1] / sum} : Xy{};
}

//! The primaries and the white of a signal
struct Gamut
{
  Xy red, green, blue, white = D65;
};
constexpr Gamut BT709{{0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}};
constexpr Gamut P3{{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}};
constexpr Gamut BT2020{{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}};

//! Linear red, green and blue, 1 being white, to XYZ whose Y of white is 1
inline Mat MatrixOf(const Gamut& gamut)
{
  const Vec r = FromXy(gamut.red, 1.0), g = FromXy(gamut.green, 1.0), b = FromXy(gamut.blue, 1.0);
  const Vec s = Inverse(Columns(r, g, b)) * FromXy(gamut.white, 1.0);
  return Columns(r * s[0], g * s[1], b * s[2]);
}

//! PQ (BT.2100): a signal from 0 to 1 to cd/m2, and back
inline double PqLight(double signal)
{
  const double p = std::pow(std::clamp(signal, 0.0, 1.0), 32.0 / 2523.0);
  const double y =
      std::max(p - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * p);
  return 10000.0 * std::pow(y, 8192.0 / 1305.0);
}
inline double PqSignal(double light)
{
  const double y = std::pow(std::max(light, 0.0) / 10000.0, 1305.0 / 8192.0);
  return std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y),
                  2523.0 / 32.0);
}
//! ... on past black, for a reading that noise takes under it: its derivative goes on, and nothing
//! is folded
inline double PqSigned(double light)
{
  static const double zero = PqSignal(0.0);
  return light >= 0.0 ? PqSignal(light) - zero : zero - PqSignal(-light);
}

//! XYZ to ICtCp of PQ (BT.2100), with Ct halved: a distance of 1/720 is one that the eye may see
//! (BT.2124)
inline Vec ItpOf(const Vec& xyz)
{
  // XYZ to linear BT.2020, and that to LMS (BT.2100): one matrix
  static const Mat lms = []
  {
    const Mat rgb = Inverse(MatrixOf(BT2020));
    const Mat to{{{1688.0 / 4096, 2146.0 / 4096, 262.0 / 4096},
                  {683.0 / 4096, 2951.0 / 4096, 462.0 / 4096},
                  {99.0 / 4096, 309.0 / 4096, 3688.0 / 4096}}};
    return to * rgb;
  }();
  const Vec cone = lms * xyz;
  const double l = PqSigned(cone[0]), m = PqSigned(cone[1]), s = PqSigned(cone[2]);
  return {0.5 * l + 0.5 * m, 0.5 * (6610.0 * l - 13613.0 * m + 7003.0 * s) / 4096.0,
          (17933.0 * l - 17390.0 * m - 543.0 * s) / 4096.0};
}
inline double ItpAway(const Vec& a, const Vec& b)
{
  const Vec d = a - b;
  return 720.0 * std::sqrt(Dot(d, d));
}
//! The difference of two lights (BT.2124): 1 is about the least that is seen, side by side
inline double DeltaItp(const Vec& xyz, const Vec& other)
{
  return ItpAway(ItpOf(xyz), ItpOf(other));
}

//! CIEDE2000 of two lights, with the white that they are seen by
inline double Delta2000(const Vec& xyz, const Vec& other, const Vec& white)
{
  const auto lab = [&white](const Vec& of)
  {
    Vec f{};
    for (size_t i = 0; i < 3; ++i)
    {
      const double t = std::max(of[i], 0.0) / white[i];
      f[i] = t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0;
    }
    return Vec{116.0 * f[1] - 16.0, 500.0 * (f[0] - f[1]), 200.0 * (f[1] - f[2])};
  };
  const double degree = std::acos(-1.0) / 180.0;
  const Vec p = lab(xyz), q = lab(other);
  const auto seventh =
      [](double c) { return std::sqrt(std::pow(c, 7) / (std::pow(c, 7) + std::pow(25.0, 7))); };
  const double g = 0.5 * (1.0 - seventh((std::hypot(p[1], p[2]) + std::hypot(q[1], q[2])) / 2.0));
  const double a1 = (1.0 + g) * p[1], a2 = (1.0 + g) * q[1];
  const double c1 = std::hypot(a1, p[2]), c2 = std::hypot(a2, q[2]);
  const auto hue = [degree](double a, double b)
  {
    const double h = a == 0.0 && b == 0.0 ? 0.0 : std::atan2(b, a) / degree;
    return h < 0.0 ? h + 360.0 : h;
  };
  const double h1 = hue(a1, p[2]), h2 = hue(a2, q[2]);
  double dh = h2 - h1, mean = (h1 + h2) / 2.0;
  if (c1 * c2 == 0.0)
  {
    dh = 0.0;
    mean = h1 + h2;
  }
  else if (std::abs(h1 - h2) > 180.0)
  {
    dh += dh > 0.0 ? -360.0 : 360.0;
    mean += h1 + h2 < 360.0 ? 180.0 : -180.0;
  }
  const double dl = q[0] - p[0], dc = c2 - c1;
  const double big = 2.0 * std::sqrt(c1 * c2) * std::sin(dh / 2.0 * degree);
  const double l = (p[0] + q[0]) / 2.0 - 50.0, c = (c1 + c2) / 2.0;
  const double t = 1.0 - 0.17 * std::cos((mean - 30.0) * degree) +
                   0.24 * std::cos(2.0 * mean * degree) +
                   0.32 * std::cos((3.0 * mean + 6.0) * degree) -
                   0.20 * std::cos((4.0 * mean - 63.0) * degree);
  const double sl = 1.0 + 0.015 * l * l / std::sqrt(20.0 + l * l);
  const double sc = 1.0 + 0.045 * c;
  const double sh = 1.0 + 0.015 * c * t;
  const double rt =
      -2.0 * seventh(c) * std::sin(60.0 * std::exp(-std::pow((mean - 275.0) / 25.0, 2)) * degree);
  return std::sqrt(std::pow(dl / sl, 2) + std::pow(dc / sc, 2) + std::pow(big / sh, 2) +
                   rt * dc / sc * big / sh);
}

} // namespace KODI::WINDOWING::GBM::MEASURE
