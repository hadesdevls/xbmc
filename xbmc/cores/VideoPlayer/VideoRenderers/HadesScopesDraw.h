/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief What the video analyser draws, from its counters (HadesScopes.h): no GL and no window in here
 *
 * The light of the film above and that of the display below, on one scale, and between them where each light goes
 * (Shape, LinesOf(), DrawLines()); the light across the picture (DrawWave()); the colours (DrawCells(),
 * DrawChartFrame()); the light of the whole film (DrawFilm()); and where the picture is at a limit (DetailOf(),
 * DrawMarks()). Every line and every word comes from what was measured: where nothing was, nothing is drawn.
 *
 * All of it is made at the size that it has on the screen, on the thread of the analyser. A Mask is one byte a pixel, how
 * much of it is covered: the window gives it its colour.
 */

#include "HadesScopes.h"
#include "HadesScopesNumbers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

namespace HADES_SCOPES
{

struct Mask
{
  int width = 0;
  int height = 0;
  std::vector<uint8_t> cover; //!< the first row the top

  void Reset(int w, int h)
  {
    width = std::max(w, 0);
    height = std::max(h, 0);
    cover.assign(static_cast<size_t>(width) * height, 0);
  }
  bool Empty() const { return cover.empty(); }
  uint8_t At(int x, int y) const { return cover[static_cast<size_t>(y) * width + x]; }
  //! The most of what was there and this (0-1)
  void Put(int x, int y, double amount)
  {
    if (x < 0 || y < 0 || x >= width || y >= height || amount <= 0.0)
      return;
    uint8_t& at = cover[static_cast<size_t>(y) * width + x];
    at = amount >= 1.0 ? 255 : std::max(at, static_cast<uint8_t>(amount * 255.0 + 0.5));
  }
};

// ---- the scale

//! From the darkest to the brightest of a graph, 0 to 1: as the eye sees light (PQ) up to topNits, or the signal itself
//! in percent of white, for a film in SDR on a display in SDR
struct Scale
{
  bool percent = false;
  double topNits = 1000.0;

  double Of(const Signal& s, double nits) const
  {
    if (percent)
      return std::clamp(NormOfLinear(s, LinearOfNits(s, nits)), 0.0, 1.0);
    return std::clamp(NitsToPq(nits) / NitsToPq(topNits), 0.0, 1.0);
  }
  double OfCode(const Signal& s, int code) const
  {
    if (percent)
      return std::clamp(NormOfCode(s, code), 0.0, 1.0);
    return Of(s, NitsOfCode(s, code));
  }
  //! ... and back: cd/m2, or percent
  double At(double place) const { return percent ? 100.0 * place : PqToNits(place * NitsToPq(topNits)); }
  bool operator==(const Scale&) const = default;
};

//! What a graph writes along its scale
inline std::vector<double> TicksOf(const Scale& scale)
{
  if (scale.percent)
    return {0.0, 25.0, 50.0, 75.0, 100.0};
  std::vector<double> out;
  for (const double nits : {0.1, 1.0, 10.0, 100.0, 500.0, 1000.0, 2000.0, 4000.0, 10000.0})
    if (nits <= scale.topNits * 1.0001)
      out.push_back(nits);
  // (between 100 and the top of a short scale there is room for one more)
  if (scale.topNits < 500.0 && scale.topNits > 100.0)
    out.push_back(scale.topNits);
  return out;
}

//! The top of the scale that follows the picture: up at once, so that nothing is ever cut, and down a step at a time
//! once the picture has long fitted in less
class AutoScale
{
public:
  static constexpr std::array<double, 8> STEPS{10.0, 100.0, 200.0, 400.0, 1000.0, 2000.0, 4000.0, 10000.0};
  //! The least of them is for a scene with nothing brighter than this: the night of a film, that would be a sliver at
  //! the foot of a scale of 100. The page of a phone has the same steps (LEVELS, in measured.js of hades-web)
  static constexpr double DIM = 5.0;
  static constexpr double DOWN_AFTER_S = 6.0;

  //! The least of the steps, and of the display's peak, that has room for this light
  static double StepFor(double nits, double display)
  {
    if (nits < DIM)
      return STEPS.front();
    double best = STEPS.back();
    for (const double step : STEPS)
      if (step >= std::max(nits, LEAST_DISPLAY))
      {
        best = step;
        break;
      }
    return display >= std::max(nits, LEAST_DISPLAY) && display < best ? display : best;
  }

