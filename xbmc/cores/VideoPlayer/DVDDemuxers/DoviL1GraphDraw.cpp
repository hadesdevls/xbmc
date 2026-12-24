/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// The parts of CL1Graph without Kodi's services (series, image, keeping): built into the tests as they are

#include "DoviL1Graph.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <numbers>
#include <numeric>

namespace KODI::DOVI
{
namespace
{
constexpr char MAGIC[4] = {'H', 'L', '1', 'G'};
constexpr uint32_t VERSION = 1;
constexpr size_t MAX_BUCKETS = 48 * 3600; // two days of film: anything longer is not a film

void PutU32(std::string& s, uint32_t v)
{
  for (int i = 0; i < 4; ++i)
    s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
uint32_t GetU32(const std::string& s, size_t at)
{
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i)
    v |= static_cast<uint32_t>(static_cast<uint8_t>(s[at + i])) << (8 * i);
  return v;
}

// PQ codes (12 bit) of the lines drawn across the graph: 100, 1000 and 4000 nits (SMPTE ST 2084)
constexpr uint16_t LINES_PQ[] = {2081, 3079, 3696};
} // namespace

void CL1Graph::Add(L1Series& series, double seconds, uint16_t maxPq, uint16_t avgPq)
{
  if (!(seconds >= 0.0) || seconds >= static_cast<double>(MAX_BUCKETS))
    return;
  const size_t i = static_cast<size_t>(seconds);
  if (series.buckets.size() <= i)
    series.buckets.resize(i + 1);
  L1Series::Bucket& b = series.buckets[i];
  b.maxPq = std::max(b.maxPq, std::min<uint16_t>(maxPq, 4095));
  b.avgSum += std::min<uint16_t>(avgPq, 4095);
  b.count++;
  series.frames++;
}

void CL1Graph::Finish(L1Series& series)
{
  uint64_t sum = 0;
  uint64_t count = 0;
  series.peakPq = 0;
  for (const auto& b : series.buckets)
  {
    series.peakPq = std::max(series.peakPq, b.maxPq);
    sum += b.avgSum;
    count += b.count;
  }
  series.meanAvgPq = count ? static_cast<double>(sum) / static_cast<double>(count) : 0.0;
}

std::vector<uint8_t> CL1Graph::Draw(const L1Series& series, double duration, int width, int height)
{
  std::vector<uint8_t> px(static_cast<size_t>(std::max(width, 0)) * std::max(height, 0) * 4, 0);
  if (width < 2 || height < 2)
    return px;
  const auto columns = static_cast<size_t>(width);

  // each column: the brightest frame of its seconds, and the mean light of their frames (-1: none came)
  std::vector<double> peak(columns, -1.0);
  std::vector<double> mean(columns, -1.0);
  const auto& seconds = series.buckets;
  const double span = std::max(duration, static_cast<double>(seconds.size()));
  const double step = span / width;
  for (size_t x = 0; x < columns && !seconds.empty(); ++x)
  {
    if (step < 1.0)
    {
      // (a short film: a second is wider than a column, and goes into the next one)
      const double at = (static_cast<double>(x) + 0.5) * step;
      const auto here = static_cast<size_t>(at);
      if (here >= seconds.size() || !seconds[here].count)
        continue;
      const double to = at - static_cast<double>(here) - 0.5; // from the middle of the second
      const size_t next =
          to < 0.0 ? (here ? here - 1 : here) : std::min(here + 1, seconds.size() - 1);
      const auto& a = seconds[here];
      const auto& b = seconds[next].count ? seconds[next] : a;
      const double part = 0.5 - 0.5 * std::cos(std::numbers::pi * std::abs(to));
      peak[x] = a.maxPq + (static_cast<double>(b.maxPq) - a.maxPq) * part;
      mean[x] = a.AvgPq() + (static_cast<double>(b.AvgPq()) - a.AvgPq()) * part;
      continue;
    }
    const auto from = static_cast<size_t>(static_cast<double>(x) * step);
    const size_t to = std::max(from + 1, static_cast<size_t>(static_cast<double>(x + 1) * step));
    uint64_t sum = 0;
    uint64_t count = 0;
    for (size_t i = from; i < to && i < seconds.size(); ++i)
    {
      if (!seconds[i].count)
        continue;
      peak[x] = std::max(peak[x], static_cast<double>(seconds[i].maxPq));
      sum += seconds[i].avgSum;
      count += seconds[i].count;
    }
    if (count)
      mean[x] = static_cast<double>(sum) / static_cast<double>(count);
  }

  // Soft, and true: a peak is first made as wide as what it is softened with, so that none is drawn lower than it is
  const int reach = std::max(1, width / 680);
  const auto over = [&](const std::vector<double>& of, auto&& with)
  {
    std::vector<double> out(columns, -1.0);
    for (int x = 0; x < width; ++x)
    {
      if (of[static_cast<size_t>(x)] < 0.0)
        continue;
      // (up to where nothing came, on either side)
      int first = x;
      int last = x;
      while (first > 0 && first > x - reach && of[static_cast<size_t>(first - 1)] >= 0.0)
        --first;
      while (last < width - 1 && last < x + reach && of[static_cast<size_t>(last + 1)] >= 0.0)
        ++last;
      out[static_cast<size_t>(x)] = with(of.begin() + first, of.begin() + last + 1);
    }
    return out;
  };
  const auto most = [](auto first, auto last) { return *std::max_element(first, last); };
  const auto average = [](auto first, auto last)
  { return std::accumulate(first, last, 0.0) / static_cast<double>(last - first); };
  peak = over(over(peak, most), average);
  mean = over(mean, average);

  // The colours of the video analyser (GUIDialogHadesScopes.cpp): the light of the film, and the warm one of Hades for
  // the average. Each is stronger towards the top of the scale, and the first has a line along it
  struct Colour
  {
    double r, g, b;
  };
  constexpr Colour LINE{255.0, 255.0, 255.0};
  constexpr Colour FILM{142.0, 153.0, 173.0};
  constexpr Colour CREST{201.0, 209.0, 224.0};
  constexpr Colour WARM{255.0, 222.0, 179.0};
  const double tall = height;
  const double line = std::max(1.0, tall / 148.0);
  // how many rows a PQ code is high: 4095, 10000 nits, is all of them
  const auto rows = [&](double pq) { return std::max(pq / 4095.0 * tall, line); };
  for (int x = 0; x < width; ++x)
  {
    const double top = peak[static_cast<size_t>(x)];
    const double middle = mean[static_cast<size_t>(x)];
    // (the line joins the columns beside this one, or it would break where the light changes at once)
    double low = top;
    for (const int beside : {x - 1, x + 1})
      if (beside >= 0 && beside < width && peak[static_cast<size_t>(beside)] >= 0.0)
        low = std::min(low, peak[static_cast<size_t>(beside)]);
    for (int y = 0; y < height; ++y)
    {
      const double foot = tall - 1.0 - y; // the rows below this one
      double alpha = 0.0;
      Colour at{0.0, 0.0, 0.0};
      const auto lay = [&](const Colour& colour, double much)
      {
        if (much <= 0.0)
          return;
        const double under = alpha * (1.0 - much);
        const double all = much + under;
        at = {(colour.r * much + at.r * under) / all, (colour.g * much + at.g * under) / all,
              (colour.b * much + at.b * under) / all};
        alpha = all;
      };
      // how much of this row is between two heights
      const auto between = [&](double from, double to)
      { return std::clamp(std::min(to, foot + 1.0) - std::max(from, foot), 0.0, 1.0); };
      for (const uint16_t pq : LINES_PQ)
      {
        const double at100 = std::round(pq / 4095.0 * tall);
        lay(LINE, 0.11 * between(at100 - line, at100));
      }
      lay(LINE, 0.18 * between(0.0, line));
      const double strong = foot / tall;
      if (top >= 0.0)
      {
        lay(FILM, between(0.0, rows(top)) * (0.42 + 0.5 * strong));
        lay(CREST, 0.9 * between(rows(low) - 1.5 * line, rows(top)));
      }
      if (middle >= 0.0)
        lay(WARM, between(0.0, rows(middle)) * (0.8 + 0.2 * strong));
      uint8_t* p = &px[(static_cast<size_t>(y) * columns + static_cast<size_t>(x)) * 4];
      p[0] = static_cast<uint8_t>(std::lround(at.b));
      p[1] = static_cast<uint8_t>(std::lround(at.g));
      p[2] = static_cast<uint8_t>(std::lround(at.r));
      p[3] = static_cast<uint8_t>(std::lround(alpha * 255.0));
    }
  }
  return px;
}

std::string CL1Graph::Serialize(const L1Series& series)
{
  std::string s(MAGIC, sizeof(MAGIC));
  PutU32(s, VERSION);
  PutU32(s, static_cast<uint32_t>(series.buckets.size()));
  for (const auto& b : series.buckets)
  {
    PutU32(s, b.maxPq);
    PutU32(s, b.avgSum);
    PutU32(s, b.count);
  }
  return s;
}

bool CL1Graph::Deserialize(const std::string& data, L1Series& series)
{
  if (data.size() < 12 || std::memcmp(data.data(), MAGIC, sizeof(MAGIC)) != 0 ||
      GetU32(data, 4) != VERSION)
    return false;
  const uint32_t n = GetU32(data, 8);
  if (n > MAX_BUCKETS || data.size() != 12 + static_cast<size_t>(n) * 12)
    return false;
  L1Series out;
  out.buckets.resize(n);
  for (uint32_t i = 0; i < n; ++i)
  {
    const size_t at = 12 + static_cast<size_t>(i) * 12;
    const uint32_t maxPq = GetU32(data, at);
    if (maxPq > 4095)
      return false;
    out.buckets[i].maxPq = static_cast<uint16_t>(maxPq);
    out.buckets[i].avgSum = GetU32(data, at + 4);
    out.buckets[i].count = GetU32(data, at + 8);
    out.frames += out.buckets[i].count;
  }
  Finish(out);
  series = std::move(out);
  return true;
}

} // namespace KODI::DOVI
