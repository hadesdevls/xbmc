/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file HadesScopes.h
 * \brief The video analyser of Hades (videoplayer.hadesscopes): what it counts and how it draws it
 *
 * Everything here is plain arithmetic, with no GL and nothing of Kodi, so that the host tests can
 * run it with known pictures (tools/regress/kodi-host, stage scopes):
 * - the layout of the counters that a pass fills (one array of 32-bit words: an SSBO on the GPU);
 * - the curves of the signals (PQ, HLG, SDR at its mapped display gamma or BT.1886) and their primaries;
 * - Accumulate(): what the compute shader of HadesScopesGL.cpp does with every sample, written
 *   once more for the CPU, the reference that the tests hold the shader to;
 * - the numbers read from the counters (peak, percentiles, average, clipped parts), the history of a film;
 * - the pictures of the graphs (histogram, waveform, chromaticity, history, clip marks), drawn on
 *   the CPU into ARGB images that the dialog shows (GUIDialogHadesScopes);
 * - Cadence: when a pass may run, so that a frame of the video is never put at risk by it.
 *
 * A sample is a pixel of the picture as a 10-bit code per channel (0-1023) in the signal of the
 * picture (its transfer, its primaries, its range). Its luminance is the light of the three
 * channels (each through the curve, from a table of the 1024 codes), weighted by the primaries,
 * then coded again in the same curve: the histogram and the waveform of "Y" are in the scale of
 * the signal, and their lines in nits are where that light is.
 */

