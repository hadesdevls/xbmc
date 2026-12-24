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
#include <limits>
#include <sstream>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
constexpr Limits LIMITS{6, 20, 0.1, 20, 18, -60, 0};
const Output OUTPUT{0, 17, 48000, {AE_CH_FR, AE_CH_FL}};
const std::string FILTER = "Channel: R\nPreamp: -12 dB\nFilter: ON PK Fc 1500 Hz Gain 3 dB Q 1";

std::unique_ptr<Processor> Start(const std::string& text = FILTER)
{
  Selection selection;
  selection.Bind(OUTPUT);
  std::istringstream input(text);
  const auto loaded = selection.Begin(LIMITS)->Load(input, text.size());
  if (!selection.Confirm(std::get<Import::Candidate>(loaded)))
    return {};
  return Processor::Create(selection);
}

TEST(TestAEPeqProcessor, KeepsTheOriginalForAReopenedDeviceAndUnchangedSpeakers)
{
  Selection disabled;
  EXPECT_FALSE(Processor::Create(disabled));
  EXPECT_FALSE(Start("Preamp: 0 dB"));
  auto effect = Start("Channel: R\nPreamp: -6 dB");
  ASSERT_TRUE(effect);
  std::array<float, 6> original{0.8f, -0.0f, -1.0f, 0.4f, 0.0f, -0.75f};
  const auto before = original;
  std::array<float, 7> scratch{};
  scratch.back() = 19.0f;
  const Plane planes[]{{original, scratch}};
  const auto stamp = effect->Render(OUTPUT, planes, 3);
  ASSERT_TRUE(stamp.Matches(0, 17));
  EXPECT_FALSE(stamp.Matches(0, 18));
  EXPECT_FALSE(stamp.Matches(3, 17));
  EXPECT_FALSE(stamp.Matches(0, 0));
  EXPECT_FALSE(Stamp().Matches(0, 17));
  for (size_t i = 0; i < before.size(); ++i)
  {
    EXPECT_EQ(std::bit_cast<uint32_t>(before[i]), std::bit_cast<uint32_t>(original[i]));
    if (i % 2 == 0)
      EXPECT_NEAR(static_cast<double>(original[i]) * std::pow(10., -0.3), scratch[i], 1.e-7);
    else
      EXPECT_EQ(std::bit_cast<uint32_t>(original[i]), std::bit_cast<uint32_t>(scratch[i]));
  }
  EXPECT_EQ(19, scratch.back());
}

TEST(TestAEPeqProcessor, PlanarAndPackedBlocksMatchIndependentHistories)
{
  auto packed = Start();
  auto planar = Start();
  ASSERT_TRUE(packed && planar);
  constexpr size_t count = 513;
  std::array<float, 2 * count> joined{}, actual{};
  std::array<float, count> right{}, left{}, pr{}, pl{};
  for (size_t i = 0; i < count; ++i)
  {
    joined[2 * i] = right[i] = static_cast<float>(std::sin(0.12 * i));
    joined[2 * i + 1] = left[i] = static_cast<float>(std::cos(0.3 * i));
  }
  const Plane both[]{{joined, actual}};
  ASSERT_TRUE(packed->Render(OUTPUT, both, count).Matches(0, 17));
  size_t from = 0;
  for (size_t n : {1, 47, 128, 13, 324})
  {
    const Plane pair[]{{std::span(right).subspan(from, n), std::span(pr).subspan(from, n)},
                       {std::span(left).subspan(from, n), std::span(pl).subspan(from, n)}};
    ASSERT_TRUE(planar->Render(OUTPUT, pair, n).Matches(0, 17));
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
    const long double x = right[i] * std::pow(10.L, -0.6L);
    const long double y = ((1 + alpha * a) * x - 2 * std::cos(w) * (x1 - y1) +
                           (1 - alpha * a) * x2 - (1 - alpha / a) * y2) /
                          (1 + alpha / a);
    x2 = x1;
    x1 = x;
    y2 = y1;
    y1 = y;
    EXPECT_NEAR(y, pr[i], 3.e-8);
    EXPECT_EQ(pr[i], actual[2 * i]);
    EXPECT_EQ(left[i], actual[2 * i + 1]);
    EXPECT_EQ(left[i], pl[i]);
  }
}

