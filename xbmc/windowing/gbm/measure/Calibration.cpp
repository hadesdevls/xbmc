/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Calibration.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <numeric>
#include <system_error>
#include <thread>
#include <utility>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{

constexpr int REFERENCE_EVERY = 10; //!< readings
constexpr double REFERENCE_SECONDS = 45.0;
constexpr double BRIGHT = 300.0; //!< cd/m2 that are followed by a rest

Vec Grey(double signal)
{
  return {signal, signal, signal};
}

//! The n-th point of a sequence that fills a cube evenly from the first one on (Roberts, "The
//! Unreasonable Effectiveness of Quasirandom Sequences", 2018: the powers of the root of
//! x^4 = x + 1)
Vec Spread(int n, double from)
{
  constexpr double root = 1.2207440846057596;
  Vec out{};
  double step = 1.0;
  for (double& one : out)
  {
    step /= root;
    one = std::fmod(from + step * (n + 1), 1.0);
  }
  return out;
}

Error ErrorOf(std::vector<double> away)
{
  if (away.empty())
    return {};
  std::ranges::sort(away);
  const double sum = std::accumulate(away.begin(), away.end(), 0.0);
  return {sum / static_cast<double>(away.size()), away[(away.size() - 1) * 9 / 10], away.back()};
}

//! Whether what comes after is better than what was before by more than the readings can be wrong,
//! and no colour pays it: none is further than it was by more than a share of what it was, if a share is given
bool IsBetter(const Error& after, const Error& before, double share = 0.0)
{
  return after.mean < before.mean - std::max(0.15, 0.05 * before.mean) &&
         after.most < before.most + std::max(0.3, share * before.most) &&
         after.worst < before.worst + std::max(1.0, share * before.worst);
}

//! ... that share, for the greys alone: where a display has colours of its own, its strong ones are far off with them and
//! without them, and a little of that is nothing next to greys, skins and skies that are right
constexpr double GREYS_MAY_COST = 0.3;

//! With the display's own white, what is darker than this (cd/m2, over its black) is left as it is:
//! a meter that counts takes 19 s for each of those, and the greys come out the same without them
constexpr double OWN_LEAST = 0.1;
//! ... and the white that is sought, from its own (0) to what its greys have on average (1)
constexpr double OWN_CENTRE = 0.5;

//! Colours of things (red, green and blue of a BT.709 video): skins, leaves, skies, fruit, cloth.
//! None is one that a correction is made with
constexpr std::array<std::array<int, 3>, 16> THINGS{{
    {118, 80, 66},
    {196, 148, 128},
    {232, 190, 168},
    {92, 118, 160},
    {150, 184, 216},
    {84, 104, 62},
    {60, 86, 48},
    {128, 124, 172},
    {212, 122, 40},
    {186, 60, 58},
    {228, 196, 40},
    {70, 140, 76},
    {64, 70, 144},
    {176, 84, 142},
    {30, 128, 150},
    {146, 126, 98},
}};
constexpr std::array<double, 8> PROOF_GREYS{0.045, 0.125, 0.225, 0.375, 0.525, 0.675, 0.825, 0.97};

} // namespace

const char* WhyId(Why why)
{
  static constexpr const char* ids[] = {"done",   "stopped", "screen", "meter", "same",
                                        "dances", "room",    "moved",  "odd"};
  return ids[static_cast<int>(why)];
}

// --------------------------------------------------------------------------- the screen, the meter

void CCalibration::Show(const Patch& patch)
{
  if (m_bench.Stopped())
    throw Stop{Why::STOPPED, {}};
  if (!m_bench.Show(patch))
    throw Stop{Why::SCREEN, {}};
  bool falls = false;
  for (size_t c = 0; c < 3; ++c)
    falls = falls || patch.signal[c] < m_shown.signal[c] - 0.01;
  m_shown = patch;
  m_shownAt = m_bench.Clock();
  if (falls)
    m_fellAt = m_shownAt;
  m_brightest = 0.0;
}

void CCalibration::Dark()
{
  // (what a very bright window warmed has half the time that it was there to cool)
  const double rest =
      m_brightest > BRIGHT ? std::min(0.5 * (m_bench.Clock() - m_shownAt), 2.0) : 0.0;
  Show(Of({}, With::NOTHING));
  if (rest > 0.0)
    m_bench.Wait(rest);
}

void CCalibration::Settled()
{
  const Facts& facts = m_result.facts;
  const double until = std::max(m_shownAt + facts.rise, m_fellAt + facts.fade);
  const double now = m_bench.Clock();
  if (until > now)
    m_bench.Wait(until - now);
}

CCalibration::Raw CCalibration::Read()
{
  for (int again = 0;; ++again)
  {
    if (m_bench.Stopped())
      throw Stop{Why::STOPPED, {}};
    const double start = m_bench.Clock();
    // (a reading that never comes: the screen does not stay lit for it)
    const Reading reading = m_bench.Read();
    const double end = m_bench.Clock();
    m_result.lines.push_back({end - m_start, m_shown, reading.xyz, reading.error});
    if (reading.error.empty() && Finite(reading.xyz))
    {
      m_brightest = std::max(m_brightest, reading.xyz[1]);
      return {0.5 * (start + end), reading.xyz};
    }
    const Patch before = m_shown;
    if (reading.error == "gone" || reading.error == "silent")
    {
      Dark();
      if (again >= 3 || !m_bench.Recover())
        throw Stop{m_bench.Stopped() ? Why::STOPPED : Why::METER, reading.error};
    }
    else if (again >= 2)
      throw Stop{Why::METER, reading.error.empty() ? "impossible" : reading.error};
    Show(before);
    Settled();
  }
}

CCalibration::Raw CCalibration::ReadWell()
{
  Raw sum = Read();
  const Noise& noise = m_result.facts.noise;
  const double sd = noise.Of(sum.xyz[1]);
  // how far from each other two readings of it may be, to the eye: a third of a step is enough
  const double away = DeltaItp(sum.xyz, sum.xyz + Vec{0.0, sd, 0.0}) / 1.5;
  const int times = std::clamp(static_cast<int>(std::ceil(std::pow(away / 0.35, 2))), 1, 4);
  int n = 1;
  for (; n < times && m_bench.Clock() - m_shownAt < 0.5 * MOST_ON; ++n)
  {
    const Raw one = Read();
    sum.at += one.at;
    sum.xyz = sum.xyz + one.xyz;
  }
  return {sum.at / n, sum.xyz * (1.0 / n)};
}