#include "utils/LimitedRange.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace HADES_SCOPES
{

// The counters of a pass: words of an array (std430 uint[] on the GPU)
constexpr int CODES = 1024; //!< 10-bit codes
constexpr int WAVE_COLUMNS = 256; //!< columns of the waveform, each the samples of k columns of the picture
constexpr int WAVE_LEVELS = 256; //!< levels of the waveform (a code / 4)
constexpr int WAVE_PLANES = 4; //!< luminance, R, G, B
constexpr int CIE_BINS = 128; //!< the CIE 1931 xy chart, CIE_BINS x CIE_BINS cells over x 0-0.8, y 0-0.9
constexpr double CIE_X_SPAN = 0.8;
constexpr double CIE_Y_SPAN = 0.9;
constexpr int CIE_EVERY = 8; //!< one sample in 8 goes to the chart ((x + 5 y) % 8 == 0)
constexpr int CLIP_COLUMNS = 128; //!< cells of the clip marks (two waveform columns wide)
constexpr int CLIP_ROWS = 72;
constexpr int MAX_DENSITY = 8; //!< columns of the picture per waveform column, at most
constexpr int GROUP_SIZE = 64; //!< invocations of a work group (one waveform column)

enum Word : uint32_t
{
  W_TOTAL = 0, //!< samples of the picture, without the black bars of a film: of every number and of the chart
  W_MAX_CODE = 1, //!< the greatest code of the brightest channel
  W_MIN_CODE_INV = 2, //!< 1023 less the smallest code of the brightest channel
  W_MAX_Y = 3, //!< the greatest code of the luminance
  W_CIE_TOTAL = 4, //!< samples that went to the chart
  W_HIGH_TOTAL = 5, //!< samples at the limit of the highlights
  W_LOW_TOTAL = 6, //!< samples at black
  W_GRID_TOTAL = 7, //!< samples of the waveform, which shows the bars too
  HEADER_WORDS = 16
};
constexpr uint32_t OFF_HIST_Y = HEADER_WORDS; //!< histogram of the luminance, CODES words
constexpr uint32_t OFF_HIST_MAX = OFF_HIST_Y + CODES; //!< histogram of the brightest channel
constexpr uint32_t OFF_WAVE = OFF_HIST_MAX + CODES; //!< [plane][column][level]
constexpr uint32_t OFF_CIE = OFF_WAVE + WAVE_PLANES * WAVE_COLUMNS * WAVE_LEVELS; //!< [y bin][x bin]
constexpr uint32_t OFF_CLIP_HIGH = OFF_CIE + CIE_BINS * CIE_BINS; //!< [row][column]
constexpr uint32_t OFF_CLIP_LOW = OFF_CLIP_HIGH + CLIP_COLUMNS * CLIP_ROWS;
constexpr uint32_t WORDS = OFF_CLIP_LOW + CLIP_COLUMNS * CLIP_ROWS;
constexpr size_t BYTES = WORDS * sizeof(uint32_t);

enum class Transfer
{
  SDR, //!< BT.1886 (gamma 2.4, black at 0) unless the picture was made for another gamma
  PQ, //!< SMPTE ST 2084
  HLG //!< ARIB STD-B67 / BT.2100, for a display of 1000 cd/m2
};

enum class Primaries
{
  BT709,
  BT601_625,
  BT601_525,
  P3D65,
  BT2020
};

enum class Matrix
{
  BT709,
  BT601,
  BT2020 //!< non-constant luminance
};

//! What a picture's codes mean
struct Signal
{
  Transfer transfer = Transfer::SDR;
  Primaries primaries = Primaries::BT709;
  bool limited = false; //!< codes 64-940 (black to white); else 0-1023
  int limitedBits = 10; //!< ... of an output of these bits: 16-235 of 255 at 8 (LimitedRange.h)
  double sdrWhite = 100.0; //!< cd/m2 of SDR white, for its nits
  double sdrGamma = 2.4;

  //! A conversion has a known target. An ordinary SDR video keeps the reference scale.
  void SetSdrTarget(float white, float gamma)
  {
    if (transfer != Transfer::SDR || !std::isfinite(white) || !std::isfinite(gamma) ||
        white <= 0.0f || gamma <= 0.0f)
      return;
    // The bridge selects 1.8 through 2.8 in 0.2 steps. Keep exactly the same double as
    // the reference 2.4, including after changing to or from a custom target.
    const double power = std::round(static_cast<double>(gamma) * 10.0) / 10.0;
    if (power <= 0.0)
      return;
    sdrWhite = white;
    sdrGamma = power;
  }

  bool operator==(const Signal& o) const
  {
    // (the bits count in a limited range only: the scale of a full one is the same at any depth)
    return transfer == o.transfer && primaries == o.primaries && limited == o.limited &&
           (!limited || limitedBits == o.limitedBits) &&
           sdrWhite == o.sdrWhite && sdrGamma == o.sdrGamma;
  }
  bool operator!=(const Signal& o) const { return !(*this == o); }
  bool Hdr() const { return transfer != Transfer::SDR; }
};

using Mat3 = std::array<double, 9>; //!< row-major

namespace CURVES
{
constexpr double PQ_M1 = 2610.0 / 16384.0;
constexpr double PQ_M2 = 2523.0 / 4096.0 * 128.0;
constexpr double PQ_C1 = 3424.0 / 4096.0;
constexpr double PQ_C2 = 2413.0 / 4096.0 * 32.0;
constexpr double PQ_C3 = 2392.0 / 4096.0 * 32.0;
constexpr double HLG_A = 0.17883277;
constexpr double HLG_B = 0.28466892; // 1 - 4a
constexpr double HLG_C = 0.55991073; // 0.5 - a ln(4a)
constexpr double HLG_WHITE = 1000.0; //!< the display that HLG is measured for, cd/m2
constexpr double HLG_GAMMA = 1.2; //!< its system gamma (BT.2100)
} // namespace CURVES

//! SMPTE ST 2084: a signal (0-1) to cd/m2
inline double PqToNits(double v)
{
  using namespace CURVES;
  v = std::clamp(v, 0.0, 1.0);
  const double p = std::pow(v, 1.0 / PQ_M2);
  return 10000.0 * std::pow(std::max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}

//! ... and back
inline double NitsToPq(double nits)
{
  using namespace CURVES;
  const double y = std::pow(std::clamp(nits / 10000.0, 0.0, 1.0), PQ_M1);
  return std::pow((PQ_C1 + PQ_C2 * y) / (1.0 + PQ_C3 * y), PQ_M2);
}

//! BT.2100 HLG: a signal (0-1) to the light of the scene (0-1)
inline double HlgToScene(double v)
{
  using namespace CURVES;
  v = std::clamp(v, 0.0, 1.0);
  return v <= 0.5 ? v * v / 3.0 : (std::exp((v - HLG_C) / HLG_A) + HLG_B) / 12.0;
}

//! ... and back (the OETF)
inline double SceneToHlg(double e)
{
  using namespace CURVES;
  e = std::clamp(e, 0.0, 1.0);
  return e <= 1.0 / 12.0 ? std::sqrt(3.0 * e) : HLG_A * std::log(12.0 * e - HLG_B) + HLG_C;
}

//! Black of a limited range, and from there to white, in codes of 0-1023 (64 and 876 at 10 bits)
inline std::pair<double, double> LimitedCodes(const Signal& s)
{
  const int step = 1 << (KODI::UTILS::LIMITED_RANGE::CodeBits(s.limitedBits) - 8);
  const double top = 256.0 * step - 1.0;
  return {16.0 * step * 1023.0 / top, 219.0 * step * 1023.0 / top};
}

//! The value of a code in the signal, 0 at black and 1 at white (beyond them outside 0-1)
inline double NormOfCode(const Signal& s, double code)
{
  if (!s.limited)
    return code / 1023.0;
  const auto [black, span] = LimitedCodes(s);
  return (code - black) / span;
}

//! The code of a value, rounded and kept to 0-1023
inline int CodeOfNorm(const Signal& s, double v)
{
  const auto [black, span] = s.limited ? LimitedCodes(s) : std::pair{0.0, 1023.0};
  const double code = black + span * v;
  return static_cast<int>(std::clamp(std::floor(code + 0.5), 0.0, 1023.0));
}

/*!
 * \brief The light of a value in the units of the table: cd/m2 for PQ, the light of the scene
 *        (0-1) for HLG, the light relative to white (0-1) for SDR
 */
inline double LinearOfNorm(const Signal& s, double v)
{
  v = std::clamp(v, 0.0, 1.0);
  switch (s.transfer)
  {
    case Transfer::PQ:
      return PqToNits(v);
    case Transfer::HLG:
      return HlgToScene(v);
    default:
      return std::pow(v, s.sdrGamma);
  }
}

//! The value (0-1) whose light this is
inline double NormOfLinear(const Signal& s, double linear)
{
  switch (s.transfer)
  {
    case Transfer::PQ:
      return NitsToPq(linear);
    case Transfer::HLG:
      return SceneToHlg(linear);
    default:
      return std::pow(std::clamp(linear, 0.0, 1.0), 1.0 / s.sdrGamma);
  }
}

//! cd/m2 of a luminance in the units of the table (HLG: through the OOTF of a 1000 cd/m2 display)
inline double NitsOfLinear(const Signal& s, double linear)
{
  switch (s.transfer)
  {
    case Transfer::PQ:
      return linear;
    case Transfer::HLG:
      return CURVES::HLG_WHITE * std::pow(std::max(linear, 0.0), CURVES::HLG_GAMMA);
    default:
      return s.sdrWhite * std::max(linear, 0.0);
  }
}

//! ... and back
inline double LinearOfNits(const Signal& s, double nits)
{
  switch (s.transfer)
  {
    case Transfer::PQ:
      return nits;
    case Transfer::HLG:
      return std::pow(std::max(nits, 0.0) / CURVES::HLG_WHITE, 1.0 / CURVES::HLG_GAMMA);
    default:
      return std::max(nits, 0.0) / s.sdrWhite;
  }
}

//! cd/m2 of a code (of a grey of that code: for HLG the OOTF depends on the three channels)
inline double NitsOfCode(const Signal& s, int code)
{
  return NitsOfLinear(s, LinearOfNorm(s, NormOfCode(s, code)));
}

//! The code of a light in cd/m2 (of a grey)
inline int CodeOfNits(const Signal& s, double nits)
{
  return CodeOfNorm(s, NormOfLinear(s, LinearOfNits(s, nits)));
}

//! IRE of a code: 0 at black, 100 at white
inline double IreOfCode(const Signal& s, int code)
{
  return 100.0 * NormOfCode(s, code);
}

//! The light of each of the 1024 codes, in the units of the table (what the shader reads)
using Table = std::array<float, CODES>;
inline Table TableOf(const Signal& s)
{
  Table t{};
  for (int c = 0; c < CODES; ++c)
    t[c] = static_cast<float>(LinearOfNorm(s, NormOfCode(s, c)));
  return t;
}

/*!
 * \brief The code of a light, from black's code to white's (first to last): the greatest code whose
 *        light is at most it, or the next one where that is nearer (a grey of a code comes back as
 *        that code, whatever rounding its sum took; one below black as black, above white as white).
 *        The shader does the same steps (HadesScopesGL.cpp, codeOf()).
 */
inline int CodeOfLinear(const Table& t, float y, int first = 0, int last = CODES - 1)
{
  int lo = first;
  int hi = last;
  while (lo < hi)
  {
    const int mid = (lo + hi + 1) >> 1;
    if (t[mid] <= y)
      lo = mid;
    else
      hi = mid - 1;
  }
  if (lo < last && t[lo + 1] - y < y - t[lo])
    ++lo;
  return lo;
}

//! The chromaticities (x, y) of red, green, blue, and white (D65 for all of these)
inline std::array<double, 8> ChromaticitiesOf(Primaries p)
{
  switch (p)
  {
    case Primaries::BT601_625:
      return {0.640, 0.330, 0.290, 0.600, 0.150, 0.060, 0.3127, 0.3290};
    case Primaries::BT601_525:
      return {0.630, 0.340, 0.310, 0.595, 0.155, 0.070, 0.3127, 0.3290};
    case Primaries::P3D65:
      return {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
    case Primaries::BT2020:
      return {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
    default:
      return {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
  }
}

inline bool Invert(const Mat3& m, Mat3& out)
{
  const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7],
               i = m[8];
  const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (std::abs(det) < 1e-12)
    return false;
  out = {(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det,
         (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det,
         (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det};
  return true;
}

//! Linear RGB of these primaries to CIE 1931 XYZ (Y of white = 1)
inline Mat3 RgbToXyz(Primaries p)
{
  const auto c = ChromaticitiesOf(p);
  const auto column = [](double x, double y) { return std::array<double, 3>{x / y, 1.0, (1.0 - x - y) / y}; };
  const auto r = column(c[0], c[1]);
  const auto g = column(c[2], c[3]);
  const auto b = column(c[4], c[5]);
  const auto w = column(c[6], c[7]);
  const Mat3 m{r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]};
  Mat3 inv{};
  Invert(m, inv);
  const double sr = inv[0] * w[0] + inv[1] * w[1] + inv[2] * w[2];
  const double sg = inv[3] * w[0] + inv[4] * w[1] + inv[5] * w[2];
  const double sb = inv[6] * w[0] + inv[7] * w[1] + inv[8] * w[2];
  return {m[0] * sr, m[1] * sg, m[2] * sb, m[3] * sr, m[4] * sg, m[5] * sb,
          m[6] * sr, m[7] * sg, m[8] * sb};
}

//! The weights of R, G and B in the luminance (the Y row of RgbToXyz())
inline std::array<float, 3> LuminanceWeights(Primaries p)
{
  const Mat3 m = RgbToXyz(p);
  return {static_cast<float>(m[3]), static_cast<float>(m[4]), static_cast<float>(m[5])};
}

//! Y'CbCr (Y' 0-1, Cb and Cr -0.5-0.5) to R'G'B'
inline Mat3 YcbcrToRgb(Matrix m)
{
  double kr = 0.2126, kb = 0.0722;
  if (m == Matrix::BT601)
  {
    kr = 0.299;
    kb = 0.114;
  }
  else if (m == Matrix::BT2020)
  {
    kr = 0.2627;
    kb = 0.0593;
  }
  const double kg = 1.0 - kr - kb;
  return {1.0, 0.0, 2.0 * (1.0 - kr), 1.0, -2.0 * kb * (1.0 - kb) / kg, -2.0 * kr * (1.0 - kr) / kg,
          1.0, 2.0 * (1.0 - kb), 0.0};
}

//! The Y'CbCr of an input picture
struct YcbcrFormat
{
  int depth = 8; //!< bits of a sample
  bool fullRange = false;
  Matrix matrix = Matrix::BT709;
};

//! Y' and C from their codes: (code - offset) x scale, for Y' then for C
inline std::array<float, 4> RangeOf(const YcbcrFormat& f)
{
  const double unit = std::ldexp(1.0, f.depth - 8);
  const double top = std::ldexp(1.0, f.depth) - 1.0;
  if (f.fullRange)
    return {0.0f, static_cast<float>(1.0 / top), static_cast<float>(std::ldexp(1.0, f.depth - 1)),
            static_cast<float>(1.0 / top)};
  return {static_cast<float>(16.0 * unit), static_cast<float>(1.0 / (219.0 * unit)),
          static_cast<float>(128.0 * unit), static_cast<float>(1.0 / (224.0 * unit))};
}

/*!
 * \brief The R'G'B' codes (0-1023, full range) of a sample of Y'CbCr, as the shader makes them
 *        (HadesScopesGL.cpp, sampleAt())
 */
inline std::array<int, 3> RgbCodesOfYcbcr(const YcbcrFormat& f, uint32_t y, uint32_t cb, uint32_t cr)
{
  const auto range = RangeOf(f);
  const Mat3 m = YcbcrToRgb(f.matrix);
  const float ys = (static_cast<float>(y) - range[0]) * range[1];
  const float cbs = (static_cast<float>(cb) - range[2]) * range[3];
  const float crs = (static_cast<float>(cr) - range[2]) * range[3];
  std::array<int, 3> out{};
  for (int i = 0; i < 3; ++i)
  {
    const float v = static_cast<float>(m[i * 3]) * ys + static_cast<float>(m[i * 3 + 1]) * cbs +
                    static_cast<float>(m[i * 3 + 2]) * crs;
    out[i] = static_cast<int>(std::floor(std::clamp(v, 0.0f, 1.0f) * 1023.0f + 0.5f));
  }
  return out;
}

//! What a pass counts with: of the signal, and of the grid of samples
struct Params
{
  int width = 0; //!< the samples of a row: WAVE_COLUMNS x density
  int height = 0;
  int density = 1; //!< columns of samples per waveform column
  Table table{};
  std::array<float, 3> weights{};
  std::array<float, 9> toXyz{};
  float chartMin = 0.0f; //!< the least luminance (units of the table) that goes to the chart
  int highCode = 1023; //!< a sample whose brightest channel is at this code or above is at the limit
  int lowCode = 0; //!< ... and one at this code or below is black
  int clipFirst = 0, clipEnd = 1; //!< rows of the picture, between its black bars, first inclusive, end exclusive
  int black = 0; //!< the codes of black and white: the luminance is coded between them
  int white = 1023;
};

/*!
 * \brief The parameters of a pass over a picture of this signal
 * \param density columns of samples per waveform column (1 to MAX_DENSITY)
 * \param height rows of samples
 * \param limitNits the brightest the output gives (a display's peak for PQ); 0: the top of the
 *        signal
 */
inline Params ParamsOf(const Signal& s, int density, int height, double limitNits)
{
  Params p;
  p.density = std::clamp(density, 1, MAX_DENSITY);
  p.width = WAVE_COLUMNS * p.density;
  p.height = std::max(height, 1);
  p.clipEnd = p.height;
  p.table = TableOf(s);
  p.weights = LuminanceWeights(s.primaries);
  const Mat3 m = RgbToXyz(s.primaries);
  for (int i = 0; i < 9; ++i)
    p.toXyz[i] = static_cast<float>(m[i]);
  p.chartMin = static_cast<float>(LinearOfNits(s, 0.1));
  p.black = p.lowCode = CodeOfNorm(s, 0.0);
  p.white = p.highCode = CodeOfNorm(s, 1.0);
  if (s.transfer == Transfer::PQ && limitNits > 0.0 && limitNits < 10000.0)
    p.highCode = std::min(p.highCode, CodeOfNits(s, limitNits));
  return p;
}

//! The waveform column, the chart and the clip cell of a sample (as the shader has them)
inline int ColumnOf(const Params& p, int x)
{
  return x / p.density;
}
inline bool ToChart(int x, int y)
{
  return ((x + 5 * y) & (CIE_EVERY - 1)) == 0;
}
inline int ClipRowOf(const Params& p, int y)
{
  return (y - p.clipFirst) * CLIP_ROWS / (p.clipEnd - p.clipFirst);
}

/*!
 * \brief One sample counted: what the compute shader does for each, the reference it is held to
 * \param x, y its place in the grid (row 0 at the top)
 * \param r, g, b its codes (0-1023)
 */
inline void AccumulateSample(uint32_t* acc, const Params& p, int x, int y, int r, int g, int b)
{
  const float lr = p.table[r];
  const float lg = p.table[g];
  const float lb = p.table[b];
  const float lum = p.weights[0] * lr + p.weights[1] * lg + p.weights[2] * lb;
  const int yc = CodeOfLinear(p.table, lum, p.black, p.white);
  const int mc = std::max(r, std::max(g, b));
  const int column = ColumnOf(p, x);
  acc[W_GRID_TOTAL]++;
  const uint32_t wave = OFF_WAVE + static_cast<uint32_t>(column) * WAVE_LEVELS;
  acc[wave + 0 * WAVE_COLUMNS * WAVE_LEVELS + (yc >> 2)]++;
  acc[wave + 1 * WAVE_COLUMNS * WAVE_LEVELS + (r >> 2)]++;
  acc[wave + 2 * WAVE_COLUMNS * WAVE_LEVELS + (g >> 2)]++;
  acc[wave + 3 * WAVE_COLUMNS * WAVE_LEVELS + (b >> 2)]++;
  // the bars are no part of the film: only the waveform, which shows where they are, has them
  if (y < p.clipFirst || y >= p.clipEnd)
    return;
  acc[W_TOTAL]++;
  acc[W_MAX_CODE] = std::max<uint32_t>(acc[W_MAX_CODE], static_cast<uint32_t>(mc));
  acc[W_MIN_CODE_INV] = std::max<uint32_t>(acc[W_MIN_CODE_INV], static_cast<uint32_t>(1023 - mc));
  acc[W_MAX_Y] = std::max<uint32_t>(acc[W_MAX_Y], static_cast<uint32_t>(yc));
  acc[OFF_HIST_Y + yc]++;
  acc[OFF_HIST_MAX + mc]++;
  if (ToChart(x, y) && lum > p.chartMin)
  {
    const float cx = p.toXyz[0] * lr + p.toXyz[1] * lg + p.toXyz[2] * lb;
    const float cy = p.toXyz[3] * lr + p.toXyz[4] * lg + p.toXyz[5] * lb;
    const float cz = p.toXyz[6] * lr + p.toXyz[7] * lg + p.toXyz[8] * lb;
    const float sum = cx + cy + cz;
    if (sum > 0.0f)
    {
      const int bx = std::clamp(static_cast<int>(cx / sum * static_cast<float>(CIE_BINS / CIE_X_SPAN)), 0, CIE_BINS - 1);
      const int by = std::clamp(static_cast<int>(cy / sum * static_cast<float>(CIE_BINS / CIE_Y_SPAN)), 0, CIE_BINS - 1);
      acc[OFF_CIE + by * CIE_BINS + bx]++;
      acc[W_CIE_TOTAL]++;
    }
  }
  const int cell = ClipRowOf(p, y) * CLIP_COLUMNS + (column >> 1);
  if (mc >= p.highCode)
  {
    acc[OFF_CLIP_HIGH + cell]++;
    acc[W_HIGH_TOTAL]++;
  }
  if (mc <= p.lowCode)
  {
    acc[OFF_CLIP_LOW + cell]++;
    acc[W_LOW_TOTAL]++;
  }
}

/*!
 * \brief A whole grid counted (the reference)
 * \param rgb three codes per sample, the rows from the top, p.width x p.height samples
 */
inline void Accumulate(uint32_t* acc, const Params& p, const uint16_t* rgb)
{
  for (int y = 0; y < p.height; ++y)
    for (int x = 0; x < p.width; ++x)
    {
      const uint16_t* s = rgb + (static_cast<size_t>(y) * p.width + x) * 3;
      AccumulateSample(acc, p, x, y, s[0], s[1], s[2]);
    }
}

//! The numbers of a pass
struct Stats
{
  bool valid = false;
  uint32_t samples = 0;
  int maxCode = 0; //!< of the brightest channel
  int minCode = 0;
  int maxLumaCode = 0;
  double peakNits = 0.0; //!< the brightest channel's greatest code, as a grey
  //! MaxRGB, nearest ranks from the same histogram as the peak. cd/m² for HDR, IRE for SDR.
  double p95 = 0.0;
  double p99 = 0.0;
  double peak999Nits = 0.0; //!< ... where 99.9 % of the samples are at or below
  double averageNits = 0.0; //!< the mean of the brightest channel, as a grey (as MaxFALL is)
  double peakIre = 0.0; //!< SDR: the brightest channel's greatest code in IRE
  double averageIre = 0.0;
  double highPercent = 0.0; //!< samples at the limit of the highlights
  double lowPercent = 0.0; //!< samples at black
};

inline Stats StatsOf(const uint32_t* acc, const Signal& s)
{
  Stats st;
  st.samples = acc[W_TOTAL];
  if (st.samples == 0)
    return st;
  st.maxCode = static_cast<int>(acc[W_MAX_CODE]);
  st.minCode = 1023 - static_cast<int>(acc[W_MIN_CODE_INV]);
  st.maxLumaCode = static_cast<int>(acc[W_MAX_Y]);
  st.peakNits = NitsOfCode(s, st.maxCode);
  st.peakIre = IreOfCode(s, st.maxCode);
  double sumNits = 0.0;
  double sumIre = 0.0;
  uint64_t seen = 0;
  const uint64_t at95 = (static_cast<uint64_t>(st.samples) * 95 + 99) / 100;
  const uint64_t at99 = (static_cast<uint64_t>(st.samples) * 99 + 99) / 100;
  const uint64_t at999 = (static_cast<uint64_t>(st.samples) * 999 + 999) / 1000;
  for (int c = 0; c < CODES; ++c)
  {
    const uint32_t n = acc[OFF_HIST_MAX + c];
    if (!n)
      continue;
    const double nits = NitsOfCode(s, c);
    const double ire = IreOfCode(s, c);
    sumNits += nits * n;
    sumIre += ire * n;
    const uint64_t first = seen + 1;
    seen += n;
    if (first <= at95 && seen >= at95)
      st.p95 = s.Hdr() ? nits : ire;
    if (first <= at99 && seen >= at99)
      st.p99 = s.Hdr() ? nits : ire;
    if (first <= at999 && seen >= at999)
      st.peak999Nits = nits;
  }
  if (seen != st.samples)
    return {};
  st.valid = true;
  st.averageNits = sumNits / st.samples;
  st.averageIre = sumIre / st.samples;
  st.highPercent = 100.0 * acc[W_HIGH_TOTAL] / st.samples;
  st.lowPercent = 100.0 * acc[W_LOW_TOTAL] / st.samples;
  return st;
}

//! The last HISTORY sampled pictures. Repeated passes over a held picture update its point.
struct HistoryPoint
{
  float outPeak = 0.0f; //!< cd/m2
  float outAverage = 0.0f;
  float inPeak = -1.0f; //!< -1: no input measured
  float inAverage = -1.0f;
  double second = -1.0; //!< whole second of video, or -1 when there is no timestamp
};
constexpr int HISTORY = 240;
class History
{
public:
  void Add(const HistoryPoint& p, bool replace = false)
  {
    if (replace && m_count > 0)
    {
      m_points[(m_next + HISTORY - 1) % HISTORY] = p;
      return;
    }
    m_points[m_next] = p;
    m_next = (m_next + 1) % HISTORY;
    m_count = std::min(m_count + 1, HISTORY);
  }
  void Clear()
  {
    m_next = 0;
    m_count = 0;
  }
  int Count() const { return m_count; }
  //! i from 0, the oldest
  const HistoryPoint& At(int i) const { return m_points[(m_next - m_count + i + HISTORY) % HISTORY]; }

private:
  std::array<HistoryPoint, HISTORY> m_points{};
  int m_next = 0;
  int m_count = 0;
};

/*!
 * \brief When a pass runs (all times in microseconds of a steady clock)
 *
 * While the analyser is open, Frame() is asked on every frame drawn, after the video: a pass is
 * started only where it says NONE. A frame that came late (more than 1.5 refresh periods after
 * the one before) holds every pass off for a second, and the time between passes doubles (to 2 s
 * at most); after 10 s without a late frame or a costly pass it is back to a quarter of a second.
 * Cost() takes the measured time of a pass (GPU and render thread): above a tenth of a refresh
 * period the pass gets lighter (fewer samples: the density halves), and when it is as light as it
 * gets, rarer; below 3 % it gets denser again. Late frames that keep following passes at the
 * lightest, rarest passes stop them: Stopped(), and the dialog says why. Late frames that hold every
 * pass off for more than a second, one after the other (Late()), the dialog says too: what it shows is
 * from before them. In pause no frame comes late: a pass a second runs also where they were stopped.
 */
class Cadence
{
public:
  enum class Skip
  {
    NONE, //!< measure on this frame
    WAIT, //!< not yet time
    LATE, //!< a frame came late a moment ago
    BUSY, //!< the passes before have not come back
    NOT_READY, //!< the programs are being made
    STOPPED //!< measuring would cost frames on this GPU
  };
  static constexpr int64_t BASE_US = 250000;
  static constexpr int64_t PAUSED_US = 1000000;
  static constexpr int64_t MAX_US = 2000000;
  static constexpr int64_t COOL_US = 1000000;
  static constexpr int64_t CLEAN_US = 10000000;
  static constexpr int64_t LATE_SAID_US = 1000000; //!< passes held off by late frames this long: Late()
  static constexpr double COSTLY = 0.10; //!< of a refresh period, that a pass should not take
  static constexpr int LATE_AFTER_PASS_FRAMES = 3; //!< a late frame this soon after a pass is its
  static constexpr int STOP_AFTER = 3; //!< late frames after the lightest, rarest passes that stop it

  explicit Cadence(int maxDensity = MAX_DENSITY) { SetMaxDensity(maxDensity); }

  void SetMaxDensity(int maxDensity)
  {
    m_maxDensity = std::clamp(maxDensity, 1, MAX_DENSITY);
    m_density = std::min(m_density, m_maxDensity);
  }

  Skip Frame(int64_t now, double periodUs, bool paused, bool busy, bool ready)
  {
    m_frames++;
    // (in pause no frame of the video can come late: a GPU that has no time while it plays has it then)
    if (!paused && m_lastFrame >= 0 && periodUs > 0.0 &&
        static_cast<double>(now - m_lastFrame) > 1.5 * periodUs)
    {
      m_lates++;
      m_lateAt = now;
      if (m_framesSincePass >= 0 && m_framesSincePass < LATE_AFTER_PASS_FRAMES)
      {
        m_latesAfterPass++;
        if (m_density == 1 && m_interval >= MAX_US && m_latesAfterPass >= STOP_AFTER)
          m_stopped = true;
      }
      Lighter(now);
    }
    m_lastFrame = paused ? -1 : now;
    if (m_framesSincePass >= 0)
      m_framesSincePass++;
    if (m_stopped && !paused)
      return Count(Skip::STOPPED, now);
    if (m_backedOffAt >= 0 && now - m_backedOffAt >= CLEAN_US)
    {
      m_interval = BASE_US;
      m_backedOffAt = -1;
      m_latesAfterPass = 0;
    }
    if (!ready)
      return Count(Skip::NOT_READY, now);
    if (!paused && m_lateAt >= 0 && now - m_lateAt < COOL_US)
      return Count(Skip::LATE, now);
    const int64_t interval = paused ? PAUSED_US : std::max(m_interval, BASE_US);
    if (m_lastPass >= 0 && now - m_lastPass < interval)
      return Count(Skip::WAIT, now);
    if (busy)
      return Count(Skip::BUSY, now);
    m_lateSince = -1;
    m_lastPass = now;
    m_framesSincePass = 0;
    m_passes++;
    return Skip::NONE;
  }

  //! The time a pass took, once known
  void Cost(int64_t now, double gpuUs, double cpuUs, double periodUs)
  {
    if (periodUs <= 0.0)
      return;
    const double cost = gpuUs + cpuUs;
    if (cost > COSTLY * periodUs)
    {
      m_costly++;
      Lighter(now);
    }
    else if (cost < 0.03 * periodUs && m_density < m_maxDensity && m_backedOffAt < 0)
      m_density = std::min(m_density * 2, m_maxDensity);
  }

  int Density() const { return m_density; }
  int64_t Interval() const { return m_interval; }
  bool Stopped() const { return m_stopped; }
  uint64_t Passes() const { return m_passes; }
  uint64_t Frames() const { return m_frames; }
  uint64_t Lates() const { return m_lates; }
  uint64_t Costly() const { return m_costly; }
  uint64_t Skipped(Skip why) const { return m_skipped[static_cast<int>(why)]; }
  //! Whether late frames held off every pass from more than LATE_SAID_US before \p now (the time of
  //! the last frame asked) to it
  bool Late(int64_t now) const { return m_lateSince >= 0 && now - m_lateSince > LATE_SAID_US; }

private:
  Skip Count(Skip why, int64_t now)
  {
    m_skipped[static_cast<int>(why)]++;
    // (the first of the frames held off by late frames, one after the other)
    if (why != Skip::LATE)
      m_lateSince = -1;
    else if (m_lateSince < 0)
      m_lateSince = now;
    return why;
  }
  void Lighter(int64_t now)
  {
    if (m_density > 1)
      m_density /= 2;
    else
      m_interval = std::min(m_interval * 2, MAX_US);
    m_backedOffAt = now;
  }

  int m_maxDensity = MAX_DENSITY;
  int m_density = MAX_DENSITY;
  int64_t m_interval = BASE_US;
  int64_t m_lastFrame = -1;
  int64_t m_lastPass = -1;
  int64_t m_lateAt = -1;
  int64_t m_lateSince = -1;
  int64_t m_backedOffAt = -1;
  int m_framesSincePass = -1;
  int m_latesAfterPass = 0;
  bool m_stopped = false;
  uint64_t m_passes = 0;
  uint64_t m_frames = 0;
  uint64_t m_lates = 0;
  uint64_t m_costly = 0;
  std::array<uint64_t, 6> m_skipped{};
};

// The pictures of the graphs

//! An ARGB picture (0xAARRGGBB per pixel, rows from the top: XB_FMT_A8R8G8B8)
struct Image
{
  int width = 0;
  int height = 0;
  std::vector<uint32_t> pixels;
  void Reset(int w, int h, uint32_t color = 0)
  {
    width = w;
    height = h;
    pixels.assign(static_cast<size_t>(w) * h, color);
  }
  void Put(int x, int y, uint32_t color)
  {
    if (x >= 0 && y >= 0 && x < width && y < height)
      pixels[static_cast<size_t>(y) * width + x] = color;
  }
  uint32_t Get(int x, int y) const
  {
    return x >= 0 && y >= 0 && x < width && y < height ? pixels[static_cast<size_t>(y) * width + x] : 0;
  }
};

namespace DRAW
{
constexpr uint32_t GRID = 0x60FFFFFF;
constexpr uint32_t LABEL = 0xC0FFFFFF;
constexpr uint32_t PEAK = 0xFF40E0FF; //!< the peak
constexpr uint32_t LIMIT = 0xFFFF4040; //!< the output limit
constexpr uint32_t LUMA = 0xFFFFD040;
constexpr uint32_t FILL = 0xE0B8B8B8;
constexpr uint32_t INPUT = 0xA0808080;
constexpr uint32_t GAMUT_709 = 0xFFFFFFFF; //!< the triangle of BT.709
constexpr uint32_t GAMUT_P3 = 0xFFFFE040; //!< the triangle of P3-D65
constexpr uint32_t GAMUT_2020 = 0xFF40E0FF; //!< the triangle of BT.2020
constexpr uint32_t AVERAGE = 0xFFFFFFFF; //!< the output's average over time (its peak: LUMA)
constexpr uint32_t IN_PEAK = 0xC0A0A0A0; //!< the input's peak over time
constexpr uint32_t IN_AVERAGE = 0xC0606060; //!< the input's average over time

inline uint32_t Argb(double a, double r, double g, double b)
{
  const auto c = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5); };
  return c(a) << 24 | c(r) << 16 | c(g) << 8 | c(b);
}

inline void Line(Image& img, int x0, int y0, int x1, int y1, uint32_t color)
{
  const int dx = std::abs(x1 - x0);
  const int dy = -std::abs(y1 - y0);
  const int sx = x0 < x1 ? 1 : -1;
  const int sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  while (true)
  {
    img.Put(x0, y0, color);
    if (x0 == x1 && y0 == y1)
      break;
    const int e2 = 2 * err;
    if (e2 >= dy)
    {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx)
    {
      err += dx;
      y0 += sy;
    }
  }
}

//! Digits and a point, 5 x 7 (the rows from the top, the bits from the left)
inline const uint8_t* Glyph(char c)
{
  static const uint8_t DIGITS[10][7] = {
      {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
      {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
      {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
      {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
      {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
  static const uint8_t POINT[7] = {0, 0, 0, 0, 0, 0x0C, 0x0C};
  if (c >= '0' && c <= '9')
    return DIGITS[c - '0'];
  if (c == '.')
    return POINT;
  return nullptr;
}

//! A number at (x, y) (its top left), each dot scale x scale pixels
inline void Text(Image& img, int x, int y, const std::string& text, uint32_t color, int scale = 1)
{
  for (char c : text)
  {
    const uint8_t* g = Glyph(c);
    if (g)
      for (int row = 0; row < 7; ++row)
        for (int col = 0; col < 5; ++col)
          if (g[row] & (0x10 >> col))
            for (int dy = 0; dy < scale; ++dy)
              for (int dx = 0; dx < scale; ++dx)
                img.Put(x + col * scale + dx, y + row * scale + dy, color);
    x += 6 * scale;
  }
}

inline int TextWidth(const std::string& text, int scale = 1)
{
  return static_cast<int>(text.size()) * 6 * scale - scale;
}
} // namespace DRAW

//! The marks of a scale: codes and their numbers (cd/m2 for HDR, IRE for SDR)
struct Mark
{
  int code;
  std::string text;
};

inline std::vector<Mark> MarksOf(const Signal& s)
{
  std::vector<Mark> marks;
  if (s.transfer == Transfer::SDR)
  {
    for (int ire : {0, 25, 50, 75, 100})
      marks.push_back({CodeOfNorm(s, ire / 100.0), std::to_string(ire)});
    return marks;
  }
  std::vector<int> nits{1, 10, 100, 203, 1000};
  if (s.transfer == Transfer::PQ)
    nits.push_back(4000);
  for (int n : nits)
    marks.push_back({CodeOfNits(s, n), std::to_string(n)});
  return marks;
}

/*!
 * \brief A histogram into rows top to top + height of an image: the brightest channel filled, the
 *        luminance as a line, the scale of the signal across (256 columns of 4 codes), counts on a
 *        logarithmic height, the peak and the limit as lines
 */
inline void DrawHistogram(Image& img,
                          int top,
                          int height,
                          const uint32_t* acc,
                          const Signal& s,
                          int peakCode,
                          int limitCode)
{
  constexpr int BINS = 256;
  std::array<double, BINS> fill{};
  std::array<double, BINS> luma{};
  double most = 1.0;
  for (int b = 0; b < BINS; ++b)
  {
    for (int c = b * 4; c < b * 4 + 4; ++c)
    {
      fill[b] += acc[OFF_HIST_MAX + c];
      luma[b] += acc[OFF_HIST_Y + c];
    }
    most = std::max({most, fill[b], luma[b]});
  }
  const double scale = std::log1p(most);
  const auto xOf = [&](double code) { return static_cast<int>(code * img.width / 1024.0); };
  const auto hOf = [&](double n) { return static_cast<int>(std::log1p(n) / scale * (height - 2)); };
  for (const Mark& m : MarksOf(s))
  {
    const int x = xOf(m.code);
    for (int y = top; y < top + height; y += 2)
      img.Put(x, y, DRAW::GRID);
    DRAW::Text(img, std::min(x + 2, img.width - DRAW::TextWidth(m.text)), top + 1, m.text, DRAW::LABEL);
  }
  int lastY = -1;
  for (int x = 0; x < img.width; ++x)
  {
    const int b = std::min(BINS - 1, x * BINS / img.width);
    const int h = hOf(fill[b]);
    for (int y = 0; y < h; ++y)
      img.Put(x, top + height - 1 - y, DRAW::FILL);
    const int ly = top + height - 1 - hOf(luma[b]);
    if (luma[b] > 0)
      DRAW::Line(img, x, lastY >= 0 ? lastY : ly, x, ly, DRAW::LUMA);
    lastY = luma[b] > 0 ? ly : -1;
  }
  if (limitCode >= 0 && limitCode < 1023)
    DRAW::Line(img, xOf(limitCode + 0.5), top, xOf(limitCode + 0.5), top + height - 1, DRAW::LIMIT);
  if (peakCode >= 0)
    DRAW::Line(img, xOf(peakCode + 0.5), top, xOf(peakCode + 0.5), top + height - 1, DRAW::PEAK);
}

enum class WaveMode
{
  LUMA,
  RGB,
  PARADE
};

/*!
 * \brief The waveform: a column of the picture across, its codes up; the brightness of a dot by
 *        how many of the column's samples are there
 * \param samplesPerColumn the samples of a waveform column (density x rows)
 */
inline void DrawWaveform(Image& img, const uint32_t* acc, WaveMode mode, int samplesPerColumn, const Signal& s)
{
  const double gain = 96.0 / std::max(samplesPerColumn, 1);
  const auto level = [&](int plane, int column, int lev)
  {
    const uint32_t n = acc[OFF_WAVE + (static_cast<uint32_t>(plane) * WAVE_COLUMNS + column) * WAVE_LEVELS + lev];
    return n ? 1.0 - std::exp(-gain * n) : 0.0;
  };
  for (int y = 0; y < img.height; ++y)
  {
    const int lev = std::clamp((img.height - 1 - y) * WAVE_LEVELS / img.height, 0, WAVE_LEVELS - 1);
    for (int x = 0; x < img.width; ++x)
    {
      double r = 0.0, g = 0.0, b = 0.0;
      if (mode == WaveMode::PARADE)
      {
        const int third = img.width / 3;
        const int part = std::min(2, x / std::max(third, 1));
        const int column = std::clamp((x - part * third) * WAVE_COLUMNS / std::max(third, 1), 0, WAVE_COLUMNS - 1);
        const double v = level(1 + part, column, lev);
        (part == 0 ? r : part == 1 ? g : b) = v;
        if (part > 0 && x == part * third)
          r = g = b = 0.35;
      }
      else
      {
        const int column = std::clamp(x * WAVE_COLUMNS / img.width, 0, WAVE_COLUMNS - 1);
        if (mode == WaveMode::LUMA)
        {
          const double v = level(0, column, lev);
          r = 0.85 * v;
          g = v;
          b = 0.85 * v;
        }
        else
        {
          r = level(1, column, lev);
          g = level(2, column, lev);
          b = level(3, column, lev);
        }
      }
      const double a = std::max({r, g, b});
      if (a > 0.0)
        img.Put(x, y, DRAW::Argb(std::min(1.0, 0.25 + a), r / a, g / a, b / a));
    }
  }
  for (const Mark& m : MarksOf(s))
  {
    const int y = img.height - 1 - (m.code >> 2) * img.height / WAVE_LEVELS;
    for (int x = 0; x < img.width; x += 3)
      if (!(img.Get(x, y) >> 24))
        img.Put(x, y, DRAW::GRID);
    DRAW::Text(img, 2, std::clamp(y - 8, 0, img.height - 7), m.text, DRAW::LABEL);
  }
}

//! The spectral locus of the CIE 1931 2-degree observer, 380 to 700 nm (x, y)
inline const std::vector<std::array<double, 2>>& Locus()
{
  static const std::vector<std::array<double, 2>> LOCUS = {
      {0.1741, 0.0050}, {0.1738, 0.0049}, {0.1733, 0.0048}, {0.1726, 0.0048}, {0.1714, 0.0051},
      {0.1689, 0.0069}, {0.1644, 0.0109}, {0.1566, 0.0177}, {0.1440, 0.0297}, {0.1241, 0.0578},
      {0.1096, 0.0868}, {0.0913, 0.1327}, {0.0687, 0.2007}, {0.0454, 0.2950}, {0.0235, 0.4127},
      {0.0082, 0.5384}, {0.0039, 0.6548}, {0.0139, 0.7502}, {0.0389, 0.8120}, {0.0743, 0.8338},
      {0.1142, 0.8262}, {0.1547, 0.8059}, {0.1929, 0.7816}, {0.2296, 0.7543}, {0.2658, 0.7243},
      {0.3016, 0.6923}, {0.3373, 0.6589}, {0.3731, 0.6245}, {0.4087, 0.5896}, {0.4441, 0.5547},
      {0.4788, 0.5202}, {0.5125, 0.4866}, {0.5448, 0.4544}, {0.5752, 0.4242}, {0.6029, 0.3965},
      {0.6270, 0.3725}, {0.6658, 0.3340}, {0.6915, 0.3083}, {0.7079, 0.2920}, {0.7190, 0.2809},
      {0.7260, 0.2740}, {0.7300, 0.2700}, {0.7334, 0.2666}, {0.7347, 0.2653}};
  return LOCUS;
}

/*!
 * \brief The chromaticity chart: the locus, the triangles of BT.709 (white), P3-D65 (yellow) and
 *        BT.2020 (cyan), D65, and the cells the samples fell in: those of the output in their own
 *        colour, those of the input alone in grey
 * \param input the input's counters, or nullptr
 */
inline void DrawChromaticity(Image& img, const uint32_t* output, const uint32_t* input)
{
  const auto px = [&](double x) { return static_cast<int>(x / CIE_X_SPAN * img.width); };
  const auto py = [&](double y) { return img.height - 1 - static_cast<int>(y / CIE_Y_SPAN * img.height); };
  Mat3 toRgb{};
  Invert(RgbToXyz(Primaries::BT709), toRgb);
  double most = 1.0;
  for (int i = 0; i < CIE_BINS * CIE_BINS; ++i)
    most = std::max({most, static_cast<double>(output[OFF_CIE + i]),
                     input ? static_cast<double>(input[OFF_CIE + i]) : 0.0});
  const double scale = std::log1p(most);
  for (int y = 0; y < img.height; ++y)
  {
    const int by = std::clamp((img.height - 1 - y) * CIE_BINS / img.height, 0, CIE_BINS - 1);
    for (int x = 0; x < img.width; ++x)
    {
      const int bx = std::clamp(x * CIE_BINS / img.width, 0, CIE_BINS - 1);
      const uint32_t n = output[OFF_CIE + by * CIE_BINS + bx];
      if (n)
      {
        const double cx = (bx + 0.5) * CIE_X_SPAN / CIE_BINS;
        const double cy = (by + 0.5) * CIE_Y_SPAN / CIE_BINS;
        const double X = cx / cy;
        const double Z = (1.0 - cx - cy) / cy;
        double r = std::max(0.0, toRgb[0] * X + toRgb[1] + toRgb[2] * Z);
        double g = std::max(0.0, toRgb[3] * X + toRgb[4] + toRgb[5] * Z);
        double b = std::max(0.0, toRgb[6] * X + toRgb[7] + toRgb[8] * Z);
        const double top = std::max({r, g, b, 1e-6});
        const double v = 0.35 + 0.65 * std::log1p(n) / scale;
        img.Put(x, y, DRAW::Argb(1.0, std::pow(r / top, 1 / 2.2) * v, std::pow(g / top, 1 / 2.2) * v,
                                 std::pow(b / top, 1 / 2.2) * v));
      }
      else if (input && input[OFF_CIE + by * CIE_BINS + bx])
        img.Put(x, y, DRAW::INPUT);
    }
  }
  const auto& locus = Locus();
  for (size_t i = 0; i + 1 < locus.size(); ++i)
    DRAW::Line(img, px(locus[i][0]), py(locus[i][1]), px(locus[i + 1][0]), py(locus[i + 1][1]), 0xB0FFFFFF);
  DRAW::Line(img, px(locus.front()[0]), py(locus.front()[1]), px(locus.back()[0]), py(locus.back()[1]), 0x80FFFFFF);
  const std::array<std::pair<Primaries, uint32_t>, 3> gamuts = {
      std::make_pair(Primaries::BT709, DRAW::GAMUT_709), std::make_pair(Primaries::P3D65, DRAW::GAMUT_P3),
      std::make_pair(Primaries::BT2020, DRAW::GAMUT_2020)};
  for (const auto& [p, color] : gamuts)
  {
    const auto c = ChromaticitiesOf(p);
    for (int i = 0; i < 3; ++i)
    {
      const int j = (i + 1) % 3;
      DRAW::Line(img, px(c[2 * i]), py(c[2 * i + 1]), px(c[2 * j]), py(c[2 * j + 1]), color);
    }
  }
  const int wx = px(0.3127), wy = py(0.3290);
  DRAW::Line(img, wx - 3, wy, wx + 3, wy, 0xFFFFFFFF);
  DRAW::Line(img, wx, wy - 3, wx, wy + 3, 0xFFFFFFFF);
}

/*!
 * \brief The history: the output's peak (yellow) and average (white), the input's (grey) where
 *        measured, the newest on the right; up, the scale of PQ in cd/m2 where any of it is HDR,
 *        else IRE
 */
inline void DrawHistory(Image& img,
                        const History& h,
                        bool hdr,
                        double sdrWhite,
                        double sdrGamma = 2.4)
{
  Signal axis;
  axis.transfer = hdr ? Transfer::PQ : Transfer::SDR;
  axis.sdrWhite = sdrWhite;
  axis.sdrGamma = sdrGamma;
  const auto yOfNorm = [&](double v)
  { return std::clamp(img.height - 1 - static_cast<int>(v * (img.height - 1)), 0, img.height - 1); };
  const auto yOf = [&](double nits)
  { return yOfNorm(NormOfLinear(axis, LinearOfNits(axis, std::max(nits, 0.0)))); };
  for (const Mark& m : MarksOf(axis))
  {
    const int y = yOfNorm(NormOfCode(axis, m.code));
    for (int x = 0; x < img.width; x += 3)
      img.Put(x, y, DRAW::GRID);
    DRAW::Text(img, 2, std::clamp(y - 8, 0, img.height - 7), m.text, DRAW::LABEL);
  }
  const int n = h.Count();
  if (n < 1)
    return;
  const auto xOf = [&](int i) { return img.width - 1 - (n - 1 - i) * img.width / HISTORY; };
  // Tick at a change of video second. The horizontal spacing is by measurement, not wall
  // time. At a reduced sampling rate an unobserved second has no tick or invented values.
  for (int i = 1; i < n; ++i)
  {
    const double before = h.At(i - 1).second;
    const double now = h.At(i).second;
    if (before >= 0.0 && now >= 0.0 && before != now)
      DRAW::Line(img, xOf(i), 0, xOf(i), 3, DRAW::LABEL);
  }
  const auto plot = [&](float HistoryPoint::*value, uint32_t color)
  {
    int lastX = -1, lastY = -1;
    for (int i = 0; i < n; ++i)
    {
      const float v = h.At(i).*value;
      if (v < 0.0f)
      {
        lastX = -1;
        continue;
      }
      const int x = xOf(i), y = yOf(v);
      if (lastX >= 0)
        DRAW::Line(img, lastX, lastY, x, y, color);
      else
        img.Put(x, y, color);
      lastX = x;
      lastY = y;
    }
  };
  plot(&HistoryPoint::inAverage, DRAW::IN_AVERAGE);
  plot(&HistoryPoint::inPeak, DRAW::IN_PEAK);
  plot(&HistoryPoint::outAverage, DRAW::AVERAGE);
  plot(&HistoryPoint::outPeak, DRAW::LUMA);
}

/*!
 * \brief The cells of the picture where something is at its limit: mark(column, row, whether it is that of the
 *        highlights, or else black) for each one with at least 2 % of its samples there
 * \return whether there is any
 */
template<class Mark>
bool ForClipped(const uint32_t* acc, const Params& p, Mark&& mark)
{
  std::array<int, CLIP_ROWS> rows{};
  for (int y = p.clipFirst; y < p.clipEnd; ++y)
    rows[ClipRowOf(p, y)]++;
  bool any = false;
  for (int r = 0; r < CLIP_ROWS; ++r)
  {
    const double samples = static_cast<double>(rows[r]) * 2 * p.density;
    if (samples <= 0.0)
      continue;
    for (int c = 0; c < CLIP_COLUMNS; ++c)
    {
      const uint32_t high = acc[OFF_CLIP_HIGH + r * CLIP_COLUMNS + c];
      const uint32_t low = acc[OFF_CLIP_LOW + r * CLIP_COLUMNS + c];
      if (high >= 0.02 * samples || low >= 0.02 * samples)
      {
        mark(c, r, high >= 0.02 * samples);
        any = true;
      }
    }
  }
  return any;
}

/*!
 * \brief The clip marks, a pixel a cell (CLIP_COLUMNS x CLIP_ROWS), drawn stretched over the video:
 *        red at the limit of the highlights, blue at black; clear elsewhere
 * \return whether any cell is marked
 */
inline bool DrawClipMarks(Image& img, const uint32_t* acc, const Params& p)
{
  img.Reset(CLIP_COLUMNS, CLIP_ROWS, 0);
  return ForClipped(acc, p, [&img](int c, int r, bool high) { img.Put(c, r, high ? 0x90FF2020 : 0x902060FF); });
}

/*!
 * \brief The grid of samples for a picture of this size: rows as many as keep its shape, at most
 *        2048 of them
 */
inline int RowsFor(int density, double pictureWidth, double pictureHeight)
{
  if (pictureWidth <= 0.0 || pictureHeight <= 0.0)
    return 0;
  const double rows = WAVE_COLUMNS * density * pictureHeight / pictureWidth;
  return std::clamp(static_cast<int>(rows + 0.5), 1, 2048);
}

//! The most columns per waveform column that a picture this wide gives (each a column of its own)
inline int MaxDensityFor(double pictureWidth)
{
  return std::clamp(static_cast<int>(pictureWidth / WAVE_COLUMNS), 1, MAX_DENSITY);
}

} // namespace HADES_SCOPES
