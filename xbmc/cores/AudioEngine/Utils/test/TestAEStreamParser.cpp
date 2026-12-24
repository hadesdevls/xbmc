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
#include <utility>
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
    delete[] out;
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

//! The CRC of A/52 (x^16 + x^15 + x^2 + 1, most significant bit first, from 0): what av_crc() with
//! AV_CRC_16_ANSI says is 0 or not
uint16_t Ac3Crc(const uint8_t* data, size_t size)
{
  uint16_t crc = 0;
  for (size_t i = 0; i < size; ++i)
  {
    crc ^= static_cast<uint16_t>(data[i] << 8);
    for (int bit = 0; bit < 8; ++bit)
      crc = static_cast<uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x8005 : crc << 1);
  }
  return crc;
}

//! An AC-3 syncframe of 2/0 (bsid 8, dialnorm -27 dB) at the sample rate of \p fscod and the bit
//! rate of \p frmsizecod, \p words 16-bit words long, as A/52 table 5.18 gives them. Its two CRCs
//! hold: the CRC of its first 5/8 after the syncword is 0, and so is the CRC of the whole frame
//! after it (the last word of the 5/8 and of the frame are set for that, as crc1 and crc2 do). The
//! other bytes are not silence, so that a frame size that is not right fails the CRC.
std::vector<uint8_t> Ac3Frame(unsigned int fscod,
                              unsigned int frmsizecod,
                              unsigned int words,
                              unsigned int seed)
{
  std::vector<uint8_t> frame(2 * words);
  uint32_t x = 2463534242u + seed;
  for (uint8_t& b : frame)
  {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b = static_cast<uint8_t>(x);
  }
  const uint8_t header[] = {
      0x0B, 0x77, 0x00, 0x00, static_cast<uint8_t>((fscod << 6) | frmsizecod), 8 << 3, 0x43, 0x60};
  std::copy(std::begin(header), std::end(header), frame.begin());
  const size_t fiveEighths = 2 * ((words >> 1) + (words >> 3));
  const uint16_t first = Ac3Crc(frame.data() + 2, fiveEighths - 4);
  frame[fiveEighths - 2] = static_cast<uint8_t>(first >> 8);
  frame[fiveEighths - 1] = static_cast<uint8_t>(first);
  const uint16_t rest = Ac3Crc(frame.data() + fiveEighths, frame.size() - fiveEighths - 2);
  frame[frame.size() - 2] = static_cast<uint8_t>(rest >> 8);
  frame[frame.size() - 1] = static_cast<uint8_t>(rest);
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

//! An AC-3 stream is found, and handed out frame by frame, at each of its three sample rates: at
//! 32 kHz the parser took every frame for a third longer than it is (4 words for each kb/s, where
//! A/52 has 3), so that no frame passed its CRC and the stream was never found.
TEST(TestAEStreamParser, Ac3FramesAreTheirSizeAtEachSampleRate)
{
  struct Case
  {
    unsigned int fscod;
    unsigned int frmsizecod;
    unsigned int words; // A/52 table 5.18
    unsigned int rate;
  };
  const Case cases[] = {{0, 0, 64, 48000},    {1, 0, 69, 44100},    {2, 0, 96, 32000},
                        {0, 21, 384, 48000},  {1, 21, 418, 44100},  {2, 21, 576, 32000},
                        {0, 37, 1280, 48000}, {1, 37, 1394, 44100}, {2, 37, 1920, 32000}};
  for (const Case& c : cases)
  {
    // (one frame for each packet, as the demuxer hands them to the passthrough codec, which keeps
    // what the parser did not take for the next call)
    CAEStreamParser parser;
    std::vector<unsigned int> sizes;
    std::vector<uint8_t> backlog;
    for (unsigned int i = 0; i < 6; ++i)
    {
      const std::vector<uint8_t> frame = Ac3Frame(c.fscod, c.frmsizecod, c.words, i);
      // the frame of the test as A/52 has it
      ASSERT_EQ(0, Ac3Crc(frame.data() + 2, frame.size() - 2));
      Append(backlog, frame);
      uint8_t* out = nullptr;
      unsigned int outSize = 0;
      const int used =
          parser.AddData(backlog.data(), static_cast<unsigned int>(backlog.size()), &out, &outSize);
      delete[] out;
      if (outSize > 0)
      {
        sizes.push_back(outSize);
        EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_AC3, parser.GetDataType());
        EXPECT_EQ(c.rate, parser.GetSampleRate());
      }
      ASSERT_GE(used, 0);
      backlog.erase(backlog.begin(), backlog.begin() + used);
    }
    // (the last frame waits for the bytes after it, where an E-AC-3 dependent frame could be)
    EXPECT_GE(sizes.size(), 5u) << "fscod " << c.fscod << ", frmsizecod " << c.frmsizecod;
    for (const unsigned int size : sizes)
      EXPECT_EQ(2 * c.words, size) << "fscod " << c.fscod << ", frmsizecod " << c.frmsizecod;
  }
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

namespace
{
//! A core frame whose AMODE (6 bits: the low nibble of byte 7, the two high bits of byte 8) is
//! \p amode; the sample rate bits of byte 8 stay
std::vector<uint8_t> CoreFrameWithAmode(unsigned int amode)
{
  std::vector<uint8_t> frame = CoreFrame();
  frame[7] = static_cast<uint8_t>((frame[7] & 0xF0) | ((amode >> 2) & 0x0F));
  frame[8] = static_cast<uint8_t>((frame[8] & 0x3F) | ((amode & 0x3) << 6));
  return frame;
}
} // namespace

//! Hades: AMODE 16 to 63 has no channel arrangement (user defined; DTSChannels[] has 16 entries):
//! such a header is no DTS header. The number of channels was read from past the end of the table.
TEST(TestAEStreamParser, ADtsHeaderWhoseAmodeHasNoArrangementIsNotTaken)
{
  for (const unsigned int amode : {16u, 37u, 63u})
  {
    std::vector<uint8_t> stream;
    for (int i = 0; i < 4; ++i)
      Append(stream, CoreFrameWithAmode(amode));

    EXPECT_TRUE(Parse(stream).empty()) << "AMODE " << amode;
  }
}

//! ... and the last one that has, 15 (eight channels), is taken as before
TEST(TestAEStreamParser, ADtsHeaderWithTheLastArrangementIsTaken)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, CoreFrameWithAmode(15));

  CAEStreamParser parser;
  uint8_t* out = nullptr;
  unsigned int outSize = 0;
  parser.AddData(stream.data(), static_cast<unsigned int>(stream.size()), &out, &outSize);
  delete[] out;
  ASSERT_GT(outSize, 0u);
  EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTS_512, parser.GetDataType());
  EXPECT_EQ(9u, parser.GetStreamInfo().m_channels); // 8 and the LFE
}

