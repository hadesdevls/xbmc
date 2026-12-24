/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplayModel.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

namespace KODI::WINDOWING::GBM::MEASURE
{

CTarget::CTarget(
    Transfer transfer, const Gamut& gamut, double white, const Vec& black, double light)
  : m_transfer(transfer),
    m_rgb(MatrixOf(gamut)),
    m_white(white),
    m_light(light),
    m_black(black)
{
  if (transfer == Transfer::PQ)
    m_top = PqSignal(white / light);
  if (transfer == Transfer::BT1886)
  {
    const double low = std::pow(std::clamp(black[1], 0.0, 0.5 * white), 1.0 / 2.4),
        high = std::pow(white, 1.0 / 2.4);
    m_a = std::pow(high - low, 2.4);
    m_b = low / (high - low);
  }
}

double CTarget::Share(double signal) const
{
  const double v = std::clamp(signal, 0.0, 1.0);
  switch (m_transfer)
  {
    case Transfer::GAMMA_22:
      return std::pow(v, 2.2);
    case Transfer::PQ:
      return std::min(PqLight(v) * m_light / m_white, 1.0);
    case Transfer::BT1886:
      if (m_b > 0.0)
      {
        const double black = m_a * std::pow(m_b, 2.4);
        return (m_a * std::pow(v + m_b, 2.4) - black) / (m_white - black);
      }
      [[fallthrough]];
    default:
      return std::pow(v, 2.4);
  }
}

Vec CTarget::Xyz(const Vec& signal) const
{
  const Vec light = m_rgb * Vec{Share(signal[0]), Share(signal[1]), Share(signal[2])};
  // (its black is there in all that is dark, and gives way to the light)
  return light * m_white + m_black * std::clamp(1.0 - light[1], 0.0, 1.0);
}

namespace
{

//! A symmetric positive matrix, by its lower triangle, as the product of one and its transpose.
//! false: it is not one
bool Cholesky(std::vector<double>& a, size_t n)
{
  for (size_t j = 0; j < n; ++j)
  {
    double* const row = &a[j * n];
    for (size_t i = 0; i < j; ++i)
    {
      double sum = row[i];
      const double* const other = &a[i * n];
      for (size_t k = 0; k < i; ++k)
        sum -= row[k] * other[k];
      row[i] = sum / other[i];
    }
    double left = row[j];
    for (size_t k = 0; k < j; ++k)
      left -= row[k] * row[k];
    if (!(left > 0.0))
      return false;
    row[j] = std::sqrt(left);
  }
  return true;
}

void SolveLower(const std::vector<double>& l, size_t n, double* x)
{
  for (size_t i = 0; i < n; ++i)
  {
    for (size_t k = 0; k < i; ++k)
      x[i] -= l[i * n + k] * x[k];
    x[i] /= l[i * n + i];
  }
}

void SolveUpper(const std::vector<double>& l, size_t n, double* x)
{
  for (size_t i = n; i-- > 0;)
  {
    x[i] /= l[i * n + i];
    for (size_t k = 0; k < i; ++k)
      x[k] -= l[i * n + k] * x[i];
  }
}

const double ROOT5 = std::sqrt(5.0);

//! Matern's of 5/2, of a distance over its length
double Kernel(double r)
{
  return (1.0 + ROOT5 * r + 5.0 / 3.0 * r * r) * std::exp(-ROOT5 * r);
}

//! The variance of the noise of a reading in ICtCp, and what no reading is nearer than (a tenth of
//! a visible step)
Vec ItpVariance(const Vec& xyz, const Noise& noise)
{
  const double by = noise.Of(xyz[1]) + 1e-9;
  const Vec here = ItpOf(xyz);
  Vec sum{1e-8, 1e-8, 1e-8};
  for (size_t j = 0; j < 3; ++j)
  {
    Vec other = xyz;
    other[j] += by;
    const Vec d = ItpOf(other) - here;
    for (size_t k = 0; k < 3; ++k)
      sum[k] += d[k] * d[k];
  }
  return sum;
}

} // namespace

double CDisplayModel::Even(double share, double reference)
{
  return PqSigned(share * reference);
}

double CDisplayModel::Share(double even, double reference)
{
  static const double zero = PqSignal(0.0);
  return PqLight(even + zero) / reference;
}

size_t CDisplayModel::Features(const Base& base, const Vec& signal,
                               std::array<double, FEATURES>& out)
{
  Vec h{};
  for (size_t c = 0; c < 3; ++c)
    h[c] = Share(base.curve[c](signal[c]), base.reference);
  out = {h[0], h[1], h[2]};
  if (!base.mixes)
    return 3;
  out[3] = h[0] * h[1];
  out[4] = h[1] * h[2];
  out[5] = h[0] * h[2];
  out[6] = h[0] * h[1] * h[2];
  out[7] = std::min(h[0], h[1]);
  out[8] = std::min(h[1], h[2]);
  out[9] = std::min(h[0], h[2]);
  out[10] = std::min({h[0], h[1], h[2]});
  return FEATURES;
}

Vec CDisplayModel::BaseXyz(const Base& base, const Vec& signal)
{
  std::array<double, FEATURES> f;
  const size_t n = Features(base, signal, f);
  Vec sum = base.black;
  for (size_t i = 0; i < n; ++i)
    sum = sum + base.light[i] * f[i];
  return sum;
}

bool CDisplayModel::FitBase(const std::vector<Sample>& samples, const Noise& noise, double top,
                            bool mixes, Base& out)
{
  out = Base{};
  out.mixes = mixes;
  size_t blacks = 0;
  double most = 0.0;
  for (const Sample& s : samples)
  {
    most = std::max(most, s.xyz[1]);
    if (s.signal == Vec{})
    {
      out.black = out.black + s.xyz;
      ++blacks;
    }
  }
  if (blacks == 0 || !(most > 0.0))
    return false;
  out.black = out.black * (1.0 / static_cast<double>(blacks));
  out.reference = most;

  // each primary alone at its top, and with it how much light of each there is in any reading
  std::array<Vec, 3> full{};
  for (size_t c = 0; c < 3; ++c)
  {
    size_t fulls = 0;
    for (const Sample& s : samples)
      if (s.signal[(c + 1) % 3] == 0.0 && s.signal[(c + 2) % 3] == 0.0 && s.signal[c] >= top - 1e-9)
      {
        full[c] = full[c] + s.xyz - out.black;
        ++fulls;
      }
    if (fulls == 0)
      return false;
    full[c] = full[c] * (1.0 / static_cast<double>(fulls));
  }
  const Mat mix = Columns(full[0], full[1], full[2]);
  if (!(std::abs(Determinant(mix)) > 1e-6 * most * most * most))
    return false;
  const Mat unmix = Inverse(mix);

  // The curve of each primary. The greys are many, and say its shape; the primary alone, at some
  // lights, how far from that it is by itself (a display with a white pixel is far)
  const auto points = [&](size_t c, bool alone)
  {
    std::vector<std::pair<double, double>> all{{0.0, 0.0}};
    for (const Sample& s : samples)
    {
      const bool grey = s.signal[0] == s.signal[1] && s.signal[1] == s.signal[2];
      const bool one = s.signal[(c + 1) % 3] == 0.0 && s.signal[(c + 2) % 3] == 0.0;
      if (s.signal[c] > 0.0 && (alone ? one : grey))
      {
        const double share = alone ? Dot(s.xyz - out.black, full[c]) / Dot(full[c], full[c])
            : (unmix * (s.xyz - out.black))[c];
        all.emplace_back(s.signal[c], Even(std::clamp(share, 0.0, 2.0), out.reference));
      }
    }
    std::ranges::sort(all);
    // (noise in the dark, or a display that is flat at its end: it never goes down)
    for (size_t i = 1; i < all.size(); ++i)
      all[i].second = std::max(all[i].second, all[i - 1].second);
    return all;
  };
  for (size_t c = 0; c < 3; ++c)
  {
    std::vector<std::pair<double, double>> own = points(c, true), shape = points(c, false);
    if (own.size() < 4)
      return false;
    if (shape.size() >= 6)
    {
      const CCurve greys(shape);
      for (auto& [at, value] : own)
        value -= greys(at);
      const CCurve apart(own);
      std::vector<std::pair<double, double>> both;
      for (const auto& [at, value] : shape)
        both.emplace_back(at, value + apart(at));
      if (shape.back().first < top - 1e-9)
        both.emplace_back(top, greys(top) + apart(top));
      for (size_t i = 1; i < both.size(); ++i)
        both[i].second = std::max(both[i].second, both[i - 1].second);
      own = std::move(both);
    }
    out.curve[c] = CCurve(own);
  }

  // the light of each feature: least squares, each reading by how well it is known, and the
  // primaries more by what they gave alone than the mixes, which are nothing unless the readings
  // say so
  const size_t n = mixes ? FEATURES : 3;
  std::vector<double> normal(n * n, 0.0);
  std::vector<Vec> right(n);
  for (const Sample& s : samples)
  {
    std::array<double, FEATURES> f;
    Features(out, s.signal, f);
    const double sd = std::hypot(noise.Of(s.xyz[1]), 0.004 * s.xyz[1], 1e-4 * most),
        w = 1.0 / (sd * sd);
    for (size_t i = 0; i < n; ++i)
    {
      for (size_t j = 0; j <= i; ++j)
        normal[i * n + j] += w * f[i] * f[j];
      right[i] = right[i] + (s.xyz - out.black) * (w * f[i]);
    }
  }
  for (size_t i = 0; i < n; ++i)
  {
    const double doubt = i < 3 ? 10.0 * most : 0.3 * most;
    normal[i * n + i] += 1.0 / (doubt * doubt);
  }
  if (!Cholesky(normal, n))
    return false;
  out.light.assign(n, {});
  for (size_t k = 0; k < 3; ++k)
  {
    std::vector<double> x(n);
    for (size_t i = 0; i < n; ++i)
      x[i] = right[i][k];
    SolveLower(normal, n, x.data());
    SolveUpper(normal, n, x.data());
    for (size_t i = 0; i < n; ++i)
      out.light[i][k] = x[i];
  }
  return true;
}

double CDisplayModel::Learn(const std::vector<Sample>& samples, const Noise& noise)
{
  const size_t n = samples.size();
  std::vector<Vec> left(n), variance(n);
  Vec spread{};
  for (size_t i = 0; i < n; ++i)
  {
    left[i] = ItpOf(samples[i].xyz) - ItpOf(BaseXyz(m_base, samples[i].signal));
    // (the shades of black are of its base, which is made of them: a reading of it is no news)
    variance[i] = ItpVariance(samples[i].xyz, noise);
    for (size_t k = 0; k < 3; ++k)
      spread[k] += left[i][k] * left[i][k] / static_cast<double>(n);
  }
  m_at.resize(n);
  for (size_t i = 0; i < n; ++i)
    m_at[i] = samples[i].signal;

  // how smooth it is, and how much there is of it: what makes the readings the least surprising
  double best = -std::numeric_limits<double>::infinity();
  std::vector<double> shape(n * n), matrix(n * n);
  Vec amount{};
  const auto fill = [&](double length)
  {
    for (size_t i = 0; i < n; ++i)
      for (size_t j = 0; j <= i; ++j)
      {
        const Vec d = m_at[i] - m_at[j];
        shape[i * n + j] = Kernel(std::sqrt(Dot(d, d)) / length);
      }
  };
  const auto factor = [&](size_t k, double by)
  {
    for (size_t i = 0; i < n; ++i)
      for (size_t j = 0; j <= i; ++j)
        matrix[i * n + j] = by * shape[i * n + j];
    for (size_t i = 0; i < n; ++i)
      matrix[i * n + i] += variance[i][k];
    return Cholesky(matrix, n);
  };
  std::vector<double> x(n);
  for (const double share : {0.15, 0.25, 0.4, 0.7, 1.2, 2.5})
  {
    const double length = share * m_top;
    fill(length);
    double all = 0.0;
    Vec chosen{};
    for (size_t k = 0; k < 3; ++k)
    {
      double top = -std::numeric_limits<double>::infinity();
      for (const double times : {0.03, 0.2, 1.0, 5.0, 25.0})
      {
        const double by = times * spread[k] + 1e-10;
        if (!factor(k, by))
          continue;
        for (size_t i = 0; i < n; ++i)
          x[i] = left[i][k];
        SolveLower(matrix, n, x.data());
        double likely = 0.0;
        for (size_t i = 0; i < n; ++i)
          likely -= 0.5 * x[i] * x[i] + std::log(matrix[i * n + i]);
        if (likely > top)
        {
          top = likely;
          chosen[k] = by;
        }
      }
      all += top;
    }
    if (all > best)
    {
      best = all;
      m_length = length;
      amount = chosen;
    }
  }
  if (!std::isfinite(best))
    return std::numeric_limits<double>::infinity();

  fill(m_length);
  m_weight.assign(n, {});
  std::vector<Vec> guess(n);
  for (size_t k = 0; k < 3; ++k)
  {
    if (!factor(k, amount[k]))
      return std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < n; ++i)
      x[i] = left[i][k];
    SolveLower(matrix, n, x.data());
    SolveUpper(matrix, n, x.data());
    for (size_t i = 0; i < n; ++i)
      m_weight[i][k] = x[i] * amount[k];
    // each one guessed from the others (Rasmussen and Williams, 5.12)
    std::vector<double> one(n);
    for (size_t i = 0; i < n; ++i)
    {
      std::ranges::fill(one, 0.0);
      one[i] = 1.0;
      SolveLower(matrix, n, one.data());
      double inverse = 0.0;
      for (size_t j = i; j < n; ++j)
        inverse += one[j] * one[j];
      guess[i][k] = x[i] / inverse;
    }
  }
  m_apart.clear();
  for (const Vec& g : guess)
    m_apart.push_back(720.0 * std::sqrt(Dot(g, g)));
  return std::accumulate(m_apart.begin(), m_apart.end(), 0.0) / static_cast<double>(n);
}

