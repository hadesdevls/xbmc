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
 * - the numbers read from the counters (peak, percentiles, average, clipped parts). The graphs that are
 *   drawn from them are in HadesScopesDraw.h;
 * - Cadence: when a pass may run, so that a frame of the video is never put at risk by it.
 *
 * A sample is a pixel of the picture as a 10-bit code per channel (0-1023) in the signal of the
 * picture (its transfer, its primaries, its range). Its luminance is the light of the three
 * channels (each through the curve, from a table of the 1024 codes), weighted by the primaries,
 * then coded again in the same curve: the histogram and the waveform of "Y" are in the scale of
 * the signal, and their lines in nits are where that light is.
 */

#include "utils/LimitedRange.h"

#include "HadesScopesRoom.h"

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
constexpr int MAX_DENSITY = 15; //!< columns of the picture per waveform column, at most: every one of 3840
constexpr int GROUP_SIZE = 64; //!< invocations of a work group (one waveform column)

enum Word : uint32_t
{
  W_TOTAL = 0, //!< samples of the picture, without the black bars of a film: nothing of a pass has those
  W_MAX_CODE = 1, //!< the greatest code of the brightest channel
  W_MIN_CODE_INV = 2, //!< 1023 less the smallest code of the brightest channel
  W_MAX_Y = 3, //!< the greatest code of the luminance
  W_CIE_TOTAL = 4, //!< samples that went to the chart
  W_HIGH_TOTAL = 5, //!< samples at the limit of the highlights
  W_LOW_TOTAL = 6, //!< samples at black
  HEADER_WORDS = 16
};
constexpr uint32_t OFF_HIST_Y = HEADER_WORDS; //!< histogram of the luminance, CODES words
constexpr uint32_t OFF_HIST_MAX = OFF_HIST_Y + CODES; //!< histogram of the brightest channel
//! [plane][column][level], two levels a word (WaveCount()): a column has 16384 samples at most
constexpr uint32_t OFF_WAVE = OFF_HIST_MAX + CODES;
constexpr uint32_t OFF_CIE = OFF_WAVE + WAVE_PLANES * WAVE_COLUMNS * WAVE_LEVELS / 2; //!< [y bin][x bin]
constexpr uint32_t OFF_CLIP_HIGH = OFF_CIE + CIE_BINS * CIE_BINS; //!< [row][column]
constexpr uint32_t OFF_CLIP_LOW = OFF_CLIP_HIGH + CLIP_COLUMNS * CLIP_ROWS;
//! [row][column] of the blocks of the picture: the least and the greatest luminance of the samples of each (SpanOf())
constexpr int DETAIL_COLUMNS = WAVE_COLUMNS;
constexpr int DETAIL_ROWS = 144;
constexpr uint32_t OFF_SPAN = OFF_CLIP_LOW + CLIP_COLUMNS * CLIP_ROWS;
constexpr uint32_t WORDS = OFF_SPAN + DETAIL_COLUMNS * DETAIL_ROWS;
constexpr size_t BYTES = WORDS * sizeof(uint32_t);

//! The samples of a column of the waveform at a level
inline uint32_t WaveCount(const uint32_t* acc, int plane, int column, int level)
{
  const auto at = static_cast<uint32_t>((plane * WAVE_COLUMNS + column) * WAVE_LEVELS + level);
  return acc[OFF_WAVE + at / 2] >> (at % 2 * 16) & 0xFFFFu;
}

//! The least and the greatest code of the luminance in a block; {0, -1}: no sample there
inline std::pair<int, int> SpanOf(const uint32_t* acc, int column, int row)
{
  const uint32_t word = acc[OFF_SPAN + static_cast<uint32_t>(row * DETAIL_COLUMNS + column)];
  return word == 0 ? std::pair{0, -1} : std::pair{1023 - static_cast<int>(word >> 16), static_cast<int>(word & 0xFFFFu)};
}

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
inline int DetailRowOf(const Params& p, int y)
{
  return (y - p.clipFirst) * DETAIL_ROWS / (p.clipEnd - p.clipFirst);
}
//! The samples that say what a block spans: of a dense grid one in two, as a chessboard. A block has 32 of them still
inline bool ToSpan(const Params& p, int x, int y)
{
  return p.density < 4 || ((x ^ y) & 1) == 0;
}

/*!
 * \brief One sample counted: what the compute shader does for each, the reference it is held to
 * \param x, y its place in the grid (row 0 at the top)
 * \param r, g, b its codes (0-1023)
 */