namespace
{
//! A TrueHD access unit of \p bytes bytes (even), whose substream directory has \p substreams
//! entries, each with the extra word (4 bytes; 2 without it); with a major sync of 48 kHz before
//! the directory when \p major, its CRC as the parser checks it (polynomial 0x2D), and one
//! extension word in it when \p extension. The parity of a unit without a major sync holds. The
//! other bytes are not silence and depend on \p seed, so that two units differ.
std::vector<uint8_t> TrueHDUnit(unsigned int bytes,
                                bool major,
                                unsigned int seed,
                                bool extension = false,
                                unsigned int substreams = 2)
{
  std::vector<uint8_t> unit(bytes);
  uint32_t x = 2463534242u + seed * 7919u;
  for (uint8_t& b : unit)
  {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b = static_cast<uint8_t>(x);
  }
  const unsigned int words = bytes / 2;
  unit[0] = static_cast<uint8_t>((words >> 8) & 0x0F);
  unit[1] = static_cast<uint8_t>(words);
  size_t p = 4;
  if (major)
  {
    const uint8_t sync[] = {0xF8, 0x72, 0x6F, 0xBA};
    std::copy(std::begin(sync), std::end(sync), unit.begin() + 4);
    unit[8] &= 0x0F; // 48 kHz
    unit[20] = static_cast<uint8_t>((substreams << 4) | (unit[20] & 0x0F));
    // the major sync is 28 bytes, and 2 more with the count of the extension words and 2 a word
    size_t size = 28;
    unit[29] &= 0xFE;
    if (extension)
    {
      unit[29] |= 0x01;
      unit[30] = static_cast<uint8_t>(0x10 | (unit[30] & 0x0F));
      size = 32;
    }
    AVCRC table[1024];
    av_crc_init(table, 0, 16, 0x2D, sizeof(table));
    uint16_t crc = av_crc(table, 0, unit.data() + 4, size - 4);
    crc ^= static_cast<uint16_t>((unit[4 + size - 3] << 8) | unit[4 + size - 4]);
    unit[4 + size - 2] = static_cast<uint8_t>(crc);
    unit[4 + size - 1] = static_cast<uint8_t>(crc >> 8);
    p = 4 + size;
  }
  for (unsigned int i = 0; i < substreams; ++i)
  {
    unit[p] |= 0x80;
    p += 4;
  }
  if (!major)
  {
    for (uint8_t nibble = 0; nibble < 16; ++nibble)
    {
      unit[0] = static_cast<uint8_t>((nibble << 4) | (unit[0] & 0x0F));
      uint8_t check = 0;
      for (size_t i = 0; i < p; ++i)
        check ^= unit[i];
      if ((((check >> 4) ^ check) & 0xF) == 0xF)
        break;
    }
  }
  return unit;
}

//! Groups of a major sync (with an extension word when \p extension) and \p minors units after it,
//! of sizes that vary
std::vector<std::vector<uint8_t>> TrueHDUnits(unsigned int groups,
                                              unsigned int minors,
                                              bool extension = false)
{
  std::vector<std::vector<uint8_t>> units;
  unsigned int seed = 0;
  for (unsigned int g = 0; g < groups; ++g)
  {
    units.push_back(TrueHDUnit(64, true, seed++, extension));
    for (unsigned int i = 0; i < minors; ++i, ++seed)
      units.push_back(TrueHDUnit(24 + 2 * (seed % 11), false, seed));
  }
  return units;
}

//! What a parser that expects TrueHD hands out of \p packets, each handed over as the passthrough
//! codec does: what the parser did not take is kept for the next call, with the next packet after
//! it.
std::vector<std::vector<uint8_t>> ParseTrueHD(const std::vector<std::vector<uint8_t>>& packets)
{
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  std::vector<std::vector<uint8_t>> out;
  std::vector<uint8_t> backlog;
  for (const auto& packet : packets)
  {
    Append(backlog, packet);
    uint8_t* data = nullptr;
    unsigned int size = 0;
    const int used =
        parser.AddData(backlog.data(), static_cast<unsigned int>(backlog.size()), &data, &size);
    if (size > 0)
    {
      out.emplace_back(data, data + size);
      EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_TRUEHD, parser.GetDataType());
    }
    delete[] data;
    if (used < 0)
      break;
    backlog.erase(backlog.begin(), backlog.begin() + used);
  }
  return out;
}