TEST(TestAEPeqProcessor, NeverTagsPartialOutputOrCarriesItIntoTheNextBlock)
{
  auto effect = Start();
  ASSERT_TRUE(effect);
  std::array<float, 4> src{1.f, 0.f, 0.f, 0.f}, dst{};
  const Plane pair[]{{src, dst}};
  const Plane overlap[]{{src, std::span(src).subspan(1)}};
  const Plane shared[]{{std::span(src).first(2), dst}, {std::span(src).last(2), dst}};
  const Plane crossed[]{{std::span(src).first(2), std::span(src).last(2)},
                        {std::span(src).last(2), dst}};
  EXPECT_FALSE(effect->Render(OUTPUT, {}, 1).Matches(0, 17));
  EXPECT_FALSE(effect->Render(OUTPUT, overlap, 1).Matches(0, 17));
  EXPECT_FALSE(effect->Render(OUTPUT, shared, 2).Matches(0, 17));
  EXPECT_FALSE(effect->Render(OUTPUT, crossed, 2).Matches(0, 17));
  EXPECT_FALSE(effect->Render(OUTPUT, pair, SIZE_MAX).Matches(0, 17));
  EXPECT_FALSE(effect->Render(OUTPUT, pair, 3).Matches(0, 17));
  EXPECT_EQ(1.f, src.front());
  for (float value : {std::numeric_limits<float>::infinity(),
                      -std::numeric_limits<float>::infinity(),
                      std::numeric_limits<float>::quiet_NaN()})
  {
    src[0] = 1.f;
    src[3] = value;
    EXPECT_FALSE(effect->Render(OUTPUT, pair, 2).Matches(0, 17));
    src.fill(0);
    ASSERT_TRUE(effect->Render(OUTPUT, pair, 2).Matches(0, 17));
    EXPECT_EQ(src, dst);
  }
  src[0] = 1.f;
  ASSERT_TRUE(effect->Render(OUTPUT, pair, 2).Matches(0, 17));
  effect->Discontinuity();
  src.fill(0);
  ASSERT_TRUE(effect->Render(OUTPUT, pair, 2).Matches(0, 17));
  EXPECT_EQ(src, dst);
}

// A lossy decoder can go above full scale for a few samples. The filter must
// give the same as for a quieter copy of the sound, during and after the peak.
TEST(TestAEPeqProcessor, PeaksAboveFullScaleStayFiltered)
{
  constexpr size_t count = 256;
  auto loud = Start();
  auto quiet = Start();
  ASSERT_TRUE(loud && quiet);
  size_t above = 0;
  for (size_t block = 0; block < 4; ++block)
  {
    std::array<float, 2 * count> src{}, half{}, dst{}, expected{};
    for (size_t i = 0; i < count; ++i)
    {
      src[2 * i] = static_cast<float>(1.4 * std::sin(0.05 * (block * count + i)));
      src[2 * i + 1] = i % 100 == 7 ? -1.25f : 0.5f;
      above += std::abs(src[2 * i]) > 1.f;
    }
    std::transform(src.begin(), src.end(), half.begin(), [](float value) { return value / 2; });
    const Plane planes[]{{src, dst}};
    const Plane reference[]{{half, expected}};
    ASSERT_TRUE(quiet->Render(OUTPUT, reference, count).Matches(0, 17));
    ASSERT_TRUE(loud->Render(OUTPUT, planes, count).Matches(0, 17)) << "block " << block;
    for (size_t i = 0; i < count; ++i)
    {
      ASSERT_NEAR(2 * expected[2 * i], dst[2 * i], 1.e-6);
      ASSERT_EQ(src[2 * i + 1], dst[2 * i + 1]);
    }
  }
  EXPECT_GT(above, count);
}