CCalibration::Raw CCalibration::ReadSure()
{
  Raw last = Read();
  for (int again = 0; again < 3; ++again)
  {
    const Raw one = Read();
    const double sd = m_result.facts.noise.Of(one.xyz[1]);
    const bool same = DeltaItp(last.xyz, one.xyz) < 1.0 + 4.0 * DeltaItp(one.xyz, one.xyz + Vec{sd, sd, sd});
    last = one;
    if (same)
      break;
  }
  return last;
}

std::vector<size_t> CCalibration::ReadDoubtful(const std::vector<Patch>& patches,
                                               std::vector<Raw>& read,
                                               const std::vector<double>& away,
                                               double least)
{
  // It may be what the display does. It may also be somebody who walked by, a lamp that was turned
  // on for a moment, or a colour that got to the screen late: one of those in thirty, in HDR, and
  // what comes out is twice as far off. When many are far, it is the display
  std::vector<double> judged;
  std::ranges::copy_if(away, std::back_inserter(judged), [](double one) { return one >= 0.0; });
  if (judged.size() < 4)
    return {};
  const auto middle = judged.begin() + static_cast<std::ptrdiff_t>(judged.size() / 2);
  std::ranges::nth_element(judged, middle);
  const double most = std::max(least, 3.0 * *middle);
  std::vector<size_t> which;
  for (size_t i = 0; i < away.size(); ++i)
    if (away[i] > most)
      which.push_back(i);
  if (which.size() > judged.size() / 3 + 2)
    return {};

  // each one until what it says was said before
  std::vector<std::pair<size_t, std::vector<Raw>>> asked;
  for (const size_t i : which)
    asked.push_back({i, {read[i]}});
  for (int round = 0; round < 4 && !asked.empty(); ++round)
  {
    std::vector<Patch> again;
    for (const auto& [i, said] : asked)
      again.push_back(patches[i]);
    const std::vector<Raw> now = Measure(again, [](int) {});
    const double when = m_references.back().at;
    for (size_t k = 0; k < asked.size(); ++k)
    {
      auto& [i, said] = asked[k];
      const Vec has = Straight(now[k], when);
      const double sd = m_result.facts.noise.Of(has[1]);
      const double same = 1.0 + 4.0 * DeltaItp(has, has + Vec{sd, sd, sd});
      const auto before = std::ranges::find_if(
          said, [&](const Raw& one) { return DeltaItp(Straight(one, when), has) < same; });
      read[i] = before == said.end() ? now[k] : *before;
      if (before == said.end())
        said.push_back(now[k]);
      else
        said.clear();
    }
    std::erase_if(asked, [](const auto& one) { return one.second.empty(); });
  }
  return which;
}

std::vector<double> CCalibration::FromBeside(const std::vector<Patch>& patches,
                                             const std::vector<Raw>& read) const
{
  const double now = m_references.back().at;
  std::vector<double> away(read.size(), -1.0);
  Vec before{}, here = Even(Straight(read[0], now));
  double from = 0.0;
  for (size_t i = 0; i + 1 < read.size(); ++i)
  {
    const Vec after = Even(Straight(read[i + 1], now));
    const double at = patches[i].signal[1], to = patches[i + 1].signal[1];
    const Vec want = before + (after - before) * ((at - from) / (to - from));
    // (in the size of a step of BT.2124)
    away[i] = 720.0 * std::max({std::abs(here[0] - want[0]), std::abs(here[1] - want[1]),
                                std::abs(here[2] - want[2])});
    before = here;
    here = after;
    from = at;
  }
  return away;
}

void CCalibration::ReadReference(bool first)
{
  Show(Of(Grey(0.75 * m_deviceTop), With::NOTHING));
  Settled();
  bool twice = false;
  for (int again = 0;; ++again)
  {
    const Raw raw = first ? ReadSure() : Read();
    const Vec light = m_unmix * (raw.xyz - m_result.facts.black);
    if (!(light[0] > 0.0) || !(light[1] > 0.0) || !(light[2] > 0.0))
      throw Stop{Why::MOVED, {}};
    if (first)
    {
      m_base = light;
      m_references.assign(1, {raw.at, {1.0, 1.0, 1.0}});
      return;
    }
    const Vec share{light[0] / m_base[0], light[1] / m_base[1], light[2] / m_base[2]};
    bool same = true;
    for (size_t c = 0; c < 3; ++c)
      same = same && std::abs(share[c] / m_references.back().light[c] - 1.0) < 0.12 &&
             share[c] > 0.6 && share[c] < 1.6;
    // (all that is read between this one and the last is put right with it)
    const Vec& last = m_references.back().light;
    const double by = std::max({std::abs(share[0] / last[0] - 1.0), std::abs(share[1] / last[1] - 1.0),
                                std::abs(share[2] / last[2] - 1.0)});
    if (same && !twice && by > 0.02 + 4.0 * m_result.facts.noise.share)
    {
      twice = true;
      continue;
    }
    if (same)
    {
      for (const double one : share)
        m_result.facts.drift = std::max(m_result.facts.drift, std::abs(one - 1.0));
      m_references.push_back({raw.at, share});
      return;
    }
    // (it may be a display that was still changing)
    if (again >= 2)
      throw Stop{Why::MOVED, {}};
    m_bench.Wait(1.0);
  }
}

Vec CCalibration::At(double when) const
{
  if (m_references.empty())
    return {1.0, 1.0, 1.0};
  const auto after = std::ranges::lower_bound(m_references, when, {}, &Reference::at);
  if (after == m_references.begin())
    return after->light;
  if (after == m_references.end())
    return std::prev(after)->light;
  const Reference& before = *std::prev(after);
  const double part = (when - before.at) / (after->at - before.at);
  return before.light * (1.0 - part) + after->light * part;
}

Vec CCalibration::Straight(const Raw& raw, double to) const
{
  const Vec then = At(raw.at), now = At(to);
  Vec light = m_unmix * (raw.xyz - m_result.facts.black);
  for (size_t c = 0; c < 3; ++c)
    light[c] *= now[c] / then[c];
  return m_mix * light + m_result.facts.black;
}

std::vector<CCalibration::Raw> CCalibration::Measure(const std::vector<Patch>& patches,
                                                     const std::function<void(int)>& done)
{
  std::vector<Raw> raw;
  int since = REFERENCE_EVERY;
  for (const Patch& patch : patches)
  {
    if (since >= REFERENCE_EVERY || m_bench.Clock() - m_references.back().at > REFERENCE_SECONDS)
    {
      ReadReference(false);
      since = 0;
    }
    Show(patch);
    Settled();
    raw.push_back(ReadWell());
    ++since;
    if (m_brightest > BRIGHT)
      Dark();
    done(static_cast<int>(raw.size()));
  }
  ReadReference(false);
  Dark();
  return raw;
}

