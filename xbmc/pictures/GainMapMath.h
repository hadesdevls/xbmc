/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the arithmetic of a gain map of ISO 21496-1 (the HDR or SDR rendition of a photo from its base picture and
// its gain map), and the colour that goes with it: the transfers to and from linear light, the primaries, Y'CbCr to
// R'G'B'. Linear light is "extended SDR" throughout, as ISO 21496-1 has it: 1.0 is the SDR white, 203 cd/m2
// (ITU-R BT.2408), and a PQ or HLG picture goes above it. Nothing but the standard library: the tests of LibreELEC
// Hades build it on the host (tools/regress/kodi-host/gainmapheif).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace KODI::PICTURES::GAINMAPMATH
{
constexpr double SDR_WHITE_NITS = 203.0;
constexpr double PQ_MAX_NITS = 10000.0;
//! the display an HLG picture is made linear for (ITU-R BT.2100, its reference display)
constexpr double HLG_PEAK_NITS = 1000.0;

// ------------------------------------------------------------------------------------------- the gain map
//! One channel of a gain map's metadata (ISO 21496-1): its least and largest gain (log2), its gamma, the offsets
//! added to the base and to the alternate rendition
struct Channel
{
  double min{0.0};
  double max{0.0};
  double gamma{1.0};
  double baseOffset{0.0};
  double alternateOffset{0.0};
};

struct Params
{
  //! the HDR headroom (log2 of its peak over the SDR white) of the base picture, and of the alternate rendition
  double baseHeadroom{0.0};
  double alternateHeadroom{0.0};
  //! the gain map is applied in the base picture's primaries (else in those of the alternate rendition)
  bool useBaseColourSpace{true};
  //! the three channels (a map of one channel has its parameters three times)
  Channel channel[3];
};

//! The parameters can be applied: gamma above 0, the least gain not above the largest, finite values, offsets not
//! below 0 (as FFmpeg, libavif and libultrahdr check them)
inline bool Valid(const Params& p)
{
  if (!std::isfinite(p.baseHeadroom) || !std::isfinite(p.alternateHeadroom) || p.baseHeadroom < 0 ||
      p.alternateHeadroom < 0)
    return false;
  for (const Channel& c : p.channel)
    if (!std::isfinite(c.min) || !std::isfinite(c.max) || !std::isfinite(c.gamma) ||
        !std::isfinite(c.baseOffset) || !std::isfinite(c.alternateOffset) || c.gamma <= 0 ||
        c.min > c.max || c.baseOffset < 0 || c.alternateOffset < 0)
      return false;
  return true;
}

//! The headroom of a display of that peak (cd/m2): log2 of the peak over the SDR white, 0 at most at the white; a peak
//! not known (0 or less) is no limit (infinite: the whole HDR rendition)
inline double Headroom(double peakNits)
{
  if (!(peakNits > 0.0))
    return INFINITY;
  return std::max(0.0, std::log2(peakNits / SDR_WHITE_NITS));
}

//! The weight of the gain map for a display of that headroom (ISO 21496-1): 0 at the base's headroom and below it
//! (towards the alternate), 1 at the alternate's and beyond, linear between them; negative where the alternate is
//! the dimmer rendition (a base of HDR: the map holds the gain from SDR to HDR, taken back); 0 where both headrooms
//! are the same
inline double Weight(const Params& p, double headroom)
{
  if (p.alternateHeadroom == p.baseHeadroom)
    return 0.0;
  const double w = std::isinf(headroom)
                       ? (p.alternateHeadroom > p.baseHeadroom ? 1.0 : 0.0)
                       : std::clamp((headroom - p.baseHeadroom) / (p.alternateHeadroom - p.baseHeadroom),
                                    0.0, 1.0);
  // (0.0 - w: 0 where w is 0, never -0)
  return p.alternateHeadroom < p.baseHeadroom ? 0.0 - w : w;
}

//! A value of the map (its code over its largest, 0 to 1) with its gamma undone: value^(1/gamma)
inline float Ungamma(const Channel& c, float value)
{
  const float v = std::clamp(value, 0.0f, 1.0f);
  return c.gamma == 1.0 ? v : std::pow(v, static_cast<float>(1.0 / c.gamma));
}

//! The factor of one channel for a value of the map with its gamma undone (Ungamma()) and that weight:
//! 2^(lerp(min, max, u) * weight)
inline float FactorOf(const Channel& c, float u, float weight)
{
  const float log2Gain = static_cast<float>(c.min) * (1.0f - u) + static_cast<float>(c.max) * u;
  return std::exp2(log2Gain * weight);
}

//! The factor of one channel for a value of the map (0 to 1) and that weight: 2^(lerp(min, max, value^(1/gamma)) *
//! weight)
inline float Factor(const Channel& c, float value, float weight)
{
  return FactorOf(c, Ungamma(c, value), weight);
}

//! One channel of the rendition, in linear light, of its factor: (base + its offset) * factor - the alternate's offset
inline float Applied(const Channel& c, float base, float factor)
{
  return (base + static_cast<float>(c.baseOffset)) * factor - static_cast<float>(c.alternateOffset);
}

//! One channel of the rendition, in linear light, of a value of the map (0 to 1) and that weight
inline float Apply(const Channel& c, float base, float value, float weight)
{
  return Applied(c, base, Factor(c, value, weight));
}

//! Where a pixel of the base falls on a map of another size, the two pictures' edges (and so their centres) aligned:
//! (x + 0.5) * mapSize / baseSize - 0.5, in pixels of the map
inline float MapCoordinate(int x, int baseSize, int mapSize)
{
  return (static_cast<float>(x) + 0.5f) * (static_cast<float>(mapSize) / static_cast<float>(baseSize)) - 0.5f;
}

// ------------------------------------------------------------------------------------------- the transfers
//! The transfers (ITU-T H.273 TransferCharacteristics) a picture is made linear from
enum class Transfer
{
  BT709, //!< 1, 6, 14, 15 (BT.709, BT.601, BT.2020)
  SRGB, //!< 13 (IEC 61966-2-1), and 2 (not said: a photo's usual)
  GAMMA22, //!< 4 (BT.470 M)
  GAMMA28, //!< 5 (BT.470 B, G)
  SMPTE240, //!< 7
  LINEAR, //!< 8
  PQ, //!< 16 (SMPTE ST 2084)
  HLG, //!< 18 (ARIB STD-B67)
};

//! The transfer of an H.273 code; false for one that cannot be made linear here
inline bool TransferOf(int code, Transfer& t)
{
  switch (code)
  {
    case 1:
    case 6:
    case 14:
    case 15:
      t = Transfer::BT709;
      return true;
    case 2:
    case 13:
      t = Transfer::SRGB;
      return true;
    case 4:
      t = Transfer::GAMMA22;
      return true;
    case 5:
      t = Transfer::GAMMA28;
      return true;
    case 7:
      t = Transfer::SMPTE240;
      return true;
    case 8:
      t = Transfer::LINEAR;
      return true;
    case 16:
      t = Transfer::PQ;
      return true;
    case 18:
      t = Transfer::HLG;
      return true;
    default:
      return false;
  }
}

inline bool IsHdr(Transfer t)
{
  return t == Transfer::PQ || t == Transfer::HLG;
}

//! SMPTE ST 2084: the light (0 to 1 of 10000 cd/m2) of a code value, and the code value of a light
inline double PqEotf(double e)
{
  constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096,
                   c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
  if (!(e > 0.0))
    return 0.0;
  const double p = std::pow(std::min(e, 1.0), 1.0 / m2);
  return std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}
inline double PqOetf(double l)
{
  constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096,
                   c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
  const double p = std::pow(std::clamp(l, 0.0, 1.0), m1);
  return std::pow((c1 + c2 * p) / (1 + c3 * p), m2);
}

//! One component (0 to 1) made linear, in extended SDR, for every transfer but HLG (HlgToLinear(): its OOTF takes the
//! three components)
inline float ToLinear(Transfer t, float e)
{
  const double v = std::clamp(static_cast<double>(e), 0.0, 1.0);
  switch (t)
  {
    case Transfer::BT709:
      return static_cast<float>(v < 4.5 * 0.018053968510807 ? v / 4.5
                                                            : std::pow((v + 0.09929682680944) / 1.09929682680944,
                                                                       1.0 / 0.45));
    case Transfer::SRGB:
      return static_cast<float>(v < 12.92 * 0.0030412825601275209
                                    ? v / 12.92
                                    : std::pow((v + 0.0550107189475866) / 1.0550107189475866, 2.4));
    case Transfer::GAMMA22:
      return static_cast<float>(std::pow(v, 2.2));
    case Transfer::GAMMA28:
      return static_cast<float>(std::pow(v, 2.8));
    case Transfer::SMPTE240:
      return static_cast<float>(v < 4.0 * 0.022821585529445
                                    ? v / 4.0
                                    : std::pow((v + 0.111572195921731) / 1.111572195921731, 1.0 / 0.45));
    case Transfer::LINEAR:
      return static_cast<float>(v);
    case Transfer::PQ:
      return static_cast<float>(PqEotf(v) * PQ_MAX_NITS / SDR_WHITE_NITS);
    case Transfer::HLG:
      break;
  }
  return 0.0f;
}

//! HLG made linear for its reference display (ITU-R BT.2100: the inverse OETF and the OOTF of a display of
//! HLG_PEAK_NITS, gamma 1.2, on the luminance of the three components with the weights given), in extended SDR
inline void HlgToLinear(const float e[3], const double luma[3], float out[3])
{
  constexpr double a = 0.17883277, b = 0.28466892, c = 0.55991073;
  double s[3];
  for (int i = 0; i < 3; ++i)
  {
    const double v = std::clamp(static_cast<double>(e[i]), 0.0, 1.0);
    s[i] = v <= 0.5 ? v * v / 3.0 : (std::exp((v - c) / a) + b) / 12.0;
  }
  const double ys = luma[0] * s[0] + luma[1] * s[1] + luma[2] * s[2];
  const double ootf = ys > 0.0 ? std::pow(ys, 1.2 - 1.0) : 0.0;
  for (int i = 0; i < 3; ++i)
    out[i] = static_cast<float>(ootf * s[i] * HLG_PEAK_NITS / SDR_WHITE_NITS);
}

//! sRGB (IEC 61966-2-1) of a linear light of 0 to 1 (the SDR rendition)
inline double SrgbOetf(double l)
{
  const double v = std::clamp(l, 0.0, 1.0);
  return v < 0.0030412825601275209 ? v * 12.92 : 1.0550107189475866 * std::pow(v, 1.0 / 2.4) - 0.0550107189475866;
}

// ------------------------------------------------------------------------------------------- the primaries
using Matrix = std::array<std::array<double, 3>, 3>;

struct Primaries
{
  double rx, ry, gx, gy, bx, by, wx, wy;
};
constexpr Primaries BT709{0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
constexpr Primaries BT2020{0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
constexpr Primaries DISPLAY_P3{0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};

//! The primaries of an H.273 ColourPrimaries code; false for one not known here. 2 (not said) is BT.709 (sRGB), as a
//! photo's usually are.
inline bool PrimariesOf(int code, Primaries& p)
{
  switch (code)
  {
    case 1:
    case 2:
      p = BT709;
      return true;
    case 4: // BT.470 M
      p = {0.67, 0.33, 0.21, 0.71, 0.14, 0.08, 0.310, 0.316};
      return true;
    case 5: // BT.470 B, G; BT.601 625
      p = {0.64, 0.33, 0.29, 0.60, 0.15, 0.06, 0.3127, 0.3290};
      return true;
    case 6: // BT.601 525
    case 7: // SMPTE 240M
      p = {0.630, 0.340, 0.310, 0.595, 0.155, 0.070, 0.3127, 0.3290};
      return true;
    case 8: // generic film (illuminant C)
      p = {0.681, 0.319, 0.243, 0.692, 0.145, 0.049, 0.310, 0.316};
      return true;
    case 9:
      p = BT2020;
      return true;
    case 10: // SMPTE ST 428-1 (CIE 1931 XYZ)
      p = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0 / 3.0, 1.0 / 3.0};
      return true;
    case 11: // SMPTE RP 431-2 (DCI-P3, its own white)
      p = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351};
      return true;
    case 12: // SMPTE EG 432-1 (Display P3)
      p = DISPLAY_P3;
      return true;
    case 22: // EBU Tech 3213-E
      p = {0.630, 0.340, 0.295, 0.605, 0.155, 0.077, 0.3127, 0.3290};
      return true;
    default:
      return false;
  }
}

inline Matrix Multiply(const Matrix& a, const Matrix& b)
{
  Matrix m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k)
        m[i][j] += a[i][k] * b[k][j];
  return m;
}

inline Matrix Inverse(const Matrix& m)
{
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                     m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                     m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  Matrix r{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
    {
      // the cofactor of m[j][i], over the determinant
      const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
      r[i][j] = (m[a][c] * m[b][d] - m[a][d] * m[b][c]) / det;
    }
  return r;
}

inline std::array<double, 3> Xyz(double x, double y)
{
  return {x / y, 1.0, (1.0 - x - y) / y};
}

//! Linear RGB of those primaries to CIE XYZ: the primaries' XYZ scaled so that RGB 1, 1, 1 is their white
inline Matrix RgbToXyz(const Primaries& p)
{
  const auto r = Xyz(p.rx, p.ry), g = Xyz(p.gx, p.gy), b = Xyz(p.bx, p.by), w = Xyz(p.wx, p.wy);
  const Matrix c{{{r[0], g[0], b[0]}, {r[1], g[1], b[1]}, {r[2], g[2], b[2]}}};
  const Matrix ci = Inverse(c);
  std::array<double, 3> s{};
  for (int i = 0; i < 3; ++i)
    s[i] = ci[i][0] * w[0] + ci[i][1] * w[1] + ci[i][2] * w[2];
  Matrix m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      m[i][j] = c[i][j] * s[j];
  return m;
}

//! XYZ of one white to XYZ of another (the Bradford transform)
inline Matrix Adapt(double fromX, double fromY, double toX, double toY)
{
  const Matrix bradford{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};
  if (fromX == toX && fromY == toY)
    return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
  const auto from = Xyz(fromX, fromY), to = Xyz(toX, toY);
  std::array<double, 3> f{}, t{};
  for (int i = 0; i < 3; ++i)
  {
    f[i] = bradford[i][0] * from[0] + bradford[i][1] * from[1] + bradford[i][2] * from[2];
    t[i] = bradford[i][0] * to[0] + bradford[i][1] * to[1] + bradford[i][2] * to[2];
  }
  const Matrix scale{{{t[0] / f[0], 0, 0}, {0, t[1] / f[1], 0}, {0, 0, t[2] / f[2]}}};
  return Multiply(Inverse(bradford), Multiply(scale, bradford));
}

//! Linear RGB of one set of primaries to linear RGB of another (the white adapted where they differ)
inline Matrix Convert(const Primaries& from, const Primaries& to)
{
  return Multiply(Inverse(RgbToXyz(to)),
                  Multiply(Adapt(from.wx, from.wy, to.wx, to.wy), RgbToXyz(from)));
}

inline bool Same(const Primaries& a, const Primaries& b)
{
  return a.rx == b.rx && a.ry == b.ry && a.gx == b.gx && a.gy == b.gy && a.bx == b.bx && a.by == b.by &&
         a.wx == b.wx && a.wy == b.wy;
}

//! The luminance weights of linear RGB of those primaries (the Y row of RgbToXyz)
inline std::array<double, 3> Luma(const Primaries& p)
{
  const Matrix m = RgbToXyz(p);
  return {m[1][0], m[1][1], m[1][2]};
}

// ------------------------------------------------------------------------------------------- Y'CbCr
//! How Y'CbCr (or R'G'B') codes are made R'G'B' (0 to 1)
struct YCbCr
{
  enum class Kind
  {
    YCBCR, //!< Kr, Kb
    IDENTITY, //!< the planes are G', B', R' (H.273 MatrixCoefficients 0)
    YCGCO, //!< H.273 MatrixCoefficients 8
  } kind{Kind::YCBCR};
  double kr{0.299}, kb{0.114};
};

//! The Y'CbCr of an H.273 MatrixCoefficients code (12, chromaticity-derived, from those primaries); false for one not
//! known here. 2 (not said) is BT.601, as a photo's usually is.
inline bool YCbCrOf(int code, const Primaries& primaries, YCbCr& m)
{
  m = YCbCr{};
  switch (code)
  {
    case 0:
      m.kind = YCbCr::Kind::IDENTITY;
      return true;
    case 1:
      m.kr = 0.2126, m.kb = 0.0722;
      return true;
    case 2:
    case 5:
    case 6:
      m.kr = 0.299, m.kb = 0.114;
      return true;
    case 4:
      m.kr = 0.30, m.kb = 0.11;
      return true;
    case 7:
      m.kr = 0.212, m.kb = 0.087;
      return true;
    case 8:
      m.kind = YCbCr::Kind::YCGCO;
      return true;
    case 9:
      m.kr = 0.2627, m.kb = 0.0593;
      return true;
    case 12:
    {
      const auto l = Luma(primaries);
      m.kr = l[0], m.kb = l[2];
      return true;
    }
    default:
      return false;
  }
}

//! R'G'B' (0 to 1) of normalized codes: y in 0 to 1, cb and cr centred on 0 (for IDENTITY: g, b, r in 0 to 1)
inline void ToRgb(const YCbCr& m, float y, float cb, float cr, float rgb[3])
{
  switch (m.kind)
  {
    case YCbCr::Kind::IDENTITY:
      rgb[0] = cr, rgb[1] = y, rgb[2] = cb;
      break;
    case YCbCr::Kind::YCGCO:
    {
      // Y, Cg (the plane of Cb), Co (that of Cr)
      const float t = y - cb;
      rgb[0] = t + cr, rgb[1] = y + cb, rgb[2] = t - cr;
      break;
    }
    case YCbCr::Kind::YCBCR:
    {
      const float kr = static_cast<float>(m.kr), kb = static_cast<float>(m.kb), kg = 1.0f - kr - kb;
      rgb[0] = y + 2.0f * (1.0f - kr) * cr;
      rgb[2] = y + 2.0f * (1.0f - kb) * cb;
      rgb[1] = (y - kr * rgb[0] - kb * rgb[2]) / kg;
      break;
    }
  }
  for (int i = 0; i < 3; ++i)
    rgb[i] = std::clamp(rgb[i], 0.0f, 1.0f);
}

// ------------------------------------------------------------------------------------------- tables
//! A function of 0 to 1 by a table of N + 1 points, linear between them (the tests measure what it costs: see
//! tools/regress/kodi-host/gainmapheif)
class CTable
{
public:
  template<typename F>
  CTable(int n, F f) : m_n(n), m_t(static_cast<size_t>(n) + 2)
  {
    for (int i = 0; i <= n; ++i)
      m_t[i] = static_cast<float>(f(static_cast<double>(i) / n));
    m_t[n + 1] = m_t[n];
  }
  float operator()(float v) const
  {
    const float x = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(m_n);
    const int i = static_cast<int>(x);
    return m_t[i] + (m_t[i + 1] - m_t[i]) * (x - static_cast<float>(i));
  }

private:
  int m_n;
  std::vector<float> m_t;
};

//! PQ of a light of 0 to 1 (of 10000 cd/m2) by a table on the bits of the float: its exponent (2^-24 to 2^0) and the
//! 10 high bits of its mantissa, the 13 low bits linear between them; below 2^-24, linear from PQ(0)
class CPqTable
{
public:
  CPqTable() : m_table(TABLE_SIZE)
  {
    for (uint32_t k = 0; k < TABLE_SIZE; ++k)
      m_table[k] = static_cast<float>(
          PqOetf(std::min(std::ldexp(1.0 + (k & 1023) / 1024.0, static_cast<int>(k >> 10) - 24), 1.0)));
    m_zero = static_cast<float>(PqOetf(0.0));
  }
  float operator()(float l) const
  {
    if (!(l >= MIN))
      return m_zero + (m_table[0] - m_zero) * (std::max(l, 0.0f) / MIN);
    l = std::min(l, 1.0f);
    uint32_t bits;
    std::memcpy(&bits, &l, sizeof(bits));
    const uint32_t k = (bits >> 13) - BASE;
    const float frac = static_cast<float>(bits & 0x1fff) * (1.0f / 8192);
    return m_table[k] + (m_table[k + 1] - m_table[k]) * frac;
  }

private:
  static constexpr float MIN = 0x1p-24f;
  static constexpr uint32_t BASE = (127 - 24) << 10;
  static constexpr uint32_t TABLE_SIZE = (24 << 10) + 2;
  std::vector<float> m_table;
  float m_zero;
};

//! A code of a plane of that depth made 0 to 1 (luma, or R'G'B' of IDENTITY) or centred on 0 (chroma), full range
//! (H.273: over 2^depth - 1) or limited (16 to 235, 16 to 240, times 2^(depth - 8))
inline float Normalize(double code, int depth, bool full, bool chroma)
{
  const double top = std::ldexp(1.0, depth) - 1.0, step = std::ldexp(1.0, depth - 8);
  if (full)
    return static_cast<float>(chroma ? (code - std::ldexp(1.0, depth - 1)) / top : code / top);
  return static_cast<float>(chroma ? (code - 128.0 * step) / (224.0 * step) : (code - 16.0 * step) / (219.0 * step));
}
} // namespace KODI::PICTURES::GAINMAPMATH
