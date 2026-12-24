/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AERoomDesign.h"

#include <cmath>
#include <complex>
#include <numbers>

#include <gtest/gtest.h>

namespace
{
using namespace AE::ROOM;

std::vector<float> Beat(size_t taps, size_t place, float level = 1)
{
  std::vector<float> filter(taps);
  filter[place] = level;
  return filter;
}

Room One(unsigned int rate, std::vector<std::vector<float>> filters, std::vector<Route> routes)
{
  return {"room", {{rate, std::move(filters), std::move(routes)}}, 0};
}

double LevelDb(const std::vector<float>& taps, double frequency, unsigned int rate)
{
  std::complex<double> sum = 0;
  for (size_t i = 0; i < taps.size(); ++i)
    sum += static_cast<double>(taps[i]) *
           std::polar(1., -2 * std::numbers::pi * frequency * static_cast<double>(i) / rate);
  return 20 * std::log10(std::abs(sum));
}

const std::vector<AEChannel> STEREO{AE_CH_FL, AE_CH_FR};
const std::vector<AEChannel> FIVE{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR};
const std::vector<AEChannel> SIDE{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR};
const std::vector<AEChannel> SEVEN{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE,
                                   AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR};

TEST(TestAERoomDesign, OneFilterForEverySpeaker)
{
  auto room = One(48000, {Beat(100, 30)}, {{AE_CH_NULL, AE_CH_NULL, 0}});
  room.loweredDb = 6;
  const auto plan = Prepare(room, FIVE, 48000);
  ASSERT_TRUE(plan);
  ASSERT_EQ(6U, plan->paths.size());
  ASSERT_EQ(1U, plan->filters.size()); // It is kept once.
  EXPECT_FLOAT_EQ(static_cast<float>(std::pow(10, -0.3)), plan->filters[0][30]);
  for (size_t i = 0; i < 6; ++i)
  {
    EXPECT_EQ(i, plan->paths[i].from);
    EXPECT_EQ(i, plan->paths[i].to);
  }
  EXPECT_EQ(30U, plan->delay);
  EXPECT_EQ(31U, plan->length);
}

TEST(TestAERoomDesign, TheFirstSpeakerSaysWhatItTakes)
{
  // The subwoofer comes earlier, and the back one has nothing.
  auto room = One(48000, {Beat(4000, 900), Beat(4000, 700, -0.5f), Beat(4000, 100)},
                  {{AE_CH_FL, AE_CH_FL, 0}, {AE_CH_FR, AE_CH_FR, 1}, {AE_CH_LFE, AE_CH_LFE, 2}});
  room.loweredDb = 20;
  auto plan = Prepare(room, FIVE, 48000);
  ASSERT_TRUE(plan);
  EXPECT_EQ(700U, plan->delay);
  EXPECT_EQ(901U, plan->length);
  EXPECT_EQ(3U, plan->paths.size());
  EXPECT_EQ((Plan::Plain{700, 0.1f}), plan->speakers[4]);
  // A correction of the subwoofer alone.
  room.versions[0].routes = {{AE_CH_LFE, AE_CH_LFE, 2}};
  plan = Prepare(room, FIVE, 48000);
  ASSERT_TRUE(plan);
  EXPECT_EQ(100U, plan->delay);
  // For stereo it has nothing.
  EXPECT_FALSE(Prepare(room, STEREO, 48000));
}

TEST(TestAERoomDesign, TheSurroundsWithEitherName)
{
  const auto room =
      One(48000, {Beat(9, 1), Beat(9, 2)}, {{AE_CH_BL, AE_CH_BL, 0}, {AE_CH_BR, AE_CH_BR, 1}});
  for (const auto* speakers : {&FIVE, &SIDE, &SEVEN})
  {
    const auto plan = Prepare(room, *speakers, 48000);
    ASSERT_TRUE(plan);
    ASSERT_EQ(2U, plan->paths.size());
    EXPECT_EQ(4U, plan->paths[0].to);
    EXPECT_EQ(5U, plan->paths[1].to);
  }
  // Those of a correction for both pairs are not mixed up.
  const auto both =
      One(48000, {Beat(9, 1), Beat(9, 2)}, {{AE_CH_BL, AE_CH_BL, 0}, {AE_CH_SL, AE_CH_SL, 1}});
  const auto plan = Prepare(both, SIDE, 48000);
  ASSERT_TRUE(plan);
  ASSERT_EQ(1U, plan->paths.size());
  EXPECT_EQ(2U, plan->delay);
}

TEST(TestAERoomDesign, TheSidesOfAnOldFile)
{
  // A file of 7.1 with the mask FF: its last two channels are for the sides.
  auto room =
      One(48000, {Beat(9, 0), Beat(9, 1), Beat(9, 2)},
          {{AE_CH_BL, AE_CH_BL, 0}, {AE_CH_FLOC, AE_CH_FLOC, 1}, {AE_CH_FROC, AE_CH_FROC, 2}});
  using Places = std::vector<std::pair<size_t, size_t>>; // The speaker, and its filter.
  const auto places = [&](const std::vector<AEChannel>& speakers)
  {
    Places places;
    if (const auto heard = Listen(room, speakers, 48000))
      for (size_t i = 0; i < speakers.size(); ++i)
        for (const auto* route : heard->speakers[i])
          places.emplace_back(i, route->filter);
    return places;
  };
  EXPECT_EQ((Places{{4, 0}, {6, 1}, {7, 2}}), places(SEVEN));
  // With one pair, it is for the back ones, whatever its name.
  EXPECT_EQ((Places{{4, 0}}), places(FIVE));
  EXPECT_EQ((Places{{4, 0}}), places(SIDE));
  // An output that has them.
  auto nine = SEVEN;
  nine.insert(nine.end(), {AE_CH_FLOC, AE_CH_FROC});
  EXPECT_EQ((Places{{4, 0}, {8, 1}, {9, 2}}), places(nine));
  // A file that also has the sides means what it says.
  room.versions[0].routes.push_back({AE_CH_SL, AE_CH_SL, 0});
  EXPECT_EQ((Places{{4, 0}, {6, 0}, {7, 2}}), places(SEVEN));
}

TEST(TestAERoomDesign, SoundForASpeakerThatIsNotThere)
{
  const auto room =
      One(48000, {Beat(9, 1)}, {{AE_CH_FL, AE_CH_FL, 0}, {AE_CH_FL, AE_CH_LFE, 0, 0.5}});
  EXPECT_FALSE(Prepare(room, STEREO, 48000));
  const auto plan = Prepare(room, FIVE, 48000);
  ASSERT_TRUE(plan);
  ASSERT_EQ(2U, plan->paths.size());
  EXPECT_EQ(0U, plan->paths[1].from);
  EXPECT_EQ(3U, plan->paths[1].to);
  EXPECT_EQ(0.5f, plan->filters[plan->paths[1].filter][1]);
  EXPECT_FALSE(Prepare(Room{}, STEREO, 48000));
}

TEST(TestAERoomDesign, DelaysOfAText)
{
  const auto room =
      One(48000, {Beat(9, 1)}, {{AE_CH_FL, AE_CH_FL, 0, 1, 2.5}, {AE_CH_FR, AE_CH_FR, 0}});
  const auto plan = Prepare(room, STEREO, 48000);
  ASSERT_TRUE(plan);
  EXPECT_EQ(1, plan->filters[plan->paths[0].filter][121]);
  EXPECT_EQ(1, plan->filters[plan->paths[1].filter][1]);
  EXPECT_EQ(1U, plan->delay);
}

TEST(TestAERoomDesign, NoFrequencyGetsLouder)
{
  EXPECT_EQ(0, MissingDb(One(48000, {Beat(9, 1)}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  EXPECT_EQ(0, MissingDb(One(48000, {Beat(9, 1, 0.1f)}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  // Two equal ones after another add up at some frequencies.
  std::vector<float> two(50);
  two[3] = two[24] = 1;
  EXPECT_NEAR(6.1, MissingDb(One(48000, {two}, {{AE_CH_NULL, AE_CH_NULL, 0}})), 1.e-9);
  // Whatever sounds in both speakers, upside down as well.
  EXPECT_NEAR(3.6,
              MissingDb(One(48000, {Beat(9, 1), Beat(9, 5)},
                            {{AE_CH_FL, AE_CH_FL, 0}, {AE_CH_FR, AE_CH_FL, 1, -0.5}})),
              1.e-9);
  // A narrow point between those that a transform looks at.
  std::vector<float> narrow(4000);
  for (size_t i = 0; i < narrow.size(); ++i)
    narrow[i] = static_cast<float>(std::cos(2 * std::numbers::pi * 1000.123 * i / 48000) / 1000);
  EXPECT_NEAR(6.1, MissingDb(One(48000, {narrow}, {{AE_CH_NULL, AE_CH_NULL, 0}})), 1.e-9);
  // One of 131,072 points and more, as REW writes them: one transform does not hold it.
  std::vector<float> most(140000);
  most[5] = most[135005] = 0.5;
  EXPECT_EQ(0, MissingDb(One(48000, {most}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  std::vector<float> long_tone(140000);
  for (size_t i = 0; i < long_tone.size(); ++i)
    long_tone[i] = static_cast<float>(std::cos(2 * std::numbers::pi * 1000.123 * i / 48000) * 2 /
                                      long_tone.size());
  EXPECT_EQ(0, MissingDb(One(48000, {long_tone}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  EXPECT_NEAR(6.1, MissingDb(One(48000, {long_tone}, {{AE_CH_NULL, AE_CH_NULL, 0, 2}})), 1.e-9);
  // The worst of all its rates.
  auto room = One(44100, {Beat(9, 1)}, {{AE_CH_NULL, AE_CH_NULL, 0}});
  room.versions.push_back({48000, {two}, {{AE_CH_FL, AE_CH_FL, 0}}});
  EXPECT_NEAR(6.1, MissingDb(room), 1.e-9);
}

// What people see of it.
TEST(TestAERoomDesign, TheCurveOfASpeaker)
{
  const std::vector<double> points{20, 100, 1000, 10000, 20000};
  const auto curve = [&](const Room& room, size_t speaker = 0)
  { return Response(*Listen(room, STEREO, 48000), speaker, points); };
  const auto flat = [&](double db, const std::vector<double>& levels)
  {
    ASSERT_EQ(points.size(), levels.size());
    for (const double level : levels)
      EXPECT_NEAR(db, level, 0.01);
  };
  flat(0, curve(One(48000, {Beat(9, 1)}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  // At its level, upside down or not, and at any rate.
  flat(-6.02, curve(One(48000, {Beat(9, 1)}, {{AE_CH_FL, AE_CH_FL, 0, -0.5}})));
  flat(-6.02, curve(One(192000, {Beat(9, 1, 0.5f)}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  flat(SILENCE_DB, curve(One(48000, {Beat(9, 1, 1.e-9f)}, {{AE_CH_NULL, AE_CH_NULL, 0}})));
  // It has none.
  EXPECT_TRUE(curve(One(48000, {Beat(9, 1)}, {{AE_CH_FL, AE_CH_FL, 0}}), 1).empty());

  // Of its own sound, whatever else comes out of it. Or of the first one, if it has none.
  const std::vector<std::vector<float>> beats{Beat(9, 1), Beat(9, 1, 0.5f), Beat(9, 1, 0.25f)};
  const auto mixed = One(48000, beats,
                         {{AE_CH_FR, AE_CH_FL, 0}, {AE_CH_FL, AE_CH_FL, 1},
                          {AE_CH_FL, AE_CH_FR, 1}, {AE_CH_FL, AE_CH_FR, 2}});
  flat(-6.02, curve(mixed));
  flat(20 * std::log10(0.75), curve(mixed, 1));

  // Two parts of one sound that come together, and two that are half a wave of 1 kHz apart.
  const auto two = [&](double delay)
  {
    return curve(One(48000, {Beat(9, 1, 0.5f)},
                     {{AE_CH_FL, AE_CH_FL, 0}, {AE_CH_FL, AE_CH_FL, 0, 1, delay}}));
  };
  flat(0, two(0));
  const auto apart = two(0.5);
  EXPECT_NEAR(0, apart[0], 0.05);
  EXPECT_LT(apart[2], -20);

  // A narrow hole is as deep as it is heard: with what is around it.
  std::vector<float> comb(4801);
  comb[0] = comb[4800] = 0.5; // 100 ms: a hole every 10 Hz.
  const auto echo = curve(One(48000, {comb}, {{AE_CH_NULL, AE_CH_NULL, 0}}));
  EXPECT_NEAR(-3.01, echo[3], 0.05);
  // Above what its file has there is nothing.
  const auto low = curve(One(16000, {Beat(9, 1)}, {{AE_CH_NULL, AE_CH_NULL, 0}}));
  EXPECT_NEAR(0, low[2], 0.01);
  EXPECT_EQ(SILENCE_DB, low[3]);
}

TEST(TestAERoomDesign, AnotherRateSoundsTheSame)
{
  // An echo makes a comb: what it does at each frequency is known.
  std::vector<float> comb(600);
  comb[0] = 1;
  comb[480] = 0.5; // 10 ms
  const auto room = One(48000, {comb}, {{AE_CH_NULL, AE_CH_NULL, 0}});
  for (const unsigned int rate : {44100U, 88200U, 96000U, 192000U, 32000U})
  {
    SCOPED_TRACE(rate);
    const auto plan = Prepare(room, STEREO, rate);
    ASSERT_TRUE(plan);
    const auto& taps = plan->filters[0];
    // The start of the filter is not cut, and the delay goes with it.
    EXPECT_GE(plan->delay, rate / 1000);
    EXPECT_LE(plan->delay, 48U + 700U);
    EXPECT_LE(plan->length, plan->delay + rate / 100 + rate / 400);
    for (const double frequency : {20., 1000., 1050., 7025., 13333.})
      EXPECT_NEAR(LevelDb(comb, frequency, 48000), LevelDb(taps, frequency, rate), 0.01)
          << frequency;
  }
}

TEST(TestAERoomDesign, TheVersionOfEachRate)
{
  Room room{"room", {}, 0};
  for (const unsigned int rate : {44100U, 48000U, 96000U})
    room.versions.push_back(
        {rate, {Beat(200000 / 1000, rate / 1000)}, {{AE_CH_NULL, AE_CH_NULL, 0}}});
  for (const unsigned int rate : {44100U, 48000U, 96000U})
    EXPECT_EQ(rate / 1000, Prepare(room, STEREO, rate)->delay);
  EXPECT_EQ(96000U, Listen(room, STEREO, 88200)->version->sampleRate);
  EXPECT_EQ(44100U, Listen(room, STEREO, 32000)->version->sampleRate);
  EXPECT_EQ(96000U, Listen(room, STEREO, 192000)->version->sampleRate);
}

TEST(TestAERoomDesign, WhatTheEngineGets)
{
  const auto room = One(48000, {Beat(4000, 700)}, {{AE_CH_NULL, AE_CH_NULL, 0}});
  const AE::SOUND::Output output{48000, STEREO};
  const auto on = Correction::Make(&room, output);
  EXPECT_EQ(700U, on->Needs());
  EXPECT_FALSE(on->Refused());
  const auto off = Correction::Make(nullptr, output);
  EXPECT_TRUE(off->Idle());
  EXPECT_FALSE(off->Refused());
}
} // namespace