//! The packets of \p units, one unit a packet, but for the units numbered in \p cut, which come in
//! two packets: their first \p at bytes, then the rest
std::vector<std::vector<uint8_t>> CutPackets(const std::vector<std::vector<uint8_t>>& units,
                                             const std::vector<size_t>& cut,
                                             size_t at)
{
  std::vector<std::vector<uint8_t>> packets;
  for (size_t i = 0; i < units.size(); ++i)
  {
    if (std::find(cut.begin(), cut.end(), i) == cut.end())
    {
      packets.push_back(units[i]);
      continue;
    }
    packets.emplace_back(units[i].begin(), units[i].begin() + at);
    packets.emplace_back(units[i].begin() + at, units[i].end());
  }
  return packets;
}
} // namespace

//! Hades: a TrueHD access unit whose header is cut where the demuxer split its packets, at any of
//! its bytes, is waited for and handed out whole: its substream directory (here 12 bytes with the
//! header) was read past the data handed over, from what an earlier unit had left in the buffer,
//! and a parity that did not hold over those bytes lost the stream up to the next major sync.
TEST(TestAEStreamParser, ATrueHDUnitCutInItsHeaderIsWaitedFor)
{
  const std::vector<std::vector<uint8_t>> units = TrueHDUnits(2, 15);
  for (size_t at = 1; at < 12; ++at)
  {
    const std::vector<std::vector<uint8_t>> out =
        ParseTrueHD(CutPackets(units, {3, 5, 7, 9, 11, 13, 19, 21, 23, 25, 27, 29}, at));
    EXPECT_EQ(units, out) << "cut after " << at << " bytes";
  }
}

//! Hades: a major sync cut before the end of its header, at the start of the data, is kept and
//! found when its rest comes: it was dropped with the units after it, up to the next major sync.
//! Its first 32 bytes, and those of its extension words, are waited for.
TEST(TestAEStreamParser, ATrueHDMajorSyncCutAtTheStartIsKept)
{
  for (const bool extension : {false, true})
  {
    const std::vector<std::vector<uint8_t>> units = TrueHDUnits(2, 9, extension);
    for (const size_t at : {9, 20, 31, 33, 35})
    {
      if (!extension && at > 31)
        continue;
      const std::vector<std::vector<uint8_t>> out = ParseTrueHD(CutPackets(units, {0}, at));
      EXPECT_EQ(units, out) << "cut after " << at << " bytes, extension " << extension;
    }
  }
}

