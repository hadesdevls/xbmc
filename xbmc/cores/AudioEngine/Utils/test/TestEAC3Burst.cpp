/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/DialnormOverride.h"
#include "cores/AudioEngine/Utils/EAC3Burst.h"

#include <numeric>
#include <optional>
#include <type_traits>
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

//! An E-AC-3 syncframe of 128 bytes at 48 kHz, 2/0, bsid 16, dialnorm 27, with its CRC: of 1, 2, 3
//! or 6 blocks (numblkscod 0..3), of stream type 0 (independent) or 2 (converted from AC-3), and its
//! convsync or blkid
std::vector<uint8_t> EAC3Frame(unsigned int numblkscod, unsigned int strmtyp, bool flag)
{
  std::vector<uint8_t> f(128, 0);
  const unsigned int words = 64;
  f[0] = 0x0B;
  f[1] = 0x77;
  f[2] = static_cast<uint8_t>((strmtyp << 6) | ((words - 1) >> 8));
  f[3] = static_cast<uint8_t>((words - 1) & 0xFF);
  f[4] = static_cast<uint8_t>((numblkscod << 4) | (2 << 1)); // fscod 0, acmod 2, lfeon 0
  f[5] = static_cast<uint8_t>((16 << 3) | (27 >> 2)); // bsid 16, dialnorm (high 3 bits)
  // bit 48: dialnorm (low 2 bits), 50 compre, 51 mixmdate, 52 infomdate, 53 convsync or blkid
  f[6] = static_cast<uint8_t>(((27 & 3) << 6) | (flag && numblkscod != 3 ? 0x04 : 0));
  KODI::AE::DIALNORM::DETAIL::WriteCrc2(f.data(), f.size());
  return f;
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

//! The first frame of a set of six blocks is read from the bit stream information: convsync of a
//! stream of 1, 2 or 3 blocks, blkid of one converted from AC-3; a frame of six blocks is one
TEST(TestEAC3Burst, TheFirstFrameOfASetIsRead)
{
  for (const unsigned int code : {0u, 1u, 2u})
    for (const unsigned int type : {0u, 2u})
    {
      const auto first = EAC3Frame(code, type, true);
      const auto next = EAC3Frame(code, type, false);
      const auto f = KODI::AE::DIALNORM::DETAIL::ReadAC3Fields(first.data(), first.size());
      ASSERT_TRUE(f.eac3 && f.parsed) << code << " " << type;
      EXPECT_TRUE(f.setStart) << code << " " << type;
      EXPECT_TRUE(KODI::AE::DIALNORM::DETAIL::EAC3BeginsSet(first.data(), first.size()));
      EXPECT_FALSE(KODI::AE::DIALNORM::DETAIL::EAC3BeginsSet(next.data(), next.size()))
          << code << " " << type;
    }
  const auto six = EAC3Frame(3, 0, false);
  EXPECT_TRUE(KODI::AE::DIALNORM::DETAIL::EAC3BeginsSet(six.data(), six.size()));
  // a frame that fails its CRC is not dropped for it
  auto broken = EAC3Frame(0, 0, false);
  broken[20] ^= 0x10;
  EXPECT_TRUE(KODI::AE::DIALNORM::DETAIL::EAC3BeginsSet(broken.data(), broken.size()));
}

//! After a start, a seek and a change of the stream, the first burst begins with the first frame of
//! a set; the frames before it are not sent, and its time is that of its first frame
TEST(TestEAC3Burst, TheFirstBurstBeginsASet)
{
  for (const unsigned int perBurst : {2u, 3u, 6u})
  {
    CEAC3Burst burst;
    const double frameTime = 32.0 / perBurst;
    for (int round = 0; round < 2; ++round)
    {
      // a start (round 0) and a seek (round 1) that land a frame before the end of a set
      unsigned int k = perBurst - 1;
      ASSERT_TRUE(burst.SeeksSet(perBurst));
      const auto before = Frame(0xEE, 100);
      EXPECT_EQ(Result::BEFORE_SET,
                burst.Add(before.data(), before.size(), perBurst, 100.0, frameTime, k % perBurst == 0));
      std::vector<uint8_t> expected;
      for (unsigned int i = 0; i < perBurst; ++i)
      {
        ++k;
        const auto frame = Frame(static_cast<uint8_t>(i + 1), 100);
        expected.insert(expected.end(), frame.begin(), frame.end());
        const Result result = burst.Add(frame.data(), frame.size(), perBurst,
                                        100.0 + (i + 1) * frameTime, frameTime, k % perBurst == 0);
        ASSERT_EQ(i + 1 < perBurst ? Result::PART : Result::BURST, result) << perBurst << " " << i;
        EXPECT_FALSE(burst.SeeksSet(perBurst));
      }
      EXPECT_EQ(expected, std::vector<uint8_t>(burst.Data(), burst.Data() + burst.Size()));
      EXPECT_DOUBLE_EQ(100.0 + frameTime, *burst.Time());
      // the next burst is not asked: the sets follow each other
      for (unsigned int i = 0; i < perBurst; ++i)
        burst.Add(before.data(), before.size(), perBurst, std::nullopt, frameTime, false);
      EXPECT_EQ(perBurst * 100, burst.Size());
      burst.Reset();
    }
  }
  // a change of the stream from 3 blocks to 2 (and its sets) in the middle of a burst
  CEAC3Burst burst;
  const auto a = Frame(0xAA, 100);
  EXPECT_EQ(Result::PART, burst.Add(a.data(), a.size(), 2, 0.0, 16, true));
  EXPECT_TRUE(burst.SeeksSet(3));
  EXPECT_EQ(Result::BEFORE_SET, burst.Add(a.data(), a.size(), 3, 10.0, 32.0 / 3, false));
  EXPECT_EQ(Result::PART, burst.Add(a.data(), a.size(), 3, 20.0, 32.0 / 3, true));
}

//! A stream that marks no set: the frames kept while a set was sought are the first burst, with the
//! time of the first of them; no frame is lost to the search
TEST(TestEAC3Burst, AStreamThatMarksNoSet)
{
  for (const unsigned int perBurst : {2u, 3u, 6u})
  {
    CEAC3Burst burst;
    std::vector<uint8_t> expected;
    for (unsigned int i = 0; i < perBurst; ++i)
    {
      const auto frame = Frame(static_cast<uint8_t>(i + 1), 100);
      expected.insert(expected.end(), frame.begin(), frame.end());
      ASSERT_TRUE(burst.SeeksSet(perBurst));
      EXPECT_EQ(i + 1 < perBurst ? Result::BEFORE_SET : Result::BURST,
                burst.Add(frame.data(), frame.size(), perBurst, 50.0 + i, 1.0, false));
    }
    EXPECT_EQ(expected, std::vector<uint8_t>(burst.Data(), burst.Data() + burst.Size()));
    EXPECT_DOUBLE_EQ(50.0, *burst.Time());
    // the next burst follows it, and is not asked
    EXPECT_FALSE(burst.SeeksSet(perBurst));
    for (unsigned int i = 0; i + 1 < perBurst; ++i)
      EXPECT_EQ(Result::PART, burst.Add(expected.data(), 100, perBurst, std::nullopt, 1.0, false));
    EXPECT_EQ(Result::BURST, burst.Add(expected.data(), 100, perBurst, std::nullopt, 1.0, false));
  }
}

namespace
{
//! The grouper of the bursts before the first one began a set: every frame from a start is in a
//! burst, in groups of perBurst
class CGroupsOfFrames
{
public:
  Result Add(const uint8_t* frame,
             unsigned int size,
             unsigned int perBurst,
             std::optional<double> time,
             double frameTime)
  {
    if (perBurst != m_perBurst)
    {
      Reset();
      m_perBurst = perBurst;
    }
    if (perBurst <= 1)
      return Result::FRAME;
    if (m_frames == 0)
    {
      m_data.clear();
      m_time.reset();
      m_tooLarge = false;
    }
    if (!m_time && time)
      m_time = *time - m_frames * frameTime;
    if (m_data.size() + size > CEAC3Burst::MAX_SIZE)
      m_tooLarge = true;
    else if (!m_tooLarge)
      m_data.insert(m_data.end(), frame, frame + size);
    if (++m_frames < perBurst)
      return Result::PART;
    m_frames = 0;
    return m_tooLarge ? Result::TOO_LARGE : Result::BURST;
  }
  void Reset()
  {
    m_frames = 0;
    m_perBurst = 0;
    m_data.clear();
    m_time.reset();
    m_tooLarge = false;
  }
  std::vector<uint8_t> Bytes() const { return m_data; }
  std::optional<double> Time() const { return m_time; }

protected:
  std::vector<uint8_t> m_data;
  unsigned int m_frames{0};
  unsigned int m_perBurst{0};
  std::optional<double> m_time;
  bool m_tooLarge{false};
};

//! ... and the first search for the first frame of a set: up to perBurst - 1 frames after a start
//! were not sent, whether a set came or not
class CDroppingSearch : public CGroupsOfFrames
{
public:
  bool SeeksSet(unsigned int perBurst) const
  {
    return perBurst > 1 && (perBurst != m_perBurst || (m_frames == 0 && m_seekLeft > 0));
  }
  Result Add(const uint8_t* frame,
             unsigned int size,
             unsigned int perBurst,
             std::optional<double> time,
             double frameTime,
             bool beginsSet)
  {
    if (perBurst != m_perBurst)
    {
      Reset();
      m_perBurst = perBurst;
      m_seekLeft = perBurst > 1 ? perBurst - 1 : 0;
    }
    if (perBurst > 1 && m_frames == 0 && m_seekLeft > 0)
    {
      if (!beginsSet)
      {
        --m_seekLeft;
        return Result::BEFORE_SET;
      }
      m_seekLeft = 0;
    }
    return CGroupsOfFrames::Add(frame, size, perBurst, time, frameTime);
  }
  void Reset()
  {
    CGroupsOfFrames::Reset();
    m_seekLeft = 0;
  }

private:
  unsigned int m_seekLeft{0};
};

//! A burst that went out: its bytes and its time
struct SentBurst
{
  std::vector<uint8_t> bytes;
  std::optional<double> time;
  bool operator==(const SentBurst& other) const
  {
    return bytes == other.bytes && time == other.time;
  }
};

//! A frame of a stream (its first byte, its size, its time and whether it begins a set), or a seek
struct StreamStep
{
  bool seek;
  uint8_t value;
  unsigned int size;
  std::optional<double> time;
  bool marked;
};

//! What a grouper sends of a stream, asked as the passthrough codec asks it (JoinEAC3()): whether a
//! frame begins a set only while the grouper seeks one. A burst too large to send is a burst without
//! bytes.
template<typename Grouper>
std::vector<SentBurst> Sent(const std::vector<StreamStep>& steps, unsigned int perBurst)
{
  Grouper grouper;
  std::vector<SentBurst> sent;
  const double frameTime = 32.0 / perBurst;
  for (const StreamStep& step : steps)
  {
    if (step.seek)
    {
      grouper.Reset();
      continue;
    }
    const auto frame = Frame(step.value, step.size);
    Result result;
    if constexpr (std::is_same_v<Grouper, CGroupsOfFrames>)
      result = grouper.Add(frame.data(), step.size, perBurst, step.time, frameTime);
    else
      result = grouper.Add(frame.data(), step.size, perBurst, step.time, frameTime,
                           !grouper.SeeksSet(perBurst) || step.marked);
    if (result == Result::BURST)
    {
      if constexpr (std::is_same_v<Grouper, CEAC3Burst>)
        sent.push_back({std::vector<uint8_t>(grouper.Data(), grouper.Data() + grouper.Size()),
                        grouper.Time()});
      else
        sent.push_back({grouper.Bytes(), grouper.Time()});
    }
    else if (result == Result::TOO_LARGE)
      sent.push_back({{}, std::nullopt});
  }
  return sent;
}

//! A stream of perBurst frames a burst: \p count frames from frame \p first, the first of a set
//! every perBurst frames from \p phase (none when it is negative); every fifth frame has no time
void AddFrames(std::vector<StreamStep>& steps,
               unsigned int perBurst,
               unsigned int first,
               unsigned int count,
               int phase)
{
  const double frameTime = 32.0 / perBurst;
  for (unsigned int i = first; i < first + count; ++i)
  {
    const std::optional<double> time =
        i % 5 == 4 ? std::nullopt : std::optional<double>(1000.0 + i * frameTime);
    const bool marked = phase >= 0 && i % perBurst == static_cast<unsigned int>(phase);
    steps.push_back({false, static_cast<uint8_t>(i), 60 + i % 7, time, marked});
  }
}
} // namespace

//! A stream that marks no set goes out as before the search: the same bursts, bytes and times, at
//! a start, after seeks that land anywhere in a burst, and at its end (where what is left is not a
//! burst)
TEST(TestEAC3Burst, UnmarkedFramesAreTheBurstsOfBefore)
{
  for (const unsigned int perBurst : {2u, 3u, 6u})
    for (unsigned int land = 0; land < perBurst; ++land)
    {
      std::vector<StreamStep> steps;
      AddFrames(steps, perBurst, 0, 3 * perBurst + land, -1);
      steps.push_back({true, 0, 0, std::nullopt, false});
      AddFrames(steps, perBurst, 100 + land, 2 * perBurst + 1, -1);
      steps.push_back({true, 0, 0, std::nullopt, false});
      AddFrames(steps, perBurst, 200, perBurst - 1, -1);
      const auto now = Sent<CEAC3Burst>(steps, perBurst);
      const auto before = Sent<CGroupsOfFrames>(steps, perBurst);
      EXPECT_EQ(before.size(), now.size()) << perBurst << " " << land;
      EXPECT_TRUE(before == now) << perBurst << " " << land;
    }
  // six frames of one block after a seek are one burst, and twelve two
  for (const unsigned int count : {6u, 12u})
  {
    std::vector<StreamStep> steps;
    AddFrames(steps, 6, 0, 9, -1);
    steps.push_back({true, 0, 0, std::nullopt, false});
    AddFrames(steps, 6, 50, count, -1);
    EXPECT_EQ(1 + count / 6, Sent<CEAC3Burst>(steps, 6).size()) << count;
  }
}

//! A stream that marks its sets goes out as the search sent it: the first burst after a start and
//! after a seek begins a set, wherever they land, with the same bytes and times
TEST(TestEAC3Burst, MarkedFramesAreTheBurstsOfTheSearch)
{
  for (const unsigned int perBurst : {2u, 3u, 6u})
    for (unsigned int phase = 0; phase < perBurst; ++phase)
      for (unsigned int land = 0; land < perBurst; ++land)
      {
        std::vector<StreamStep> steps;
        AddFrames(steps, perBurst, 0, 4 * perBurst + 1, static_cast<int>(phase));
        steps.push_back({true, 0, 0, std::nullopt, false});
        AddFrames(steps, perBurst, 100 + land, 3 * perBurst, static_cast<int>(phase));
        steps.push_back({true, 0, 0, std::nullopt, false});
        AddFrames(steps, perBurst, 200 + land, perBurst + 1, static_cast<int>(phase));
        const auto now = Sent<CEAC3Burst>(steps, perBurst);
        const auto search = Sent<CDroppingSearch>(steps, perBurst);
        EXPECT_EQ(search.size(), now.size()) << perBurst << " " << phase << " " << land;
        EXPECT_TRUE(search == now) << perBurst << " " << phase << " " << land;
      }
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