double CCalibration::Settle(const Vec& from, const Vec& to)
{
  // how long it takes from one to the other: readings one after another until they are the same
  Show(Of(from, With::NOTHING));
  m_bench.Wait(1.5);
  Show(Of(to, With::NOTHING));
  std::vector<Raw> all;
  const auto near = [this](const Raw& a, const Raw& b)
  {
    const double most = std::max({a.xyz[1], b.xyz[1], 1.0});
    return std::abs(a.xyz[1] - b.xyz[1]) < 0.015 * most + 3.0 * m_result.facts.noise.floor;
  };
  while (m_bench.Clock() - m_shownAt < 5.0)
  {
    all.push_back(Read());
    const size_t n = all.size();
    if (n >= 4 && near(all[n - 1], all[n - 2]) && near(all[n - 1], all[n - 3]) &&
        near(all[n - 1], all[n - 4]))
      break;
  }
  double until = 0.0;
  for (const Raw& one : all)
    if (!near(one, all.back()))
      until = one.at - m_shownAt;
  return std::clamp(1.3 * until + 0.1, 0.2, 3.0);
}

// ------------------------------------------------------------------------------------- what it has

void CCalibration::Prepare(bool all)
{
  Facts& facts = m_result.facts;
  Say(Stage::CHECK, 0, 6);

  // black, and how much the readings dance in it
  Show(Of({}, With::NOTHING));
  m_bench.Wait(2.0);
  const double start = m_bench.Clock();
  std::vector<Vec> dark;
  for (int i = 0; i < 3; ++i)
    dark.push_back(Read().xyz);
  facts.seconds = (m_bench.Clock() - start) / 3.0;
  for (const Vec& one : dark)
    facts.black = facts.black + one * (1.0 / 3.0);
  double spread = 0.0;
  for (const Vec& one : dark)
    spread += Dot(one - facts.black, one - facts.black) / 6.0;
  for (double& one : facts.black)
    one = std::max(one, 0.0);
  facts.noise.floor = std::max(std::sqrt(spread), 0.0005);
  Say(Stage::CHECK, 1, 6);

  // white, how long it takes to be there, and how much its readings dance
  facts.rise = Settle({}, Grey(1.0));
  Vec white{};
  std::vector<Vec> lit;
  for (int i = 0; i < 5; ++i)
  {
    lit.push_back(Read().xyz);
    white = white + lit.back() * 0.2;
  }
  Say(Stage::CHECK, 2, 6);
  if (!(white[1] > 1.0) || white[1] < 3.0 * facts.black[1])
    throw Stop{Why::SAME, {}};
  spread = 0.0;
  for (const Vec& one : lit)
    spread += Dot(one - white, one - white) / 12.0;
  facts.noise.share = std::max(std::sqrt(spread) / white[1], 0.001);
  if (facts.noise.share > 0.03)
    throw Stop{Why::DANCES, {}};
  if (facts.black[1] > 0.02 * white[1] && facts.black[1] > 0.3)
    throw Stop{Why::ROOM, {}};
  // (going dark takes a display longer, and what is left of a white is in the reading of what comes
  // after it)
  facts.fade = std::max(Settle(Grey(1.0), {}), facts.rise);

  // from which signal it is no brighter: in PQ, far from the last one
  m_deviceTop = 1.0;
  if (m_wanted.transfer == Transfer::PQ)
    for (const double more : {0.0, 0.015, 0.03, 0.05, 0.08, 0.12, 0.17, 0.25})
    {
      const double signal = PqSignal(white[1]) + more;
      if (signal >= 1.0)
        break;
      Show(Of(Grey(signal), With::NOTHING));
      Settled();
      const Vec now = ReadSure().xyz;
      Dark();
      if (now[1] > 0.985 * white[1])
      {
        m_deviceTop = signal;
        white = now;
        break;
      }
    }
  facts.white = white[1];
  facts.whiteAt = XyOf(white);
  Say(Stage::CHECK, 3, 6);

  // each primary
  std::array<Vec, 3> primary{};
  for (size_t c = 0; c < 3; ++c)
  {
    Vec signal{};
    signal[c] = m_deviceTop;
    Show(Of(signal, With::NOTHING));
    Settled();
    primary[c] = ReadSure().xyz - facts.black;
    Dark();
    Say(Stage::CHECK, 4 + static_cast<int>(c), 6 + (all ? 1 : 0));
  }
  facts.red = XyOf(primary[0]);
  facts.green = XyOf(primary[1]);
  facts.blue = XyOf(primary[2]);
  const double area = std::abs((facts.green.x - facts.red.x) * (facts.blue.y - facts.red.y) -
                               (facts.blue.x - facts.red.x) * (facts.green.y - facts.red.y)) / 2.0;
  const auto same = [](const Xy& a, const Xy& b)
  { return std::hypot(a.x - b.x, a.y - b.y) < 0.01; };
  if (same(facts.red, facts.whiteAt) && same(facts.green, facts.whiteAt) &&
      same(facts.blue, facts.whiteAt))
    throw Stop{Why::SAME, {}};
  if (!(area > 0.03) || facts.red.x < facts.green.x || facts.red.x < facts.blue.x ||
      facts.green.y < facts.red.y || facts.green.y < facts.blue.y ||
      primary[1][1] < primary[2][1])
    throw Stop{Why::ODD, {}};
  m_mix = Columns(primary[0], primary[1], primary[2]);
  m_unmix = Inverse(m_mix);
  if (m_wanted.ownWhite)
    m_aim = {facts.red, facts.green, facts.blue, facts.whiteAt};

  if (all)
    ReadReference(true);
}

