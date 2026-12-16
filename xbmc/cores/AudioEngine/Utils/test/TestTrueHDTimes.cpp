/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/TrueHDTimes.h"

#include <cstdint>
#include <optional>

#include <gtest/gtest.h>

using AE::CTrueHDTimes;

namespace
{
constexpr double UNIT = 40.0 / 48000;

void Expect(double expected, const std::optional<double>& time)
{
  ASSERT_TRUE(time.has_value());
  EXPECT_NEAR(expected, *time, 1e-9);
}
} // unnamed namespace

TEST(TestTrueHDTimes, UnitLasts)
{
  for (const unsigned int rate : {48000, 96000, 192000})
    EXPECT_DOUBLE_EQ(40.0 / 48000, CTrueHDTimes::UnitSeconds(rate));
  for (const unsigned int rate : {44100, 88200, 176400})
    EXPECT_DOUBLE_EQ(40.0 / 44100, CTrueHDTimes::UnitSeconds(rate));
}

//! A packet for each unit, the first ones skipped until a major sync
TEST(TestTrueHDTimes, FirstUnitIsNotThatOfTheFirstPacket)
{
  CTrueHDTimes times;
  uint64_t at = 0;
  for (int i = 0; i < 2000; ++i)
  {
    const size_t size = 200 + 2 * (i % 5);
    times.AddPacket(size, 10.0 + i * UNIT);
    if (i >= 127)
      Expect(10.0 + i * UNIT, times.TimeOf(times.AddUnit(at, size, UNIT)));
    at += size;
  }
}

//! A packet has the time of the first unit that starts in it
TEST(TestTrueHDTimes, UnitsAcrossPackets)
{
  for (const size_t cut : {100, 299, 301, 450, 1000})
  {
    CTrueHDTimes times;
    const size_t first = (cut + 299) / 300;
    times.AddPacket(cut, 1.0);
    times.AddPacket(6000 - cut, 1.0 + first * UNIT + 0.1);
    for (size_t i = 0; i < 20; ++i)
      Expect(1.0 + i * UNIT + (i >= first ? 0.1 : 0.0),
             times.TimeOf(times.AddUnit(i * 300, 300, UNIT)));
  }
}

//! Units without a time of their own have that of the nearest one
TEST(TestTrueHDTimes, PacketsWithoutATime)
{
  CTrueHDTimes times;
  for (int i = 0; i < 10; ++i)
  {
    times.AddPacket(300, i % 4 == 2 ? std::optional<double>(7.0 + i * UNIT) : std::nullopt);
    const int64_t unit = times.AddUnit(i * 300, 300, UNIT);
    EXPECT_EQ(i, unit);
    EXPECT_EQ(i >= 2, times.TimeOf(unit).has_value());
  }
  for (int i = 0; i < 10; ++i)
    Expect(7.0 + i * UNIT, times.TimeOf(i));
}

//! Nothing is guessed across skipped bytes, nor for what starts in the middle of a packet
TEST(TestTrueHDTimes, NoTimeIsGuessed)
{
  CTrueHDTimes times;
  times.AddPacket(2000, 5.0);
  const int64_t first = times.AddUnit(500, 300, UNIT); // (the bytes before it were skipped)
  const int64_t second = times.AddUnit(800, 300, UNIT);
  EXPECT_FALSE(times.TimeOf(first));
  EXPECT_FALSE(times.TimeOf(second));
  const int64_t third = times.AddUnit(1400, 600, UNIT); // (300 more skipped)
  times.AddPacket(1000, 6.0);
  Expect(6.0, times.TimeOf(times.AddUnit(2000, 300, UNIT)));
  Expect(6.0 - UNIT, times.TimeOf(third));
  EXPECT_FALSE(times.TimeOf(first));
  EXPECT_FALSE(times.TimeOf(second));
}

//! After a reset nothing has the time of what was before it
TEST(TestTrueHDTimes, Reset)
{
  CTrueHDTimes times;
  times.AddPacket(600, 5.0);
  const int64_t before = times.AddUnit(0, 300, UNIT);
  Expect(5.0, times.TimeOf(before));
  times.Reset();
  EXPECT_FALSE(times.TimeOf(before));
  times.AddPacket(0, 40.0);
  times.AddPacket(600, 50.0);
  const int64_t after = times.AddUnit(0, 300, UNIT);
  EXPECT_NE(before, after);
  EXPECT_FALSE(times.TimeOf(before));
  Expect(50.0, times.TimeOf(after));
  EXPECT_FALSE(times.TimeOf(-1));
  EXPECT_FALSE(times.TimeOf(after + 1));
}
