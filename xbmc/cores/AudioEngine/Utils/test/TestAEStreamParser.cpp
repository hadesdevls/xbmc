/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr unsigned int CORE_SIZE = 2012;
constexpr unsigned int HD_SIZE = 1000;

//! A 16-bit big-endian DTS core frame: 512 samples, 48 kHz, 5.1.
std::vector<uint8_t> CoreFrame()
{
  std::vector<uint8_t> frame(CORE_SIZE, 0);
  const uint8_t header[] = {0x7F, 0xFE, 0x80, 0x01, 0x00, 0x3C, 0x7D, 0xB2, 0x77, 0x00, 0x02};
  std::copy(std::begin(header), std::end(header), frame.begin());
  return frame;
}

//! A DTS-HD extension substream carrying XLL, so the frame is DTS-HD MA.
std::vector<uint8_t> HdExtension()
{
  std::vector<uint8_t> ext(HD_SIZE, 0);
  const uint8_t header[] = {0x64, 0x58, 0x20, 0x25, 0x00, 0x01, 0xE0, 0x7C, 0xE0};
  std::copy(std::begin(header), std::end(header), ext.begin());
  const uint8_t xll[] = {0x41, 0xA2, 0x95, 0x47};
  std::copy(std::begin(xll), std::end(xll), ext.begin() + 16);
  return ext;
}

//! A DTS-HD extension substream whose asset starts with no sync the parser knows.
std::vector<uint8_t> UnknownExtension()
{
  std::vector<uint8_t> ext = HdExtension();
  const uint8_t unknown[] = {0xF0, 0xC7, 0x89, 0x11};
  std::copy(std::begin(unknown), std::end(unknown), ext.begin() + 16);
  return ext;
}

//! A DTS-HD MA extension at peak bit rate, where an XLL frame straddles the substream frame: the
//! word after the header is XLL payload, here one that happens to read as the XCH sync.
std::vector<uint8_t> StraddlingExtension()
{
  std::vector<uint8_t> ext = HdExtension();
  const uint8_t xchLookalike[] = {0x5A, 0x5A, 0x5A, 0x5A};
  std::copy(std::begin(xchLookalike), std::end(xchLookalike), ext.begin() + 16);
  return ext;
}

std::vector<uint8_t> StraddlingFrame()
{
  std::vector<uint8_t> frame = CoreFrame();
  const std::vector<uint8_t> ext = StraddlingExtension();
  frame.insert(frame.end(), ext.begin(), ext.end());
  return frame;
}

std::vector<uint8_t> MaFrame()
{
  std::vector<uint8_t> frame = CoreFrame();
  const std::vector<uint8_t> ext = HdExtension();
  frame.insert(frame.end(), ext.begin(), ext.end());
  return frame;
}

void Append(std::vector<uint8_t>& stream, const std::vector<uint8_t>& bytes)
{
  stream.insert(stream.end(), bytes.begin(), bytes.end());
}

//! The type the parser reported for every frame it handed out, fed at most \p chunk bytes a call.
std::vector<CAEStreamInfo::DataType> Parse(std::vector<uint8_t> stream,
                                           size_t chunk = SIZE_MAX,
                                           bool knownMa = false)
{
  CAEStreamParser parser;
  parser.SetDTSHDMA(knownMa);
  std::vector<CAEStreamInfo::DataType> types;
  size_t pos = 0;
  while (pos < stream.size())
  {
    uint8_t* out = nullptr;
    unsigned int outSize = 0;
    const size_t available = std::min(chunk, stream.size() - pos);
    const int used =
        parser.AddData(stream.data() + pos, static_cast<unsigned int>(available), &out, &outSize);
    if (outSize > 0)
      types.push_back(parser.GetDataType());
    if (used <= 0 && outSize == 0)
      break;
    pos += used;
  }
  return types;
}

//! A DTS-HD MA frame whose extension header says it is \p bytes long (a blown-up header, 20 bits)
std::vector<uint8_t> MaFrameSaying(unsigned int bytes)
{
  std::vector<uint8_t> frame = MaFrame();
  uint8_t* ext = frame.data() + CORE_SIZE;
  const unsigned int hd = bytes - CORE_SIZE - 1;
  ext[5] = 0x20; // blown up; the header is 1 byte
  ext[6] = static_cast<uint8_t>((hd >> 19) & 0x01);
  ext[7] = static_cast<uint8_t>((hd >> 11) & 0xFF);
  ext[8] = static_cast<uint8_t>((hd >> 3) & 0xFF);
  ext[9] = static_cast<uint8_t>((hd & 0x07) << 5);
  return frame;
}

//! An E-AC-3 frame of 512 bytes, 48 kHz, 6 blocks, 3/2 without LFE: what a few bytes of another
//! stream can read as, as its header is not checked with a CRC.
std::vector<uint8_t> Eac3Frame()
{
  std::vector<uint8_t> frame(512, 0x5A);
  const uint8_t header[] = {0x0B, 0x77, 0x00, 0xFF, 0x3E, 0x80};
  std::copy(std::begin(header), std::end(header), frame.begin());
  return frame;
}

//! The types of the frames a parser that expects \p expected hands out
std::vector<CAEStreamInfo::DataType> ParseExpecting(const std::vector<uint8_t>& stream,
                                                    CAEStreamInfo::DataType expected)
{
  CAEStreamParser parser;
  parser.SetExpectedType(expected);
  std::vector<CAEStreamInfo::DataType> types;
  size_t pos = 0;
  while (pos < stream.size())
  {
    uint8_t* out = nullptr;
    unsigned int outSize = 0;
    const int used = parser.AddData(const_cast<uint8_t*>(stream.data()) + pos,
                                    static_cast<unsigned int>(stream.size() - pos), &out, &outSize);
    delete[] out;
    if (outSize > 0)
      types.push_back(parser.GetDataType());
    if (used <= 0 && outSize == 0)
      break;
    pos += used;
  }
  return types;
}
} // namespace