void CCalibration::SetNative()
{
  // The signal's red may be one that the display does not have, and that it shows as the nearest
  // that it has: from there on it changes nothing. A model of it is made of its own colours, not of
  // those that it cannot tell apart. It may also show each signal with its own primary, whatever it
  // is: then there is nothing to change. It is asked which.
  const Facts& facts = m_result.facts;
  Mat to = Inverse(MatrixOf(m_wanted.gamut)) * MatrixOf({facts.red, facts.green, facts.blue, D65});
  bool other = false, inside = true;
  for (size_t r = 0; r < 3; ++r)
    for (size_t c = 0; c < 3; ++c)
    {
      other = other || std::abs(to[r][c] - (r == c ? 1.0 : 0.0)) > 0.03;
      inside = inside && to[r][c] > -0.15; // (a primary may be a hair out of the signal's)
    }
  if (!other || !inside)
    return;
  for (Vec& row : to)
  {
    for (double& one : row)
      one = std::max(one, 0.0);
    row = row * (1.0 / (row[0] + row[1] + row[2])); // (white stays white)
  }
  m_native = to;
  double away = 0.0;
  const std::array<Xy, 3> primary{facts.red, facts.green, facts.blue};
  for (size_t c = 0; c < 3; ++c)
  {
    Vec one{};
    one[c] = m_deviceTop;
    Show(Of(Device(one), With::NOTHING));
    Settled();
    const Xy at = XyOf(ReadSure().xyz - facts.black);
    Dark();
    away = std::max(away, std::hypot(at.x - primary[c].x, at.y - primary[c].y));
  }
  if (away > 0.03)
    m_native.reset();
  m_result.facts.turns = m_native.has_value();
}

Vec CCalibration::Device(const Vec& native) const
{
  if (!m_native)
    return native;
  const bool pq = m_wanted.transfer == Transfer::PQ;
  Vec light{};
  for (size_t c = 0; c < 3; ++c)
    light[c] = pq ? PqLight(native[c]) : std::pow(std::clamp(native[c], 0.0, 1.0), 2.4);
  light = *m_native * light;
  for (double& one : light)
    one = pq ? PqSignal(one) : std::pow(std::clamp(one, 0.0, 1.0), 1.0 / 2.4);
  // (a grey stays the same grey, whatever the last bits of its powers)
  return native[0] == native[1] && native[1] == native[2] ? native : light;
}

// --------------------------------------------------------------------------------------- the greys

Vec CCalibration::Even(const Vec& xyz) const
{
  // the light of each of the three, in steps that are even to the eye
  const Vec light = m_unmix * (xyz - m_result.facts.black);
  const double by = m_result.facts.white;
  return {PqSigned(light[0] * by), PqSigned(light[1] * by), PqSigned(light[2] * by)};
}

void CCalibration::LearnResponse(const std::vector<Patch>& patches, const std::vector<Raw>& read)
{
  // how much light each signal of each of the three gives, in greys as the display has them
  const double now = m_references.back().at;
  std::array<std::vector<std::pair<double, double>>, 3> points;
  points.fill({{0.0, 0.0}});
  for (size_t i = 0; i < read.size(); ++i)
  {
    const Vec light = Even(Straight(read[i], now));
    for (size_t c = 0; c < 3; ++c)
      points[c].emplace_back(patches[i].signal[c], std::max(light[c], points[c].back().second));
  }
  for (size_t c = 0; c < 3; ++c)
    m_response[c] = CCurve(points[c]);
}

double CCalibration::MostWhite(const Vec& device, const Vec& xyz) const
{
  // The most light that it gives in the right white: where the first of the three has no more. A
  // reading near its top says what each of the three gave there, and their curves how much more
  // there is
  const Vec& black = m_result.facts.black;
  const Vec light = m_unmix * (xyz - black);
  const Vec perLight = m_unmix * FromXy(m_aim.white, 1.0);
  const Vec under = m_unmix * black;
  double white = 1.02 * m_result.facts.white;
  for (size_t c = 0; c < 3; ++c)
    if (perLight[c] > 0.0)
    {
      const double here = PqLight(m_response[c](device[c]) + PqSignal(0.0));
      const double top = PqLight(m_response[c](m_deviceTop) + PqSignal(0.0));
      const double more = here > 0.0 ? std::max(top / here, 1.0) : 1.0;
      white = std::min(white, (light[c] * more + under[c]) / perLight[c]);
    }
  return white;
}

double CCalibration::Judge()
{
  // the best that each level has had, for what is wanted now and as the display is now
  const double now = m_references.back().at;
  const CTarget target = Target(m_result.white);
  double sum = 0.0;
  for (GreyLevel& level : m_levels)
  {
    double least = 1e9;
    const Vec before = level.best;
    const Vec want = target.Xyz(Grey(level.share * target.Top()));
    for (const auto& [device, read] : level.tries)
    {
      const double away = DeltaItp(Straight(read, now), want);
      if (away >= least)
        continue;
      least = away;
      level.best = device;
      level.read = read;
    }
    // (a step that went wrong was too long, and the next one from there is shorter)
    if (level.tries.size() > 1)
      level.step = level.best == before ? 0.4 * level.step : 1.0;
    sum += least;
  }
  return sum / static_cast<double>(m_levels.size());
}

void CCalibration::Improve()
{
  // Each level from where it was the best, by what it lacks and how the display changes there; and
  // less, where what it lacks is no more than what the readings dance
  const double now = m_references.back().at;
  const CTarget target = Target(m_result.white);
  for (GreyLevel& level : m_levels)
  {
    const Vec xyz = Straight(level.read, now);
    const Vec want = Even(target.Xyz(Grey(level.share * target.Top())));
    const Vec had = Even(xyz);
    const double sd = m_result.facts.noise.Of(xyz[1]);
    const Vec dance = Even(xyz + Vec{sd, sd, sd}) - had;
    for (size_t c = 0; c < 3; ++c)
    {
      const double lacks = want[c] - had[c];
      const double step = 0.01 * m_deviceTop;
      const double from = std::max(level.best[c] - step, 0.0);
      const double to = std::min(level.best[c] + step, m_deviceTop);
      const double slope = std::max((m_response[c](to) - m_response[c](from)) / (to - from), 0.1);
      const double sure = lacks * lacks / (lacks * lacks + dance[c] * dance[c] + 1e-12);
      const double by = std::clamp(level.step * sure * lacks / slope, -0.05, 0.05);
      level.device[c] = std::clamp(level.best[c] + by, 0.0, m_deviceTop);
    }
  }
}

void CCalibration::TakeTable()
{
  const double top = Target(m_result.white).Top();
  Greys table;
  table.at.resize(Greys::POINTS);
  for (size_t c = 0; c < 3; ++c)
  {
    std::vector<std::pair<double, double>> points{{0.0, 0.0}};
    for (const GreyLevel& level : m_levels)
      points.emplace_back(level.share * top, level.device[c]);
    for (size_t i = 1; i < points.size(); ++i)
      points[i].second = std::max(points[i].second, points[i - 1].second);
    const CCurve curve(points);
    for (size_t i = 0; i < Greys::POINTS; ++i)
      table.at[i][c] = std::clamp(curve(static_cast<double>(i) / (Greys::POINTS - 1)), 0.0, 1.0);
  }
  m_result.correction.greys = std::move(table);
  m_bench.Take(m_result.correction);
}