bool CDisplayModel::Fit(const std::vector<Sample>& samples, const Noise& noise, double top)
{
  m_top = top;
  std::optional<CDisplayModel> best;
  for (const bool mixes : {false, true})
  {
    CDisplayModel one;
    one.m_top = top;
    if (!FitBase(samples, noise, top, mixes, one.m_base))
      return false;
    one.m_guess = one.Learn(samples, noise);
    // (the plain one unless the other is clearly better)
    if (std::isfinite(one.m_guess) && (!best || one.m_guess < 0.9 * best->m_guess))
      best = std::move(one);
  }
  if (!best)
    return false;
  *this = std::move(*best);
  return true;
}

Vec CDisplayModel::Itp(const Vec& signal, Mat* change) const
{
  const Vec base = ItpOf(BaseXyz(m_base, signal));
  Vec sum = base;
  if (change)
  {
    // (the base by a small step, towards the middle at the ends)
    for (size_t c = 0; c < 3; ++c)
    {
      const double step = signal[c] > 0.5 * m_top ? -1e-4 : 1e-4;
      Vec other = signal;
      other[c] += step;
      const Vec d = (ItpOf(BaseXyz(m_base, other)) - base) * (1.0 / step);
      for (size_t k = 0; k < 3; ++k)
        (*change)[k][c] = d[k];
    }
  }
  const double by = 1.0 / m_length;
  for (size_t i = 0; i < m_at.size(); ++i)
  {
    const Vec d = (signal - m_at[i]) * by;
    const double r = ROOT5 * std::sqrt(Dot(d, d)), e = std::exp(-r);
    sum = sum + m_weight[i] * ((1.0 + r + r * r / 3.0) * e);
    if (change)
    {
      const double slope = -5.0 / 3.0 * (1.0 + r) * e * by;
      for (size_t k = 0; k < 3; ++k)
        for (size_t c = 0; c < 3; ++c)
          (*change)[k][c] += m_weight[i][k] * slope * d[c];
    }
  }
  return sum;
}

