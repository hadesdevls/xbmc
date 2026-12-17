/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI
{
namespace UTILS
{
namespace HDR10PLUS
{

//! The payload of the HDR10+ vendor-specific InfoFrame: PB1..PB27, the IEEE OUI of HDR10+
//! Technologies (90-84-8B, least significant byte first) and 24 bytes of metadata
constexpr std::size_t VSIF_PAYLOAD_SIZE = 27;
using Payload = std::array<uint8_t, VSIF_PAYLOAD_SIZE>;

/*!
 * \brief The value of a rational of FFmpeg in the units that SMPTE ST 2094-40 codes it in (den),
 *        rounded, never negative
 */
inline int64_t Coded(AVRational q, int64_t den)
{
  if (q.den <= 0 || q.num <= 0)
    return 0;
  if (q.den == den)
    return q.num;
  return (static_cast<int64_t>(q.num) * den + q.den / 2) / q.den;
}

/*!
 * \brief A value of 1/100000 (average_maxrgb and the percentiles of the distribution of maxRGB)
 *        as the InfoFrame codes it: in units of 16 / 10000, rounded, 255 at most
 */
inline uint8_t CodedMaxRgb(int64_t coded)
{
  const int64_t v = coded / 10;
  return static_cast<uint8_t>(std::min<int64_t>(255, (v + (1 << 3)) >> 4));
}

/*!
 * \brief The percentages of the nine values of the distribution of maxRGB that the InfoFrame
 *        carries, PB6..PB14 in that order
 *
 * The InfoFrame has nine places and no percentages: each place is of one percentage. Those of the
 * code of Amlogic that its layout comes from (above): the first nine entries of the metadata in
 * their places, and in application version 0 with ten entries the tenth in the ninth place,
 * which it names the 99th percentile (maxrgb_99_percentiles); neither looks at a percentage.
 * The forms of the metadata that hdr10plus_tool (MIT, read as data: hdr10plus/src/metadata.rs,
 * DISTRIBUTION_INDEXES_9 and _10, main 82cb01ba3871) takes: nine entries at 1, 5, 10, 25, 50, 75,
 * 90, 95 and 99, or ten with 98 before 99. ST 2094-40 has the entry at 99 made at 99.98 percent
 * (as dvbridge_hdr10plus.h reads it). The HDR10+ specification itself is given to adopters only:
 * not read.
 */
constexpr std::array<uint8_t, 9> VSIF_PERCENTAGES{1, 5, 10, 25, 50, 75, 90, 95, 99};

/*!
 * \brief The entry of the distribution of maxRGB of a window that each place of the InfoFrame
 *        takes (VSIF_PERCENTAGES), by its percentage; nothing when the distribution is not one
 *        of the two forms: nine entries of those percentages, in that order, or ten with an
 *        entry at 98 before the one at 99 (that one is left out). Hades: Kodi took the entries by
 *        their places, whatever their percentages: a distribution of other percentages went out
 *        with its values in the places of others, one of fewer than nine with zeros, and one of
 *        ten in application version 1 with its 98th percentile in the place of the 99th.
 */
inline std::optional<std::array<unsigned int, 9>> DistributionFrom(
    const AVHDRPlusColorTransformParams& w)
{
  const int count = w.num_distribution_maxrgb_percentiles;
  if (count != 9 && count != 10)
    return std::nullopt;
  std::array<unsigned int, 9> from{};
  unsigned int entry = 0;
  for (unsigned int i = 0; i < 9; ++i, ++entry)
  {
    if (count == 10 && i == 8)
    {
      if (w.distribution_maxrgb[entry].percentage != 98)
        return std::nullopt;
      ++entry;
    }
    if (w.distribution_maxrgb[entry].percentage != VSIF_PERCENTAGES[i])
      return std::nullopt;
    from[i] = entry;
  }
  return from;
}

/*!
 * \brief Hades: the points of the range of a tone curve where FitNineAnchors() fits the curve of
 *        nine anchors to it and checks it, and how far from it that curve may be
 *
 * FIT_MAX_ERROR is the most that the InfoFrame's own coding moves a curve of nine anchors that it
 * carries: each anchor goes out in 8 of its 10 bits, rounded, so up to 2/1023 from its value, and
 * 3/1023 for an anchor of 1023, which goes out as 1020; each point of the curve, a mean of the
 * anchors weighted by the Bernstein polynomials (which sum to 1), moves by as much at most.
 */
constexpr unsigned int FIT_POINTS = 1025;
constexpr double FIT_MAX_ERROR = 3.0 / 1023.0;

namespace FIT
{
//! The Bezier curve of SMPTE ST 2094-40 (8.7) at t, 0..1: from 0 to 1 through count anchors
//! (de Casteljau)
inline double Curve(const double* anchors, unsigned int count, double t)
{
  double b[17];
  b[0] = 0.0;
  for (unsigned int k = 0; k < count; ++k)
    b[k + 1] = anchors[k];
  b[count + 1] = 1.0;
  for (unsigned int r = count + 1; r > 0; --r)
    for (unsigned int k = 0; k < r; ++k)
      b[k] = (1.0 - t) * b[k] + t * b[k + 1];
  return b[0];
}

//! The Bernstein polynomials of degree 10 at the FIT_POINTS points of 0..1, and the lower factor
//! (Cholesky) of the normal equations of the nine anchors between 0 and 1: made once
struct Table
{
  std::array<std::array<double, 11>, FIT_POINTS> basis{};
  std::array<std::array<double, 9>, 9> lower{};
  std::array<std::array<double, 9>, 9> gram{};
};

inline const Table& Tables()
{
  static const std::unique_ptr<const Table> table = []
  {
    auto f = std::make_unique<Table>();
    constexpr double binomial[11] = {1, 10, 45, 120, 210, 252, 210, 120, 45, 10, 1};
    for (unsigned int j = 0; j < FIT_POINTS; ++j)
    {
      const double t = static_cast<double>(j) / (FIT_POINTS - 1);
      for (unsigned int k = 0; k <= 10; ++k)
        f->basis[j][k] = binomial[k] * std::pow(t, k) * std::pow(1.0 - t, 10 - k);
    }
    for (const auto& b : f->basis)
      for (unsigned int i = 0; i < 9; ++i)
        for (unsigned int k = 0; k < 9; ++k)
          f->gram[i][k] += b[i + 1] * b[k + 1];
    for (unsigned int i = 0; i < 9; ++i)
      for (unsigned int k = 0; k <= i; ++k)
      {
        double s = f->gram[i][k];
        for (unsigned int m = 0; m < k; ++m)
          s -= f->lower[i][m] * f->lower[k][m];
        f->lower[i][k] = i == k ? std::sqrt(s) : s / f->lower[k][k];
      }
    return std::unique_ptr<const Table>(std::move(f));
  }();
  return *table;
}

// A constrained least-squares fit of the nine anchors. Its first and last
// endpoints stay fixed. Every face of the monotone interval is described by
// contiguous groups of equal anchors, with either endpoint optionally fixed.
// The reduced normal equations of these faces depend only on the basis.
using Anchors = std::array<double, 9>;
using Codes = std::array<uint8_t, 9>;
constexpr double LAST_CODE = 1020.0 / 1023.0;

struct Face
{
  std::array<unsigned int, 9> group{};
  unsigned int groups{0};
  unsigned int first{0};
  unsigned int end{0};
  Anchors bias{};
  std::array<Anchors, 9> lower{};
};

inline const std::vector<Face>& Faces()
{
  static const std::vector<Face> faces = []
  {
    std::vector<Face> result;
    const auto& gram = Tables().gram;
    result.reserve(1024);
    for (unsigned int mask = 0; mask < 256; ++mask)
    {
      Face grouping;
      for (unsigned int i = 1; i < 9; ++i)
        grouping.group[i] = grouping.group[i - 1] + ((mask >> (i - 1)) & 1);
      grouping.groups = grouping.group.back() + 1;
      for (unsigned int low = 0; low < 2; ++low)
      {
        for (unsigned int high = 0; high < 2; ++high)
        {
          if (grouping.groups < low + high)
            continue;
          Face f = grouping;
          f.first = low;
          f.end = f.groups - high;
          std::array<Anchors, 9> reduced{};
          for (unsigned int i = 0; i < 9; ++i)
          {
            const unsigned int gi = f.group[i];
            if (gi < f.first || gi >= f.end)
              continue;
            for (unsigned int j = 0; j < 9; ++j)
            {
              const unsigned int gj = f.group[j];
              if (gj >= f.first && gj < f.end)
                reduced[gi - f.first][gj - f.first] += gram[i][j];
              else if (gj >= f.end)
                f.bias[gi - f.first] += gram[i][j] * LAST_CODE;
            }
          }
          const unsigned int n = f.end - f.first;
          bool positive = true;
          for (unsigned int i = 0; positive && i < n; ++i)
          {
            for (unsigned int j = 0; j <= i; ++j)
            {
              double v = reduced[i][j];
              for (unsigned int m = 0; m < j; ++m)
                v -= f.lower[i][m] * f.lower[j][m];
              if (i == j && !(v > 0.0))
              {
                positive = false;
                break;
              }
              f.lower[i][j] = i == j ? std::sqrt(v) : v / f.lower[j][j];
            }
          }
          if (positive)
            result.push_back(f);
        }
      }
    }
    return result;
  }();
  return faces;
}

// Certify the continuous error polynomial using the convex hull property
// of its Bernstein coefficients. Subdivide where the control polygon is
// wider than the bound. If the bound is not proved, discard the curve.
inline bool ErrorBound(const std::array<double, 17>& error, unsigned int degree,
                       unsigned int depth)
{
  constexpr double limit = FIT_MAX_ERROR - 1e-10;
  bool within = true;
  for (unsigned int i = 0; i <= degree; ++i)
    within = within && std::abs(error[i]) <= limit;
  if (within)
    return true;
  if (!depth || std::abs(error[0]) > limit || std::abs(error[degree]) > limit)
    return false;

  auto row = error;
  std::array<double, 17> left{}, right{};
  left[0] = row[0];
  right[degree] = row[degree];
  for (unsigned int level = 1; level <= degree; ++level)
  {
    for (unsigned int i = 0; i <= degree - level; ++i)
      row[i] = (row[i] + row[i + 1]) * 0.5;
    left[level] = row[0];
    right[degree - level] = row[degree - level];
  }
  return ErrorBound(left, degree, depth - 1) && ErrorBound(right, degree, depth - 1);
}

inline bool CertifiedError(const std::array<double, 17>& original, unsigned int count,
                           const Codes& codes)
{
  std::array<double, 17> sent{};
  for (unsigned int i = 0; i < 9; ++i)
    sent[i + 1] = codes[i] * 4.0 / 1023.0;
  sent[10] = 1.0;
  const unsigned int degree = count + 1;
  // Degree elevation preserves the sent curve, so the difference is a
  // Bernstein polynomial of the same degree as the original.
  for (unsigned int d = 10; d < degree; ++d)
  {
    sent[d + 1] = sent[d];
    for (unsigned int i = d; i > 0; --i)
      sent[i] = (i * sent[i - 1] + (d + 1 - i) * sent[i]) / (d + 1);
  }
  for (unsigned int i = 0; i <= degree; ++i)
    sent[i] -= original[i];
  return ErrorBound(sent, degree, 12);
}

inline std::optional<Codes> MonotoneNine(const AVHDRPlusColorTransformParams& w,
                                        const Anchors& rhs)
{
  const unsigned int count = w.num_bezier_curve_anchors;
  if (count <= 9 || count > 15)
    return std::nullopt;
  std::array<double, 17> original{};
  for (unsigned int i = 0; i < count; ++i)
  {
    original[i + 1] = static_cast<double>(Coded(w.bezier_curve_anchors[i], 1023)) / 1023.0;
    if (original[i + 1] < original[i] || original[i + 1] > 1.0)
      return std::nullopt;
  }
  original[count + 1] = 1.0;

  const auto& gram = Tables().gram;
  std::optional<Codes> best;
  double bestScore = 0.0;
  for (const Face& face : Faces())
  {
    const unsigned int n = face.end - face.first;
    Anchors y{};
    for (unsigned int i = 0; i < 9; ++i)
      if (face.group[i] >= face.first && face.group[i] < face.end)
        y[face.group[i] - face.first] += rhs[i];
    for (unsigned int i = 0; i < n; ++i)
    {
      double v = y[i] - face.bias[i];
      for (unsigned int j = 0; j < i; ++j)
        v -= face.lower[i][j] * y[j];
      y[i] = v / face.lower[i][i];
    }
    for (unsigned int i = n; i-- > 0;)
    {
      double v = y[i];
      for (unsigned int j = i + 1; j < n; ++j)
        v -= face.lower[j][i] * y[j];
      y[i] = v / face.lower[i][i];
    }

    double previous = 0.0;
    Anchors sent{};
    Codes codes{};
    bool feasible = true;
    for (unsigned int i = 0; i < 9; ++i)
    {
      const unsigned int g = face.group[i];
      const double value = g < face.first ? 0.0 : g >= face.end ? LAST_CODE : y[g - face.first];
      if (!std::isfinite(value) || value < previous - 1e-10 || value > LAST_CODE + 1e-10)
      {
        feasible = false;
        break;
      }
      previous = std::clamp(value, 0.0, LAST_CODE);
      codes[i] = static_cast<uint8_t>(std::lround(previous * 1023.0 / 4.0));
      sent[i] = codes[i] * 4.0 / 1023.0;
    }
    if (!feasible || !std::is_sorted(codes.begin(), codes.end()) || (best && *best == codes))
      continue;

    // Compare the quantized candidates, not the fitted real-valued anchors.
    // The constant of the least-squares objective is common to all faces.
    double score = 0.0;
    for (unsigned int i = 0; i < 9; ++i)
    {
      double v = -2.0 * rhs[i];
      for (unsigned int j = 0; j < 9; ++j)
        v += gram[i][j] * sent[j];
      score += sent[i] * v;
    }
    if ((!best || score < bestScore) && CertifiedError(original, count, codes))
    {
      best = codes;
      bestScore = score;
    }
  }
  return best;
}
} // namespace FIT

/*!
 * \brief Hades: the nine anchors that the InfoFrame carries for a tone curve of more (SMPTE ST
 *        2094-40 allows 15 in application version 0)
 *
 * Above its knee point, the curve of ST 2094-40 is a Bezier curve: the Bernstein polynomials of
 * degree n, one more than its anchors, weighting 0, the anchors and 1. The InfoFrame has room for
 * nine anchors, a curve of degree 10. The first nine of more are the anchors of no such curve (a
 * curve of another degree weights each of its points otherwise), so the curve sent is the one of
 * degree 10, from 0 to 1, closest to the curve of the metadata: least squares over the FIT_POINTS
 * points of its range, its nine anchors solved from the normal equations. They are sent in 8 bits,
 * each the code nearest to it (255 at most: the display reads 4 times the code, in 10 bits), and
 * only when, checked in this order:
 *  - each is the value of an anchor (0 to 1023 in 10 bits);
 *  - the curve that they make is nowhere further from the curve of the metadata than
 *    FIT_MAX_ERROR, at the FIT_POINTS points: as close as the InfoFrame brings any curve of nine;
 *  - that curve never goes down;
 *  - they never go down from one to the next (the shape of the curves of HDR10+ video, which a
 *    display may take for granted; anchors that never go down make a curve that never goes down,
 *    but anchors that go down may still make one that does not).
 * \param why where the curve of nine is not sent: why, a fixed text for the log
 * \return their codes, PB18..PB26; nothing where the curve of nine is not sent
 */
inline std::optional<std::array<uint8_t, 9>> FitNineAnchors(const AVHDRPlusColorTransformParams& w,
                                                            const char** why,
                                                            std::optional<FIT::Anchors>* refit = nullptr)
{
  if (refit)
    refit->reset();
  const unsigned int count = w.num_bezier_curve_anchors;
  if (count > 15)
  {
    *why = "a tone curve of more Bezier curve anchors than SMPTE ST 2094-40 allows";
    return std::nullopt;
  }
  double anchors[15];
  for (unsigned int k = 0; k < count; ++k)
    anchors[k] = static_cast<double>(Coded(w.bezier_curve_anchors[k], 1023)) / 1023.0;

  const FIT::Table& f = FIT::Tables();
  // (the curve of the metadata at each point, and the right-hand side of the normal equations)
  std::array<double, FIT_POINTS> source;
  double rhs[9] = {};
  for (unsigned int j = 0; j < FIT_POINTS; ++j)
  {
    source[j] = FIT::Curve(anchors, count, static_cast<double>(j) / (FIT_POINTS - 1));
    const double rest = source[j] - f.basis[j][10];
    for (unsigned int i = 0; i < 9; ++i)
      rhs[i] += f.basis[j][i + 1] * rest;
  }
  // (the nine anchors: L y = rhs, then L^T x = y)
  double x[9];
  for (unsigned int i = 0; i < 9; ++i)
  {
    double s = rhs[i];
    for (unsigned int k = 0; k < i; ++k)
      s -= f.lower[i][k] * x[k];
    x[i] = s / f.lower[i][i];
  }
  for (unsigned int i = 9; i-- > 0;)
  {
    double s = x[i];
    for (unsigned int k = i + 1; k < 9; ++k)
      s -= f.lower[k][i] * x[k];
    x[i] = s / f.lower[i][i];
  }

  // (each in range as a value of an anchor, 10 bits; sent in 8 bits, the code nearest to it, 255 at
  // most, of which the display reads 4 times the code. Halfway between two codes it goes up, as a
  // curve of nine does, (v + 2) >> 2, taken within 1/10000 of a code: the anchors solved for a curve
  // of nine given as more are off by less than 1/1000000 of a 10-bit step, so that it goes out in the
  // same bytes)
  std::array<uint8_t, 9> codes{};
  double sent[11];
  sent[0] = 0.0;
  sent[10] = 1.0;
  for (unsigned int i = 0; i < 9; ++i)
  {
    const long long v = std::llround(x[i] * 1023.0);
    if (v < 0 || v > 1023)
    {
      *why = "a tone curve of more Bezier curve anchors than the nine its InfoFrame carries, whose "
             "closest curve of nine has an anchor out of range";
      return std::nullopt;
    }
    codes[i] = static_cast<uint8_t>(
        std::min<long long>(255, static_cast<long long>(std::floor(x[i] * 1023.0 / 4.0 + 0.5 + 1e-4))));
    sent[i + 1] = codes[i] * 4.0 / 1023.0;
  }
  // (the curve sent at each point: how far from the curve of the metadata, and whether it goes down)
  double before = 0.0;
  double worst = 0.0;
  bool down = false;
  for (unsigned int j = 0; j < FIT_POINTS; ++j)
  {
    double y = 0.0;
    for (unsigned int k = 0; k <= 10; ++k)
      y += f.basis[j][k] * sent[k];
    down = down || y < before - 1e-12;
    before = y;
    worst = std::max(worst, std::abs(y - source[j]));
  }
  if (worst > FIT_MAX_ERROR)
  {
    *why = "a tone curve of more Bezier curve anchors than the nine its InfoFrame carries, whose "
           "closest curve of nine is further from it than the InfoFrame's own coding moves a curve";
    return std::nullopt;
  }
  if (down)
  {
    *why = "a tone curve of more Bezier curve anchors than the nine its InfoFrame carries, whose "
           "closest curve of nine goes down";
    return std::nullopt;
  }
  for (unsigned int i = 1; i < 9; ++i)
  {
    if (codes[i] < codes[i - 1])
    {
      *why = "a tone curve of more Bezier curve anchors than the nine its InfoFrame carries, whose "
             "closest curve of nine has anchors that go down";
      if (refit)
      {
        FIT::Anchors right{};
        std::copy_n(rhs, 9, right.begin());
        *refit = right;
      }
      return std::nullopt;
    }
  }
  return codes;
}

/*!
 * \brief The payload of the HDR10+ vendor-specific InfoFrame of a picture, from its SMPTE ST
 *        2094-40 (application 4) metadata as FFmpeg gives it (AV_FRAME_DATA_DYNAMIC_HDR_PLUS,
 *        parsed from the ITU-T T.35 message of the picture in HEVC and AV1)
 *
 * The InfoFrame is defined by the HDR10+ specification, which HDR10+ Technologies gives to its
 * adopters only. Its layout and the coding of each field here are those of the GPL code that
 * CoreELEC (Amlogic) sends it with, read as data: hdmitx_set_hdr10plus_pkt() of
 * hdmitx20/hdmi_tx_main.c and hdr10_plus_hdmitx_vsif_parser() of amvecm/hdr/am_hdr10_plus.c,
 * common_drivers 207374d38afd:
 *  - PB4: the application version (2 bits) and the targeted system display maximum luminance
 *    in units of 32 cd/m2, rounded (5 bits, 31 from 976 cd/m2 up);
 *  - PB5: average_maxrgb; PB6..PB14: the nine percentiles of the distribution of maxRGB of the
 *    first window, each in units of 16/10000 and at most 255, except the third one of
 *    application version 1, which is given as it is coded (it is no percentile there: the HDR10+
 *    LLC specification has DistributionY100nit there, a percentage of pixels, and
 *    DistributionY99, a luminance, in the second place, as quietvoid quoted it in the CoreELEC
 *    forum, thread 51770, post 369; dvbridge_dvplus.h);
 *    in version 0, a tenth percentile replaces the ninth (see VSIF_PERCENTAGES);
 *  - PB15..PB17: the number of Bezier curve anchors (4 bits, 9 at most), the knee point x and
 *    y (10 bits each, of the 12 of the metadata); PB18..PB26: the anchors (8 of their 10
 *    bits); all of them 0 without tone mapping;
 *  - PB27: graphics overlay 0 (the picture is the video only; WithGraphicsOverlay() sets it
 *    where Kodi composes its GUI over the video) and no delay 1 (it is sent with the frame it
 *    is of).
 * Every field comes from the picture's own metadata of its first processing window; nothing is
 * made up. Nothing when there is no window, for an application version above 1, or for a
 * distribution of maxRGB that is not the one the InfoFrame carries (VSIF_PERCENTAGES): its
 * values would go out in the places of others. A tone curve of more than nine Bezier curve
 * anchors (SMPTE ST 2094-40 allows 15 in application version 0), as PB18..PB26 hold nine, goes
 * out as the curve of nine closest to it, where that one is as close to it as the InfoFrame
 * brings any curve (FitNineAnchors()). If only its anchor order is wrong, try a constrained
 * fit with ordered anchors and a certified continuous error bound (FIT::MonotoneNine());
 * otherwise nothing: the first nine of more are the anchors
 * of another curve, of a lower order, whose every point is weighted otherwise (the display gets
 * plain HDR10 instead, and the player maps the whole curve itself where it maps the picture).
 * why (may be nullptr): then why, a fixed text for the log; else nullptr.
 */
inline std::optional<Payload> MakeVsif(const AVDynamicHDRPlus& m, const char** why = nullptr)
{
  const char* unused = nullptr;
  if (!why)
    why = &unused;
  *why = nullptr;
  if (m.num_windows < 1)
  {
    *why = "the metadata have no processing window";
    return std::nullopt;
  }
  if (m.application_version > 1)
  {
    *why = "an application version above 1";
    return std::nullopt;
  }

  const AVHDRPlusColorTransformParams& w = m.params[0];
  // Hades: the entry of the distribution that each value of the InfoFrame is (DistributionFrom())
  const auto from = DistributionFrom(w);
  if (!from)
  {
    *why = "a distribution of maxRGB that is not the one its InfoFrame carries (the nine "
           "percentiles at 1, 5, 10, 25, 50, 75, 90, 95 and 99 %, or ten with 98 % before 99 %)";
    return std::nullopt;
  }
  // Hades: a tone curve of more anchors goes out as the curve of nine closest to it, or not at all
  std::optional<std::array<uint8_t, 9>> fitted;
  if (w.tone_mapping_flag && w.num_bezier_curve_anchors > 9)
  {
    std::optional<FIT::Anchors> refit;
    fitted = FitNineAnchors(w, why, &refit);
    // Only try the constrained fit when the closest curve was accurate and
    // increasing, but its individual anchors were not ordered.
    if (!fitted && refit)
    {
      fitted = FIT::MonotoneNine(w, *refit);
      if (fitted)
        *why = nullptr;
    }
    if (!fitted)
      return std::nullopt;
  }
  Payload p{};
  p[0] = 0x8B;
  p[1] = 0x84;
  p[2] = 0x90;

  const int64_t targeted = Coded(m.targeted_system_display_maximum_luminance, 1);
  const int64_t targetedCode = targeted < 1024 ? std::min<int64_t>(31, (targeted + 16) >> 5) : 31;
  p[3] = static_cast<uint8_t>(((m.application_version & 0x3) << 6) | ((targetedCode & 0x1F) << 1));

  p[4] = CodedMaxRgb(Coded(w.average_maxrgb, 100000));

  for (unsigned int i = 0; i < 9; ++i)
  {
    const int64_t coded = Coded(w.distribution_maxrgb[(*from)[i]].percentile, 100000);
    if (i == 2 && m.application_version != 0)
      p[5 + i] = static_cast<uint8_t>(std::min<int64_t>(255, coded));
    else
      p[5 + i] = CodedMaxRgb(coded);
  }

  if (w.tone_mapping_flag)
  {
    const unsigned int anchors = std::min<unsigned int>(w.num_bezier_curve_anchors, 9);
    const int64_t kneeX = std::min<int64_t>(1023, (Coded(w.knee_point_x, 4095) + 2) >> 2);
    const int64_t kneeY = std::min<int64_t>(1023, (Coded(w.knee_point_y, 4095) + 2) >> 2);
    p[14] = static_cast<uint8_t>(((anchors & 0xF) << 4) | ((kneeX >> 6) & 0xF));
    p[15] = static_cast<uint8_t>(((kneeX & 0x3F) << 2) | ((kneeY >> 8) & 0x3));
    p[16] = static_cast<uint8_t>(kneeY & 0xFF);
    for (unsigned int i = 0; i < anchors; ++i)
      p[17 + i] = fitted ? (*fitted)[i]
                         : static_cast<uint8_t>(std::min<int64_t>(
                               255, (Coded(w.bezier_curve_anchors[i], 1023) + 2) >> 2));
  }

  p[26] = 0x40;
  return p;
}

/*!
 * \brief Hades: what a payload says, for the player information: the values as the InfoFrame
 *        codes them (the layout of MakeVsif()), in cd/m2
 */
struct Shown
{
  unsigned int version = 0; //!< application version (PB4)
  unsigned int target = 0; //!< targeted system display maximum luminance: 0 not given; 992 means
                           //!< 976 or more (the code is in units of 32, 31 at most)
  unsigned int average = 0; //!< average_maxrgb, in units of 16 (PB5)
  unsigned int p99 = 0; //!< the 99th percentile of maxRGB (the ninth place, PB14), in units of 16
  unsigned int anchors = 0; //!< the Bezier curve anchors of the tone mapping, 0 for none
  bool overlay = false; //!< the graphics overlay flag (PB27, bit 7)
};

inline Shown Describe(const Payload& p)
{
  Shown s;
  s.version = p[3] >> 6;
  s.target = ((p[3] >> 1) & 0x1F) * 32u;
  s.average = p[4] * 16u;
  s.p99 = p[13] * 16u;
  s.anchors = p[14] >> 4;
  s.overlay = (p[26] & 0x80) != 0;
  return s;
}

/*!
 * \brief The payload with the graphics overlay flag (PB27, bit 7) set where overlay is true:
 *        the picture sent holds graphics composed over the video, which the metadata does not
 *        describe. Kodi sets it while it composes its GUI over the video (OSD, dialogs, menus),
 *        not for subtitles alone (CWinSystemGbm::SetHDR10Plus()). The GPL code of Amlogic,
 *        read as data, sends it 0 with the comment "only video, don't include graphic", and
 *        passes on what an HDMI source sends; what a display does with it is its own.
 */
inline Payload WithGraphicsOverlay(Payload p, bool overlay)
{
  p[26] = static_cast<uint8_t>(overlay ? (p[26] | 0x80) : (p[26] & ~0x80));
  return p;
}

/*!
 * \brief The HDR10+ InfoFrame of each picture of a stream across pictures without metadata of
 *        their own, as Hades does with the RPUs of Dolby Vision (CDVDVideoCodecFFmpeg)
 *
 * Fewer than MISSING_MAX pictures in a row without metadata keep the InfoFrame of the last one
 * that had it: the same scene, and no InfoFrame that comes and goes from one picture to the
 * next. MISSING_MAX in a row leave HDR10+ (the output is plain HDR10); it comes back after BACK
 * pictures in a row with metadata, twice as many each time it leaves again, up to BACK_MAX, so
 * that metadata that keeps coming and going does not switch the output back and forth. A stream
 * whose first pictures have none (fewer than MISSING_MAX) starts HDR10+ with the first that has.
 * After a flush (a seek), the first return asks for BACK pictures at most, as a first return of
 * the stream does: the stretch whose metadata came and went is another part of the video. The
 * count before the flush goes on from there, should it leave again.
 *
 * A stream may lack it: an AV1 one may not (HDR10+ AV1 Metadata Handling Specification v1.0.1,
 * 2.2.2: one HDR10+ metadata OBU for each shown frame), and FFmpeg's HEVC decoder gives the
 * metadata of the last SEI to the pictures after it until a flush. So this acts at the start of
 * a stream, after a seek, and where a stream does without.
 *
 * A picture whose metadata its InfoFrame cannot carry (MakeVsif() refused them) counts as one
 * without, but it has metadata of its own, which are not those of the last InfoFrame: that one
 * is not held over it, nor over the pictures without metadata after it (the curve of another
 * scene would go out for up to 11 pictures while the player maps the picture by its own). They
 * go out as plain HDR10, and HDR10+ goes on with the next picture whose InfoFrame can be made.
 */
class CGap
{
public:
  static constexpr unsigned int MISSING_MAX = 12;
  static constexpr unsigned int BACK = 48;
  static constexpr unsigned int BACK_MAX = 1440;

  /*!
   * \brief The InfoFrame of the next picture, whose own is own (nothing without metadata).
   *        refused: the picture has HDR10+ metadata that its InfoFrame cannot carry, and why
   *        (MakeVsif()): it counts as a picture without; the log says it once a stream.
   */
  std::optional<Payload> Picture(const std::optional<Payload>& own, const char* refused = nullptr)
  {
    m_message.clear();
    std::string told;
    if (!own && refused && !m_refusedTold)
    {
      m_refusedTold = true;
      told = std::string("the metadata of a picture of this video cannot go in its InfoFrame: ") +
             refused + "; such pictures go out as pictures without HDR10+ metadata";
    }
    std::optional<Payload> sent = Next(own, refused != nullptr);
    if (!told.empty())
      m_message = m_message.empty() ? told : told + "; " + m_message;
    return sent;
  }

  //! A flush (a seek): nothing of the pictures before is held
  void Flush()
  {
    m_missing = 0;
    m_present = 0;
    m_last.reset();
    m_lastStale = false;
    m_backAfterFlush = m_absent;
  }

  //! A new stream
  void Reset() { *this = CGap(); }

  //! What the last picture changed, for the log (empty for nothing)
  const std::string& Message() const { return m_message; }

private:
  std::optional<Payload> Next(const std::optional<Payload>& own, bool refused)
  {
    if (!own)
    {
      m_present = 0;
      // (Hades: metadata of its own that cannot go out: the last InfoFrame is not held over it)
      if (refused)
        m_lastStale = true;
      if (m_absent)
        return std::nullopt;
      if (++m_missing < MISSING_MAX)
        return m_lastStale ? std::nullopt : m_last;
      if (m_returns)
        m_back = std::min(m_back * 2, BACK_MAX);
      m_absent = true;
      if (m_last)
        m_message = std::to_string(MISSING_MAX) +
                    " pictures in a row without HDR10+ metadata: plain HDR10 until " +
                    std::to_string(m_back) + " in a row have it";
      m_last.reset();
      m_lastStale = false;
      return std::nullopt;
    }
    m_missing = 0;
    if (m_absent)
    {
      // (Hades: the first return after a flush, as a first return of the stream)
      const unsigned int back = m_backAfterFlush ? std::min(m_back, BACK) : m_back;
      if (++m_present < back)
        return std::nullopt;
      m_absent = false;
      m_backAfterFlush = false;
      ++m_returns;
      m_message = std::to_string(back) + " pictures in a row with HDR10+ metadata: HDR10+";
    }
    m_last = own;
    m_lastStale = false;
    return own;
  }

  std::optional<Payload> m_last;
  //! Hades: a picture after m_last had metadata of its own that its InfoFrame cannot carry
  bool m_lastStale = false;
  unsigned int m_missing = 0;
  unsigned int m_present = 0;
  unsigned int m_back = BACK;
  unsigned int m_returns = 0;
  bool m_absent = false;
  //! Hades: HDR10+ was left when a flush came, and has not come back since
  bool m_backAfterFlush = false;
  bool m_refusedTold = false; //!< Hades: a refusal of MakeVsif() was told in this stream
  std::string m_message;
};

/*!
 * \brief Hades: the HDR10+ metadata of each picture of a stream as the player maps it to the display
 *        itself (VideoPicture::hdr10PlusDynamic, dvbridge_plain::hdr10plus), across pictures without
 *        metadata of their own, as CGap holds its InfoFrame
 *
 * Fewer than MISSING_MAX pictures in a row without keep those of the last picture that had them (a
 * gap in a scene); from the MISSING_MAX-th on, none: those pictures are mapped by their static HDR10
 * metadata, so that no curve of a scene goes on being applied to pictures that may be of another. A
 * flush (a seek) and a new stream keep nothing: the first picture after them is mapped by its own, or
 * by the static metadata. (FFmpeg's HEVC decoder gives the metadata of the last SEI to the pictures
 * after it until a flush, CGap: in such a stream this acts at its start and after a seek.) The
 * pictures with the same metadata share one copy of them.
 */
class CMetadataHold
{
public:
  static constexpr unsigned int MISSING_MAX = CGap::MISSING_MAX;

  //! The metadata of the next picture, whose own are own (nullptr: none)
  std::shared_ptr<const AVDynamicHDRPlus> Picture(const AVDynamicHDRPlus* own)
  {
    if (own)
    {
      m_missing = 0;
      if (!m_last || std::memcmp(m_last.get(), own, sizeof(*own)) != 0)
        m_last = std::make_shared<const AVDynamicHDRPlus>(*own);
      return m_last;
    }
    if (!m_last)
      return nullptr;
    if (++m_missing < MISSING_MAX)
      return m_last;
    m_last.reset();
    m_missing = 0;
    return nullptr;
  }

  //! A flush (a seek), or a new stream: nothing of the pictures before is held
  void Flush()
  {
    m_last.reset();
    m_missing = 0;
  }

private:
  std::shared_ptr<const AVDynamicHDRPlus> m_last;
  unsigned int m_missing = 0;
};

/*!
 * \brief Hades: the HDR10+ metadata that a picture drawn natively takes to the bridge, which maps it by their tone
 *        curve in Dolby Vision Low-Latency (CDVBridgeGLES::Layer::hdr10plus): those that it holds
 *        (VideoPicture::hdr10PlusDynamic, CMetadataHold: its own, or the last picture's over a gap of fewer than
 *        MISSING_MAX), where its Dolby Vision metadata are made from them (HDR10+ sent as Dolby Vision,
 *        VideoPicture::doviFromHdr10Plus) and it is in PQ (HDR10+ is of SMPTE ST 2084); none for a picture whose
 *        Dolby Vision is its own (its HDR10+ beside it are left aside, as in Dolby Vision Standard) or that holds
 *        none
 */
inline const AVDynamicHDRPlus* ForDolbyVision(bool doviFromHdr10Plus, int transfer, const AVDynamicHDRPlus* held)
{
  return doviFromHdr10Plus && transfer == AVCOL_TRC_SMPTE2084 ? held : nullptr;
}

/*!
 * \brief Hades: the tone curve that the HDR10+ metadata of a picture carry (ST 2094-40 8.7, of its first
 *        processing window) and the display it is for (7.1, TargetedSystemDisplayMaximumLuminance), for
 *        the log: what the output of the video does with them (CurveTold())
 */
struct Curve
{
  bool curve = false; //!< tone_mapping_flag
  double target = 0; //!< cd/m2, 0 not given
  double kneeX = 0, kneeY = 0;
  unsigned int anchors = 0;
  unsigned int version = 0; //!< the application version
};

inline Curve CurveOf(const AVDynamicHDRPlus& m)
{
  Curve c;
  c.version = m.application_version;
  const AVRational t = m.targeted_system_display_maximum_luminance;
  c.target = t.den > 0 && t.num > 0 ? static_cast<double>(t.num) / t.den : 0.0;
  if (m.num_windows < 1)
    return c;
  const AVHDRPlusColorTransformParams& w = m.params[0];
  c.curve = w.tone_mapping_flag != 0;
  if (c.curve)
  {
    c.kneeX = w.knee_point_x.den > 0 ? static_cast<double>(w.knee_point_x.num) / w.knee_point_x.den : 0;
    c.kneeY = w.knee_point_y.den > 0 ? static_cast<double>(w.knee_point_y.num) / w.knee_point_y.den : 0;
    c.anchors = w.num_bezier_curve_anchors;
  }
  return c;
}

//! What the output of a video does with the HDR10+ metadata of its pictures (CurveTold())
enum class CurveWay
{
  //! the player maps the picture to the display or to SDR (the bridge: "HDR10 and HDR10+ adapted to
  //! the display", or the tone mapping method "Reference (BT.2390)" on an SDR output); its tone curve
  //! is applied where it is one the bridge takes, and the bridge's own note says how
  MAPPED,
  //! sent as Dolby Vision made from its HDR10+ statistics ("Play HDR10+ videos as Dolby Vision"), Standard: the
  //! display maps the picture
  DOLBY_VISION,
  //! Hades: ... in Dolby Vision Low-Latency, where Hades maps the picture: by its tone curve where it carries one
  //! that the bridge takes, else from the level 1 made from its statistics
  LOW_LATENCY,
  //! passed through as HDR10 with the HDR10+ InfoFrame of each picture
  INFOFRAME,
  //! passed through as HDR10 without HDR10+ (the display or its driver takes none, or the InfoFrame
  //! cannot carry these metadata)
  STATIC_ONLY,
  //! mapped to SDR by Kodi's own tone mapping (a method other than "Reference (BT.2390)")
  KODI_SDR,
};

/*!
 * \brief The line of the log that says what the output does with the tone curve of a video and the
 *        display it is made for, once a video, with its first picture that carries either; empty
 *        where there is nothing to say: neither is carried, or the picture is mapped by its curve (the
 *        bridge says that, and how: CDVBridgeGLES::LogNotes())
 * \param refused for MAPPED: why the bridge does not take the curve (dvbridge_hdr10plus_plain()),
 *        nullptr where it takes it
 */
inline std::string CurveTold(const Curve& c, CurveWay way, const char* refused = nullptr)
{
  if (!c.curve && !(c.target > 0))
    return {};
  if (way == CurveWay::MAPPED && c.curve && !refused)
    return {};
  char head[256];
  if (c.curve)
  {
    char target[64];
    if (c.target > 0)
      std::snprintf(target, sizeof(target), "a display of %.0f cd/m2", c.target);
    else
      std::snprintf(target, sizeof(target), "a display it does not name");
    std::snprintf(head, sizeof(head),
                  "this video's HDR10+ metadata carry a tone curve for %s (knee point %.4f, %.4f; "
                  "%u Bezier curve anchors)",
                  target, c.kneeX, c.kneeY, c.anchors);
  }
  else
    std::snprintf(head, sizeof(head),
                  "this video's HDR10+ metadata are made for a display of %.0f cd/m2 (they carry no "
                  "tone curve)",
                  c.target);
  std::string text = std::string("HDR10+: ") + head;
  switch (way)
  {
    case CurveWay::MAPPED:
      // (a curve the bridge does not take, or none: the statistics guide the mapping)
      if (c.curve)
        text += std::string("; the curve is not used: ") + (refused ? refused : "") +
                "; the picture is mapped by the curve of the mapping, from the brightest of each "
                "scene that its HDR10+ statistics give";
      else
        text += "; the picture is mapped by the curve of the mapping, from the brightest of each "
                "scene that its HDR10+ statistics give";
      break;
    case CurveWay::DOLBY_VISION:
      text += std::string("; Dolby Vision has no place for ") + (c.curve ? "a tone curve" : "it") +
              ", so it is not carried: each scene goes out with level 1 made from the HDR10+ "
              "statistics (the highest MaxSCL and the percentiles of maxRGB), and the TV maps it "
              "by its own curve (in Low-Latency, Hades maps the picture itself: " +
              (c.curve ? "by this curve, where it is one the bridge takes" : "from that level 1") +
              "). With \"Play HDR10+ videos as Dolby Vision\" off, \"HDR10 and HDR10+ adapted to the "
              "display\" has Hades map it by " +
              (c.curve ? "this curve" : "its HDR10+ statistics");
      break;
    case CurveWay::LOW_LATENCY:
      // Hades: in Low-Latency the curve is applied within Dolby Vision (the bridge's line says how)
      if (c.curve && !refused)
        text += "; in Dolby Vision Low-Latency Hades maps the picture to the display itself, and maps it "
                "by this curve, scene by scene, without leaving Dolby Vision (the bridge's line says how; "
                "a scene whose metadata carry no curve is mapped from the level 1 made from its HDR10+ "
                "statistics)";
      else if (c.curve)
        text += std::string("; in Dolby Vision Low-Latency Hades maps the picture to the display itself, "
                            "and this curve is not used: ") +
                refused +
                "; each scene is mapped from the level 1 made from its HDR10+ statistics (the highest "
                "MaxSCL and the percentiles of maxRGB)";
      else
        text += "; in Dolby Vision Low-Latency Hades maps each scene to the display from the level 1 made "
                "from its HDR10+ statistics (the highest MaxSCL and the percentiles of maxRGB)";
      break;
    case CurveWay::INFOFRAME:
      if (c.curve)
      {
        char carried[320];
        std::snprintf(carried, sizeof(carried),
                      "; it goes to the display in the HDR10+ InfoFrame of each picture, as the "
                      "InfoFrame carries it: the knee point in 10 of its 12 bits, %s in 8 of their "
                      "10 bits, the target in steps of 32 cd/m2 up to 976 and more",
                      c.anchors > 9 ? "the 9 anchors of the curve of nine closest to its curve"
                                    : "the anchors");
        text += carried;
      }
      else
        text += "; it goes to the display in the HDR10+ InfoFrame of each picture, in steps of 32 "
                "cd/m2 up to 976 and more";
      break;
    case CurveWay::STATIC_ONLY:
      text += std::string("; the display is not sent HDR10+ (it takes none, or its driver cannot "
                          "send it, or the InfoFrame cannot carry these metadata), so ") +
              (c.curve ? "the curve is" : "this is") +
              " not used: the display maps the picture from its static HDR10 metadata by its own "
              "curve. \"HDR10 and HDR10+ adapted to the display\" has Hades map it by " +
              (c.curve ? "this curve" : "its HDR10+ statistics");
      break;
    case CurveWay::KODI_SDR:
      text += std::string("; Kodi's own tone mapping maps the picture to SDR from its static HDR10 "
                          "metadata and does not use ") +
              (c.curve ? "the curve" : "them") +
              ": the tone mapping method \"Reference (BT.2390)\" maps it by " +
              (c.curve ? "this curve" : "its HDR10+ statistics");
      break;
  }
  return text;
}

} // namespace HDR10PLUS
} // namespace UTILS
} // namespace KODI