void CCalibration::FindOwn(const std::vector<Patch>& patches, const std::vector<Raw>& read)
{
  // This meter cannot say how far a white is from the right one, and it may be the white that is
  // off and not the greys: with all of them where the white is, they would go there too. Where their
  // average is they are never further than they were, on average (a distance is convex), but there
  // the white moves more, and the greys gain less. So, half way: of 4200 displays of a simulation,
  // 23 in a thousand end further from D65 than they were by more than half of what is seen, and
  // not 70, and the worst of them by 2.1 and not by 4.1. In PQ the light of a signal is absolute:
  // it is the same with how much of it this meter sees
  const Facts& facts = m_result.facts;
  const double now = m_references.back().at;
  Vec greys{};
  double light = 0.0;
  int coloured = 0, lit = 0;
  for (size_t i = 0; i < read.size(); ++i)
  {
    const Vec has = Straight(read[i], now) - facts.black;
    if (has[1] > 0.01 * facts.white)
    {
      greys = greys + has * (1.0 / has[1]);
      ++coloured;
    }
    // (up to where a display starts to hold its light back, or a little more)
    if (const double says = PqLight(patches[i].signal[1]);
        m_wanted.transfer == Transfer::PQ && has[1] > 0.5 && says < 0.95 * facts.white)
    {
      light += std::log(has[1] / says);
      ++lit;
    }
  }
  if (coloured)
    m_aim.white = XyOf(FromXy(facts.whiteAt, 1.0 - OWN_CENTRE) + greys * (OWN_CENTRE / coloured));
  if (lit)
    m_light = std::exp(OWN_CENTRE * light / lit);
  m_result.aim = m_aim.white;
}

void CCalibration::MakeGreys()
{
  const Facts& facts = m_result.facts;
  constexpr std::array<double, 22> LEVELS{0.03, 0.06, 0.1,  0.15, 0.2,  0.25, 0.3,  0.35,
                                          0.4,  0.45, 0.5,  0.55, 0.6,  0.65, 0.7,  0.75,
                                          0.8,  0.85, 0.9,  0.95, 0.98, 1.0};
  constexpr int ROUNDS = 5;
  // (what gives less light than the meter can tell from none is left as it is)
  std::vector<double> levels;
  for (const double level : LEVELS)
    if (const CTarget target = Target(facts.white);
        target.Xyz(Grey(level * target.Top()))[1] - facts.black[1] >
        std::max(6.0 * facts.noise.floor, m_wanted.ownWhite ? OWN_LEAST : 0.0))
      levels.push_back(level);
  if (levels.size() < 8)
    throw Stop{Why::DANCES, {}};
  const int of = static_cast<int>(levels.size()) * ROUNDS;
  int before = 0;
  const auto progress = [this, &before, of](int done)
  { Say(Stage::GREYS, std::min(before + done, of), of); };

  // the display as it is: how much light of each of the three each signal of a grey gives
  std::vector<Patch> patches;
  for (const double level : levels)
    patches.push_back(Of(Grey(level * m_deviceTop), With::NOTHING));
  std::vector<Raw> read = Measure(patches, progress);
  ReadDoubtful(patches, read, FromBeside(patches, read), 8.0);
  for (size_t i = 1; i < read.size(); ++i)
    if (read[i].xyz[1] < 0.9 * read[i - 1].xyz[1] - 5.0 * facts.noise.Of(read[i].xyz[1]))
      throw Stop{Why::ODD, {}};
  LearnResponse(patches, read);
  if (m_wanted.ownWhite)
    FindOwn(patches, read);
  m_result.white = MostWhite(Grey(m_deviceTop), Straight(read.back(), m_references.back().at));
  if (!(m_result.white > 0.3 * facts.white))
    throw Stop{Why::ODD, {}};

  m_levels.clear();
  {
    const CTarget target = Target(m_result.white);
    for (const double share : levels)
    {
      GreyLevel level;
      level.share = share;
      const Vec want = Even(target.Xyz(Grey(share * target.Top())));
      for (size_t c = 0; c < 3; ++c)
        level.device[c] = std::clamp(m_response[c].Where(want[c]), 0.0, m_deviceTop);
      m_levels.push_back(level);
    }
  }

  // and measured again with the table on, each level by itself: the best that each one had is kept
  double last = 1e9;
  for (int round = 0;; ++round)
  {
    before += static_cast<int>(read.size());
    TakeTable();
    patches.clear();
    const double top = Target(m_result.white).Top();
    for (const GreyLevel& level : m_levels)
      patches.push_back(Of(Grey(level.share * top), With::GREYS));
    read = Measure(patches, progress);
    {
      const CTarget target = Target(m_result.white);
      std::vector<double> away;
      for (size_t i = 0; i < read.size(); ++i)
        away.push_back(DeltaItp(Straight(read[i], m_references.back().at),
                                target.Xyz(Grey(m_levels[i].share * target.Top()))));
      ReadDoubtful(patches, read, away, 3.0);
    }
    for (size_t i = 0; i < m_levels.size(); ++i)
      m_levels[i].tries.emplace_back(m_levels[i].device, read[i]);
    const GreyLevel& most = m_levels.back();
    if (round < 2)
      m_result.white = MostWhite(most.device, Straight(read.back(), m_references.back().at));
    const double mean = Judge();
    if (mean < 0.4 || mean > 0.85 * last || round == ROUNDS - 2)
      break;
    last = mean;
    Improve();
  }
  for (GreyLevel& level : m_levels)
    level.device = level.best;
  TakeTable();
}

void CCalibration::Refresh()
{
  // The display is not the one that it was: it went on warming up while its colours were read. Its
  // greys are put right for what it is now, with what the references say of it
  const GreyLevel& most = m_levels.back();
  m_result.white = std::min(
      m_result.white, MostWhite(most.best, Straight(most.read, m_references.back().at)));
  Improve();
  TakeTable();
}

// ------------------------------------------------------------------------------------- the colours

