/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// PcmPause.h: what the sink keeps of what it wrote, and gives back when the device takes it back,
// and the reckoning of the silence around a pause of PCM that keeps its sound.

#include "cores/AudioEngine/Utils/PcmPause.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

using namespace AE::PCMPAUSE;

namespace
{
// frames of 4 bytes, each the number n in its four bytes
std::vector<uint8_t> Frames(unsigned int from, unsigned int count)
{
  std::vector<uint8_t> b;
  for (unsigned int n = from; n < from + count; ++n)
    for (int i = 0; i < 4; ++i)
      b.push_back(static_cast<uint8_t>(n >> (8 * i)));
  return b;
}

std::vector<unsigned int> Numbers(const std::vector<uint8_t>& b)
{
  std::vector<unsigned int> n;
  for (size_t i = 0; i + 4 <= b.size(); i += 4)
    n.push_back(b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) |
                (static_cast<unsigned int>(b[i + 3]) << 24));
  return n;
}

std::vector<unsigned int> Range(unsigned int from, unsigned int count)
{
  std::vector<unsigned int> n;
  for (unsigned int i = from; i < from + count; ++i)
    n.push_back(i);
  return n;
}
} // namespace

TEST(TestPcmPause, TheNewestFramesComeBackInTheirOrder)
{
  CWrittenTail tail;
  tail.Reset(4, 100);
  const auto a = Frames(0, 30);
  tail.Add(a.data(), 30, false);
  const auto b = Frames(30, 20);
  tail.Add(b.data(), 20, false);
  EXPECT_EQ(tail.Frames(), 50u);
  EXPECT_EQ(Numbers(tail.TakeBack(25)), Range(25, 25));
  EXPECT_EQ(tail.Frames(), 25u);
  // what is written next follows what is left
  const auto c = Frames(100, 10);
  tail.Add(c.data(), 10, false);
  auto expected = Range(20, 5);
  for (unsigned int n : Range(100, 10))
    expected.push_back(n);
  EXPECT_EQ(Numbers(tail.TakeBack(15)), expected);
  EXPECT_EQ(tail.Frames(), 20u);
}

TEST(TestPcmPause, TheSinksOwnSilenceIsNotGivenBack)
{
  CWrittenTail tail;
  tail.Reset(4, 100);
  const auto a = Frames(0, 10);
  tail.Add(a.data(), 10, false);
  const auto s = Frames(9000, 5);
  tail.Add(s.data(), 5, true);
  const auto b = Frames(10, 10);
  tail.Add(b.data(), 10, false);
  tail.Add(s.data(), 5, true);
  EXPECT_EQ(tail.OwnAtEnd(), 5u);
  // the newest 22: 2 of the first sound, the silence, 10 of the sound, the silence
  auto expected = Range(8, 2);
  for (unsigned int n : Range(10, 10))
    expected.push_back(n);
  EXPECT_EQ(Numbers(tail.TakeBack(22)), expected);
  EXPECT_EQ(tail.Frames(), 8u);
  EXPECT_EQ(tail.OwnAtEnd(), 0u);
  // only silence at the end: nothing comes back, and it is taken off
  tail.Add(s.data(), 5, true);
  EXPECT_TRUE(tail.TakeBack(3).empty());
  EXPECT_EQ(tail.OwnAtEnd(), 2u);
  EXPECT_EQ(tail.Frames(), 10u);
}

TEST(TestPcmPause, TheOldestGoAroundTheRing)
{
  CWrittenTail tail;
  tail.Reset(4, 16);
  for (unsigned int i = 0; i < 10; ++i)
  {
    const auto f = Frames(i * 7, 7);
    tail.Add(f.data(), 7, i % 3 == 2);
  }
  EXPECT_EQ(tail.Frames(), 16u);
  // the newest 16: frames 54..69, of writes 7 (49..55, sound), 8 (56..62, own), 9 (63..69, sound)
  auto expected = Range(54, 2);
  for (unsigned int n : Range(63, 7))
    expected.push_back(n);
  EXPECT_EQ(Numbers(tail.TakeBack(100)), expected);
  EXPECT_EQ(tail.Frames(), 0u);
  // a write larger than it keeps leaves its newest frames
  const auto big = Frames(1000, 40);
  tail.Add(big.data(), 40, false);
  EXPECT_EQ(Numbers(tail.TakeBack(16)), Range(1024, 16));
}

