/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqDesign.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
constexpr AEChannel LAYOUT[]{AE_CH_FR, AE_CH_FL, AE_CH_LFE};

// Independent evaluation of the transfer function on the unit circle.
double Gain(const Path& path, double frequency, unsigned int rate)
{
  const auto z = std::polar(1., -2. * std::numbers::pi * frequency / rate);
  std::complex<double> value = path.gain;
  for (const auto& stage : path.sections)
    value *= (stage.b0 + stage.b1 * z + stage.b2 * z * z) /
             (1. + stage.a1 * z + stage.a2 * z * z);
  return 20 * std::log10(std::abs(value));
}

Profile File(const std::string& text)
{
  const auto read = Read(text);
  const auto* failure = std::get_if<Failure>(&read);
  if (!failure)
    return std::get<Profile>(read);
  ADD_FAILURE() << "line " << failure->line << " of " << text;
  return {{Channel{AE_CH_NULL}}};
}

std::vector<Path> Paths(const std::string& text, unsigned int rate = 48000, double loweredDb = 0)
{
  return Prepare(File(text), loweredDb, LAYOUT, rate);
}

TEST(TestAEPeqDesign, ImportsPerSpeakerOffsetsAndRepeatedPeaksInFileOrder)
{
  constexpr auto text = "Preamp: -14 dB\n"
                        "Filter 1: ON PK Fc 1000 Hz Gain 3 dB Q 2\n"
                        "Channel: L\n"
                        "Preamp: +0.75 dB\n"
                        "Filter 1: ON PEQ Fc 1000 Hz Gain -2 dB Q 3\n"
                        "Channel: LFE\n"
                        "Preamp: -1.5 dB";
  const auto paths = Paths(text);
  ASSERT_EQ(3u, paths.size());
  ASSERT_EQ(1u, paths[0].sections.size());
  ASSERT_EQ(2u, paths[1].sections.size());
  ASSERT_EQ(1u, paths[2].sections.size());
  EXPECT_NEAR(-11., Gain(paths[0], 1000., 48000), 1.e-9);
  EXPECT_NEAR(-12.25, Gain(paths[1], 1000., 48000), 1.e-9);
  EXPECT_NEAR(-12.5, Gain(paths[2], 1000., 48000), 1.e-9);
  EXPECT_EQ(paths[0].sections.front(), paths[1].sections.front());
}

// The values at both ends, at the frequency of the filter and, for this Q, at
// the points an octave away are the definition of a shelf.
TEST(TestAEPeqDesign, AShelfHasHalfItsGainAtItsFrequency)
{
  for (const unsigned rate : {44100u, 48000u, 192000u})
    for (const double gain : {6., -6.})
    {
      const auto text = [&](const char* type) {
        return "Preamp: -20 dB\nFilter: ON " + std::string(type) + " Fc 1000 Hz Gain " +
               std::to_string(gain) + " dB Q 0.5\n";
      };
      const auto bass = Paths(text("LSC"), rate).front();
      const auto treble = Paths(text("HSC"), rate).front();
      EXPECT_NEAR(gain - 20, Gain(bass, 0, rate), 1.e-9);
      EXPECT_NEAR(gain / 2 - 20, Gain(bass, 1000, rate), 1.e-9);
      EXPECT_NEAR(-20, Gain(bass, rate / 2., rate), 1.e-9);
      EXPECT_NEAR(-20, Gain(treble, 0, rate), 1.e-9);
      EXPECT_NEAR(gain / 2 - 20, Gain(treble, 1000, rate), 1.e-9);
      EXPECT_NEAR(gain - 20, Gain(treble, rate / 2., rate), 1.e-9);
      // The analog shelf with a slope of one, sampled well below half the rate.
      const double a = std::pow(10., gain / 40);
      for (const double frequency : {250., 500., 2000.})
      {
        const double w = std::tan(std::numbers::pi * frequency / rate) /
                         std::tan(std::numbers::pi * 1000 / rate);
        const std::complex<double> s(0, w);
        const auto h = a * (s * s + std::sqrt(a) / 0.5 * s + a) /
                       (a * s * s + std::sqrt(a) / 0.5 * s + 1.);
        EXPECT_NEAR(20 * std::log10(std::abs(h)) - 20, Gain(bass, frequency, rate), 1.e-9);
      }
    }
}