void CCalibration::MakeColours()
{
  const Facts& facts = m_result.facts;
  const CTarget target = Target(m_result.white);
  const double top = target.Top();
  SetNative();

  // what the model is made of: each primary and each pair alone, and the rest all over its colours
  const int again = m_wanted.colours / 4, first = m_wanted.colours - again;
  std::vector<Vec> native;
  const auto put = [&native, top](double r, double g, double b)
  { native.push_back({r * top, g * top, b * top}); };
  for (const double level : {1.0, 0.75, 0.5, 0.25})
  {
    put(level, 0, 0);
    put(0, level, 0);
    put(0, 0, level);
  }
  for (const double level : {1.0, 0.6})
  {
    put(level, level, 0);
    put(0, level, level);
    put(level, 0, level);
  }
  for (int i = 0; static_cast<int>(native.size()) < first; ++i)
  {
    const Vec at = Spread(i, 0.5);
    // (what is nearly black says little, and takes long)
    if (std::max({at[0], at[1], at[2]}) > 0.2)
      put(at[0], at[1], at[2]);
  }
  // in no order: what drifts is then of none of them
  uint32_t chance = 1;
  for (size_t i = native.size(); i > 1; --i)
  {
    chance = chance * 1664525u + 1013904223u;
    std::swap(native[i - 1], native[(chance >> 8) % i]);
  }

  int before = 0;
  const auto progress = [this, &before](int done)
  { Say(Stage::COLOURS, before + done, m_wanted.colours); };
  std::vector<Sample> greys{{{}, facts.black}};
  // (all of it as the display was when the table of greys that is over it was made)
  const double when = m_references.back().at;
  for (const GreyLevel& level : m_levels)
    greys.push_back({Grey(level.share * top), Straight(level.read, when)});
  std::vector<Vec> asked;
  std::vector<Patch> patches;
  std::vector<Raw> read;
  size_t known = 0; // (these were looked at already)
  const auto learn = [&](const std::vector<Vec>& at, CDisplayModel& model)
  {
    std::vector<Patch> more;
    for (const Vec& one : at)
      more.push_back(Of(Device(one), With::GREYS));
    const std::vector<Raw> got = Measure(more, progress);
    before += static_cast<int>(at.size());
    asked.insert(asked.end(), at.begin(), at.end());
    patches.insert(patches.end(), more.begin(), more.end());
    read.insert(read.end(), got.begin(), got.end());
    const auto fit = [&]
    {
      std::vector<Sample> samples = greys;
      for (size_t i = 0; i < asked.size(); ++i)
        samples.push_back({asked[i], Straight(read[i], when)});
      return model.Fit(samples, facts.noise, top);
    };
    // (one that is far from what the others say pulls them too: when it is put right, another may be seen)
    std::vector<bool> sure(read.size(), false);
    for (size_t i = 0; i < known; ++i)
      sure[i] = true;
    known = read.size();
    for (int round = 0; round < 4; ++round)
    {
      if (!fit())
        return false;
      std::vector<double> away(read.size(), -1.0);
      for (size_t i = 0; i < read.size(); ++i)
        if (!sure[i])
          away[i] = model.Apart()[greys.size() + i];
      const std::vector<size_t> twice = ReadDoubtful(patches, read, away, 4.0);
      if (twice.empty())
        return true;
      for (const size_t i : twice)
        sure[i] = true;
    }
    return fit();
  };
  CDisplayModel model;
  if (!learn(native, model))
    throw Stop{Why::ODD, {}};

  // and of its own results: it is asked for colours, and learns from what they come out as
  for (int round = 0; round < 2; ++round)
  {
    native.clear();
    for (int i = 0; i < again / 2; ++i)
    {
      const Vec at = Spread(i + round * again, 0.13);
      const double grey = (at[0] + at[1] + at[2]) / 3.0;
      const double most =
          std::max({at[0], at[1], at[2], 0.25}) / std::max({at[0], at[1], at[2], 1e-3});
      // (most of what is seen is not of the strongest colours)
      Vec signal{};
      for (size_t c = 0; c < 3; ++c)
        signal[c] = std::min((grey + 0.7 * (at[c] - grey)) * most, 1.0) * top;
      native.push_back(model.SignalFor(target.Xyz(signal)));
    }
    CDisplayModel better;
    if (learn(native, better))
      model = std::move(better);
  }
  m_result.guess = model.Guess();

  Say(Stage::WORKING, 0, 1);
  Dark();
  Cube cube = MakeCube(model, target);
  Say(Stage::WORKING, 1, 1);
  m_result.correction.cube = std::move(cube);
  Refresh();
}

Cube CCalibration::MakeCube(const CDisplayModel& model, const CTarget& target) const
{
  Cube cube;
  const int side = m_wanted.side;
  const double top = target.Top(), last = side - 1;
  cube.side = side;
  cube.at.resize(static_cast<size_t>(side) * side * side);

  // The greys were put right one by one, by the table: they are not moved. What the model would
  // move them by is taken from them, and from what is near them the less the further it is
  std::vector<std::pair<double, double>> moves[3];
  for (int i = 0; i <= 64; ++i)
  {
    const Vec grey = Grey(top * i / 64.0), by = model.SignalFor(target.Xyz(grey)) - grey;
    for (size_t c = 0; c < 3; ++c)
      moves[c].emplace_back(grey[c], by[c]);
  }
  const std::array<CCurve, 3> move{CCurve(moves[0]), CCurve(moves[1]), CCurve(moves[2])};

  const auto work = [&](int first, int end)
  {
    for (int b = first; b < end; ++b)
      for (int g = 0; g < side; ++g)
      {
        Vec near{0.5 * top, std::min(g / last, top), std::min(b / last, top)};
        for (int r = 0; r < side; ++r)
        {
          Vec signal{std::min(r / last, top), std::min(g / last, top), std::min(b / last, top)};
          near = model.SignalFor(target.Xyz(signal), &near);
          const double middle = (signal[0] + signal[1] + signal[2]) / 3.0;
          const double colour = std::max({signal[0], signal[1], signal[2]}) -
                                std::min({signal[0], signal[1], signal[2]});
          const double grey = std::exp(-std::pow(colour / (0.06 * top), 2));
          Vec native{};
          for (size_t c = 0; c < 3; ++c)
            native[c] = std::clamp(near[c] - grey * move[c](middle), 0.0, top);
          if (colour < 1e-9)
            native = signal;
          const Vec out = Device(native);
          std::array<float, 3>& at = cube.at[static_cast<size_t>(r + side * (g + side * b))];
          for (size_t c = 0; c < 3; ++c)
            at[c] = static_cast<float>(std::clamp(out[c], 0.0, 1.0));
        }
      }
  };
  // (some of the processors: the player may be doing something else)
  const int workers = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 6);
  std::vector<std::thread> threads;
  threads.reserve(static_cast<size_t>(workers));
  for (int i = 0; i < workers; ++i)
  {
    const int first = side * i / workers, end = side * (i + 1) / workers;
    try
    {
      if (i > 0)
      {
        threads.emplace_back(work, first, end);
        continue;
      }
    }
    catch (const std::system_error&) // (the system gives no more threads)
    {
    }
    work(first, end);
  }
  for (std::thread& one : threads)
    one.join();
  return cube;
}

