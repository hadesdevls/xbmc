/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEUtil.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

namespace
{
double Reference(double x)
{
  if (std::isnan(x))
    return 0.0;
  x = std::clamp(x, -3.0, 3.0);
  return x * (27.0 + x * x) / (27.0 + 9.0 * x * x);
}
} // namespace

TEST(TestAESoftClamp, TwoSimultaneousSources)
{
  alignas(16) float samples[]{0.75f, -0.75f, 0.25f, 0.0f, -0.75f, 0.75f};
  alignas(16) float second[]{0.75f, -0.75f, 0.25f, -0.5f, -0.75f, 0.75f};
#if defined(HAVE_SSE) && defined(__SSE__)
  CAEUtil::SSEMulAddArray(samples, second, 1.0f, 6);
#else
  for (unsigned int i = 0; i < 6; ++i)
    samples[i] += second[i];
#endif
  CAEUtil::ClampArray(samples, 6);
  EXPECT_FLOAT_EQ(samples[0], 13.0f / 14.0f);
  EXPECT_FLOAT_EQ(samples[2], 109.0f / 234.0f);
  EXPECT_EQ(samples[1], -samples[0]);
  EXPECT_EQ(samples[3], -samples[2]);
  EXPECT_EQ(samples[4], samples[1]);
  EXPECT_EQ(samples[5], samples[0]);
}

TEST(TestAESoftClamp, PlaneOffsetsAndPartialBlocks)
{
  constexpr float peak = std::numeric_limits<float>::max();
  constexpr float inf = std::numeric_limits<float>::infinity();
  constexpr float nan = std::numeric_limits<float>::quiet_NaN();
  constexpr std::array inputs{1.5f, -2.0f, 3.0f, 0.125f, 0.0f, -0.0f, -1.5f, 4.0f, -3.0f,
                              -5.5f, -peak, peak, inf, -inf, nan, -nan, 2.9999f, -2.9999f};
  for (size_t shift = 0; shift < 8; ++shift)
  {
    for (uint32_t count = 0; count <= 159; ++count)
    {
      alignas(32) std::array<float, 176> buffer;
      buffer.fill(17.0f);
      float* first = buffer.data() + 4 + shift;
      for (uint32_t i = 0; i < count; ++i)
        first[i] = inputs[i % inputs.size()];
      CAEUtil::ClampArray(first, count);
      ASSERT_EQ(first[-1], 17.0f);
      ASSERT_EQ(first[count], 17.0f);
      for (uint32_t i = 0; i < count; ++i)
      {
        float one = inputs[i % inputs.size()];
        const double expected = Reference(one);
        CAEUtil::ClampArray(&one, 1);
        ASSERT_EQ(std::bit_cast<uint32_t>(one), std::bit_cast<uint32_t>(first[i]));
        ASSERT_LE(std::abs(first[i]), 1.0f);
        ASSERT_NEAR(static_cast<double>(first[i]), expected, 2.0e-7);
      }
    }
  }
}

TEST(TestAESoftClamp, RoundingAtFullScale)
{
  float x = 3.0f;
  for (unsigned int i = 0; i < 4096; ++i)
  {
    x = std::nextafter(x, 0.0f);
    alignas(16) float samples[]{x, -x, x, -x, x};
    CAEUtil::ClampArray(samples, 5);
    ASSERT_LE(samples[0], 1.0f);
    ASSERT_EQ(samples[1], -samples[0]);
    ASSERT_EQ(samples[4], samples[0]);
    ASSERT_NEAR(static_cast<double>(samples[0]), Reference(x), 2.0e-7);
  }
}