// The same file serves every rate. Above half of it there is no sound that a
// filter could change. The others, and the preamp, go on.
TEST(TestAEPeqDesign, AFilterAboveWhatTheRateCarriesLeavesTheRest)
{
  const std::string rest = "Preamp: -9 dB\nFilter: ON PK Fc 1000 Hz Gain 3 dB Q 1\n";
  const auto plain = Paths(rest, 32000).front();
  const auto same = [&](const std::string& line, unsigned int rate)
  {
    const auto path = Paths(rest + line, rate).front();
    return path.gain == plain.gain && path.sections.size() == 1;
  };
  for (const auto* type : {"PK", "HSC"})
  {
    const auto line = [&](const std::string& frequency)
    { return "Filter: ON " + std::string(type) + " Fc " + frequency + " Hz Gain 6 dB Q 4"; };
    EXPECT_TRUE(same(line("16000"), 32000)) << type;
    EXPECT_FALSE(same(line("16000"), 44100)) << type;
    // Above the rate itself, the formula would make a filter at another frequency.
    EXPECT_TRUE(same(line("50000"), 48000)) << type;
    // So close to half the rate that rounding would leave it unstable.
    EXPECT_TRUE(same(line("23999.999999999996"), 48000)) << type;
  }
  // All the sound of this rate is on the side of a low shelf that it changes.
  const auto shelf = Paths(rest + "Filter: ON LSC Fc 20000 Hz Gain 6 dB Q 0.7", 32000).front();
  for (const double frequency : {20., 1000., 15000.})
    EXPECT_NEAR(Gain(plain, frequency, 32000) + 6, Gain(shelf, frequency, 32000), 1.e-9);
}

// Windows calls the surrounds of 5.1 the side or the back, by the device.
TEST(TestAEPeqDesign, OnePairOfSurroundsHasTwoNames)
{
  constexpr AEChannel back[]{AE_CH_FL, AE_CH_FR, AE_CH_BL, AE_CH_BR};
  constexpr AEChannel side[]{AE_CH_FL, AE_CH_FR, AE_CH_SL, AE_CH_SR};
  constexpr AEChannel both[]{AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR};
  const auto levels = [](const std::string& text, std::span<const AEChannel> speakers)
  {
    std::vector<int> db;
    for (const auto& path : Prepare(File(text), 0, speakers, 48000))
      db.push_back(static_cast<int>(std::lround(Gain(path, 1000, 48000))));
    return db;
  };
  const std::string all = "Preamp: -1 dB\n";
  const std::string sides = all + "Channel: SL\nPreamp: -3 dB\nChannel: SR\nPreamp: -4 dB\n";
  const std::string backs = all + "Channel: RL\nPreamp: -5 dB\nChannel: RR\nPreamp: -6 dB\n";
  EXPECT_EQ((std::vector{-1, -1, -4, -5}), levels(sides, back));
  EXPECT_EQ((std::vector{-1, -1, -4, -5}), levels(sides, side));
  EXPECT_EQ((std::vector{-1, -1, -6, -7}), levels(backs, side));
  // Each pair keeps its own name where there are two, in the output or the file.
  EXPECT_EQ((std::vector{-1, -1, -4, -5}), levels(sides, both));
  EXPECT_EQ((std::vector{-6, -7, -1, -1}), levels(backs, both));
  EXPECT_EQ((std::vector{-1, -1, -6, -7}), levels(sides + "Channel: ALL\n" + backs.substr(all.size()), back));
}

TEST(TestAEPeqDesign, OnlyBuildsTheFiltersThatDoSomething)
{
  const auto paths = Paths("Channel: L\nPreamp: -18 dB\n"
                           "Filter 1: ON PK Fc 1000 Hz Gain 5 dB Q 2\n"
                           "Filter 2: OFF PK Fc 1000 Hz Gain 18 dB Q 1\n"
                           "Filter 3: ON PK Fc 1000 Hz Gain -2 dB Q 3\n"
                           "Channel: R\nFilter: ON PK Fc 100 Hz Gain 0 dB Q 4\n"
                           "Channel: SUB\nPreamp: -6 dB");
  ASSERT_EQ(3u, paths.size());
  EXPECT_TRUE(paths[0].Neutral());
  ASSERT_EQ(2u, paths[1].sections.size());
  EXPECT_NEAR(-15., Gain(paths[1], 1000., 48000), 1.e-9);
  EXPECT_NEAR(-18., Gain(paths[1], 0., 48000), 1.e-9);
  EXPECT_FALSE(paths[2].Neutral());
  EXPECT_NEAR(-6., Gain(paths[2], 1000., 48000), 1.e-9);
}