// --------------------------------------------------------------------------------------- the proof

void CCalibration::Prove(bool look)
{
  Facts& facts = m_result.facts;
  const CTarget with = Target(m_result.white);
  const Mat from709 = MatrixOf(BT709), to = Inverse(MatrixOf(m_wanted.gamut));
  std::vector<Vec> signals;
  for (const double grey : PROOF_GREYS)
    signals.push_back(Grey(grey * with.Top()));
  const size_t greys = signals.size();
  const bool pq = m_wanted.transfer == Transfer::PQ;
  int n = 0;
  for (const auto& thing : THINGS)
  {
    Vec light{};
    for (size_t c = 0; c < 3; ++c)
      light[c] = std::pow(thing[c] / 255.0, 2.4);
    light = to * (from709 * light);
    // (in HDR, things in the shade, in a room and in the sun)
    const double most = m_result.white * std::array{0.08, 0.3, 0.9}[static_cast<size_t>(n++ % 3)];
    Vec signal{};
    for (size_t c = 0; c < 3; ++c)
      signal[c] = pq ? PqSignal(std::max(light[c], 0.0) * most)
                     : std::pow(std::clamp(light[c], 0.0, 1.0), 1.0 / 2.4);
    signals.push_back(signal);
  }
  // strong ones: in HDR of P3, which is what films have in their BT.2020
  const Mat strongs = to * MatrixOf(P3);
  for (const auto& [r, g, b]
       : {std::tuple{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {0, 1, 1}, {1, 0, 1}})
  {
    if (!pq)
    {
      signals.push_back({r ? 0.78 : 0.13, g ? 0.78 : 0.13, b ? 0.78 : 0.13});
      continue;
    }
    const Vec light = strongs * Vec{r ? 0.25 : 0.01, g ? 0.25 : 0.01, b ? 0.25 : 0.01};
    signals.push_back({PqSignal(light[0] * m_result.white), PqSignal(light[1] * m_result.white),
                       PqSignal(light[2] * m_result.white)});
  }

  std::vector<With> ways{With::NOTHING};
  if (!look)
    ways.push_back(With::GREYS);
  if (m_result.correction.cube.side)
    ways.push_back(With::ALL);
  const int of = static_cast<int>(signals.size() * ways.size());
  std::vector<Patch> patches;
  for (const Vec& signal : signals)
    for (const With way : ways)
      patches.push_back(Of(signal, way));
  std::vector<Raw> read = Measure(patches, [this, of](int done) { Say(Stage::PROOF, done, of); });
  {
    // what the display does by itself: its greys by the ones beside them, and with those, its colours
    std::vector<Patch> plain;
    std::vector<Raw> had;
    for (size_t i = 0; i < greys; ++i)
    {
      plain.push_back(patches[i * ways.size()]);
      had.push_back(read[i * ways.size()]);
    }
    for (const size_t i : ReadDoubtful(plain, had, FromBeside(plain, had), 8.0))
      read[i * ways.size()] = had[i];
    LearnResponse(plain, had);
    if (look && m_wanted.ownWhite)
      FindOwn(plain, had);
    // and with each of the two corrections, by what is wanted
    for (size_t way = 0; way < ways.size(); ++way)
    {
      std::vector<double> away(read.size(), -1.0);
      for (size_t i = way; i < read.size(); i += ways.size())
      {
        const Vec& signal = signals[i / ways.size()];
        Vec light{};
        for (size_t c = 0; c < 3; ++c)
          light[c] = PqLight(m_response[c](signal[c]) + PqSignal(0.0)) / facts.white;
        const Vec want = way ? with.Xyz(signal) : m_mix * light + facts.black;
        away[i] = DeltaItp(Straight(read[i], m_references.back().at), want);
      }
      ReadDoubtful(patches, read, away, 4.0);
    }
  }
  const double now = m_references.back().at;
  const CTarget without = Target(facts.white);
  std::array<std::vector<double>, 3> away, grey, known;
  for (size_t i = 0; i < read.size(); ++i)
  {
    const size_t way = i % ways.size(), which = i / ways.size();
    const CTarget& target = way == 0 ? without : with;
    const Vec xyz = Straight(read[i], now), want = target.Xyz(signals[which]);
    const double one = DeltaItp(xyz, want);
    away[way].push_back(one);
    known[way].push_back(Delta2000(xyz, want, FromXy(m_aim.white, target.White())));
    if (which < greys)
      grey[way].push_back(one);
  }
  if (!pq)
  {
    // (of the middle: near black it is the light of the room, and near white there is nothing to see)
    double sum = 0.0;
    int many = 0;
    for (size_t i = 0; i < greys; ++i)
    {
      const double signal = signals[i][1];
      const double light = (Straight(read[i * ways.size()], now)[1] - facts.black[1]) /
                           (facts.white - facts.black[1]);
      if (signal < 0.25 || signal > 0.85 || !(light > 0.0) || !(light < 1.0))
        continue;
      sum += std::log(light) / std::log(signal);
      ++many;
    }
    facts.gamma = many ? sum / many : 0.0;
  }
  m_result.before = ErrorOf(away[0]);
  m_result.greysBefore = ErrorOf(grey[0]);
  if (look)
  {
    m_result.before2000 = ErrorOf(known[0]);
    return;
  }
  m_result.afterGreys = ErrorOf(away[1]);
  m_result.greysAfter = ErrorOf(grey[1]);
  m_result.after = m_result.before;
  m_result.before2000 = m_result.after2000 = ErrorOf(known[0]);
  const Error all = m_result.afterAll = ErrorOf(away[2]);
  if (ways.size() == 3 && IsBetter(all, m_result.before) &&
      all.mean < m_result.afterGreys.mean - 0.1 && all.most < m_result.afterGreys.most + 0.3)
  {
    m_result.greys = m_result.cube = true;
    m_result.after = all;
    m_result.after2000 = ErrorOf(known[2]);
    m_result.greysAfter = ErrorOf(grey[2]);
  }
  else if (IsBetter(m_result.greysAfter, m_result.greysBefore) &&
           IsBetter(m_result.afterGreys, m_result.before, GREYS_MAY_COST))
  {
    m_result.greys = true;
    m_result.after = m_result.afterGreys;
    m_result.after2000 = ErrorOf(known[1]);
  }
  else
    m_result.greysAfter = m_result.greysBefore;
}

// --------------------------------------------------------------------------------------- all of it

Result CCalibration::Run(const Wanted& wanted, const std::function<void()>& steps)
{
  m_wanted = wanted;
  if (wanted.ownWhite)
    m_wanted.colours = 0;
  m_aim = wanted.gamut;
  m_light = 1.0;
  m_result = Result{};
  m_references.clear();
  m_native.reset();
  m_start = m_bench.Clock();
  try
  {
    steps();
  }
  catch (const Stop& stop)
  {
    m_result.why = stop.why;
    m_result.error = stop.error;
    m_bench.Show(Of({}, With::NOTHING));
  }
  // what is not proved is not given
  if (!m_result.cube)
    m_result.correction.cube = Cube{};
  if (!m_result.greys)
    m_result.correction.greys = Greys{};
  m_result.seconds = m_bench.Clock() - m_start;
  return m_result;
}

Result CCalibration::Check(const Wanted& wanted)
{
  return Run(wanted,
             [this]
             {
               Prepare(false);
               Dark();
             });
}

Result CCalibration::Look(const Wanted& wanted)
{
  return Run(wanted,
             [this]
             {
               Prepare(true);
               m_result.white = m_result.facts.white;
               Prove(true);
             });
}

Result CCalibration::Calibrate(const Wanted& wanted)
{
  Result result = Run(wanted,
                      [this]
                      {
                        Prepare(true);
                        MakeGreys();
                        if (m_wanted.colours > 0)
                          MakeColours();
                        Prove(false);
                      });
  m_bench.Take(result.correction);
  return result;
}

std::string CCalibration::Report(const Result& result, const Wanted& wanted,
                                 const std::string& meter, const std::string& display)
{
  std::string out;
  const auto put = [&out](const char* format, auto... values)
  {
    std::array<char, 400> line{};
    const int size = std::snprintf(line.data(), line.size(), format, values...);
    out.append(line.data(),
               std::min<size_t>(static_cast<size_t>(std::max(size, 0)), line.size() - 1)) += '\n';
  };
  const auto error = [&put](const char* what, const Error& e)
  {
    put("  %-28s %6.2f on average, %6.2f for nine in ten, %6.2f the worst", what, e.mean, e.most,
        e.worst);
  };
  static constexpr const char* transfers[] = {"gamma 2.2", "gamma 2.4", "BT.1886", "PQ (HDR10)"};
  const Facts& f = result.facts;
  out += "LibreELEC Hades: calibration with a meter\n";
  put("Meter: %s", meter.c_str());
  put("Display: %s", display.c_str());
  if (wanted.ownWhite)
    put("Wanted: %s; the greys and their light, to its own white; a window of %.0f%%",
        transfers[static_cast<int>(wanted.transfer)], wanted.window * 100.0);
  else
    put("Wanted: %s; %d colours; a window of %.0f%%", transfers[static_cast<int>(wanted.transfer)],
        wanted.colours, wanted.window * 100.0);
  put("Ended: %s%s%s, after %.0f s and %zu readings", WhyId(result.why),
      result.error.empty() ? "" : ": ", result.error.c_str(), result.seconds, result.lines.size());
  out += "\nThe display as it is\n";
  put("  White %.1f cd/m2 at x %.4f y %.4f; black %.4f cd/m2", f.white, f.whiteAt.x, f.whiteAt.y,
      f.black[1]);
  put("  Red %.4f %.4f, green %.4f %.4f, blue %.4f %.4f", f.red.x, f.red.y, f.green.x, f.green.y,
      f.blue.x, f.blue.y);
  if (wanted.ownWhite)
    out += "  (as this meter sees them: it is not told of which display, and may be far off)\n";
  put("  It takes %.2f s to light up and %.2f s to go dark", f.rise, f.fade);
  put("  The readings dance by %.4f cd/m2 in the dark and %.2f%% in white", f.noise.floor,
      f.noise.share * 100.0);
  if (f.turns)
    out += "  It turns the colours of the signal into its own\n";
  if (f.drift > 0.0)
    put("  Its light changed by %.1f%% while it was read", f.drift * 100.0);
  if (result.why == Why::DONE && result.before.mean > 0.0)
  {
    out += "\nColours that nothing was made with (BT.2124; 1 is about the least that is seen, side by "
           "side)\n";
    if (wanted.ownWhite)
      put("  (for a display with its own colours, and a white at x %.4f y %.4f)", result.aim.x,
          result.aim.y);
    error("without a correction", result.before);
    // (measured, and nothing made)
    const bool looked = !(result.afterGreys.mean > 0.0);
    if (!looked)
      error("with the table of greys", result.afterGreys);
    if (result.afterAll.mean > 0.0)
      error("... and with the 3D LUT", result.afterAll);
    error("the greys, without", result.greysBefore);
    if (!looked)
      error("the greys, with", result.greysAfter);
    if (f.gamma > 0.0)
      put("  Its greys are those of a gamma of %.2f", f.gamma);
    if (looked)
    {
      if (wanted.transfer != Transfer::PQ)
        put("  In CIEDE2000: %.2f on average and %.2f the worst", result.before2000.mean,
            result.before2000.worst);
      out += "  Measured alone: no correction was asked for\n";
    }
    else if (wanted.transfer != Transfer::PQ)
      put("  In CIEDE2000: %.2f on average and %.2f the worst, and with what was kept %.2f and "
          "%.2f",
          result.before2000.mean, result.before2000.worst, result.after2000.mean,
          result.after2000.worst);
    if (!looked)
      put("  Better: %s. White with it: %.1f cd/m2",
          result.cube    ? "the table of greys and the 3D LUT"
          : result.greys ? "the table of greys"
                         : "nothing",
          result.Better() ? result.white : f.white);
  }
  out += "\nReadings: seconds, what was over the colour, red, green and blue of the signal, X, Y, Z in "
         "cd/m2\n";
  static constexpr const char* withs[] = {"nothing", "greys", "all"};
  for (const Line& one : result.lines)
    if (one.error.empty())
      put("  %7.1f %-7s %.4f %.4f %.4f  %.5g %.5g %.5g", one.at,
          withs[static_cast<int>(one.patch.with)], one.patch.signal[0], one.patch.signal[1],
          one.patch.signal[2], one.xyz[0], one.xyz[1], one.xyz[2]);
    else
      put("  %7.1f %-7s %.4f %.4f %.4f  %s", one.at, withs[static_cast<int>(one.patch.with)],
          one.patch.signal[0], one.patch.signal[1], one.patch.signal[2], one.error.c_str());
  return out;
}

} // namespace KODI::WINDOWING::GBM::MEASURE