  double Take(double nits, double display, double seconds)
  {
    const double wanted = StepFor(nits, display);
    if (m_top <= 0.0 || wanted > m_top)
    {
      m_top = wanted;
      m_since = -1.0;
    }
    else if (wanted == m_top || seconds < m_since)
      m_since = -1.0;
    else if (m_since < 0.0)
      m_since = seconds;
    else if (seconds - m_since >= DOWN_AFTER_S)
    {
      // (the step below, not the one that would do: the graph never jumps down)
      double below = wanted;
      for (const double step : STEPS)
        if (step < m_top)
          below = std::max(below, step);
      m_top = display >= LEAST_DISPLAY && display < m_top && display > below ? display : below;
      m_since = seconds;
    }
    return m_top;
  }
  void Clear()
  {
    m_top = 0.0;
    m_since = -1.0;
  }

private:
  static constexpr double LEAST_DISPLAY = 100.0; //!< cd/m2: no display that says less is a step of its own
  double m_top = 0.0;
  double m_since = -1.0;
};

//! How far the display reaches along the scale: its peak or, in SDR, its white, in cd/m2. 0 where it is not on the scale,
//! or where nobody but the display knows it
inline double ReachOf(const Signal& display, double limitNits, const Scale& scale)
{
  if (scale.percent)
    return 0.0;
  const double nits = display.transfer == Transfer::PQ ? limitNits : display.Hdr() ? 0.0 : NitsOfLinear(display, 1.0);
  return nits <= scale.topNits * 1.001 ? nits : 0.0;
}

// ---- how much there is of each light

struct Shape
{
  std::vector<float> heights; //!< 0 to 1, across the scale
  double end = 0.0; //!< where the brightest of the picture is: nothing is drawn past it
};

inline Shape ShapeOf(const uint32_t* acc, const Signal& s, const Scale& scale, int width)
{
  Shape shape;
  if (width <= 0 || acc[W_TOTAL] == 0)
    return shape;
  std::vector<double> bins(static_cast<size_t>(width), 0.0);
  double black = 0.0;
  const double toBin = static_cast<double>(width);
  for (int c = 0; c < CODES; ++c)
  {
    const double n = acc[OFF_HIST_MAX + static_cast<uint32_t>(c)];
    if (n <= 0.0)
      continue;
    if (NormOfCode(s, c) <= 0.0)
    {
      black += n;
      continue;
    }
    // a code stands for the lights up to the next one: spread over them, or a fine graph would have a comb
    const double from = scale.OfCode(s, c) * toBin;
    const double to = std::max(c + 1 < CODES ? scale.OfCode(s, c + 1) * toBin : from, from + 0.001);
    for (int x = std::clamp(static_cast<int>(from), 0, width - 1); x < width && x < to; ++x)
    {
      const double part = std::min(to, x + 1.0) - std::max(from, static_cast<double>(x));
      if (part > 0.0)
        bins[static_cast<size_t>(x)] += n * part / (to - from);
    }
    if (from >= toBin)
      bins.back() += n;
  }
  const int most = static_cast<int>(acc[W_MAX_CODE]);
  // (nothing is after the last code: the pixel that it is in)
  shape.end = most + 1 < CODES ? scale.OfCode(s, most + 1) : std::min((std::floor(scale.OfCode(s, most) * toBin) + 1.0) / toBin, 1.0);
  const int last = std::clamp(static_cast<int>(std::ceil(shape.end * toBin - 1e-6)), 1, width);
  // softened, and never past the brightest that there is
  const double sigma = std::max(0.6, 0.008 * toBin);
  const int reach = static_cast<int>(std::ceil(3.0 * sigma));
  std::vector<double> kernel(static_cast<size_t>(reach) + 1);
  for (int i = 0; i <= reach; ++i)
    kernel[static_cast<size_t>(i)] = std::exp(-0.5 * (i / sigma) * (i / sigma));
  std::vector<double> soft(static_cast<size_t>(width), 0.0);
  double top = 0.0;
  for (int x = 0; x < last; ++x)
  {
    double sum = 0.0, weight = 0.0;
    for (int i = std::max(-reach, -x); i <= reach && x + i < last; ++i)
    {
      const double k = kernel[static_cast<size_t>(std::abs(i))];
      sum += bins[static_cast<size_t>(x + i)] * k;
      weight += k;
    }
    soft[static_cast<size_t>(x)] = sum / weight;
    top = std::max(top, soft[static_cast<size_t>(x)]);
  }
  double weight = 0.0;
  for (int x = 0; x <= std::min(reach, last - 1); ++x)
    weight += kernel[static_cast<size_t>(x)];
  if (top <= 0.0)
    top = black / weight;
  const auto tall = [&](double amount) { return amount > 0.0 ? std::pow(std::min(amount / top, 1.0), 0.55) : 0.0; };
  shape.heights.resize(static_cast<size_t>(width), 0.0f);
  for (int x = 0; x < width; ++x)
  {
    double here = tall(soft[static_cast<size_t>(x)]);
    // black is all at the edge, and goes down from there into the rest, however much there is of it: a dark scene does
    // not make everything else small
    if (black > 0.0 && x <= std::min(reach, last - 1))
      here = std::max(here, tall(black / weight) * 0.5 * (1.0 + std::cos(std::numbers::pi * x / (reach + 1.0))));
    shape.heights[static_cast<size_t>(x)] = static_cast<float>(here);
  }
  return shape;
}

//! What the display is sent and cannot show, next to what it shows
constexpr double SENT_ONLY = 0.3;

//! Standing on the last row (up) or hanging from the first. Softer towards its foot, where foot is less than 1; and
//! after what the display reaches, reach of the scale
inline void DrawShape(Mask& mask, const Shape& shape, bool up, double foot = 1.0, double reach = 1.0)
{
  const int width = std::min(mask.width, static_cast<int>(shape.heights.size()));
  for (int x = 0; x < width; ++x)
  {
    const double here = shape.heights[static_cast<size_t>(x)];
    if (here <= 0.0)
      continue;
    const double tall = std::max(1.0, here * mask.height);
    const double shown = std::clamp(reach * width - x, 0.0, 1.0);
    const double wide = std::clamp(shape.end * static_cast<double>(shape.heights.size()) - x, 0.0, 1.0);
    for (int d = 0; d < mask.height && d < tall; ++d)
      mask.Put(x, up ? mask.height - 1 - d : d,
               std::min(tall - d, 1.0) * wide * (shown + (1.0 - shown) * SENT_ONLY) * (foot + (1.0 - foot) * d / mask.height));
  }
}

// ---- where each light goes

//! How much of the graph's height each of the two lights has: the rest is for the lines between them
constexpr double LIGHT_SIDE = 0.375;

//! The rows of a graph of height rows that each light has, and those between the two. A light that is alone (that of the
//! film, where the display maps it; that of the screen, where the film is it) stands on the foot and has them all
struct LightRows
{
  int side = 0;
  int between = 0;
};
inline LightRows RowsOfLight(int height, bool both)
{
  if (!both)
    return {std::max(1, height), 0};
  const int side = std::clamp(static_cast<int>(std::lround(height * LIGHT_SIDE)), 1, std::max(1, (height - 1) / 2));
  return {side, std::max(1, height - 2 * side)};
}

struct Line
{
  double from = 0.0; //!< of the scale, in the film
  double to = 0.0; //!< ... and on the display
  bool moved = false;
};
constexpr int LINES = 47;
//! A line of less than this much of the scale is one that stays: some 5 % of the light
constexpr double MOVED = 0.008;

/*!
 * \brief A line for each of LINES places of the scale that the picture has light at
 * \param curve CurveNumbers(): the light that each light of the film has become, as measured
 */
inline std::vector<Line> LinesOf(const std::vector<std::array<float, 2>>& curve,
                                 const uint32_t* in,
                                 const Signal& film,
                                 const Signal& display,
                                 const Scale& scale)
{
  std::vector<Line> lines;
  if (curve.empty() || in[W_TOTAL] == 0)
    return lines;
  std::vector<std::pair<double, double>> places;
  for (const auto& point : curve)
    places.emplace_back(scale.Of(film, point[0]), scale.Of(display, point[1]));
  // how many samples are up to each code, by where the codes are
  std::array<double, CODES> place{};
  std::array<double, CODES + 1> below{};
  for (int c = 0; c < CODES; ++c)
  {
    place[static_cast<size_t>(c)] = scale.OfCode(film, c);
    below[static_cast<size_t>(c) + 1] = below[static_cast<size_t>(c)] + in[OFF_HIST_MAX + static_cast<uint32_t>(c)];
  }
  const auto upTo = [&](double at)
  { return below[static_cast<size_t>(std::ranges::upper_bound(place, at) - place.begin())]; };
  constexpr double STEP = 1.0 / (LINES - 1);
  for (int i = 0; i < LINES; ++i)
  {
    const double at = i * STEP;
    // none of a light that this picture does not have, nor of the last few specks of it
    if (upTo(at + STEP / 2.0) - upTo(at - STEP / 2.0) < 1.0 || in[W_TOTAL] - upTo(at) < 2e-4 * in[W_TOTAL])
      continue;
    const auto next = std::ranges::lower_bound(places, at, {}, [](const auto& p) { return p.first; });
    if (next == places.end() || (next == places.begin() && next->first > at + STEP / 2.0))
      continue;
    Line line{at, next->second, false};
    if (next == places.begin())
      line.to = at + next->second - next->first;
    else
    {
      const auto before = std::prev(next);
      const double span = next->first - before->first;
      line.to = span > 0.0 ? before->second + (next->second - before->second) * (at - before->first) / span : next->second;
    }
    line.to = std::clamp(line.to, 0.0, 1.0);
    line.moved = std::abs(line.to - line.from) > MOVED;
    lines.push_back(line);
  }
  return lines;
}

//! What became of the light, in words
enum class Told
{
  NOTHING, //!< nothing to compare
  SAME,
  LOWERS_ABOVE,
  LIFTS_BELOW,
  LOWERS_BELOW,
  LIFTS_ABOVE,
  LOWERS_ALL,
  LIFTS_ALL,
  LOWERS_SOME, //!< some of it, here and there
  LIFTS_SOME,
  CHANGES, //!< some of it up and some down
  BEYOND //!< the same, and more than the display reaches: that it adapts itself
};
struct Verdict
{
  Told told = Told::NOTHING;
  double from = 0.0; //!< the light of the film where it starts, or ends: cd/m2, and in percent where the scale is
};

//! Two lights that nobody tells apart, of the scale of the eye (PQ, whole): some 4 % of a light
constexpr double SAME_LIGHT = 0.005;

/*!
 * \brief What the light of the film has become, in words that are true of it
 * \param curve CurveNumbers(): as measured, in cd/m2
 *
 * The page of a phone says the same of the same numbers: became(), in measured.js of hades-web. Verdict::from is a light
 * of the film that stays, the last one next to those that move.
 */
inline Verdict VerdictOf(const std::vector<std::array<float, 2>>& curve)
{
  // cd/m2: under it the codes of a picture are too few to say anything
  constexpr double UNSEEN = 0.1;
  std::vector<std::pair<double, int>> ways; // each light of the film, and whether it goes up, down or nowhere
  for (const auto& [film, shown] : curve)
    if (film >= static_cast<float>(UNSEEN))
    {
      const double by = NitsToPq(shown) - NitsToPq(film);
      ways.emplace_back(film, std::abs(by) <= SAME_LIGHT ? 0 : by > 0.0 ? 1 : -1);
    }
  if (ways.empty())
    return {};
  const auto count = [&](int way) { return std::ranges::count(ways, way, [](const auto& p) { return p.second; }); };
  const auto up = count(1), down = count(-1);
  if (up + down == 0)
    return {Told::SAME, 0.0};
  const auto all = static_cast<std::ptrdiff_t>(ways.size());
  // (one in ten that goes another way is of a scene with few samples there)
  if (std::min(up, down) * 10 > all)
    return {Told::CHANGES, 0.0};
  const bool lifts = up > down;
  const auto goes = [&](const auto& p) { return p.second == (lifts ? 1 : -1); };
  const auto still = [&](auto first, auto last)
  { return first != last && std::count_if(first, last, [](const auto& p) { return p.second != 0; }) * 10 <= last - first; };
  const auto below = std::ranges::find_if_not(ways, goes);
  if (below == ways.end())
    return {lifts ? Told::LIFTS_ALL : Told::LOWERS_ALL, 0.0};
  const auto above = std::find_if_not(ways.rbegin(), ways.rend(), goes).base();
  if (above != ways.end() && still(ways.begin(), above))
    return {lifts ? Told::LIFTS_ABOVE : Told::LOWERS_ABOVE, std::prev(above)->first};
  if (below != ways.begin() && still(below, ways.end()))
    return {lifts ? Told::LIFTS_BELOW : Told::LOWERS_BELOW, below->first};
  return {lifts ? Told::LIFTS_SOME : Told::LOWERS_SOME, 0.0};
}

//! A light as a person says it: two figures of it
inline double Rounded(double value)
{
  if (!(value > 0.0))
    return 0.0;
  const double unit = std::pow(10.0, std::floor(std::log10(value)) - 1.0);
  return std::round(value / unit) * unit;
}

//! What is said does not change with every pass: another thing once it has been so for a moment, and a light that is
//! still about the same stays as it was said
class SteadyVerdict
{
public:
  static constexpr double HOLD_S = 0.6;
  //! \param seconds measured, of a picture that moves
  Verdict Take(const Verdict& now, double seconds)
  {
    if (now.told == m_said.told)
    {
      m_since = -1.0;
      if (std::abs(now.from - m_said.from) > 0.12 * m_said.from)
        m_said.from = Rounded(now.from);
      return m_said;
    }
    if (now.told != m_next || m_since < 0.0 || seconds < m_since)
      m_since = seconds;
    m_next = now.told;
    if (seconds - m_since >= HOLD_S || m_said.told == Told::NOTHING)
    {
      m_said = {now.told, Rounded(now.from)};
      m_since = -1.0;
    }
    return m_said;
  }
  void Clear() { *this = SteadyVerdict(); }

private:
  Verdict m_said;
  Told m_next = Told::NOTHING;
  double m_since = -1.0; //!< when m_next was first
};

//! From a line to the next, at least: so many times as wide as they are
constexpr double LINES_APART = 9.0;

//! The lines that move, from the first row (the film) to the last (the display), wide pixels each; and those that stay,
//! which are straight: a single row. Where they would be too close to each other to be told apart, only one of every few
inline void DrawLines(Mask& moved, Mask& stay, const std::vector<Line>& lines, double wide)
{
  const int width = moved.width, height = moved.height;
  const int every = std::max(1, static_cast<int>(std::ceil(LINES_APART * wide * (LINES - 1) / std::max(width, 1))));
  for (const Line& line : lines)
  {
    if (std::lround(line.from * (LINES - 1)) % every != 0)
      continue;
    const double a = line.from * width, b = line.to * width;
    const auto across = [&](Mask& mask, int y, double x, double w)
    {
      for (int px = static_cast<int>(std::floor(x - w / 2.0)); px <= static_cast<int>(std::floor(x + w / 2.0)); ++px)
        mask.Put(px, y, std::min(x + w / 2.0, px + 1.0) - std::max(x - w / 2.0, static_cast<double>(px)));
    };
    if (!line.moved)
    {
      if (stay.height > 0)
        across(stay, 0, std::clamp(a, wide / 2.0, width - wide / 2.0), wide);
      continue;
    }
    // x = a (1-t)^2 (1+2t) + b t^2 (3-2t): it leaves and arrives upright; y goes as evenly as t
    for (int y = 0; y < height; ++y)
    {
      const double t = (y + 0.5) / height;
      const double at = a + (b - a) * t * t * (3.0 - 2.0 * t);
      const double slope = (b - a) * 6.0 * t * (1.0 - t) / height;
      across(moved, y, std::clamp(at, wide / 2.0, width - wide / 2.0), wide * std::sqrt(1.0 + slope * slope));
    }
  }
}

// ---- the light across the picture

//! Red, green, blue and the light, where a graph draws them
constexpr std::array<std::array<double, 3>, 4> WAVE_COLOURS{
    {{247.0, 246.0, 242.0}, {255.0, 112.0, 98.0}, {112.0, 226.0, 140.0}, {112.0, 158.0, 255.0}}};
constexpr int STRIP_COLUMNS = 128; //!< of each of the four, side by side

/*!
 * \brief The waveform: from left to right as the picture, the brighter the higher. A column of the image is one of the
 *        waveform (in PARADE STRIP_COLUMNS for each of the light, red, green and blue): the window stretches it
 */
inline void DrawWave(Image& img, const uint32_t* acc, const Signal& s, const Scale& scale, WaveMode mode, int height)
{
  const bool apart = mode == WaveMode::PARADE;
  const int each = apart ? STRIP_COLUMNS : WAVE_COLUMNS;
  img.Reset(apart ? 4 * STRIP_COLUMNS : WAVE_COLUMNS, std::max(height, 1), 0x00C8C8C8);
  if (acc[W_TOTAL] == 0)
    return;
  // the levels between the two edges of each row of the image
  std::vector<double> edges(static_cast<size_t>(img.height) + 1);
  std::array<double, WAVE_LEVELS + 1> places{};
  for (int l = 0; l <= WAVE_LEVELS; ++l)
    places[static_cast<size_t>(l)] = scale.OfCode(s, std::min(l * 4, CODES - 1));
  for (int y = 0; y <= img.height; ++y)
  {
    const double place = static_cast<double>(img.height - y) / img.height;
    const auto next = std::ranges::upper_bound(places, place);
    if (next == places.end() || y == 0)
      edges[static_cast<size_t>(y)] = WAVE_LEVELS;
    else if (next == places.begin())
      edges[static_cast<size_t>(y)] = 0.0;
    else
    {
      const double from = *std::prev(next);
      edges[static_cast<size_t>(y)] =
          static_cast<double>(next - places.begin() - 1) + (*next > from ? (place - from) / (*next - from) : 0.0);
    }
  }
  edges.back() = 0.0;
  const int together = WAVE_COLUMNS / each;
  const double samples = static_cast<double>(acc[W_TOTAL]) / WAVE_COLUMNS * together;
  std::vector<std::array<double, 3>> colour(static_cast<size_t>(img.height));
  std::vector<double> amount(static_cast<size_t>(img.height));
  std::array<double, WAVE_LEVELS + 1> sum{};
  const auto seen = [&](int y)
  {
    const auto upTo = [&](double level)
    {
      const int l = std::min(static_cast<int>(level), WAVE_LEVELS - 1);
      return sum[static_cast<size_t>(l)] + (sum[static_cast<size_t>(l) + 1] - sum[static_cast<size_t>(l)]) * (level - l);
    };
    const double n = upTo(edges[static_cast<size_t>(y)]) - upTo(edges[static_cast<size_t>(y) + 1]);
    return n <= 0.0 ? 0.0 : std::max(0.05, 1.0 - std::exp(-0.12 * n / samples * img.height));
  };
  // the rows that have something of it: the first, and the one after the last (most of a column is empty)
  const auto load = [&](int plane, int column) -> std::pair<int, int>
  {
    int least = WAVE_LEVELS, most = -1;
    for (int l = 0; l < WAVE_LEVELS; ++l)
    {
      double n = 0.0;
      for (int c = 0; c < together; ++c)
        n += WaveCount(acc, plane, column * together + c, l);
      if (n > 0.0)
      {
        least = std::min(least, l);
        most = l;
      }
      sum[static_cast<size_t>(l) + 1] = sum[static_cast<size_t>(l)] + n;
    }
    // (edges goes down: a row has something where it goes from under the end of the most to over the least)
    const auto under = std::ranges::partition_point(edges, [&](double edge) { return edge >= most + 1.0; });
    const auto over = std::ranges::partition_point(edges, [&](double edge) { return edge > least; });
    return {std::max(static_cast<int>(under - edges.begin()) - 1, 0),
            std::min(static_cast<int>(over - edges.begin()), img.height)};
  };
  for (int x = 0; x < img.width; ++x)
  {
    std::ranges::fill(colour, std::array<double, 3>{});
    std::ranges::fill(amount, 0.0);
    int from = img.height, to = 0;
    const int first = apart ? x / each : mode == WaveMode::LUMA ? 0 : 1;
    const int end = apart ? first + 1 : mode == WaveMode::LUMA ? 1 : WAVE_PLANES;
    for (int plane = first; plane < end; ++plane)
    {
      const auto [top, foot] = load(plane, x % each);
      from = std::min(from, top);
      to = std::max(to, foot);
      for (int y = top; y < foot; ++y)
      {
        const double v = seen(y);
        for (size_t i = 0; i < 3; ++i)
          colour[static_cast<size_t>(y)][i] += WAVE_COLOURS[static_cast<size_t>(plane)][i] * v;
        amount[static_cast<size_t>(y)] = std::max(amount[static_cast<size_t>(y)], v);
      }
    }
    for (int y = from; y < to; ++y)
    {
      const double v = amount[static_cast<size_t>(y)];
      if (v <= 0.0)
        continue;
      // (the colour whole, the amount in the alpha: so its edges do not darken where it is stretched)
      const auto& c = colour[static_cast<size_t>(y)];
      const double scaleTo = 1.0 / (255.0 * std::max(v, std::max({c[0], c[1], c[2]}) / 255.0));
      img.Put(x, y, DRAW::Argb(std::min(1.0, 1.1 * v), c[0] * scaleTo, c[1] * scaleTo, c[2] * scaleTo));
    }
  }
}

// ---- the colours

//! Where the chart of CIE 1931 is inside a place of this size: all of the colours, with their shape
struct ChartPlace
{
  double unit = 0.0; //!< pixels of 1 of x or of y
  double left = 0.0;
  double bottom = 0.0;
  ChartPlace(int width, int height)
    : unit(std::max(1.0, std::min((width - 8.0) / 0.76, (height - 8.0) / 0.86))),
      left((width - 0.76 * unit) / 2.0),
      bottom(height - 4.0)
  {
  }
  double X(double x) const { return left + x * unit; }
  double Y(double y) const { return bottom - y * unit; }
};

inline void DrawStroke(Mask& mask, double x0, double y0, double x1, double y1, double wide, double amount, double dash = 0.0)
{
  const double dx = x1 - x0, dy = y1 - y0, length = std::hypot(dx, dy);
  if (length <= 0.0)
    return;
  const double reach = wide / 2.0 + 1.0;
  const int top = static_cast<int>(std::floor(std::min(y0, y1) - reach)), foot = static_cast<int>(std::ceil(std::max(y0, y1) + reach));
  const int left = static_cast<int>(std::floor(std::min(x0, x1) - reach)), right = static_cast<int>(std::ceil(std::max(x0, x1) + reach));
  for (int y = std::max(top, 0); y <= std::min(foot, mask.height - 1); ++y)
    for (int x = std::max(left, 0); x <= std::min(right, mask.width - 1); ++x)
    {
      const double px = x + 0.5 - x0, py = y + 0.5 - y0;
      const double along = std::clamp((px * dx + py * dy) / length, 0.0, length);
      if (dash > 0.0 && std::fmod(along, 2.0 * dash) > dash)
        continue;
      const double away = std::hypot(px - along * dx / length, py - along * dy / length);
      mask.Put(x, y, amount * std::clamp(wide / 2.0 + 0.5 - away, 0.0, 1.0));
    }
}

//! What the strokes on the picture are, for the words that say it: a piece of them in a frame
inline void DrawHatch(Mask& mask)
{
  const double side = mask.width, line = side / 12.0, edge = line / 2.0 + 0.5;
  for (double at = side * 0.36; at < 2.0 * side; at += side * 0.36)
  {
    const double from = std::max(edge, at - side + edge), to = std::min(at - edge, side - edge);
    if (to > from)
      DrawStroke(mask, from, at - from, to, at - to, line, 1.0);
  }
  DrawStroke(mask, edge, edge, side - edge, edge, line, 1.0);
  DrawStroke(mask, edge, side - edge, side - edge, side - edge, line, 1.0);
  DrawStroke(mask, edge, edge, edge, side - edge, line, 1.0);
  DrawStroke(mask, side - edge, edge, side - edge, side - edge, line, 1.0);
}

//! What a kind of screen reaches in the chart: how strong its lines are, the length of their dashes (0: whole), and how
//! long its name is, in heights of its capitals
struct Triangle
{
  Primaries gamut;
  double amount;
  double dash;
  double letters;
};

//! ... in the order of Shown::outInside
constexpr std::array<Triangle, 3> TRIANGLES{
    {{Primaries::BT709, 0.6, 4.0, 4.4}, {Primaries::P3D65, 1.0, 0.0, 1.8}, {Primaries::BT2020, 0.55, 0.0, 5.3}}};

//! Which of them a display is, by the primaries that it declares (CIE x and y of its red, green and blue): the one that
//! has each of its corners beside them; -1 where there is none, or it declares none
inline int TriangleOf(const std::array<double, 6>& declared)
{
  constexpr double BESIDE = 0.02;
  for (size_t i = 0; i < TRIANGLES.size(); ++i)
  {
    const auto c = ChromaticitiesOf(TRIANGLES[i].gamut);
    bool beside = true;
    for (size_t j = 0; j < 6; j += 2)
      beside = beside && std::hypot(declared[j] - c[j], declared[j + 1] - c[j + 1]) <= BESIDE;
    if (beside)
      return static_cast<int>(i);
  }
  return -1;
}

//! Where the name of a triangle goes, in letters whose capitals are this tall: at the height of its green corner and past
//! the edge of the colours that there are, where no line of the chart crosses it. A line of its own joins the two. In a
//! small chart the rows of two names are so near that the lower one begins where the other ends, with its dot
struct NamePlace
{
  double from = 0.0;
  double to = 0.0;
  double name = 0.0;
  double y = 0.0;
};

inline NamePlace NameOf(const ChartPlace& at, size_t triangle, const std::array<bool, 3>& named, double tall)
{
  constexpr double NEAR = 1.6;
  constexpr double DOT = 1.5; // (what marks the one of the display, and the gap before it)
  const auto c = ChromaticitiesOf(TRIANGLES[triangle].gamut);
  const double half = tall / 2.0 / at.unit;
  double edge = c[2];
  const auto& locus = Locus();
  for (size_t i = 0; i < locus.size(); ++i)
  {
    const auto& a = locus[i];
    const auto& b = locus[(i + 1) % locus.size()];
    if (std::max(a[1], b[1]) < c[3] - half || std::min(a[1], b[1]) > c[3] + half)
      continue;
    // (as far as it is as high as the name)
    for (const auto& [one, other] : {std::pair{a, b}, std::pair{b, a}})
    {
      const double y = std::clamp(one[1], c[3] - half, c[3] + half);
      edge = std::max(edge, y == one[1] ? one[0] : std::lerp(one[0], other[0], (y - one[1]) / (other[1] - one[1])));
    }
  }
  double to = at.X(edge) + 0.3 * tall;
  for (size_t i = 0; i < TRIANGLES.size(); ++i)
    if (const double y = at.Y(ChromaticitiesOf(TRIANGLES[i].gamut)[3]); named[i] && y < at.Y(c[3]) && at.Y(c[3]) - y < NEAR * tall)
      to = std::max(to, NameOf(at, i, named, tall).name + (TRIANGLES[i].letters + DOT) * tall);
  return {at.X(c[2]) + 0.3 * tall, to, to + 0.4 * tall, at.Y(c[3])};
}

//! What does not change in the chart: the edge of the colours that there are, what each kind of screen reaches, and the
//! lines to the names of those that have one
inline void DrawChartFrame(Mask& mask, double wide, const std::array<bool, 3>& named, double tall)
{
  const ChartPlace at(mask.width, mask.height);
  const auto& locus = Locus();
  for (size_t i = 0; i < locus.size(); ++i)
  {
    const auto& a = locus[i];
    const auto& b = locus[(i + 1) % locus.size()];
    DrawStroke(mask, at.X(a[0]), at.Y(a[1]), at.X(b[0]), at.Y(b[1]), wide, 0.24);
  }
  for (size_t t = 0; t < TRIANGLES.size(); ++t)
  {
    const auto& [gamut, amount, dash, letters] = TRIANGLES[t];
    const auto c = ChromaticitiesOf(gamut);
    if (named[t])
    {
      const NamePlace name = NameOf(at, t, named, tall);
      DrawStroke(mask, name.from, name.y, name.to, name.y, 0.65 * wide, amount);
    }
    for (size_t i = 0; i < 3; ++i)
    {
      const size_t j = (i + 1) % 3;
      DrawStroke(mask, at.X(c[2 * i]), at.Y(c[2 * i + 1]), at.X(c[2 * j]), at.Y(c[2 * j + 1]), wide, amount, dash * wide / 1.6);
    }
  }
}

//! A cell a pixel, the first row the top of the chart: the colours that go out, and in grey the ones that only the film has
inline void DrawCells(Image& img, const uint32_t* out, const uint32_t* in)
{
  img.Reset(CIE_BINS, CIE_BINS, 0x00C8C8C8);
  Mat3 toRgb{};
  Invert(RgbToXyz(Primaries::BT709), toRgb);
  double most = 1.0;
  for (int i = 0; i < CIE_BINS * CIE_BINS; ++i)
    most = std::max({most, static_cast<double>(out[OFF_CIE + i]), in ? static_cast<double>(in[OFF_CIE + i]) : 0.0});
  const double scale = std::log1p(most);
  for (int by = 0; by < CIE_BINS; ++by)
    for (int bx = 0; bx < CIE_BINS; ++bx)
    {
      const uint32_t n = out[OFF_CIE + by * CIE_BINS + bx];
      if (n == 0)
      {
        if (in && in[OFF_CIE + by * CIE_BINS + bx])
          img.Put(bx, CIE_BINS - 1 - by, 0x90A9B4C8);
        continue;
      }
      const double cx = (bx + 0.5) * CIE_X_SPAN / CIE_BINS, cy = (by + 0.5) * CIE_Y_SPAN / CIE_BINS;
      const double X = cx / cy, Z = (1.0 - cx - cy) / cy;
      std::array<double, 3> rgb{};
      for (size_t i = 0; i < 3; ++i)
        rgb[i] = std::max(0.0, toRgb[i * 3] * X + toRgb[i * 3 + 1] + toRgb[i * 3 + 2] * Z);
      const double top = std::max({rgb[0], rgb[1], rgb[2], 1e-6});
      const auto coded = [&](double v) { return std::pow(v / top, 1.0 / 2.2); };
      img.Put(bx, CIE_BINS - 1 - by,
              DRAW::Argb(0.35 + 0.65 * std::log1p(n) / scale, coded(rgb[0]), coded(rgb[1]), coded(rgb[2])));
    }
}

//! How much of the picture's colour is inside these primaries, in percent; -1 where the picture has no colour to look at
//! (near black there is none). To a cell of the chart: what lies on the edge is inside
inline double InsidePercent(const uint32_t* acc, Primaries gamut)
{
  const double all = acc[W_CIE_TOTAL];
  if (all < 1.0)
    return -1.0;
  const auto c = ChromaticitiesOf(gamut);
  const double turn = (c[2] - c[0]) * (c[5] - c[1]) - (c[3] - c[1]) * (c[4] - c[0]) > 0.0 ? 1.0 : -1.0;
  const double edge = 0.5 * std::hypot(CIE_X_SPAN / CIE_BINS, CIE_Y_SPAN / CIE_BINS);
  double inside = 0.0;
  for (int by = 0; by < CIE_BINS; ++by)
    for (int bx = 0; bx < CIE_BINS; ++bx)
    {
      const uint32_t n = acc[OFF_CIE + by * CIE_BINS + bx];
      if (n == 0)
        continue;
      const double x = (bx + 0.5) * CIE_X_SPAN / CIE_BINS, y = (by + 0.5) * CIE_Y_SPAN / CIE_BINS;
      bool in = true;
      for (size_t i = 0; i < 3 && in; ++i)
      {
        const size_t j = (i + 1) % 3;
        const double dx = c[2 * j] - c[2 * i], dy = c[2 * j + 1] - c[2 * i + 1];
        in = turn * (dx * (y - c[2 * i + 1]) - dy * (x - c[2 * i])) / std::hypot(dx, dy) >= -edge;
      }
      if (in)
        inside += n;
    }
  return 100.0 * inside / all;
}

// ---- how much is in shadow, in between and in the highlights

struct Shares
{
  bool valid = false;
  double shadows = 0.0; //!< percent of the picture
  double middle = 0.0;
  double highlights = 0.0;
  double low = 0.0, high = 0.0; //!< where one ends and the next starts: cd/m2, or percent of white in SDR