//! Hades: an access unit whose length is shorter than its own header (here 0) is no unit: the
//! stream is found again at the next major sync. With a length of 0 the parser never moved on,
//! and nothing more came out of it.
TEST(TestAEStreamParser, ATrueHDUnitShorterThanItsHeaderIsNoUnit)
{
  // a unit without a major sync (with its parity holding over its 12 bytes of header), and one
  // with it (whose length is outside its CRC); each with the next major sync after it
  for (const auto& [index, next] : {std::pair<size_t, size_t>{3, 7}, {7, 14}})
  {
    std::vector<std::vector<uint8_t>> units = TrueHDUnits(3, 6);
    std::vector<uint8_t>& bad = units[index];
    bad[0] &= 0xF0;
    bad[1] = 0;
    for (uint8_t nibble = 0; index != 7 && nibble < 16; ++nibble)
    {
      bad[0] = static_cast<uint8_t>(nibble << 4);
      uint8_t check = 0;
      for (size_t i = 0; i < 12; ++i)
        check ^= bad[i];
      if ((((check >> 4) ^ check) & 0xF) == 0xF)
        break;
    }

    const std::vector<std::vector<uint8_t>> out = ParseTrueHD(units);
    // the units before it, and every unit from the next major sync on
    std::vector<std::vector<uint8_t>> expected(units.begin(), units.begin() + index);
    expected.insert(expected.end(), units.begin() + next, units.end());
    EXPECT_EQ(expected, out) << "unit " << index;
  }
}

//! Hades: a major sync whose CRC or rate does not hold, where a unit was due, loses the stream:
//! the parser stayed synced and took the next byte as the start of a unit, here one whose parity
//! holds by chance, and handed it out with the length its bytes happened to give.
TEST(TestAEStreamParser, ATrueHDMajorSyncThatDoesNotHoldLosesTheStream)
{
  for (const bool rate : {false, true})
  {
    std::vector<std::vector<uint8_t>> units = TrueHDUnits(3, 6);
    std::vector<uint8_t>& bad = units[7];
    if (rate)
      bad[8] |= 0xF0; // a rate that is none
    else
      bad[30] ^= 0x01; // its CRC
    // from its second byte: a header of 4 bytes and a directory of 2 entries, the first without
    // the extra word (0x72) and the second with it (0xBA): 10 bytes, a length of 40 bytes
    bad[2] = 20;
    for (unsigned int timing = 0; timing < 256; ++timing)
    {
      bad[3] = static_cast<uint8_t>(timing);
      uint8_t check = 0;
      for (size_t i = 1; i < 11; ++i)
        check ^= bad[i];
      if ((((check >> 4) ^ check) & 0xF) == 0xF)
        break;
    }

    const std::vector<std::vector<uint8_t>> out = ParseTrueHD(units);
    std::vector<std::vector<uint8_t>> expected(units.begin(), units.begin() + 7);
    expected.insert(expected.end(), units.begin() + 14, units.end());
    EXPECT_EQ(expected, out) << (rate ? "rate" : "CRC");
  }
}

