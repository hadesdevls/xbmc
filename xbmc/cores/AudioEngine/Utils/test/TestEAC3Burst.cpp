/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/EAC3Burst.h"

#include <numeric>
#include <vector>

#include <gtest/gtest.h>

using AE::CEAC3Burst;
using Result = CEAC3Burst::Result;

namespace
{
std::vector<uint8_t> Frame(uint8_t value, unsigned int size)
{
  return std::vector<uint8_t>(size, value);
}
} // namespace

//! Frames of six blocks are bursts by themselves
TEST(TestEAC3Burst, SixBlocksGoOnAsTheyAre)
{
  CEAC3Burst burst;
  const auto frame = Frame(1, 1000);
  for (int i = 0; i < 4; ++i)
    EXPECT_EQ(Result::FRAME, burst.Add(frame.data(), frame.size(), 1, 10.0 + i * 32, 32));
}

//! 6, 3 and 2 frames make a burst, of their bytes one after the other, with the time of the first
TEST(TestEAC3Burst, FramesAreJoined)
{
  for (const unsigned int perBurst : {2u, 3u, 6u})
  {
    CEAC3Burst burst;
    const double frameTime = 32.0 / perBurst;
    for (int round = 0; round < 3; ++round)
    {
      std::vector<uint8_t> expected;
      for (unsigned int i = 0; i < perBurst; ++i)
      {
        const auto frame = Frame(static_cast<uint8_t>(round * 10 + i), 100 + i);
        expected.insert(expected.end(), frame.begin(), frame.end());
        const double time = 1000.0 + (round * perBurst + i) * frameTime;
        const Result result = burst.Add(frame.data(), frame.size(), perBurst, time, frameTime);
        ASSERT_EQ(i + 1 < perBurst ? Result::PART : Result::BURST, result);
      }
      ASSERT_EQ(expected.size(), burst.Size());
      EXPECT_EQ(expected, std::vector<uint8_t>(burst.Data(), burst.Data() + burst.Size()));
      ASSERT_TRUE(burst.Time());
      EXPECT_DOUBLE_EQ(1000.0 + round * 32.0, *burst.Time());
    }
  }
}

//! A burst whose first frame has no time has the one that the next frame with a time gives it
TEST(TestEAC3Burst, TimeOfTheFirstFrame)
{
  CEAC3Burst burst;
  const auto frame = Frame(1, 100);
  EXPECT_EQ(Result::PART, burst.Add(frame.data(), frame.size(), 3, std::nullopt, 32.0 / 3));
  EXPECT_EQ(Result::PART, burst.Add(frame.data(), frame.size(), 3, std::nullopt, 32.0 / 3));
  EXPECT_EQ(Result::BURST, burst.Add(frame.data(), frame.size(), 3, 500.0, 32.0 / 3));
  ASSERT_TRUE(burst.Time());
  EXPECT_DOUBLE_EQ(500.0 - 64.0 / 3, *burst.Time());

  for (int i = 0; i < 2; ++i)
    burst.Add(frame.data(), frame.size(), 3, std::nullopt, 32.0 / 3);
  EXPECT_EQ(Result::BURST, burst.Add(frame.data(), frame.size(), 3, std::nullopt, 32.0 / 3));
  EXPECT_FALSE(burst.Time());
}

//! What a reset or a change of the stream leaves unfinished is never sent
TEST(TestEAC3Burst, NothingIsSentIncomplete)
{
  CEAC3Burst burst;
  const auto a = Frame(0xaa, 100);
  const auto b = Frame(0xbb, 100);
  EXPECT_EQ(Result::PART, burst.Add(a.data(), a.size(), 3, 0.0, 32.0 / 3));
  burst.Reset();
  for (int i = 0; i < 2; ++i)
    EXPECT_EQ(Result::PART, burst.Add(b.data(), b.size(), 3, 100.0 + i, 32.0 / 3));
  EXPECT_EQ(Result::BURST, burst.Add(b.data(), b.size(), 3, 102.0, 32.0 / 3));
  EXPECT_EQ(std::vector<uint8_t>(300, 0xbb),
            std::vector<uint8_t>(burst.Data(), burst.Data() + burst.Size()));
  EXPECT_DOUBLE_EQ(100.0, *burst.Time());

  // the stream goes from 3 blocks to 2 in the middle of a burst, and then to 6
  EXPECT_EQ(Result::PART, burst.Add(a.data(), a.size(), 2, 0.0, 16));
  EXPECT_EQ(Result::PART, burst.Add(b.data(), b.size(), 3, 200.0, 32.0 / 3));
  EXPECT_EQ(Result::FRAME, burst.Add(a.data(), a.size(), 1, 300.0, 32));
  EXPECT_EQ(Result::PART, burst.Add(b.data(), b.size(), 2, 400.0, 16));
  EXPECT_EQ(Result::BURST, burst.Add(b.data(), b.size(), 2, 416.0, 16));
  EXPECT_EQ(std::vector<uint8_t>(200, 0xbb),
            std::vector<uint8_t>(burst.Data(), burst.Data() + burst.Size()));
  EXPECT_DOUBLE_EQ(400.0, *burst.Time());
}

//! A burst that would not fit is not sent, and the next one is whole
TEST(TestEAC3Burst, ABurstThatDoesNotFitIsNotSent)
{
  CEAC3Burst burst;
  const auto large = Frame(1, CEAC3Burst::MAX_SIZE / 2 + 1);
  EXPECT_EQ(Result::PART, burst.Add(large.data(), large.size(), 2, 0.0, 16));
  EXPECT_EQ(Result::TOO_LARGE, burst.Add(large.data(), large.size(), 2, 16.0, 16));
  const auto exact = Frame(2, CEAC3Burst::MAX_SIZE / 2);
  EXPECT_EQ(Result::PART, burst.Add(exact.data(), exact.size(), 2, 32.0, 16));
  EXPECT_EQ(Result::BURST, burst.Add(exact.data(), exact.size(), 2, 48.0, 16));
  EXPECT_EQ(CEAC3Burst::MAX_SIZE, burst.Size());
  EXPECT_DOUBLE_EQ(32.0, *burst.Time());
}