TEST(TestAEPeqDesign, KnowsAFileThatLeavesTheSoundAsItIs)
{
  for (const auto* text : {"Preamp: 0 dB", "Channel: L", "Preamp: 3 dB\nPreamp: -3 dB",
                           "Filter: OFF PK Fc 100 Hz Gain 9 dB Q 1",
                           "Filter: ON LSC Fc 100 Hz Gain 0 dB Q 1"})
    EXPECT_FALSE(ChangesSound(File(text))) << text;
  for (const auto* text : {"Preamp: -0.1 dB", "Channel: SR\nPreamp: 3 dB",
                           "Channel: BC\nFilter: ON PK Fc 100 Hz Gain -1 dB Q 1"})
    EXPECT_TRUE(ChangesSound(File(text))) << text;
}

TEST(TestAEPeqDesign, NothingIsMissingWhereThePreampCoversTheCurve)
{
  // Cuts need no preamp. The other three are the usual exports.
  for (const auto* text :
       {"Filter: ON PK Fc 60 Hz Gain -3 dB Q 4",
        "Filter: ON PK Fc 41.3 Hz Gain -7.2 dB Q 6.5\nFilter: ON PK Fc 63.8 Hz Gain -4.1 dB Q 5\n"
        "Filter: ON HSC Fc 8000 Hz Gain -2 dB Q 0.7",
        "Preamp: -6 dB\nFilter: ON PK Fc 1000 Hz Gain 6 dB Q 1",
        "Preamp: -6.3 dB\nFilter: ON LSC Fc 105 Hz Gain 6.3 dB Q 0.7",
        "Preamp: -3.96 dB\nFilter: ON PK Fc 100 Hz Gain 4 dB Q 1"})
    EXPECT_EQ(0, MissingDb(File(text))) << text;
}

TEST(TestAEPeqDesign, SaysHowFarTheVolumeHasToGoDown)
{
  EXPECT_DOUBLE_EQ(6, MissingDb(File("Filter: ON PK Fc 1000 Hz Gain 6 dB Q 1")));
  EXPECT_DOUBLE_EQ(2.6, MissingDb(File("Preamp: -1 dB\nFilter: ON HSC Fc 9000 Hz Gain 3.55 dB Q 0.7")));
  EXPECT_DOUBLE_EQ(1.5, MissingDb(File("Preamp: 1.5 dB")));
  // The loudest speaker decides, also when this output does not have it.
  EXPECT_DOUBLE_EQ(9, MissingDb(File("Preamp: -4 dB\nChannel: SL\nPreamp: 1 dB\n"
                                     "Filter: ON PK Fc 90 Hz Gain 12 dB Q 3")));
  // The narrowest and highest filter of all, away from every round frequency.
  EXPECT_DOUBLE_EQ(30, MissingDb(File("Filter: ON PK Fc 12.345 Hz Gain 30 dB Q 100")));
  EXPECT_DOUBLE_EQ(30, MissingDb(File("Filter: ON PK Fc 95432.1 Hz Gain 30 dB Q 100")));
}

// Filters add up between their frequencies, where no line of the file says how
// much. Look for the highest point in steps far smaller than any filter here.
TEST(TestAEPeqDesign, TheLoweredCurveNeverPassesFullScale)
{
  for (const auto* text :
       {"Filter: ON PK Fc 800 Hz Gain 6 dB Q 1\nFilter: ON PK Fc 1100 Hz Gain 6 dB Q 1",
        "Filter: ON LSC Fc 80 Hz Gain 9 dB Q 1.4\nFilter: ON PK Fc 70 Hz Gain -5 dB Q 8\n"
        "Filter: ON PK Fc 19000 Hz Gain 4 dB Q 0.4",
        "Filter: ON PK Fc 300 Hz Gain 8 dB Q 30\nFilter: ON PK Fc 306 Hz Gain 8 dB Q 30"})
  {
    const double missing = MissingDb(File(text));
    double worst = -100;
    for (const unsigned int rate : {44100u, 48000u, 192000u})
    {
      const auto path = Paths(text, rate, missing).front();
      double loudest = -100;
      for (double f = 5; f < rate / 2.; f *= 1.0002)
        loudest = std::max(loudest, Gain(path, f, rate));
      EXPECT_LE(loudest, 1.e-3) << rate << " Hz, " << text;
      worst = std::max(worst, loudest);
    }
    EXPECT_GT(worst, -0.11) << text;
  }
}
} // namespace