  //! As they are written, on the TV and in the page: whole, and the three are all of it
  std::array<double, 3> Written() const
  {
    const double dark = std::round(shadows), bright = std::min(std::round(highlights), 100.0 - dark);
    return {dark, 100.0 - dark - bright, bright};
  }
};

//! Thirds of the scale that the film was mastered on, as its signal has it: up to the peak of the display that it was
//! mastered on (PQ; 1000 cd/m2 where the film does not say), or its white
inline Shares SharesOf(const uint32_t* acc, const Signal& s, double masteringPeak)
{
  Shares shares;
  const double all = acc[W_TOTAL];
  if (all < 1.0)
    return shares;
  const double top = s.transfer == Transfer::PQ
                         ? NitsToPq(masteringPeak >= 100.0 ? std::min(masteringPeak, 10000.0) : 1000.0)
                         : 1.0;
  double shadows = 0.0, highlights = 0.0;
  for (int c = 0; c < CODES; ++c)
  {
    const double n = acc[OFF_HIST_MAX + static_cast<uint32_t>(c)];
    const double at = NormOfCode(s, c) / top;
    if (at < 1.0 / 3.0)
      shadows += n;
    else if (at >= 2.0 / 3.0)
      highlights += n;
  }
  const auto light = [&](double at) { return s.Hdr() ? NitsOfLinear(s, LinearOfNorm(s, at * top)) : 100.0 * at; };
  return {true, 100.0 * shadows / all, 100.0 * (all - shadows - highlights) / all, 100.0 * highlights / all,
          light(1.0 / 3.0), light(2.0 / 3.0)};
}

// ---- at the limit, and what is lost there

enum class Cell : uint8_t
{
  CLEAR,
  TOP, //!< it reaches the most that there is
  BLACK, //!< ... or black, where the film is not known
  LOST //!< points beside each other, not the same in the film, that come out the same
};
struct Detail
{
  bool compared = false; //!< the film was measured too: what is lost is known
  std::vector<Cell> cells; //!< DETAIL_COLUMNS x DETAIL_ROWS
  double lostPercent = 0.0; //!< of the picture
  bool any = false;
};
constexpr int LOST_FROM = 16; //!< codes of 10 bits between the points of a block of the film, from which they are not the same
constexpr int LOST_TO = 4; //!< ... and up to which they are, as they go out: a step of 8 bits
constexpr double LOST_LEAST_NITS = 0.05; //!< darker than this in the film nobody sees it

//! ... of a block, or of the nearest one above or below: a grid of few rows between two bars has less than there are blocks
inline std::pair<int, int> SpanNear(const uint32_t* acc, int column, int row)
{
  for (int away = 0; away <= 4; ++away)
    for (const int r : {row - away, row + away})
      if (r >= 0 && r < DETAIL_ROWS)
        if (const auto span = SpanOf(acc, column, r); span.second >= 0)
          return span;
  return {0, -1};
}

inline Detail DetailOf(const uint32_t* out, const Params& shown, const uint32_t* in, const Signal& film)
{
  Detail detail;
  detail.compared = in != nullptr && in[W_TOTAL] > 0;
  detail.cells.assign(static_cast<size_t>(DETAIL_COLUMNS) * DETAIL_ROWS, Cell::CLEAR);
  const int seen = detail.compared ? CodeOfNits(film, LOST_LEAST_NITS) : 0;
  int blocks = 0, lost = 0;
  std::array<Cell, static_cast<size_t>(CLIP_COLUMNS) * CLIP_ROWS> clipped{};
  ForClipped(out, shown, [&clipped](int c, int r, bool high)
             { clipped[static_cast<size_t>(r * CLIP_COLUMNS + c)] = high ? Cell::TOP : Cell::BLACK; });
  for (int r = 0; r < DETAIL_ROWS; ++r)
    for (int c = 0; c < DETAIL_COLUMNS; ++c)
    {
      Cell& cell = detail.cells[static_cast<size_t>(r) * DETAIL_COLUMNS + c];
      const auto [outLeast, outMost] = SpanNear(out, c, r);
      if (outMost < 0)
        continue;
      blocks++;
      // (what is black in the film too is no limit that was reached)
      if (const Cell at = clipped[static_cast<size_t>(r * CLIP_ROWS / DETAIL_ROWS * CLIP_COLUMNS + c * CLIP_COLUMNS / DETAIL_COLUMNS)];
          at != Cell::BLACK || !detail.compared)
        cell = at;
      if (detail.compared)
      {
        const auto [inLeast, inMost] = SpanNear(in, c, r);
        if (inMost >= 0 && inMost - inLeast >= LOST_FROM && inMost >= seen && outMost - outLeast <= LOST_TO)
        {
          cell = Cell::LOST;
          lost++;
        }
      }
      detail.any = detail.any || cell != Cell::CLEAR;
    }
  detail.lostPercent = blocks ? 100.0 * lost / blocks : 0.0;
  return detail;
}

//! What is lost, in the cells of ClipNumbers(): but for that of black, which are black there
inline void AddLost(std::vector<uint8_t>& clipped, const Detail& detail)
{
  if (detail.cells.empty() || clipped.empty())
    return;
  for (int r = 0; r < DETAIL_ROWS; ++r)
    for (int c = 0; c < DETAIL_COLUMNS; ++c)
      if (detail.cells[static_cast<size_t>(r) * DETAIL_COLUMNS + c] == Cell::LOST)
      {
        const auto at = static_cast<size_t>(r * CLIP_ROWS / DETAIL_ROWS * CLIP_COLUMNS + c * CLIP_COLUMNS / DETAIL_COLUMNS);
        const int place = 6 - static_cast<int>(at % 4) * 2;
        if (static_cast<Clipped>(clipped[at / 4] >> place & 3) != Clipped::LOW)
          clipped[at / 4] |= static_cast<uint8_t>(static_cast<int>(Clipped::LOST) << place);
      }
}

//! Hatched over the picture: lightly what reaches a limit, and thick what loses detail there. step pixels from one
//! stroke to the next
inline void DrawMarks(Mask& mask, const Detail& detail, int step)
{
  if (detail.cells.empty())
    return;
  for (int y = 0; y < mask.height; ++y)
    for (int x = 0; x < mask.width; ++x)
    {
      const Cell cell = detail.cells[static_cast<size_t>(y * DETAIL_ROWS / mask.height) * DETAIL_COLUMNS +
                                     static_cast<size_t>(x * DETAIL_COLUMNS / mask.width)];
      if (cell == Cell::CLEAR)
        continue;
      const int along = (x + y) % step;
      if (cell == Cell::LOST)
        mask.Put(x, y, along * 2 < step ? 0.95 : 0.35);
      else
        mask.Put(x, y, along == 0 ? 0.75 : along == 1 ? 0.3 : 0.0);
    }
}

// ---- the whole film

//! The light of a second of the film, as measured (cd/m2, -1: not)
struct FilmSecond
{
  int at = 0;
  float outPeak = -1.0f;
  float outAverage = -1.0f;
  float inPeak = -1.0f;
  float inAverage = -1.0f;
  int passes = 0; //!< that these come from
  int inPasses = 0;
};

//! The average of a picture, as a light: the mean of its lights; of a signal in SDR, whose average is said in percent of
//! its white, the light of that percentage
inline double AverageOf(const Signal& s, const Stats& stats)
{
  return s.Hdr() ? stats.averageNits : NitsOfLinear(s, LinearOfNorm(s, stats.averageIre / 100.0));
}

/*!
 * \brief The figures of a picture that goes out as it came: those of the film
 *
 * A picture is rounded on its way, so the brightest of its pixels goes out a code or two from where it was, and a
 * figure that moves says that something was done. Only what nobody tells apart is taken as the same.
 */
inline void Settle(const Stats& film, Stats& shown)
{
  const auto same = [](double a, double b) { return std::abs(NitsToPq(a) - NitsToPq(b)) <= SAME_LIGHT; };
  if (same(film.peakNits, shown.peakNits))
  {
    shown.peakNits = film.peakNits;
    shown.peakIre = film.peakIre;
  }
  if (same(film.averageNits, shown.averageNits))
  {
    shown.averageNits = film.averageNits;
    shown.averageIre = film.averageIre;
  }
}

//! What was seen of a film, by the second. A second that is seen again is measured again: the peak is the most that it
//! had, the average the mean of its pictures
class FilmLight
{
public:
  static constexpr size_t MOST = 36000; //!< ten hours: a channel that never ends keeps its last ones