inline void AccumulateSample(uint32_t* acc, const Params& p, int x, int y, int r, int g, int b)
{
  // the bars are no part of the film: no number and no graph has them
  if (y < p.clipFirst || y >= p.clipEnd)
    return;
  const float lr = p.table[r];
  const float lg = p.table[g];
  const float lb = p.table[b];
  const float lum = p.weights[0] * lr + p.weights[1] * lg + p.weights[2] * lb;
  const int yc = CodeOfLinear(p.table, lum, p.black, p.white);
  const int mc = std::max(r, std::max(g, b));
  const int column = ColumnOf(p, x);
  acc[W_TOTAL]++;
  acc[W_MAX_CODE] = std::max<uint32_t>(acc[W_MAX_CODE], static_cast<uint32_t>(mc));
  acc[W_MIN_CODE_INV] = std::max<uint32_t>(acc[W_MIN_CODE_INV], static_cast<uint32_t>(1023 - mc));
  acc[W_MAX_Y] = std::max<uint32_t>(acc[W_MAX_Y], static_cast<uint32_t>(yc));
  acc[OFF_HIST_Y + yc]++;
  acc[OFF_HIST_MAX + mc]++;
  const std::array<int, WAVE_PLANES> levels{yc >> 2, r >> 2, g >> 2, b >> 2};
  for (int plane = 0; plane < WAVE_PLANES; ++plane)
  {
    const auto at = static_cast<uint32_t>((plane * WAVE_COLUMNS + column) * WAVE_LEVELS + levels[static_cast<size_t>(plane)]);
    acc[OFF_WAVE + at / 2] += 1u << (at % 2 * 16);
  }
  if (ToSpan(p, x, y))
  {
    uint32_t& span = acc[OFF_SPAN + static_cast<uint32_t>(DetailRowOf(p, y) * DETAIL_COLUMNS + column)];
    span = std::max(span >> 16, static_cast<uint32_t>(1023 - yc)) << 16 | std::max(span & 0xFFFFu, static_cast<uint32_t>(yc));
  }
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

//! The light of a pass, and when in the film
struct HistoryPoint
{
  float outPeak = 0.0f; //!< cd/m2
  float outAverage = 0.0f;
  float inPeak = -1.0f; //!< -1: no input measured
  float inAverage = -1.0f;
  double second = -1.0; //!< whole second of video, or -1 when there is no timestamp
};

/*!
 * \brief When a pass runs, and of how many samples (times in microseconds of a steady clock)
 *
 * While the analyser is open, Frame() is asked on every frame drawn: a pass is started only where it says NONE. Every
 * picture of the film is measured once, as it comes. What gives way for that is how many samples it is measured with
 * (Density(): columns of the picture for each of the waveform's, and as many rows), from all of them down to 256 x 144,
 * and only then how many pictures are left out: STEPS, one after the other.
 *
 * What a pass takes is known from those before it (Cost()), and what the film takes from its own (Tick::filmUs): the
 * richest step that leaves the film its time is the one in use, so that a frame does not have to come late to find out.
 * One that does (more than 1.5 refresh periods after the one before) right after a pass means a step down, no pass for a
 * moment, and a wait before the next step up that doubles each time (a film has late frames of its own: where both
 * together leave a good part of the period, it takes two of them). Late frames that go on following the passes of the
 * last step stop them: Stopped(), and the dialog says why. Late frames that hold every pass off for more than a second,
 * one after the other (Late()), the dialog says too: what it shows is from before them.
 *
 * What it takes goes up a step at a time, RAMP_US apart, and not in the SETTLE_US after a pause: a GPU that rests at its
 * lowest clock answers more work all at once with a change of its clocks, which can hold up a frame of the film by itself.
 * And where what passes were known to take leaves no time for one, one is tried again after a while (RETRY_US, twice as
 * long each time): with none, what is known of them would never change.
 *
 * In pause no frame comes late and the GPU has nothing else to do: the picture is measured at once with all the samples
 * that fit in a refresh, and then once a second (it is the same, but the settings that draw it may change), also where
 * the passes were stopped.
 */
class Cadence
{
public:
  enum class Skip
  {
    NONE, //!< measure on this frame
    WAIT, //!< not yet time: this picture was measured, or one that is left out, or whoever looks has enough
    LATE, //!< a frame came late a moment ago
    BUSY, //!< the passes before have not come back
    NOT_READY, //!< the programs are being made
    STOPPED, //!< measuring would cost frames on this GPU
    NO_ROOM //!< the film leaves no time for one
  };
  struct Step
  {
    int density;
    int every; //!< one of so many pictures
  };
  static constexpr std::array<Step, 11> STEPS{{{MAX_DENSITY, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}, {1, 2}, {1, 3}, {1, 6}, {1, 12}, {1, 24}, {1, 48}}};
  static constexpr size_t FIRST = 4; //!< every picture, with the fewest samples: from there up as soon as it is known to fit
  static constexpr size_t LAST = STEPS.size() - 1;
  static constexpr size_t UNTIMED = 1; //!< the richest where the GPU does not say what a pass takes

  static constexpr int64_t PAUSED_US = 1000000;
  static constexpr int64_t COOL_US = 300000; //!< no pass for so long after a late frame
  static constexpr int64_t UP_US = 8000000; //!< a step up so long after a late frame, and twice as long each time
  static constexpr int64_t MOST_UP_US = 300000000;
  static constexpr int64_t RAMP_US = 400000; //!< between two steps to more samples, whatever fits
  static constexpr int64_t SETTLE_US = 1000000; //!< no pass for so long after a pause
  static constexpr int64_t RETRY_US = 3000000; //!< without time for a pass: another is tried after so long
  static constexpr int64_t CLEAN_US = 30000000; //!< after so long (or twice that wait) without one, as if there had been none
  static constexpr int64_t LATE_SAID_US = 1000000; //!< passes held off by late frames this long: Late()
  static constexpr double FREE = 0.9; //!< of a refresh period, that a frame and a pass may take together
  static constexpr double FREE_AHEAD = 1.3; //!< ... presented a frame ahead, which has two for one that is slow
  static constexpr double SHARE = 0.85; //!< ... that both take of all the time there is, one frame with another
  static constexpr double UNKNOWN = 0.65; //!< ... that the film is taken to need where nobody times it
  static constexpr int LATE_AFTER_PASS_FRAMES = 3; //!< a late frame this soon after a pass is its
  static constexpr double ROOMY = 0.6; //!< ... but where both took no more than this of the period: only the second of two
  static constexpr int64_t ROOMY_US = 10000000; //!< ... that are no further apart than this. A film has others of its own
  static constexpr int STOP_AFTER = 3; //!< late frames after passes of the last step that stop it
  static constexpr size_t DOWN_AFAR = 3; //!< steps down at a late frame where only somebody afar looks: three stop it

  //! A frame, as the render thread has it
  struct Tick
  {
    int64_t now = 0;
    double periodUs = 0.0;
    bool paused = false;
    bool busy = false;
    bool ready = true;
    uint64_t picture = 0; //!< the number of its picture, the same while it is shown; 0: not known
    bool wanted = true; //!< whoever looks can take another
    bool afar = false; //!< only somebody afar looks: the film on the screen goes first
    double filmUs = -1.0; //!< what a frame of the film takes of the GPU; less than 0: not known
    bool ahead = false; //!< frames are presented a frame ahead
  };

  explicit Cadence(int maxDensity = MAX_DENSITY) { SetMaxDensity(maxDensity); }

  //! The most that the picture gives (MaxDensityFor())
  void SetMaxDensity(int maxDensity) { m_maxDensity = std::clamp(maxDensity, 1, MAX_DENSITY); }

  //! It was stopped before in this video for somebody afar: the first late frame after a pass is enough now
  void Wary() { m_wary = true; }

  //! The pictures before this frame were let go (a seek), or it is of another video. That it comes late is no pass's
  //! doing, and what stopped the passes in one video says nothing of the next. \param told whether Frame() had this
  //! frame already. \return whether that had stopped them, which is taken back
  bool Cut(bool otherVideo, bool told)
  {
    const bool back = told && m_stoppedNow;
    if (told && m_blamed)
      m_now = m_before;
    if (otherVideo)
    {
      m_now = {};
      m_wary = false;
      m_costs = {};
      m_withFrame = {};
    }
    m_blamed = m_stoppedNow = false;
    m_framesSincePass = -1;
    m_lastFrame = -1;
    return back;
  }

  //! Every frame is told, whatever it is: one that is not is taken for a late one
  Skip Frame(const Tick& t)
  {
    m_frames++;
    m_blamed = m_stoppedNow = false;
    // (in pause no frame of the video can come late: a GPU that has no time while it plays has it then)
    if (!t.paused && m_lastFrame >= 0 && t.periodUs > 0.0 &&
        static_cast<double>(t.now - m_lastFrame) > 1.5 * t.periodUs)
      LateFrame(t);
    m_lastFrame = t.paused ? -1 : t.now;
    if (t.paused != m_paused)
    {
      m_pausedDensity = 0;
      if (!t.paused)
      {
        // (from the least again: what passes took while nothing else was drawn says little)
        m_settleUntil = t.now + SETTLE_US;
        m_now.step = std::max(m_now.step, FIRST);
        m_now.since = m_settleUntil;
      }
    }
    m_paused = t.paused;
    if (m_framesSincePass >= 0)
      m_framesSincePass++;
    if (t.picture == 0 || t.picture != m_picture)
      m_pictures++;
    m_picture = t.picture;
    if (m_now.stopped && !t.paused)
      return Count(Skip::STOPPED, t.now);
    if (!t.ready)
      return Count(Skip::NOT_READY, t.now);
    int density = 0;
    if (t.paused)
    {
      density = PausedDensity(t.periodUs);
      if (density <= m_pausedDensity && t.now - m_lastPass < PAUSED_US)
        return Count(Skip::WAIT, t.now);
    }
    else
    {
      if (m_lateAt >= 0 && t.now - m_lateAt < COOL_US)
        return Count(Skip::LATE, t.now);
      if (t.now < m_settleUntil)
        return Count(Skip::WAIT, t.now);
      if (!Choose(t) && !Retry(t))
        return Count(Skip::NO_ROOM, t.now);
      density = DensityOf(m_now.step);
      if (!t.wanted || (m_passes > 0 && m_pictures - m_passPicture < static_cast<uint64_t>(STEPS[m_now.step].every)))
        return Count(Skip::WAIT, t.now);
    }
    if (t.busy)
      return Count(Skip::BUSY, t.now);
    m_density = density;
    if (t.paused)
      m_pausedDensity = density;
    m_lateSince = -1;
    m_interval = m_lastPass >= 0 ? t.now - m_lastPass : 0;
    m_lastPass = t.now;
    m_passPicture = m_pictures;
    m_framesSincePass = 0;
    m_passes++;
    return Skip::NONE;
  }

  //! What a pass of that density took, once known. \param gpuUs less than 0: the GPU does not say
  //! \param withFrameUs ... of it, what its frame waited for
  void Cost(int density, double gpuUs, double withFrameUs)
  {
    if (gpuUs < 0.0)
      return;
    const size_t at = Costs(density);
    // (one that is well under those before it: what made them long is over)
    if (m_costs[at].Known() && gpuUs < 0.5 * m_costs[at].High())
      m_costs[at] = {};
    m_costs[at].Take(gpuUs);
    m_withFrame.Take(withFrameUs);
  }
  //! The GPU says nothing of what passes take: only late frames tell
  void Untimed() { m_untimed = true; }

  //! The time that a pass may take beside the film, one a picture
  static double RoomUs(double periodUs, double filmUs) { return SHARE * periodUs - FilmUs(periodUs, filmUs); }

  int Density() const { return m_density; } //!< of the last pass that was started
  int64_t Interval() const { return m_interval; } //!< ... from the one before it
  size_t StepNow() const { return m_now.step; }
  bool Stopped() const { return m_now.stopped; }
  bool StoppedNow() const { return m_stoppedNow; } //!< by the last frame told
  uint64_t Passes() const { return m_passes; }
  uint64_t Frames() const { return m_frames; }
  uint64_t Lates() const { return m_lates; }
  uint64_t Skipped(Skip why) const { return m_skipped[static_cast<int>(why)]; }
  //! Whether late frames, or a film that leaves no time, held off every pass from more than LATE_SAID_US before \p now
  //! (the time of the last frame asked) to it
  bool Late(int64_t now) const { return m_lateSince >= 0 && now - m_lateSince > LATE_SAID_US; }

private:
  //! What late frames change, and a cut takes back
  struct Now
  {
    size_t step = FIRST;
    int64_t upWait = 0; //!< without a late frame yet: as soon as it is known to fit
    int64_t since = -1; //!< of the last step
    int latesAtLast = 0;
    int64_t doubt = -1; //!< the last late frame after a pass
    bool stopped = false;
  };

  static double FilmUs(double periodUs, double filmUs) { return filmUs >= 0.0 ? filmUs : UNKNOWN * periodUs; }
  static size_t Costs(int density)
  {
    size_t at = 0;
    while (at < FIRST && STEPS[at].density > density)
      ++at;
    return at;
  }
  int DensityOf(size_t step) const { return std::min(STEPS[step].density, m_maxDensity); }

  //! What a pass of a step takes, by those that are known; less than 0: nothing is
  double CostOf(size_t step) const
  {
    const size_t at = Costs(DensityOf(step));
    if (m_costs[at].Known())
      return m_costs[at].High();
    const auto times = [&](size_t of) { return static_cast<double>(DensityOf(at)) / DensityOf(of); };
    // (with more samples: as many times longer as there are more of them; with fewer, not all that shorter)
    for (size_t of = at + 1; of <= FIRST; ++of)
      if (m_costs[of].Known())
        return m_costs[of].High() * times(of) * times(of);
    for (size_t of = at; of-- > 0;)
      if (m_costs[of].Known())
        return m_costs[of].High() * times(of);
    return -1.0;
  }
  bool Fits(size_t step, const Tick& t) const
  {
    if (t.periodUs <= 0.0)
      return true;
    const double pass = CostOf(step);
    const double film = FilmUs(t.periodUs, t.filmUs);
    if (pass < 0.0)
      return step >= (m_untimed ? UNTIMED : FIRST) && film <= SHARE * t.periodUs;
    const int every = STEPS[step].every;
    return film + std::max(m_withFrame.High(), 0.0) <= (t.ahead ? FREE_AHEAD : FREE) * t.periodUs &&
           film + pass <= (t.ahead && every > 1 ? FREE_AHEAD : FREE) * t.periodUs &&
           film + pass / every <= SHARE * t.periodUs;
  }
  //! The step for this frame. \return false where nothing fits and the film goes first
  bool Choose(const Tick& t)
  {
    if (m_lateAt >= 0 && t.now - m_lateAt >= std::max(CLEAN_US, 2 * m_now.upWait))
    {
      m_lateAt = -1;
      m_now.upWait = 0;
      m_now.latesAtLast = 0;
    }
    const size_t was = m_now.step;
    while (m_now.step < LAST && !Fits(m_now.step, t))
      ++m_now.step;
    if (m_now.step == was && m_now.step > 0 && Fits(m_now.step - 1, t) &&
        (m_now.since < 0 || t.now - m_now.since >= std::max(m_now.upWait, m_now.step > FIRST ? 0 : RAMP_US)))
      --m_now.step;
    if (m_now.step != was)
      m_now.since = t.now;
    // (who opened it on the screen wants to see something of it, and late frames say when it is too much)
    return !t.afar || Fits(m_now.step, t);
  }
  //! Nothing fits by what is known: whether it is time to find out again, with the least there is
  bool Retry(const Tick& t)
  {
    if (m_retryAt < 0 || t.now - m_retryAt > 2 * m_retryWait)
    {
      // (the first in a while)
      m_retryWait = m_retryAt < 0 ? RETRY_US : m_retryWait;
      m_retryAt = t.now + m_retryWait;
      return false;
    }
    if (t.now < m_retryAt)
      return false;
    m_retryWait = std::min(2 * m_retryWait, MOST_UP_US);
    m_retryAt = t.now + m_retryWait;
    m_costs = {};
    m_withFrame = {};
    return Fits(m_now.step, t);
  }
  int PausedDensity(double periodUs) const
  {
    for (size_t step = 0; step < FIRST; ++step)
      if (const double cost = CostOf(step); cost >= 0.0 ? cost <= periodUs : m_untimed && step >= UNTIMED)
        return DensityOf(step);
    return DensityOf(FIRST);
  }
  void LateFrame(const Tick& t)
  {
    m_lates++;
    m_lateAt = t.now;
    if (m_framesSincePass < 0 || m_framesSincePass >= LATE_AFTER_PASS_FRAMES)
      return;
    m_framesSincePass = -1; // (one pass, one step: what it holds up may be two frames)
    m_before = m_now;
    m_blamed = true;
    const double pass = CostOf(m_now.step);
    const bool roomy = pass >= 0.0 && t.filmUs >= 0.0 && t.filmUs + pass <= ROOMY * t.periodUs;
    const int64_t doubt = std::exchange(m_now.doubt, t.now);
    if (roomy && (doubt < 0 || t.now - doubt > ROOMY_US))
      return;
    if (!m_now.stopped && ((t.afar && m_wary) || (m_now.step == LAST && ++m_now.latesAtLast >= (t.afar ? 1 : STOP_AFTER))))
      m_stoppedNow = m_now.stopped = true;
    m_now.step = std::min(m_now.step + (t.afar ? DOWN_AFAR : 1), LAST);
    m_now.upWait = std::clamp(2 * m_now.upWait, UP_US, MOST_UP_US);
    m_now.since = t.now;
  }
  Skip Count(Skip why, int64_t now)
  {
    m_skipped[static_cast<int>(why)]++;
    // (the first of the frames held off by late frames, or for want of time, one after the other)
    if (why != Skip::LATE && why != Skip::NO_ROOM)
      m_lateSince = -1;
    else if (m_lateSince < 0)
      m_lateSince = now;
    return why;
  }

  int m_maxDensity = MAX_DENSITY;
  Now m_now;
  Now m_before; //!< the last late frame that was a pass's
  int m_density = 1;
  int m_pausedDensity = 0; //!< of the last pass in this pause
  std::array<LastTimes, FIRST + 1> m_costs; //!< by the densities of the steps
  LastTimes m_withFrame;
  bool m_untimed = false;
  int64_t m_interval = 0;
  int64_t m_lastFrame = -1;
  int64_t m_lastPass = -1;
  int64_t m_lateAt = -1;
  int64_t m_lateSince = -1;
  int64_t m_settleUntil = -1; //!< no pass before it: the video goes on after a pause
  int64_t m_retryAt = -1; //!< Retry(): when the next is
  int64_t m_retryWait = RETRY_US;
  int m_framesSincePass = -1;
  bool m_wary = false;
  bool m_blamed = false; //!< the last frame told: late right after a pass
  bool m_stoppedNow = false; //!< ... and it stopped them
  bool m_paused = false;
  uint64_t m_picture = 0; //!< the number of the last one
  uint64_t m_pictures = 0;
  uint64_t m_passPicture = 0; //!< how many there were at the last pass
  uint64_t m_passes = 0;
  uint64_t m_frames = 0;
  uint64_t m_lates = 0;
  std::array<uint64_t, 7> m_skipped{};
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
inline uint32_t Argb(double a, double r, double g, double b)
{
  const auto c = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5); };
  return c(a) << 24 | c(r) << 16 | c(g) << 8 | c(b);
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

enum class WaveMode
{
  LUMA,
  RGB,
  PARADE
};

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
 * \brief The cells of the picture where something is at its limit: mark(column, row, whether it is that of the
 *        highlights, or else black) for each one with enough of its samples there. The same for the marks over the video
 *        and for who looks from elsewhere
 * \return whether there is any
 */
constexpr double MARKED = 0.125; //!< how much of a cell is at a limit, for it to be marked: with less it would seem much more
template<class Mark>
bool ForClipped(const uint32_t* acc, const Params& p, Mark&& mark)
{
  std::array<int, CLIP_ROWS> rows{};
  for (int y = p.clipFirst; y < p.clipEnd; ++y)
    rows[ClipRowOf(p, y)]++;
  bool any = false;
  for (int r = 0; r < CLIP_ROWS; ++r)
  {
    const double least = MARKED * rows[r] * 2 * p.density;
    if (least <= 0.0)
      continue;
    for (int c = 0; c < CLIP_COLUMNS; ++c)
    {
      const bool high = acc[OFF_CLIP_HIGH + r * CLIP_COLUMNS + c] >= least;
      if (high || acc[OFF_CLIP_LOW + r * CLIP_COLUMNS + c] >= least)
      {
        mark(c, r, high);
        any = true;
      }
    }
  }
  return any;
}

/*!
 * \brief The grid of samples for a picture of this size: rows as many as keep its shape, at most
 *        2160 of them
 */
inline int RowsFor(int density, double pictureWidth, double pictureHeight)
{
  if (pictureWidth <= 0.0 || pictureHeight <= 0.0)
    return 0;
  const double rows = WAVE_COLUMNS * density * pictureHeight / pictureWidth;
  return std::clamp(static_cast<int>(rows + 0.5), 1, 2160);
}

//! The most columns per waveform column that a picture this wide gives (each a column of its own)
inline int MaxDensityFor(double pictureWidth)
{
  return std::clamp(static_cast<int>(pictureWidth / WAVE_COLUMNS), 1, MAX_DENSITY);
}

} // namespace HADES_SCOPES
