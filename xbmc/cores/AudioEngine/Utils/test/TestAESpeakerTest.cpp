/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AESpeakerTest.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

using namespace AE::SPEAKERS;

namespace
{
double Db(double power)
{
  return 10 * std::log10(std::max(power, 1.e-30));
}

double Power(const std::vector<float>& noise)
{
  double sum = 0;
  for (const float value : noise)
    sum += static_cast<double>(value) * value;
  return sum / noise.size();
}

// Of the tones between two frequencies.
double Band(const std::vector<float>& noise, unsigned int rate, double low, double high)
{
  const double length = noise.size();
  double sum = 0;
  for (auto bin = std::lround(low * length / rate); bin < std::lround(high * length / rate); ++bin)
  {
    const auto turn = std::polar(1., -2 * std::numbers::pi * bin / length);
    std::complex<double> total = 0;
    for (const float value : noise)
      total = total * turn + static_cast<double>(value);
    sum += 2 * std::norm(total) / (length * length);
  }
  return sum;
}
} // namespace

// The same level at every rate, as much in each octave, and nothing else.
TEST(TestAESpeakerTest, SoftPinkNoise)
{
  for (const unsigned int rate : {44100u, 48000u, 192000u})
  {
    const auto noise = Noise(rate, 500, 2000, TEST_DB);
    EXPECT_NEAR(TEST_DB, Db(Power(noise)), 0.01) << rate;
    // (a surprise for nobody)
    const auto [least, most] = std::minmax_element(noise.begin(), noise.end());
    EXPECT_LT(20 * std::log10(std::max(-*least, *most)), TEST_DB + 15) << rate;
  }
  const auto rumble = Noise(8000, 40, 80, TEST_DB);
  const double all = Power(rumble);
  EXPECT_NEAR(all, Band(rumble, 8000, 39, 81), all * 1.e-3);
  EXPECT_NEAR(Band(rumble, 8000, 39, 56.5), Band(rumble, 8000, 56.5, 81), all * 0.03);
}

TEST(TestAESpeakerTest, OneSpeakerAtATime)
{
  const std::vector<AEChannel> speakers{AE_CH_FL, AE_CH_FR, AE_CH_LFE};
  TestSound sound(speakers, 48000, true);
  std::vector<float> all;
  const auto play = [&](double seconds)
  {
    std::vector<float> block(480 * speakers.size());
    bool heard = false;
    for (int i = 0; i < seconds * 100; ++i)
    {
      heard = sound.Fill(block.data(), 480);
      all.insert(all.end(), block.begin(), block.end());
    }
    return heard;
  };
  const auto level = [&](size_t speaker, double from, double to)
  {
    std::vector<float> part;
    for (auto n = static_cast<size_t>(from * 48000); n < static_cast<size_t>(to * 48000); ++n)
      part.push_back(all[n * speakers.size() + speaker]);
    return Db(Power(part));
  };
  EXPECT_FALSE(play(0.1));
  sound.Play(AE_CH_FR);
  EXPECT_TRUE(play(1.5));
  sound.Play(AE_CH_LFE);
  EXPECT_TRUE(play(2.4));
  sound.Play(AE_CH_BL); // It is not there: silence.
  EXPECT_FALSE(play(0.5));

  EXPECT_NEAR(TEST_DB, level(1, 0.2, 1.6), 1);
  EXPECT_NEAR(TEST_DB - 10, level(2, 1.8, 4), 1); // It plays it 10 dB louder.
  EXPECT_LT(level(0, 0, 4.5), -200);
  EXPECT_LT(level(1, 1.7, 4.5), -200);
  EXPECT_LT(level(2, 0, 1.6), -200);
  EXPECT_LT(level(2, 4.1, 4.5), -200);
  // Little by little at both ends, and a hiss cannot step by more than it would by itself.
  EXPECT_LT(level(1, 0.1, 0.105), TEST_DB - 15);
  EXPECT_LT(level(1, 1.655, 1.66), TEST_DB - 15);
  float step = 0;
  for (size_t n = 1; n < all.size() / speakers.size(); ++n)
    for (size_t i = 0; i < speakers.size(); ++i)
      step = std::max(step,
                      std::abs(all[n * speakers.size() + i] - all[(n - 1) * speakers.size() + i]));
  EXPECT_LT(step, 0.06);
}
