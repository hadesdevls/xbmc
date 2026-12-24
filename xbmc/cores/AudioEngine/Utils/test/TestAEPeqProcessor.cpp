/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqProcessor.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
const std::string FILTER = "Channel: R\nPreamp: -12 dB\nFilter: ON PK Fc 1500 Hz Gain 3 dB Q 1";

Processor Start(const std::string& text = FILTER)
{
  const std::array speakers{AE_CH_FR, AE_CH_FL};
  auto paths = Prepare(std::get<Profile>(Read(text)), 0, speakers, 48000);
  return Processor(std::get<std::vector<Path>>(std::move(paths)), 48000);
}

template<class Sound>
void Packed(Processor& filters, Sound& sound)
{
  float* const planes[]{sound.data()};
  filters.Process(planes, 2, sound.size() / 2);
}

TEST(TestAEPeqProcessor, UnchangedSpeakersKeepEveryBit)
{
  auto filters = Start("Channel: R\nPreamp: -6 dB");
  const std::array<float, 8> before{0.8f,  -0.0f,  -1.0f, 1.e-40f,
                                    0.25f, -0.75f, 0.1f,  std::numeric_limits<float>::infinity()};
  auto sound = before;
  Packed(filters, sound);
  for (size_t i = 0; i < before.size(); ++i)
  {
    if (i % 2 == 0)
      EXPECT_NEAR(static_cast<double>(before[i]) * std::pow(10., -0.3), sound[i], 1.e-7);
    else
      EXPECT_EQ(std::bit_cast<uint32_t>(before[i]), std::bit_cast<uint32_t>(sound[i]));
  }
}

TEST(TestAEPeqProcessor, PlanarAndPackedBlocksMatchAnIndependentFilter)
{
  auto packed = Start();
  auto planar = Start();
  constexpr size_t count = 513;
  std::array<float, 2 * count> joined{};
  std::array<float, count> right{}, left{};
  for (size_t i = 0; i < count; ++i)
  {
    joined[2 * i] = right[i] = static_cast<float>(std::sin(0.12 * i));
    joined[2 * i + 1] = left[i] = static_cast<float>(std::cos(0.3 * i));
  }
  const auto original = joined;
  Packed(packed, joined);
  size_t from = 0;
  for (size_t n : {1, 47, 128, 13, 324})
  {
    float* const planes[]{right.data() + from, left.data() + from};
    planar.Process(planes, 2, n);
    from += n;
  }
  ASSERT_EQ(count, from);
  // Independent direct form I reference for the right speaker.
  const long double a = std::pow(10.L, 3.L / 40);
  const long double w = 2 * std::acos(-1.L) * 1500 / 48000;
  const long double alpha = std::sin(w) / 2;
  long double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  for (size_t i = 0; i < count; ++i)
  {
    const long double x = original[2 * i] * std::pow(10.L, -0.6L);
    const long double y = ((1 + alpha * a) * x - 2 * std::cos(w) * (x1 - y1) +
                           (1 - alpha * a) * x2 - (1 - alpha / a) * y2) /
                          (1 + alpha / a);
    x2 = x1;
    x1 = x;
    y2 = y1;
    y1 = y;
    EXPECT_NEAR(y, right[i], 3.e-8);
    EXPECT_EQ(right[i], joined[2 * i]);
    EXPECT_EQ(original[2 * i + 1], joined[2 * i + 1]);
    EXPECT_EQ(original[2 * i + 1], left[i]);
  }
}

// A lossy decoder can go above full scale for a few samples. The filter must
// give the same as for a quieter copy of the sound, during and after the peak.
TEST(TestAEPeqProcessor, PeaksAboveFullScaleStayFiltered)
{
  constexpr size_t count = 256;
  auto loud = Start();
  auto quiet = Start();
  size_t above = 0;
  for (size_t block = 0; block < 4; ++block)
  {
    std::array<float, 2 * count> sound{}, half{};
    for (size_t i = 0; i < count; ++i)
    {
      sound[2 * i] = static_cast<float>(1.4 * std::sin(0.05 * (block * count + i)));
      above += std::abs(sound[2 * i]) > 1.f;
    }
    std::transform(sound.begin(), sound.end(), half.begin(), [](float x) { return x / 2; });
    Packed(quiet, half);
    Packed(loud, sound);
    for (size_t i = 0; i < count; ++i)
      ASSERT_NEAR(2 * half[2 * i], sound[2 * i], 1.e-6) << "block " << block;
  }
  EXPECT_GT(above, count);
}

TEST(TestAEPeqProcessor, OneDamagedSampleDoesNotStayInTheFilters)
{
  for (float damaged : {std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity(),
                        std::numeric_limits<float>::quiet_NaN()})
  {
    auto filters = Start();
    auto reference = Start();
    std::array<float, 8> sound{0.5f, 0, damaged, 0, 0.25f, 0, 0, 0}, clean = sound;
    clean[2] = 0;
    Packed(filters, sound);
    Packed(reference, clean);
    EXPECT_EQ(clean, sound);
  }
}