namespace
{
//! An E-AC-3 frame of \p bytes, 48 kHz, of \p numblkscod (3: 6 blocks), 3/2 with LFE, bsid 16: of
//! stream type \p type (0 independent, 1 dependent) and substream \p substream. Its bytes after the
//! header are \p fill, which holds no syncword.
std::vector<uint8_t> Eac3Substream(unsigned int type,
                                   unsigned int substream,
                                   unsigned int bytes,
                                   uint8_t fill,
                                   unsigned int numblkscod = 3)
{
  std::vector<uint8_t> frame(bytes, fill);
  const unsigned int words = bytes / 2 - 1;
  frame[0] = 0x0B;
  frame[1] = 0x77;
  frame[2] = static_cast<uint8_t>((type << 6) | (substream << 3) | ((words >> 8) & 0x7));
  frame[3] = static_cast<uint8_t>(words & 0xFF);
  frame[4] = static_cast<uint8_t>((numblkscod << 4) | (7 << 1) | 1);
  frame[5] = 16 << 3;
  return frame;
}

//! \p count access units of E-AC-3: an independent frame and a dependent frame for each of
//! \p dependents (substreams 0, 1, ...), each of its own bytes
std::vector<std::vector<uint8_t>> Eac3Units(unsigned int count, unsigned int dependents)
{
  std::vector<std::vector<uint8_t>> units;
  for (unsigned int i = 0; i < count; ++i)
  {
    std::vector<uint8_t> unit =
        Eac3Substream(0, 0, 512, static_cast<uint8_t>(0x10 + (i & 0x0F)));
    for (unsigned int d = 0; d < dependents; ++d)
      Append(unit, Eac3Substream(1, d, 256 + 64 * d, static_cast<uint8_t>(0x40 + 0x10 * d)));
    units.push_back(unit);
  }
  return units;
}

//! The packets that a parser for the family of AC-3 hands out, fed one demuxer packet a call as the
//! passthrough codec feeds it (what it did not take is kept for the next call); \p split cuts each
//! of \p units in two packets there (0: whole)
std::vector<std::vector<uint8_t>> ParseAc3Family(const std::vector<std::vector<uint8_t>>& units,
                                                 size_t split = 0)
{
  std::vector<std::vector<uint8_t>> packets;
  for (const auto& unit : units)
  {
    if (split && split < unit.size())
    {
      packets.emplace_back(unit.begin(), unit.begin() + split);
      packets.emplace_back(unit.begin() + split, unit.end());
    }
    else
      packets.push_back(unit);
  }
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
  std::vector<std::vector<uint8_t>> out;
  std::vector<uint8_t> backlog;
  for (const auto& packet : packets)
  {
    Append(backlog, packet);
    uint8_t* buffer = nullptr;
    unsigned int size = 0;
    const int used =
        parser.AddData(backlog.data(), static_cast<unsigned int>(backlog.size()), &buffer, &size);
    if (size > 0)
      out.emplace_back(buffer, buffer + size);
    delete[] buffer;
    if (used <= 0)
      break;
    backlog.erase(backlog.begin(), backlog.begin() + used);
  }
  return out;
}
} // namespace

//! An independent frame with one dependent frame (7.1) goes on as it did, each unit in the call that
//! brought its last byte, whole or cut anywhere
TEST(TestAEStreamParser, AnEac3UnitOfOneDependentGoesOnAsItDid)
{
  const auto units = Eac3Units(6, 1);
  for (const size_t split : {size_t{0}, size_t{100}, size_t{520}, size_t{600}, size_t{767}})
  {
    const auto out = ParseAc3Family(units, split);
    EXPECT_EQ(units, out) << split;
  }
}

//! An E-AC-3 unit of more than one dependent frame (more than 7.1 channels) goes on whole: the
//! second dependent frame went on as a frame of its own, a burst of its own on the receiver
TEST(TestAEStreamParser, AnEac3UnitGoesOnWithAllItsDependentFrames)
{
  for (const unsigned int dependents : {2u, 3u, 8u})
  {
    const auto units = Eac3Units(6, dependents);
    EXPECT_EQ(units, ParseAc3Family(units)) << dependents;
    // a unit cut in two packets in the header of a dependent frame after the first, or after it:
    // the rest of the frame whose header is there is waited for
    const size_t afterHeader = 512 + 256 + 64 + 10;
    EXPECT_EQ(units, ParseAc3Family(units, afterHeader)) << dependents;
  }
}

//! ... after an AC-3 core too
TEST(TestAEStreamParser, AnAc3CoreGoesOnWithAllItsDependentFrames)
{
  std::vector<std::vector<uint8_t>> units;
  for (unsigned int i = 0; i < 6; ++i)
  {
    std::vector<uint8_t> unit = Ac3Frame(0, 20, 384, i);
    Append(unit, Eac3Substream(1, 0, 256, 0x40));
    Append(unit, Eac3Substream(1, 1, 320, 0x50));
    units.push_back(unit);
  }
  EXPECT_EQ(units, ParseAc3Family(units));
}

//! A dependent frame that does not follow the one before (its substream is not after it, or its
//! blocks are not those of the first one) is not joined: the unit goes on as before
TEST(TestAEStreamParser, AFrameThatIsNoNextDependentIsNotJoined)
{
  for (const bool sameSubstream : {true, false})
  {
    std::vector<std::vector<uint8_t>> units = Eac3Units(4, 1);
    std::vector<uint8_t> odd = sameSubstream ? Eac3Substream(1, 0, 256, 0x60)
                                             : Eac3Substream(1, 1, 256, 0x60, 2);
    Append(units[1], odd);
    const auto out = ParseAc3Family(units);
    ASSERT_GE(out.size(), 2u);
    EXPECT_EQ(units[0], out[0]);
    EXPECT_EQ(std::vector<uint8_t>(units[1].begin(), units[1].end() - odd.size()), out[1])
        << (sameSubstream ? "the same substream" : "other blocks");
  }
}