Vec CDisplayModel::Start(const Vec& xyz) const
{
  // as if its light were the sum of its three primaries
  const Mat mix = Columns(m_base.light[0], m_base.light[1], m_base.light[2]);
  const Vec light = Inverse(mix) * (xyz - m_base.black);
  Vec at{};
  for (size_t c = 0; c < 3; ++c)
  {
    const double share = std::isfinite(light[c]) ? std::clamp(light[c], 0.0, 1.0) : 0.5;
    // (not from the very end of its curve, where it is flat and says nothing of which way to go)
    at[c] = std::clamp(m_base.curve[c].Where(Even(share, m_base.reference)), 0.04 * m_top, m_top);
  }
  return at;
}

double CDisplayModel::Search(const Vec& itp, Vec& at) const
{
  Mat change{};
  Vec away = Itp(at, &change) - itp;
  double error = Dot(away, away), doubt = 1e-6;
  for (int round = 0; round < 24 && error > 1e-14; ++round)
  {
    // downhill, and which of them cannot go further that way
    Vec down{};
    Mat normal{};
    for (size_t a = 0; a < 3; ++a)
    {
      for (size_t k = 0; k < 3; ++k)
        down[a] -= change[k][a] * away[k];
      for (size_t b = 0; b < 3; ++b)
        for (size_t k = 0; k < 3; ++k)
          normal[a][b] += change[k][a] * change[k][b];
    }
    for (size_t a = 0; a < 3; ++a)
      if ((at[a] <= 0.0 && down[a] < 0.0) || (at[a] >= m_top && down[a] > 0.0))
      {
        down[a] = 0.0;
        for (size_t b = 0; b < 3; ++b)
          normal[a][b] = normal[b][a] = 0.0;
        normal[a][a] = 1.0;
      }
    if (Dot(down, down) < 1e-18)
      break;
    bool better = false;
    double moved = 0.0;
    for (int less = 0; less < 10 && !better; ++less, doubt = std::max(doubt * 8.0, 1e-6))
    {
      Mat m = normal;
      for (size_t a = 0; a < 3; ++a)
        m[a][a] += doubt * (normal[a][a] + 1e-4);
      const Vec step = Inverse(m) * down;
      if (!Finite(step))
        continue;
      Vec next{};
      for (size_t a = 0; a < 3; ++a)
        next[a] = std::clamp(at[a] + step[a], 0.0, m_top);
      Mat then{};
      const Vec gap = Itp(next, &then) - itp;
      if (const double now = Dot(gap, gap); now < error)
      {
        moved = std::abs(next[0] - at[0]) + std::abs(next[1] - at[1]) + std::abs(next[2] - at[2]);
        at = next;
        away = gap;
        change = then;
        error = now;
        better = true;
        doubt = std::max(doubt * 0.02, 1e-9);
      }
    }
    if (!better || moved < 1e-6)
      break;
  }
  return error;
}

Vec CDisplayModel::SignalFor(const Vec& xyz, const Vec* near) const
{
  const Vec itp = ItpOf(xyz);
  Vec best = Start(xyz);
  const double error = Search(itp, best);
  // (a colour that the display does not have may have more than one that is the nearest by its
  // surroundings)
  if (near && error > std::pow(0.5 / 720.0, 2))
  {
    Vec other = *near;
    for (double& one : other)
      one = std::clamp(one, 0.04 * m_top, m_top);
    if (Search(itp, other) < 0.99 * error)
      return other;
  }
  return best;
}

} // namespace KODI::WINDOWING::GBM::MEASURE