//! After a flush the first bytes can hold a core frame cut from its extension. Taking it as a
//! plain DTS stream reconfigures the output twice - to DTS, then back to DTS-HD MA - and the
//! receiver has to acquire the format again for nothing.
TEST(TestAEStreamParser, ACoreFrameNotFollowedByASyncIsNotTakenAsTheStream)
{
  std::vector<uint8_t> stream = CoreFrame();
  Append(stream, {0x1C, 0x4A, 0x40, 0xA6, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88});
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream);

  ASSERT_FALSE(types.empty());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! After a lost sync there is no previous type to fall back on, and a stream without a type has no
//! frame duration, which ActiveAE cannot buffer.
TEST(TestAEStreamParser, AnExtensionWithAnUnknownAssetIsNotTakenAsTheStream)
{
  std::vector<uint8_t> stream = CoreFrame();
  Append(stream, UnknownExtension());
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream);

  ASSERT_FALSE(types.empty());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

TEST(TestAEStreamParser, AnExtensionSplitBeforeItsAssetIsStillDetected)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + 12);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

TEST(TestAEStreamParser, ADtsHdMaStreamIsDetectedFromItsFirstFrame)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream);

  ASSERT_FALSE(types.empty());
  EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, types.front());
}

TEST(TestAEStreamParser, ACoreOnlyStreamIsStillDts)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, CoreFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream);

  ASSERT_FALSE(types.empty());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTS_512, type);
}

//! At peak bit rate the word after an MA extension header can be XLL payload that reads as the XCH
//! sync. Taking such frames as DTS-HD HRA packs 8320-byte MA frames into 8192-byte HRA bursts.
TEST(TestAEStreamParser, AnMaStreamStaysMaThroughXllPayloadThatLooksLikeXch)
{
  std::vector<uint8_t> stream = MaFrame();
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());
  Append(stream, MaFrame());

  // One frame per call, as the demuxer delivers them.
  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE);

  ASSERT_EQ(6u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! A resume or chapter jump can start inside a straddling run, before any XLL sync is seen. The
//! codec knows the stream is MA from the demuxer's profile and tells the parser.
TEST(TestAEStreamParser, AKnownMaStreamStartingInsideAStraddlingRunIsMa)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());
  Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE, true);

  ASSERT_EQ(5u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! The MA latch must not catch a real DTS-HD HRA stream, which never carries an XLL sync.
TEST(TestAEStreamParser, ADtsHdHraStreamIsStillHra)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD, type);
}

//! After a seek a TrueHD stream starts inside an access unit, and its bytes can pass as an E-AC-3
//! header: a parser that expects TrueHD does not take them for E-AC-3, one that expects nothing does.
TEST(TestAEStreamParser, BytesThatPassAsEac3AreNotTakenForItInTrueHD)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, Eac3Frame());

  const std::vector<CAEStreamInfo::DataType> any =
      ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_NULL);
  ASSERT_FALSE(any.empty());
  for (const CAEStreamInfo::DataType type : any)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_EAC3, type);

  EXPECT_TRUE(ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_TRUEHD).empty());
  EXPECT_TRUE(ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_DTSHD_MA).empty());
}

//! The family of AC-3: a stream that the demuxer says is AC-3 or E-AC-3 is still found as E-AC-3
TEST(TestAEStreamParser, TheAc3FamilyTakesEac3)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, Eac3Frame());

  for (const auto expected : {CAEStreamInfo::STREAM_TYPE_AC3, CAEStreamInfo::STREAM_TYPE_EAC3})
  {
    const std::vector<CAEStreamInfo::DataType> types = ParseExpecting(stream, expected);
    ASSERT_FALSE(types.empty());
    for (const CAEStreamInfo::DataType type : types)
      EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_EAC3, type);
  }
}

//! The family of DTS: DTS-HD MA expected, DTS-HD MA found; TrueHD or AC-3 expected, nothing
TEST(TestAEStreamParser, TheDtsFamilyIsOnlyDts)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types =
      ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_DTSHD_MA);
  ASSERT_FALSE(types.empty());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);

  EXPECT_TRUE(ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_TRUEHD).empty());
  EXPECT_TRUE(ParseExpecting(stream, CAEStreamInfo::STREAM_TYPE_EAC3).empty());
}

//! A frame whose header says it is larger than the parser can hold is not waited for: the frames
//! after it are found, and every byte handed to the parser is taken.
TEST(TestAEStreamParser, AFrameLargerThanTheParserIsNotWaitedFor)
{
  std::vector<std::vector<uint8_t>> packets;
  for (int i = 0; i < 2; ++i)
    packets.push_back(MaFrame());
  packets.push_back(MaFrameSaying(100000));
  for (int i = 0; i < 8; ++i)
    packets.push_back(MaFrame());

  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_DTSHD_MA);
  std::vector<uint8_t> backlog; // what the passthrough codec keeps for the next call
  unsigned int frames = 0;
  for (const auto& packet : packets)
  {
    backlog.insert(backlog.end(), packet.begin(), packet.end());
    uint8_t* out = nullptr;
    unsigned int outSize = 0;
    const int used = parser.AddData(backlog.data(), static_cast<unsigned int>(backlog.size()),
                                    &out, &outSize);
    delete[] out;
    if (outSize > 0)
      ++frames;
    ASSERT_GT(used, 0);
    backlog.erase(backlog.begin(), backlog.begin() + used);
  }
  EXPECT_GE(frames, 8u);
  EXPECT_LT(backlog.size(), 2 * (CORE_SIZE + HD_SIZE));
}