TEST(TestPcmPause, NothingIsKeptWithoutRoom)
{
  CWrittenTail tail;
  tail.Reset(0, 100);
  const auto a = Frames(0, 10);
  tail.Add(a.data(), 10, false);
  EXPECT_EQ(tail.Frames(), 0u);
  EXPECT_TRUE(tail.TakeBack(10).empty());
}

TEST(TestPcmPause, TheSinkWaitsForRoom)
{
  EXPECT_DOUBLE_EQ(RoomWaitMs(150.0, 50.0, 200.0), 0.0);
  EXPECT_DOUBLE_EQ(RoomWaitMs(190.0, 50.0, 200.0), 40.0);
  EXPECT_DOUBLE_EQ(RoomWaitMs(0.0, 50.0, 200.0), 0.0);
}

TEST(TestPcmPause, TheFirstFrameKeptPlaysWhereThePictureIs)
{
  // 1.5 ms played after the picture stopped, the picture moved 0.2 ms before the engine heard of
  // the resume and 0.3 ms since: 1 ms of silence before the frame, at 48 kHz
  EXPECT_EQ(ResumeGapFrames(1.3, 0.3, 0.0, 48000), 48);
  // the device holds 200 ms of its silence: all but that ms of it is taken back
  EXPECT_EQ(ResumeGapFrames(1.3, 0.3, 200.0, 48000), -9552);
  // to the frame at 44.1 kHz
  EXPECT_EQ(ResumeGapFrames(10.0, 0.0, 0.0, 44100), 441);
  EXPECT_EQ(ResumeGapFrames(0.0, 0.0, 0.0, 44100), 0);
}

TEST(TestPcmPause, OnlyAStreamThatFadedItselfOutPlaysOutAtItsPause)
{
  // the music player's stream, faded out (a little off 0, from the steps of the fade)
  EXPECT_TRUE(PlaysOutAtPause(true, false, false, 0.0f));
  EXPECT_TRUE(PlaysOutAtPause(true, false, false, 0.0002f));
  EXPECT_TRUE(PlaysOutAtPause(true, false, false, -0.0002f));
  // still fading, or not faded out: flushed as before
  EXPECT_FALSE(PlaysOutAtPause(true, false, true, 0.0f));
  EXPECT_FALSE(PlaysOutAtPause(true, false, false, 0.01f));
  EXPECT_FALSE(PlaysOutAtPause(true, false, false, 1.0f));
  // the video player's (held instead), and sound that is passed through or encoded
  EXPECT_FALSE(PlaysOutAtPause(true, true, false, 0.0f));
  EXPECT_FALSE(PlaysOutAtPause(false, false, false, 0.0f));
}

TEST(TestPcmPause, TheSilenceOfAPauseIsHeldUnderTheSoundThatPlayedOut)
{
  // 200 ms of sound played out, periods of 50 ms: the silence is held under 150 ms
  EXPECT_FALSE(HeldSilenceWaitMs(0.0, 200.0, 50.0));
  EXPECT_FALSE(HeldSilenceWaitMs(100.0, 200.0, 50.0));
  ASSERT_TRUE(HeldSilenceWaitMs(120.0, 200.0, 50.0));
  EXPECT_DOUBLE_EQ(*HeldSilenceWaitMs(120.0, 200.0, 50.0), 20.0);
  // with less than two periods of it, no silence goes in at all
  ASSERT_TRUE(HeldSilenceWaitMs(0.0, 80.0, 50.0));
  EXPECT_GE(*HeldSilenceWaitMs(0.0, 80.0, 50.0), 1.0);
}