namespace
{
using NextAC3 = CAEStreamParser::NextAC3;

std::vector<uint8_t> TakeEac3(CAEStreamParser& parser,
                               uint8_t* data,
                               unsigned int length,
                               NextAC3 next = NextAC3::UNKNOWN)
{
  parser.SetNextAC3(next);
  uint8_t* buffer = nullptr;
  unsigned int size = 0;
  EXPECT_EQ(static_cast<int>(length), parser.AddData(data, length, &buffer, &size));
  std::vector<uint8_t> out;
  if (size)
  {
    EXPECT_EQ(size, parser.GetStreamInfo().m_frameSize);
    out.assign(buffer, buffer + size);
  }
  delete[] buffer;
  return out;
}
} // namespace

TEST(TestAEStreamParser, Eac3KeepsTheUnitAcrossEverySplit)
{
  auto unit = Eac3Units(1, 3).front();
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
  for (unsigned int cut = 1; cut < unit.size(); ++cut)
  {
    SCOPED_TRACE(cut);
    parser.Reset();
    auto* rest = unit.data() + cut;
    const unsigned int length = static_cast<unsigned int>(unit.size()) - cut;
    const auto next = CAEStreamParser::NextAC3Header(rest, length);
    ASSERT_TRUE(TakeEac3(parser, unit.data(), cut, next).empty());
    ASSERT_EQ(unit, TakeEac3(parser, rest, length));
    EXPECT_EQ(0u, parser.GetBufferSize());
  }
}

TEST(TestAEStreamParser, AQueuedFragmentCanBeShorterThanItsHeader)
{
  auto unit = Eac3Units(1, 2).front();
  for (unsigned int bytes = 1; bytes <= 8; ++bytes)
  {
    SCOPED_TRACE(bytes);
    CAEStreamParser parser;
    parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
    auto* second = unit.data() + 768;
    const auto hint = CAEStreamParser::NextAC3Header(second, bytes);
    ASSERT_TRUE(TakeEac3(parser, unit.data(), 768, hint).empty());
    ASSERT_TRUE(TakeEac3(parser, second, bytes).empty());
    EXPECT_EQ(unit, TakeEac3(parser, second + bytes, 320 - bytes));
  }
}

TEST(TestAEStreamParser, ADependentAfterASeekCannotStartAUnit)
{
  auto orphan = Eac3Substream(1, 1, 320, 0x42);
  const auto decoy = Eac3Substream(0, 0, 128, 0x27);
  std::copy(decoy.begin(), decoy.end(), orphan.begin() + 40);
  auto good = Eac3Units(1, 1).front();
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
  ASSERT_TRUE(TakeEac3(parser, good.data(), 512).empty());
  parser.Reset();
  ASSERT_TRUE(TakeEac3(parser, orphan.data(), 63).empty());
  ASSERT_TRUE(TakeEac3(parser, orphan.data() + 63, 257, NextAC3::INDEPENDENT).empty());
  EXPECT_EQ(good, TakeEac3(parser, good.data(), static_cast<unsigned int>(good.size())));
  EXPECT_EQ(0u, parser.GetBufferSize());
}

TEST(TestAEStreamParser, OnlyCompleteBufferedUnitsCanDrain)
{
  auto units = Eac3Units(3, 0);
  auto block = units[0];
  Append(block, units[1]);
  Append(block, units[2]);
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
  ASSERT_EQ(units[0], TakeEac3(parser, block.data(), static_cast<unsigned int>(block.size())));
  ASSERT_EQ(units[1], TakeEac3(parser, nullptr, 0));
  ASSERT_TRUE(TakeEac3(parser, nullptr, 0).empty());
  EXPECT_EQ(units[2], TakeEac3(parser, nullptr, 0, NextAC3::INDEPENDENT));
  EXPECT_TRUE(TakeEac3(parser, nullptr, 0, NextAC3::INDEPENDENT).empty());
  EXPECT_EQ(0u, parser.GetBufferSize());
  for (unsigned int bytes = 0; bytes < 512; ++bytes)
  {
    parser.Reset();
    ASSERT_TRUE(TakeEac3(parser, units[0].data(), bytes, NextAC3::INDEPENDENT).empty())
        << bytes;
  }
}
