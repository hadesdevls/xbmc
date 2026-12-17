/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPackIEC61937.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// The packer pads to the burst size, so give it room past MAX_IEC61937_PACKET to see an overrun.
constexpr unsigned int GUARD = 8192;
constexpr uint8_t CANARY = 0xA5;
} // namespace

TEST(TestAEPackIEC61937, ADtsHdFrameThatFitsItsBurstIsPacked)
{
  std::vector<uint8_t> frame(8000, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(8192, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 2048));
}

//! A DTS-HD MA frame at peak bit rate taken for HRA: 8320 bytes into an 8192-byte burst. The
//! padding length went negative and memset ran for about 4 GB.
TEST(TestAEPackIEC61937, ADtsHdFrameLargerThanItsBurstIsDropped)
{
  std::vector<uint8_t> frame(8320, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(0, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 2048));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

//! A period of 16384 is a 65536-byte burst, the largest IEC 61937 defines: it is packed whole, in
//! the MAX_IEC61937_PACKET destination and not a byte past it.
TEST(TestAEPackIEC61937, APeriod16384BurstFitsTheDestinationBuffer)
{
  std::vector<uint8_t> frame(1000, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  ASSERT_EQ(65536, MAX_IEC61937_PACKET);
  EXPECT_EQ(65536, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 16384));
  EXPECT_EQ(0x11u, dest[IEC61937_DATA_OFFSET]);
  EXPECT_EQ(0u, dest[MAX_IEC61937_PACKET - 1]);
  for (unsigned int i = MAX_IEC61937_PACKET; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the destination buffer";
}

//! The largest frame a period of 16384 takes, and one byte more
TEST(TestAEPackIEC61937, AFrameThatFillsAPeriod16384BurstIsPackedAndOneMoreIsDropped)
{
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);
  std::vector<uint8_t> frame(MAX_IEC61937_PACKET - IEC61937_DATA_OFFSET, 0x22);
  EXPECT_EQ(65536, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 16384));
  for (unsigned int i = MAX_IEC61937_PACKET; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the destination buffer";

  std::fill(dest.begin(), dest.end(), CANARY);
  frame.push_back(0x22);
  EXPECT_EQ(0, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 16384));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

//! A DTS frame of an odd size, followed in memory by a byte that is not the frame's: the packed
//! frame ends with its last byte and a zero, swapped, and the byte after it is not read.
TEST(TestAEPackIEC61937, AnOddSizedDtsHdFrameIsReadNoFurtherThanItsEnd)
{
  constexpr unsigned int SIZE = 8001;
  std::vector<uint8_t> memory(SIZE + 1, 0x11);
  memory[SIZE - 1] = 0x33; // the frame's last byte
  memory[SIZE] = 0xEE; // not the frame's
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(8192, CAEPackIEC61937::PackDTSHD(memory.data(), SIZE, dest.data(), 2048));
  EXPECT_EQ(0x11u, dest[IEC61937_DATA_OFFSET + SIZE - 2]);
  EXPECT_EQ(0x00u, dest[IEC61937_DATA_OFFSET + SIZE - 1]);
  EXPECT_EQ(0x33u, dest[IEC61937_DATA_OFFSET + SIZE]);
  EXPECT_EQ(0x00u, dest[IEC61937_DATA_OFFSET + SIZE + 1]);
}

TEST(TestAEPackIEC61937, AnOddSizedDtsCoreFrameIsReadNoFurtherThanItsEnd)
{
  constexpr unsigned int SIZE = 2013;
  std::vector<uint8_t> memory(SIZE + 1, 0x11);
  memory[SIZE - 1] = 0x33;
  memory[SIZE] = 0xEE;
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  // big-endian data, packed for a little-endian sink: swapped
  EXPECT_EQ(2048, CAEPackIEC61937::PackDTS_512(memory.data(), SIZE, dest.data(), false));
  EXPECT_EQ(static_cast<uint16_t>(SIZE << 3),
            static_cast<uint16_t>(dest[6] | (dest[7] << 8))); // length in bits, of the frame
  EXPECT_EQ(0x00u, dest[IEC61937_DATA_OFFSET + SIZE - 1]);
  EXPECT_EQ(0x33u, dest[IEC61937_DATA_OFFSET + SIZE]);
  EXPECT_EQ(0x00u, dest[IEC61937_DATA_OFFSET + SIZE + 1]);
  for (unsigned int i = 2048; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the burst";
}

//! A period IEC 61937 has no DTS type IV subtype for writes nothing
TEST(TestAEPackIEC61937, AnUnknownPeriodIsDropped)
{
  std::vector<uint8_t> frame(1000, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(0, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 32768));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

//! Hades: an AC-3, E-AC-3 or TrueHD frame larger than the payload of its burst (the burst less its
//! 8 bytes of preamble) is dropped and nothing is written, in a release build too; one that fills it
//! is packed, and nothing past its burst is written. An assert() stood there, against the whole
//! burst: out of a release build, the padding after the frame got a length that wraps to 4 GB.
TEST(TestAEPackIEC61937, AnAc3FrameLargerThanItsPayloadIsDropped)
{
  const unsigned int burst = OUT_FRAMESTOBYTES(AC3_FRAME_SIZE);
  std::vector<uint8_t> frame(burst - IEC61937_DATA_OFFSET, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(static_cast<int>(burst), CAEPackIEC61937::PackAC3(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = burst; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the burst";

  std::fill(dest.begin(), dest.end(), CANARY);
  frame.resize(burst - IEC61937_DATA_OFFSET + 2, 0x11);
  EXPECT_EQ(0, CAEPackIEC61937::PackAC3(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

TEST(TestAEPackIEC61937, AnEac3FrameLargerThanItsPayloadIsDropped)
{
  const unsigned int burst = OUT_FRAMESTOBYTES(EAC3_FRAME_SIZE);
  std::vector<uint8_t> frame(burst - IEC61937_DATA_OFFSET, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(static_cast<int>(burst), CAEPackIEC61937::PackEAC3(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = burst; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the burst";

  std::fill(dest.begin(), dest.end(), CANARY);
  frame.resize(burst - IEC61937_DATA_OFFSET + 1, 0x11); // odd: one word over once rounded up
  EXPECT_EQ(0, CAEPackIEC61937::PackEAC3(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

TEST(TestAEPackIEC61937, ATrueHdFrameLargerThanItsPayloadIsDropped)
{
  const unsigned int burst = OUT_FRAMESTOBYTES(TRUEHD_FRAME_SIZE);
  std::vector<uint8_t> frame(burst - IEC61937_DATA_OFFSET, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(static_cast<int>(burst), CAEPackIEC61937::PackTrueHD(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = burst; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the burst";

  std::fill(dest.begin(), dest.end(), CANARY);
  frame.resize(burst, 0x11);
  EXPECT_EQ(0, CAEPackIEC61937::PackTrueHD(frame.data(), frame.size(), dest.data()));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

//! An AC-3 frame of an odd size, followed in memory by a byte that is not the frame's: the packed
//! frame ends with its last byte and a zero, swapped, and the byte after it is not read
TEST(TestAEPackIEC61937, AnOddSizedAc3FrameIsReadNoFurtherThanItsEnd)
{
  constexpr unsigned int SIZE = 1001;
  std::vector<uint8_t> memory(SIZE + 1, 0x11);
  memory[SIZE - 1] = 0x33; // the frame's last byte
  memory[SIZE] = 0xEE; // not the frame's
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(static_cast<int>(OUT_FRAMESTOBYTES(AC3_FRAME_SIZE)),
            CAEPackIEC61937::PackAC3(memory.data(), SIZE, dest.data()));
  EXPECT_EQ(0x00u, dest[IEC61937_DATA_OFFSET + SIZE - 1]);
  EXPECT_EQ(0x33u, dest[IEC61937_DATA_OFFSET + SIZE]);
}

// Hades: the pauses
namespace
{
// a pause as the packer makes it (2 channels of 16 bits)
std::vector<uint8_t> Pause(double ms,
                           unsigned int rate,
                           unsigned int repPeriod,
                           unsigned int encodedRate)
{
  std::vector<uint8_t> out(MAX_IEC61937_PACKET + 64, 0xAA);
  const int size = CAEPackIEC61937::PackPause(out.data(), ms, 4, rate, repPeriod, encodedRate);
  out.resize(size);
  return out;
}

bool BurstAt(const std::vector<uint8_t>& data, size_t at)
{
  return at + 8 <= data.size() && data[at] == 0x72 && data[at + 1] == 0xF8 &&
         data[at + 2] == 0x1F && data[at + 3] == 0x4E && (data[at + 4] & 0x1F) == 3;
}
} // namespace

// A pause is as long as it is asked, to the frame of the output: a frame of DTS (512 samples at
// 48 kHz, 10.667 ms) is paused for 512 frames
TEST(TestAEPackIEC61937, PauseOfAFrameOfDts)
{
  const auto pause = Pause(512.0 * 1000 / 48000, 48000, 3, 48000);
  EXPECT_EQ(512u * 4, pause.size());
  // 170 bursts of 3 frames, and the 2 frames left over are zeros
  for (size_t at = 0; at < 170 * 12; at += 12)
    EXPECT_TRUE(BurstAt(pause, at)) << at;
  for (size_t i = 170 * 12; i < pause.size(); ++i)
    EXPECT_EQ(0, pause[i]) << i;
}

// What was already whole stays as it was: AC-3 at 48 kHz and E-AC-3 at 192 kHz, 32 ms
TEST(TestAEPackIEC61937, WholePausesAsBefore)
{
  const auto ac3 = Pause(32, 48000, 3, 48000);
  ASSERT_EQ(1536u * 4, ac3.size());
  for (size_t at = 0; at < ac3.size(); at += 12)
    EXPECT_TRUE(BurstAt(ac3, at)) << at;
  // the gap, in the first burst: 1536 samples of the stream
  EXPECT_EQ(1536, ac3[8] | ac3[9] << 8);
  EXPECT_EQ(0, ac3[12 + 8] | ac3[12 + 9] << 8);

  const auto eac3 = Pause(32, 192000, 4, 48000);
  ASSERT_EQ(6144u * 4, eac3.size());
  for (size_t at = 0; at < eac3.size(); at += 16)
    EXPECT_TRUE(BurstAt(eac3, at)) << at;
}

// Less than a burst is zeros only; nothing is nothing
TEST(TestAEPackIEC61937, ShortPauses)
{
  const auto two = Pause(2.0 * 1000 / 48000, 48000, 3, 48000);
  ASSERT_EQ(8u, two.size());
  for (uint8_t b : two)
    EXPECT_EQ(0, b);
  EXPECT_TRUE(Pause(0, 48000, 3, 48000).empty());
}
