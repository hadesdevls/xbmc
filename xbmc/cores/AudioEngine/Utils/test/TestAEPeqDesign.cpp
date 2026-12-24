/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqDesign.h"

#include <complex>
#include <numbers>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
using Reason = DesignError::Reason;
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

TEST(TestAEPeqDesign, ImportsPerSpeakerOffsetsAndRepeatedPeaksInFileOrder)
{
  constexpr auto text = "Preamp: -14 dB\n"
                        "Filter 1: ON PK Fc 1000 Hz Gain 3 dB Q 2\n"
                        "Channel: L\n"
                        "Preamp: +0.75 dB\n"
                        "Filter 1: ON PEQ Fc 1000 Hz Gain -2 dB Q 3\n"
                        "Channel: LFE\n"
                        "Preamp: -1.5 dB";
  const auto result = Prepare(text, LAYOUT, 48000);
  const auto* preview = std::get_if<Preview>(&result);
  ASSERT_NE(nullptr, preview);
  ASSERT_EQ(3u, preview->paths.size());
  ASSERT_EQ(1u, preview->paths[0].sections.size());
  ASSERT_EQ(2u, preview->paths[1].sections.size());
  ASSERT_EQ(1u, preview->paths[2].sections.size());
  EXPECT_NEAR(-11., Gain(preview->paths[0], 1000., 48000), 1.e-9);
  EXPECT_NEAR(-12.25, Gain(preview->paths[1], 1000., 48000), 1.e-9);
  EXPECT_NEAR(-12.5, Gain(preview->paths[2], 1000., 48000), 1.e-9);
  EXPECT_EQ(preview->paths[0].sections.front(), preview->paths[1].sections.front());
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
      const auto low = Prepare(text("LSC"), LAYOUT, rate);
      const auto high = Prepare(text("HSC"), LAYOUT, rate);
      ASSERT_TRUE(std::holds_alternative<Preview>(low) && std::holds_alternative<Preview>(high));
      const auto& bass = std::get<Preview>(low).paths.front();
      const auto& treble = std::get<Preview>(high).paths.front();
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

// The same file serves every rate. A filter above the highest frequency of an
// output cannot be made there, and leaving it out would not be the same sound.
TEST(TestAEPeqDesign, RefusesAFilterThatThisRateCannotCarry)
{
  constexpr auto text = "Preamp: -20 dB\nFilter: OFF PK Fc 23000 Hz Gain 3 dB Q 1\n"
                        "Channel: R\nFilter: ON PK Fc 22050 Hz Gain 3 dB Q 1";
  EXPECT_TRUE(std::holds_alternative<Preview>(Prepare(text, LAYOUT, 48000)));
  const auto result = Prepare(text, LAYOUT, 44100);
  const auto* error = std::get_if<Failure>(&result);
  ASSERT_NE(nullptr, error);
  EXPECT_EQ(Code::FREQUENCY, error->code);
  EXPECT_EQ(4u, error->line);
}

TEST(TestAEPeqDesign, RejectsExcessiveCombinedGainOnOnlyOneSpeaker)
{
  const auto result = Prepare("Preamp: -14 dB\n"
                              "Filter 1: ON PK Fc 1000 Hz Gain 3 dB Q 2\n"
                              "Channel: L\nPreamp: 13 dB",
                              LAYOUT, 48000);
  const auto* error = std::get_if<DesignError>(&result);
  ASSERT_NE(nullptr, error);
  EXPECT_EQ(Reason::INSUFFICIENT_HEADROOM, error->reason);
  EXPECT_EQ(AE_CH_FL, error->speaker);
}

TEST(TestAEPeqDesign, PreservesTheFullPreviewAndOnlyBuildsActiveStages)
{
  const auto result = Prepare("Channel: L\nPreamp: -18 dB\n"
                              "Filter 1: ON PK Fc 1000 Hz Gain 5 dB Q 2\n"
                              "Filter 2: OFF PK Fc 1000 Hz Gain 18 dB Q 1\n"
                              "Filter 3: ON PK Fc 1000 Hz Gain -2 dB Q 3\n"
                              "Channel: R\nFilter: ON PK Fc 100 Hz Gain 0 dB Q 4\n"
                              "Channel: SUB\nPreamp: -6 dB",
                              LAYOUT, 48000);
  const auto* preview = std::get_if<Preview>(&result);
  ASSERT_NE(nullptr, preview);
  ASSERT_EQ(3u, preview->paths.size());
  EXPECT_TRUE(preview->paths[0].Neutral());
  EXPECT_DOUBLE_EQ(1., preview->paths[0].peakBound);
  EXPECT_EQ(AE_CH_FL, preview->profile.channels[1].speaker);
  ASSERT_EQ(3u, preview->profile.channels[1].effects.size());
  EXPECT_FALSE(preview->profile.channels[1].effects[1].on);
  const auto& left = preview->paths[1];
  ASSERT_EQ(2u, left.sections.size());
  EXPECT_NEAR(-15., Gain(left, 1000., 48000), 1.e-9);
  EXPECT_NEAR(-18., Gain(left, 0., 48000), 1.e-9);
  EXPECT_GT(left.peakBound, left.gain);
  EXPECT_LT(left.peakBound, 1.);
  EXPECT_FALSE(preview->paths[2].Neutral());
  EXPECT_NEAR(-6., Gain(preview->paths[2], 1000., 48000), 1.e-9);
}

TEST(TestAEPeqDesign, BoundsTheImpulseIncludingTheDecayOfNarrowSections)
{
  for (unsigned rate : {44100u, 48000u, 96000u, 192000u, 384000u})
  {
    const auto r = Prepare("Preamp: -40 dB\nFilter: ON PK Fc 20 Hz Gain 18 dB Q 20",
                           LAYOUT, rate);
    const auto* preview = std::get_if<Preview>(&r);
    ASSERT_NE(nullptr, preview) << rate;
    ASSERT_EQ(3u, preview->paths.size());
    const auto& path = preview->paths.front();
    ASSERT_EQ(1u, path.sections.size());
    EXPECT_NEAR(-22., Gain(path, 20, rate), 1.e-5);
    EXPECT_DOUBLE_EQ(path.peakBound, preview->paths.back().peakBound);
    EXPECT_NE(path.sections.data(), preview->paths.back().sections.data());

    // Direct form I. Matching the sign of the reversed impulse gives the
    // largest possible output at the last sample for that finite history.
    const auto& b = path.sections.front();
    long double previous = 0, older = 0, absolute = 0;
    for (size_t i = 0; i < 262144; ++i)
    {
      const long double feed = i == 0 ? b.b0 : i == 1 ? b.b1 : i == 2 ? b.b2 : 0.;
      const long double sample = feed * path.gain - b.a1 * previous - b.a2 * older;
      older = previous;
      previous = sample;
      absolute += std::abs(sample);
    }
    EXPECT_LE(absolute, path.peakBound + 1.e-9);
    EXPECT_LT(path.peakBound, 1.);
  }
}

TEST(TestAEPeqDesign, ChecksTheCombinedResponseEvenWhenEachStageFits)
{
  const std::string tone = "Filter: ON PK Fc 1000 Hz Gain 6 dB Q 1\n";
  const std::string text = "Channel: R\nPreamp: -9 dB\nChannel: L\nPreamp: -9 dB\n";
  ASSERT_TRUE(std::holds_alternative<Preview>(Prepare(text + tone, LAYOUT, 48000)));
  const auto result = Prepare(text + tone + tone, LAYOUT, 48000);
  const auto* failure = std::get_if<DesignError>(&result);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(Reason::INSUFFICIENT_HEADROOM, failure->reason);
  EXPECT_EQ(AE_CH_FL, failure->speaker);
  EXPECT_EQ(4u, failure->line);
}

TEST(TestAEPeqDesign, RejectsBoostThatOnlyExceedsUnityAfterTheFirstBatch)
{
  // The center gain is +12 dB after the preamp. At 192 kHz the first
  // 128 samples cover less than 1/70 of one cycle of this 20 Hz tone.
  const auto r = Prepare("Preamp: -6 dB\nFilter: ON PK Fc 20 Hz Gain 18 dB Q 20",
                         LAYOUT, 192000);
  const auto* failure = std::get_if<DesignError>(&r);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(Reason::INSUFFICIENT_HEADROOM, failure->reason);
  EXPECT_EQ(AE_CH_FR, failure->speaker);
}

TEST(TestAEPeqDesign, DoesNotConfuseIdenticalBandsWithIdenticalHeadroom)
{
  constexpr auto text = "Channel: R\nPreamp: -15 dB\nChannel: ALL\n"
                        "Filter: ON PK Fc 900 Hz Gain 3 dB Q 1";
  const auto r = Prepare(text, LAYOUT, 48000);
  const auto* failure = std::get_if<DesignError>(&r);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(AE_CH_FL, failure->speaker);
  EXPECT_EQ(4u, failure->line);
  EXPECT_EQ(Reason::INSUFFICIENT_HEADROOM, failure->reason);
}

TEST(TestAEPeqDesign, ReturnsNoPartialPlanForBadInputCancellationOrUnstableFilters)
{
  const auto bad = Prepare("Preamp: -5 dB\nInclude: foo", LAYOUT, 48000);
  ASSERT_TRUE(std::holds_alternative<Failure>(bad));
  EXPECT_EQ(Code::UNKNOWN_DIRECTIVE, std::get<Failure>(bad).code);
  std::stop_source cancel;
  cancel.request_stop();
  const auto stopped = Prepare("Preamp: -5 dB", LAYOUT, 48000, cancel.get_token());
  ASSERT_TRUE(std::holds_alternative<DesignError>(stopped));
  EXPECT_EQ(Reason::CANCELLED, std::get<DesignError>(stopped).reason);
  const auto edge = Prepare("Preamp: -60 dB\nFilter: ON PK Fc 23999.999999999996 Hz Gain 6 dB Q 20",
                            LAYOUT, 48000);
  const auto* failure = std::get_if<DesignError>(&edge);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(Reason::UNSTABLE, failure->reason);
  EXPECT_EQ(2u, failure->line);
}
} // namespace
