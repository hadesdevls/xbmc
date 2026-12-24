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
  std::vector<uint8_t> px(static_cast<size_t>(width) * height * 4, 0);
  if (width < 2 || height < 2)
    return px;
  const auto put = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
  {
    if (x < 0 || y < 0 || x >= width || y >= height)
      return;
    uint8_t* p = &px[(static_cast<size_t>(y) * width + x) * 4];
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
  };
  // row of a PQ code: 0 at the bottom, 4095 (10000 nits) at the top
  const auto row = [&](unsigned int pq)
  { return height - 1 - static_cast<int>(std::lround(pq / 4095.0 * (height - 1))); };

  // the background, and the lines of 100, 1000 and 4000 nits
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      put(x, y, 0, 0, 0, 150);
  for (const uint16_t pq : LINES_PQ)
    for (int x = 0; x < width; x += 2)
      put(x, row(pq), 140, 140, 140, 200);

  const double span = std::max(duration, static_cast<double>(series.buckets.size()));
  if (span <= 0.0 || series.buckets.empty())
    return px;
  // each column: the brightest frame of the seconds it spans, and the mean light of their frames
  int lastTop = -1;
  for (int x = 0; x < width; ++x)
  {
    const size_t from = static_cast<size_t>(x * span / width);
    const size_t to = std::max(from + 1, static_cast<size_t>((x + 1) * span / width));
    uint16_t maxPq = 0;
    uint64_t sum = 0;
    uint64_t count = 0;
    for (size_t i = from; i < to && i < series.buckets.size(); ++i)
    {
      maxPq = std::max(maxPq, series.buckets[i].maxPq);
      sum += series.buckets[i].avgSum;
      count += series.buckets[i].count;
    }
    if (!count)
    {
      lastTop = -1;
      continue;
    }
    const int avgRow = row(static_cast<unsigned int>(sum / count));
    for (int y = avgRow; y < height; ++y)
      put(x, y, 142, 153, 173,
          210); // the mean light, filled (the grey blue of the film's own light)
    const int top = row(maxPq);
    // the brightest frame, a line joined to the column before (the warm white of Hades)
    const int a = lastTop < 0 ? top : std::min(top, lastTop);
    const int b = lastTop < 0 ? top : std::max(top, lastTop);
    for (int y = a; y <= b; ++y)
    {
      put(x, y, 255, 222, 179, 255);
      put(x, y + 1, 255, 222, 179, 255);
    }
    lastTop = top;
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
