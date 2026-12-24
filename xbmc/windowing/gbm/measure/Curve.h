/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::GBM::MEASURE
{

/*!
 * \brief Hades: a curve through points, that goes up where they do and never past them (the
 *        monotone cubic of Fritsch and Carlson, 1980, with Brodlie's slopes, as in Fritsch and
 *        Butland, 1984).
 *
 * Past its first and last points it stays at them.
 */
class CCurve
{
public:
  CCurve() = default;
  explicit CCurve(std::vector<std::pair<double, double>> points) : m_at(std::move(points))
  {
    std::ranges::sort(m_at);
    // (two of the same place: their mean)
    std::vector<std::pair<double, double>> one;
    for (size_t i = 0; i < m_at.size();)
    {
      double sum = 0.0;
      const size_t first = i;
      for (; i < m_at.size() && m_at[i].first - m_at[first].first < 1e-9; ++i)
        sum += m_at[i].second;
      one.emplace_back(m_at[first].first, sum / static_cast<double>(i - first));
    }
    m_at = std::move(one);
    const size_t n = m_at.size();
    m_slope.assign(n, 0.0);
    if (n < 2)
      return;
    std::vector<double> h(n - 1), d(n - 1);
    for (size_t i = 0; i + 1 < n; ++i)
    {
      h[i] = m_at[i + 1].first - m_at[i].first;
      d[i] = (m_at[i + 1].second - m_at[i].second) / h[i];
    }
    for (size_t i = 1; i + 1 < n; ++i)
      if (d[i - 1] * d[i] > 0.0)
      {
        const double a = 2.0 * h[i] + h[i - 1], b = h[i] + 2.0 * h[i - 1];
        m_slope[i] = (a + b) / (a / d[i - 1] + b / d[i]);
      }
    const auto end = [](double h0, double h1, double d0, double d1)
    {
      const double s = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
      if (s * d0 <= 0.0)
        return 0.0;
      return d0 * d1 <= 0.0 && std::abs(s) > 3.0 * std::abs(d0) ? 3.0 * d0 : s;
    };
    m_slope[0] = n == 2 ? d[0] : end(h[0], h[1], d[0], d[1]);
    m_slope[n - 1] = n == 2 ? d[0] : end(h[n - 2], h[n - 3], d[n - 2], d[n - 3]);
  }

  bool Empty() const { return m_at.empty(); }
  const std::vector<std::pair<double, double>>& Points() const { return m_at; }

  double operator()(double x) const
  {
    if (m_at.empty())
      return x;
    if (x <= m_at.front().first)
      return m_at.front().second;
    if (x >= m_at.back().first)
      return m_at.back().second;
    const size_t i = Before(x);
    const double h = m_at[i + 1].first - m_at[i].first, t = (x - m_at[i].first) / h;
    const double a = m_at[i].second, b = m_at[i + 1].second;
    const double sa = m_slope[i] * h, sb = m_slope[i + 1] * h;
    return a + t * (sa + t * (3.0 * (b - a) - 2.0 * sa - sb + t * (2.0 * (a - b) + sa + sb)));
  }

  //! Where a curve that never goes down has this value: the first place, held at its ends
  double Where(double y) const
  {
    if (m_at.empty())
      return y;
    double low = m_at.front().first, high = m_at.back().first;
    if (y <= m_at.front().second)
      return low;
    if (y >= m_at.back().second)
    {
      // (a curve that is flat at its end: where it gets there)
      for (size_t i = m_at.size() - 1; i > 0 && m_at[i - 1].second >= m_at.back().second; --i)
        high = m_at[i - 1].first;
      return high;
    }
    for (int i = 0; i < 48; ++i)
    {
      const double middle = 0.5 * (low + high);
      ((*this)(middle) < y ? low : high) = middle;
    }
    return 0.5 * (low + high);
  }

private:
  size_t Before(double x) const
  {
    const auto after = std::ranges::upper_bound(m_at, x, {}, &std::pair<double, double>::first);
    return static_cast<size_t>(after - m_at.begin()) - 1;
  }

  std::vector<std::pair<double, double>> m_at;
  std::vector<double> m_slope;
};

} // namespace KODI::WINDOWING::GBM::MEASURE