  void Add(const HistoryPoint& p)
  {
    if (!std::isfinite(p.second) || p.second < 0.0 || p.second > 1e8)
      return;
    const int second = static_cast<int>(p.second);
    auto it = std::ranges::lower_bound(m_seconds, second, {}, &FilmSecond::at);
    if (it == m_seconds.end() || it->at != second)
    {
      it = m_seconds.insert(it, FilmSecond{second});
      if (m_seconds.size() > MOST)
      {
        const auto first = it - m_seconds.begin();
        m_seconds.erase(m_seconds.begin());
        if (first == 0)
          return;
        it = m_seconds.begin() + first - 1;
      }
    }
    const auto mean = [](float& of, float now, int passes) { of += (now - of) / static_cast<float>(passes); };
    it->outPeak = std::max(it->outPeak, p.outPeak);
    mean(it->outAverage, p.outAverage, ++it->passes);
    if (p.inPeak >= 0.0f)
    {
      it->inPeak = std::max(it->inPeak, p.inPeak);
      mean(it->inAverage, p.inAverage, ++it->inPasses);
    }
    ++m_changes;
  }
  //! The white or the gamma that a picture in SDR goes out with changed: what went out before was the same percent of it
  void Rescale(const Signal& from, const Signal& to)
  {
    const auto turn = [&](float& nits)
    {
      if (nits >= 0.0f)
        nits = static_cast<float>(NitsOfLinear(to, LinearOfNorm(to, NormOfLinear(from, LinearOfNits(from, static_cast<double>(nits))))));
    };
    for (FilmSecond& second : m_seconds)
    {
      turn(second.outPeak);
      turn(second.outAverage);
    }
    ++m_changes;
  }
  void Clear()
  {
    m_seconds.clear();
    ++m_changes;
  }
  const std::vector<FilmSecond>& Seconds() const { return m_seconds; }
  uint64_t Changes() const { return m_changes; }
  //! The greatest light of all of it (cd/m2)
  double Peak(bool film) const
  {
    float most = 0.0f;
    for (const FilmSecond& s : m_seconds)
      most = std::max(most, film ? s.inPeak : s.outPeak);
    return static_cast<double>(most);
  }
  //! The mean of its seconds (cd/m2; -1: none), each as AverageOf() has it for that signal
  double Average(bool film, const Signal& signal) const
  {
    double sum = 0.0;
    int count = 0;
    for (const FilmSecond& s : m_seconds)
      if (const float v = film ? s.inAverage : s.outAverage; v >= 0.0f)
      {
        const double nits = static_cast<double>(v);
        sum += signal.Hdr() ? nits : NormOfLinear(signal, LinearOfNits(signal, nits));
        ++count;
      }
    if (!count)
      return -1.0;
    return signal.Hdr() ? sum / count : NitsOfLinear(signal, LinearOfNorm(signal, sum / count));
  }

private:
  std::vector<FilmSecond> m_seconds;
  uint64_t m_changes = 0;
};

//! Two seconds of the film that are this far from each other, at most, have been seen one after the other
constexpr int FILM_JOINED = 3;

//! The film from left to right, length seconds of it: the peak of the film, that on the display and the average, each
//! standing on the last row. Where nothing was seen, nothing
inline void DrawFilm(Mask& film,
                     Mask& display,
                     Mask& average,
                     const std::vector<FilmSecond>& seconds,
                     const Signal& in,
                     const Signal& out,
                     const Scale& scale,
                     double length)
{
  const int width = display.width;
  if (length <= 0.0 || width <= 0)
    return;
  const auto across = [&](Mask& mask, const Signal& s, float FilmSecond::*value)
  {
    if (mask.width != width)
      return;
    std::vector<double> most(static_cast<size_t>(width), -1.0);
    for (auto it = seconds.begin(); it != seconds.end(); ++it)
    {
      const double v = static_cast<double>((*it).*value);
      if (v < 0.0)
        continue;
      // (a slow graphics card measures every two seconds: what was seen between two of them is as the first)
      const auto next = std::next(it);
      const int until = next != seconds.end() && next->at - it->at <= FILM_JOINED ? next->at : it->at + 1;
      // (a second that is wider than a pixel fills them all)
      const int from = static_cast<int>(it->at * static_cast<double>(width) / length);
      const int to = std::max(from, static_cast<int>(std::ceil(until * static_cast<double>(width) / length)) - 1);
      for (int x = std::max(from, 0); x <= std::min(to, width - 1); ++x)
        most[static_cast<size_t>(x)] = std::max(most[static_cast<size_t>(x)], v);
    }
    for (int x = 0; x < width; ++x)
    {
      if (most[static_cast<size_t>(x)] < 0.0)
        continue;
      const double h = std::max(1.0, scale.Of(s, most[static_cast<size_t>(x)]) * mask.height);
      for (int d = 0; d < mask.height && d < h; ++d)
        mask.Put(x, mask.height - 1 - d, std::min(h - d, 1.0));
    }
  };
  across(film, in, &FilmSecond::inPeak);
  across(display, out, &FilmSecond::outPeak);
  across(average, out, &FilmSecond::outAverage);
}

} // namespace HADES_SCOPES