TEST(TestAEPeqProcessor, AStaleRendererCannotRestartItself)
{
  const std::array<float, 2> src{1.f, 0.f};
  for (const auto& next : {Output{1, 17, 48000, OUTPUT.layout}, Output{0, 18, 48000, OUTPUT.layout},
                           Output{0, 17, 44100, OUTPUT.layout},
                           Output{0, 17, 48000, {AE_CH_FL, AE_CH_FR}}})
  {
    std::array<float, 2> dst{};
    const Plane planes[]{{src, dst}};
    auto effect = Start();
    ASSERT_TRUE(effect);
    ASSERT_TRUE(effect->Render(OUTPUT, planes, 1).Matches(0, 17));
    EXPECT_FALSE(effect->Render(next, planes, 1).Matches(next.account, next.opening));
    EXPECT_FALSE(effect->Render(OUTPUT, planes, 1).Matches(0, 17));
  }
}

TEST(TestAEPeqProcessor, InsertedSilenceDoesNotPlayOrConsumeTheFilterTail)
{
  for (const bool planar : {false, true})
  {
    auto effect = Start();
    auto reference = Start();
    ASSERT_TRUE(effect && reference);
    // One frame of program followed by two frames inserted for synchronization.
    std::array<float, 6> src{1.f}, dst{};
    dst.fill(5.f);
    const Plane packed[]{{src, dst}};
    const Plane split[]{{std::span(src).first(3), std::span(dst).first(3)},
                        {std::span(src).last(3), std::span(dst).last(3)}};
    const auto planes = planar ? std::span<const Plane>(split) : std::span<const Plane>(packed);
    const std::array<float, 4> original{1.f, 0.f, 0.f, 0.f};
    std::array<float, 4> expected{};
    const Plane both[]{{original, expected}};
    ASSERT_TRUE(reference->Render(OUTPUT, both, 2).Matches(0, 17));
    ASSERT_NE(0.f, expected[2]);
    ASSERT_TRUE(effect->RenderProgram(OUTPUT, planes, 3, 1).Matches(0, 17));
    EXPECT_EQ(expected[0], dst[0]);
    for (size_t i = 1; i < dst.size(); ++i)
      EXPECT_EQ(0.f, dst[i]);

    src.fill(0.f);
    EXPECT_FALSE(effect->RenderProgram(OUTPUT, planes, 3, 0).Matches(0, 17));
    // A zero in the recording itself is real program. It carries the filter's response.
    ASSERT_TRUE(effect->RenderProgram(OUTPUT, planes, 3, 3).Matches(0, 17));
    EXPECT_EQ(expected[2], dst[0]);
  }
}

TEST(TestAEPeqProcessor, RequiresACompleteDisjointBlockIncludingSyncPadding)
{
  auto effect = Start();
  ASSERT_TRUE(effect);
  std::array<float, 6> src{1.f}, dst{};
  const Plane both[]{{src, dst}};
  const Plane shortOut[]{{src, std::span(dst).first(2)}};
  const Plane alias[]{{std::span(src).first(4), std::span(src).last(4)}};
  EXPECT_FALSE(effect->RenderProgram(OUTPUT, both, 2, 3).Matches(0, 17));
  EXPECT_FALSE(effect->RenderProgram(OUTPUT, shortOut, 2, 1).Matches(0, 17));
  EXPECT_FALSE(effect->RenderProgram(OUTPUT, alias, 2, 1).Matches(0, 17));
  EXPECT_EQ(0.f, src[2]);
  src[3] = 0.5f;
  EXPECT_FALSE(effect->RenderProgram(OUTPUT, both, 2, 1).Matches(0, 17));
  src.fill(0.f);
  ASSERT_TRUE(effect->RenderProgram(OUTPUT, both, 2, 2).Matches(0, 17));
  EXPECT_EQ(0.f, dst[0]);
  auto other = OUTPUT;
  ++other.opening;
  EXPECT_FALSE(effect->RenderProgram(other, both, 2, 0).Matches(other.account, other.opening));
  EXPECT_FALSE(effect->RenderProgram(OUTPUT, both, 2, 2).Matches(0, 17));
}
} // namespace