TEST(TestAEPeqProcessor, ADiscontinuityForgetsTheFilterTail)
{
  auto filters = Start();
  std::array<float, 4> sound{1.f};
  Packed(filters, sound);
  std::array<float, 4> tail{};
  Packed(filters, tail);
  EXPECT_NE(0.f, tail[0]);
  filters.Discontinuity();
  tail = {};
  Packed(filters, tail);
  EXPECT_EQ((std::array<float, 4>{}), tail);
}

// Changes the filters in the middle of a tone of 101 Hz. Gives the sound that
// comes out, from one tenth of a second before the change to one after it.
constexpr size_t TENTH = 4800;
std::vector<float> Change(const std::string& from, const std::string& to, bool fade, size_t block)
{
  const auto version = [](const std::string& text) {
    return text.empty() ? std::make_unique<Processor>(std::vector<Path>{}, 48000)
                        : std::make_unique<Processor>(Start(text));
  };
  auto active = version(from);
  std::vector<float> sound(2 * 48000 + 4 * TENTH);
  for (size_t i = 0; i < sound.size() / 2; ++i)
    sound[2 * i] = sound[2 * i + 1] =
        static_cast<float>(0.25 * std::sin(2 * std::acos(-1) * 101 * (i + 71) / 48000));
  for (size_t at = 0; at < sound.size() / 2; at += block)
  {
    if (at == 48000 + TENTH)
    {
      auto next = version(to);
      EXPECT_EQ(nullptr, next->Follow(nullptr, false));
      auto last = std::exchange(active, std::move(next));
      const auto* const raw = last.get();
      last = active->Follow(std::move(last), fade);
      EXPECT_EQ(fade ? nullptr : raw, last.get());
      EXPECT_EQ(fade, active->Fading());
    }
    float* const planes[]{sound.data() + 2 * at};
    active->Process(planes, 2, block);
  }
  EXPECT_FALSE(active->Fading());
  std::vector<float> heard;
  for (size_t i = 48000; i < 48000 + 2 * TENTH; ++i)
    heard.push_back(sound[2 * i]);
  return heard;
}

double LargestStep(std::span<const float> sound)
{
  double largest = 0;
  for (size_t i = 1; i < sound.size(); ++i)
    largest = std::max(largest, std::abs(static_cast<double>(sound[i]) - static_cast<double>(sound[i - 1])));
  return largest;
}

TEST(TestAEPeqProcessor, AChangeDoesNotClick)
{
  // The change falls on a peak of the tone. Its own largest step is 0.0033.
  EXPECT_NEAR(0.10, LargestStep(Change("", "Preamp: -4.44 dB", false, 100)), 0.002);
  const std::array<std::array<std::string, 2>, 6> changes{{
      {"", "Preamp: -4.44 dB"},
      {"Preamp: -20 dB", ""},
      {"", "Preamp: -6 dB\nFilter: ON LSC Fc 105 Hz Gain 6 dB Q 0.7"},
      {"Preamp: -6 dB\nFilter: ON LSC Fc 105 Hz Gain 6 dB Q 0.7", ""},
      {"Filter: ON PK Fc 101 Hz Gain -20 dB Q 10", "Preamp: -12 dB\nFilter: ON PK Fc 101 Hz Gain 12 dB Q 10"},
      {FILTER, "Preamp: -1 dB\nFilter: ON HSC Fc 3000 Hz Gain -9 dB Q 0.7"},
  }};
  for (const auto& [from, to] : changes)
  {
    SCOPED_TRACE(from + " > " + to);
    const auto heard = Change(from, to, true, 100);
    const auto at = std::span(heard);
    const double own = std::max(LargestStep(at.first(TENTH)), LargestStep(at.last(TENTH / 2)));
    EXPECT_LT(own, 0.0034);
    EXPECT_LE(LargestStep(at), 1.01 * own);
    // It takes 20 ms, whatever the size of the blocks. Then only the new one is left.
    EXPECT_EQ(heard, Change(from, to, true, 32));
    const auto alone = Change(to, to, false, 100);
    for (size_t i = to.empty() ? TENTH + 960 : 2 * TENTH - 100; i < heard.size(); ++i)
      ASSERT_NEAR(alone[i], heard[i], to.empty() ? 0 : 1.e-4) << i;
  }
}

TEST(TestAEPeqProcessor, ASeekEndsAChange)
{
  auto filters = Start("Preamp: -6 dB");
  EXPECT_EQ(nullptr, filters.Follow(nullptr, true));
  std::array<float, 8> sound;
  sound.fill(0.5f);
  Packed(filters, sound);
  EXPECT_NEAR(0.5, sound[6], 0.001);
  EXPECT_TRUE(filters.Fading());
  filters.Discontinuity();
  EXPECT_FALSE(filters.Fading());
  sound.fill(0.5f);
  Packed(filters, sound);
  EXPECT_NEAR(0.5 * std::pow(10., -0.3), sound[0], 1.e-7);
}
} // namespace
