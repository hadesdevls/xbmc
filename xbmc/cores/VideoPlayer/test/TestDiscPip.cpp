/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/BlurayPipTail.h"
#include "cores/VideoPlayer/DiscPipClock.h"
#include "cores/VideoPlayer/DiscPipCope.h"
#include "cores/VideoPlayer/DiscPipFilm.h"
#include "cores/VideoPlayer/DiscPipLevels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::DISCPIP;
using KODI::BLURAYPIP::CTail;

namespace
{
using Bytes = std::vector<uint8_t>;

class CWriter
{
public:
  CWriter& Put(uint64_t value, unsigned int bits)
  {
    while (bits-- > 0)
    {
      if (m_bits++ % 8 == 0)
        m_data.push_back(0);
      m_data.back() |= static_cast<uint8_t>((value >> bits & 1) << (7 - (m_bits - 1) % 8));
    }
    return *this;
  }
  Bytes Data(size_t size = 64) const
  {
    Bytes data{m_data};
    data.resize(std::max(size, data.size()));
    return data;
  }

private:
  Bytes m_data;
  size_t m_bits{0};
};

//! E-AC-3 as far as what comes before mixmdate
CWriter Eac3(unsigned int mode, bool lfe = false)
{
  CWriter w;
  w.Put(0x0B77, 16).Put(0, 2).Put(0, 3).Put(383, 11).Put(0, 2).Put(3, 2);
  w.Put(mode, 3).Put(lfe, 1).Put(16, 5).Put(27, 5).Put(1, 1).Put(0xAA, 8);
  return w;
}

float Db(float db)
{
  return static_cast<float>(std::pow(10.0, static_cast<double>(db) / 20.0));
}

const std::vector<AEChannel> STEREO{AE_CH_FL, AE_CH_FR};
const std::vector<AEChannel> FIVE_ONE{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR};
const std::vector<AEChannel> FIVE_ONE_BACK{AE_CH_FL,  AE_CH_FR, AE_CH_FC,
                                           AE_CH_LFE, AE_CH_BL, AE_CH_BR};
const std::vector<AEChannel> SEVEN_ONE{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE,
                                       AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR};

std::vector<double> Tone(size_t frames, double level, size_t from = 0)
{
  std::vector<double> samples(frames);
  for (size_t n = 0; n < frames; ++n)
    samples[n] =
        level * std::sin(2 * std::numbers::pi * 1000 * static_cast<double>(n + from) / 48000);
  return samples;
}

double Peak(const std::vector<double>& samples)
{
  double peak{0};
  for (const double sample : samples)
    peak = std::max(peak, std::abs(sample));
  return peak;
}

//! One packet of 192 bytes
Bytes Packet(uint16_t pid, bool begins, const Bytes& payload, uint32_t arrival)
{
  Bytes b{static_cast<uint8_t>(arrival >> 24),
          static_cast<uint8_t>(arrival >> 16),
          static_cast<uint8_t>(arrival >> 8),
          static_cast<uint8_t>(arrival),
          0x47,
          static_cast<uint8_t>((begins ? 0x40 : 0) | pid >> 8),
          static_cast<uint8_t>(pid)};
  if (payload.size() == 184)
    b.push_back(0x10);
  else
  {
    b.push_back(0x30);
    b.push_back(static_cast<uint8_t>(183 - payload.size()));
    if (payload.size() < 183)
    {
      b.push_back(0);
      b.resize(b.size() + 182 - payload.size(), 0xFF);
    }
  }
  b.insert(b.end(), payload.begin(), payload.end());
  EXPECT_EQ(b.size(), 192u);
  return b;
}

//! A picture of a stream as a disc has it
void Give(CTail& tail, uint16_t pid, const Bytes& data, int64_t pts, uint32_t& arrival, bool length)
{
  Bytes pes{0,
            0,
            1,
            0xE0,
            0,
            0,
            0x84,
            0x80,
            5,
            static_cast<uint8_t>(0x21 | (pts >> 29 & 0xE)),
            static_cast<uint8_t>(pts >> 22),
            static_cast<uint8_t>(pts >> 14 | 1),
            static_cast<uint8_t>(pts >> 7),
            static_cast<uint8_t>(pts << 1 | 1)};
  if (length)
  {
    pes[4] = static_cast<uint8_t>((data.size() + 8) >> 8);
    pes[5] = static_cast<uint8_t>(data.size() + 8);
  }
  pes.insert(pes.end(), data.begin(), data.end());
  for (size_t at = 0; at < pes.size(); at += 184, arrival += 1000)
  {
    const size_t size{std::min<size_t>(184, pes.size() - at)};
    const auto from{pes.begin() + static_cast<std::ptrdiff_t>(at)};
    // (a read may end inside a packet)
    const Bytes packet{
        Packet(pid, at == 0, {from, from + static_cast<std::ptrdiff_t>(size)}, arrival)};
    const std::span<const uint8_t> bytes{packet};
    tail.Read(bytes.first(5));
    tail.Read(bytes.subspan(5, 80));
    tail.Read(bytes.subspan(85));
  }
}

Bytes Picture(uint8_t value, size_t size)
{
  Bytes b(size, value);
  b[0] = b[1] = 0;
  b[2] = 1;
  return b;
}
} // unnamed namespace

// ------------------------------------------------------------------------------------- the levels

TEST(TestDiscPipLevels, Eac3WithNothingOfTheMix)
{
  const auto levels{ReadEac3(Eac3(2).Put(0, 1).Data())};
  ASSERT_TRUE(levels);
  EXPECT_EQ(*levels, Levels{});
  EXPECT_FALSE(ReadEac3(Bytes(64)));
  EXPECT_FALSE(ReadEac3(Bytes{0x0B, 0x77}));
  // AC-3, whose bsid is 8 (the stream of the film)
  Bytes ac3{Eac3(2).Put(0, 1).Data()};
  ac3[5] = 0x40;
  EXPECT_FALSE(ReadEac3(ac3));
}

TEST(TestDiscPipLevels, Eac3ScalesOfBoth)
{
  // stereo: the commentary at -6 dB, the film at -12 dB
  auto levels{
      ReadEac3(Eac3(2).Put(1, 1).Put(1, 1).Put(45, 6).Put(1, 1).Put(39, 6).Put(0, 2).Data())};
  ASSERT_TRUE(levels);
  for (const std::vector<AEChannel>& film : {STEREO, FIVE_ONE, SEVEN_ONE})
  {
    const std::vector<Gains> gains{Route(*levels, film, 2)};
    ASSERT_EQ(gains.size(), film.size());
    for (size_t c = 0; c < film.size(); ++c)
    {
      EXPECT_NEAR(gains[c].film, Db(-12), 1e-5f);
      EXPECT_NEAR(gains[c].commentary[0], film[c] == AE_CH_FL ? Db(-6) : 0.0f, 1e-5f);
      EXPECT_NEAR(gains[c].commentary[1], film[c] == AE_CH_FR ? Db(-6) : 0.0f, 1e-5f);
    }
  }
  // 5.1, with the levels of a downmix and of the LFE before them; 0 is silence, 63 is 12 dB
  levels = ReadEac3(Eac3(7, true)
                        .Put(1, 1)
                        .Put(1, 2)
                        .Put(9, 6)
                        .Put(9, 6)
                        .Put(1, 1)
                        .Put(5, 5)
                        .Put(1, 1)
                        .Put(63, 6)
                        .Put(1, 1)
                        .Put(0, 6)
                        .Put(0, 2)
                        .Data());
  ASSERT_TRUE(levels);
  EXPECT_NEAR(levels->commentary, Db(12), 1e-4f);
  EXPECT_EQ(Route(*levels, FIVE_ONE, 2)[0].film, 0.0f);
}

TEST(TestDiscPipLevels, Eac3OneForEachChannelOfTheFilm)
{
  // mono: the film at -2 dB, and of it: left -1 dB more, centre silent, LFE -28 dB more; the
  // commentary 90 degrees to the right
  CWriter w{Eac3(1)};
  w.Put(1, 1).Put(0, 1).Put(1, 1).Put(49, 6).Put(3, 2).Put(2, 5);
  // 32 bits: mixdata2e, premix (1+1+3), then the channels: L, C, R, Ls, Rs, LFE
  w.Put(1, 1).Put(0, 5).Put(1, 1).Put(0, 4).Put(1, 1).Put(15, 4).Put(0, 1).Put(0, 1).Put(0, 1);
  w.Put(1, 1).Put(14, 4).Put(0, 8);
  w.Put(1, 1).Put(60, 8).Put(0, 6);
  const auto levels{ReadEac3(w.Data())};
  ASSERT_TRUE(levels);
  const std::vector<Gains> gains{Route(*levels, FIVE_ONE, 1)};
  EXPECT_NEAR(gains[0].film, Db(-3), 1e-5f);
  EXPECT_NEAR(gains[1].film, Db(-2), 1e-5f);
  EXPECT_EQ(gains[2].film, 0.0f);
  EXPECT_NEAR(gains[3].film, Db(-30), 1e-5f);
  EXPECT_NEAR(gains[4].film, Db(-2), 1e-5f);
  EXPECT_EQ(levels->commentary, 1.0f);
  EXPECT_EQ(levels->angle, 90.0f);
}

TEST(TestDiscPipLevels, WhatIsCut)
{
  const Bytes whole{
      Eac3(2).Put(1, 1).Put(1, 1).Put(45, 6).Put(1, 1).Put(39, 6).Put(3, 2).Put(31, 5).Data()};
  for (size_t n = 0; n < whole.size(); ++n)
  {
    // (with the address sanitizer: nothing is read out of the bytes)
    const Bytes part(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n));
    if (n < 9)
    {
      EXPECT_FALSE(ReadEac3(part));
    }
    ReadEac3(part);
    ReadDts(part);
  }
}

namespace
{
//! An extension substream of one asset, as far as what comes before bMixMetadataPresent
CWriter Dts(unsigned int channels, const std::vector<uint32_t>& outputs, bool range = false)
{
  CWriter w;
  w.Put(0x64582025, 32).Put(0, 8).Put(0, 2).Put(0, 1).Put(20, 8).Put(500, 16).Put(1, 1);
  w.Put(0, 2).Put(0, 3).Put(0, 1).Put(0, 3).Put(0, 3).Put(0, 1);
  w.Put(1, 1).Put(0, 2).Put(3, 2).Put(outputs.size() - 1, 2); // masks of 16 bits
  for (const uint32_t mask : outputs)
    w.Put(mask, 16);
  w.Put(500, 16);
  w.Put(9, 9).Put(0, 3).Put(0, 1).Put(1, 1).Put(0x656E67, 24).Put(0, 1).Put(23, 5).Put(13, 4);
  w.Put(channels - 1, 8).Put(1, 1); // each channel a speaker
  if (channels > 2)
    w.Put(1, 1); // with a mix of two within
  if (channels > 6)
    w.Put(1, 1);
  w.Put(1, 1).Put(0, 2).Put(channels == 1 ? 1 : channels == 2 ? 2 : 15, 4);
  // a set of others for two speakers: the first of one of the channels, the second of none
  w.Put(1, 3).Put(2, 4).Put(channels - 1, 5).Put(1, channels).Put(7, 5).Put(0, channels);
  w.Put(range, 1);
  if (range)
    w.Put(127, 8);
  w.Put(1, 1).Put(20, 5); // the level of the dialogue
  if (range && channels > 2)
    w.Put(127, 8);
  return w;
}

constexpr uint32_t MASK_5_1{0x000F}; // C, L R, Ls Rs, LFE
constexpr uint32_t MASK_7_1{0x004F}; // ... and Lsr Rsr
} // namespace

TEST(TestDiscPipLevels, DtsScales)
{
  // table D.11 by C.6: what the first and the last code of each of its three regions are
  for (const auto& [code, db] : {std::pair{1, -60.0f},
                                 {2, -58.0f},
                                 {16, -30.0f},
                                 {17, -29.0f},
                                 {31, -15.0f},
                                 {32, -14.5f},
                                 {33, -14.0f},
                                 {61, 0.0f},
                                 {62, 0.0f},
                                 {63, 0.0f}})
    EXPECT_NEAR(DETAIL::MixScale(static_cast<uint32_t>(code)), Db(db), 1e-5f) << code;
  EXPECT_EQ(DETAIL::MixScale(0), 0.0f);
}

TEST(TestDiscPipLevels, DtsLevelsOfAFilm)
{
  // one scale for the film of 5.1, and the commentary of two channels to its left and right
  CWriter w{Dts(2, {MASK_5_1})};
  w.Put(1, 1).Put(1, 1).Put(18, 6).Put(1, 2).Put(0, 3); // -6 dB once mixed
  w.Put(0, 1).Put(37, 6); // the film at -12 dB
  w.Put(0b000010, 6).Put(55, 6); // the left one to L at -3 dB
  w.Put(0b000101, 6).Put(49, 6).Put(61, 6); // the right one to C at -6 dB and to R
  const auto levels{ReadDts(w.Data())};
  ASSERT_TRUE(levels);
  std::vector<Gains> gains{Route(*levels, FIVE_ONE, 2)};
  for (const Gains& gain : gains)
    EXPECT_NEAR(gain.film, Db(-18), 1e-5f);
  EXPECT_NEAR(gains[0].commentary[0], Db(-9), 1e-5f);
  EXPECT_NEAR(gains[2].commentary[1], Db(-12), 1e-5f);
  EXPECT_NEAR(gains[1].commentary[1], Db(-6), 1e-5f);
  EXPECT_EQ(gains[1].commentary[0] + gains[2].commentary[0] + gains[0].commentary[1], 0.0f);
  // two channels: what goes to the centre is in both, with the same power
  gains = Route(*levels, STEREO, 2);
  EXPECT_NEAR(gains[0].commentary[1], Db(-12) * std::numbers::sqrt2_v<float> / 2, 1e-5f);
  EXPECT_NEAR(gains[1].commentary[1], Db(-6) + Db(-12) * std::numbers::sqrt2_v<float> / 2, 1e-5f);
  // the sound has one channel and the numbers are for two: at the centre
  EXPECT_EQ(Route(*levels, FIVE_ONE, 1)[2].commentary[0], Db(-6));
}

TEST(TestDiscPipLevels, DtsOrderOfTheSpeakers)
{
  // C, L, R, Ls, Rs, LFE, Lsr, Rsr, each with its own; and one channel, to Rsr
  CWriter w{Dts(1, {MASK_7_1}, true)};
  w.Put(1, 1).Put(0, 1).Put(30, 6).Put(3, 2).Put(127 - 24, 8); // -6 dB of the range, for both
  w.Put(1, 1);
  for (const int code : {61, 59, 57, 55, 53, 51, 49, 47})
    w.Put(static_cast<uint64_t>(code), 6);
  w.Put(0b10000000, 8).Put(61, 6);
  const auto levels{ReadDts(w.Data())};
  ASSERT_TRUE(levels);
  const std::vector<Gains> gains{Route(*levels, SEVEN_ONE, 1)};
  const std::vector<float> film{-1, -2, 0, -5, -6, -7, -3, -4}; // FL FR FC LFE BL BR SL SR
  for (size_t c = 0; c < 8; ++c)
  {
    EXPECT_NEAR(gains[c].film, Db(film[c] - 6), 1e-5f) << c;
    EXPECT_NEAR(gains[c].commentary[0], c == 5 ? Db(-6) : 0.0f, 1e-5f) << c;
  }
  // a film of 5.1 has them all at its sides
  for (const std::vector<AEChannel>& channels : {FIVE_ONE, FIVE_ONE_BACK})
  {
    const std::vector<Gains> five{Route(*levels, channels, 1)};
    EXPECT_NEAR(five[4].film, Db(-3 - 6), 1e-5f);
    EXPECT_NEAR(five[5].film, Db(-4 - 6), 1e-5f);
    EXPECT_NEAR(five[5].commentary[0], Db(-6), 1e-5f);
  }
}

TEST(TestDiscPipLevels, DtsSetForTheFilm)
{
  // the film at -20 dB for 2.0, at -10 dB for 5.1 and at -5 dB for 7.1; the one channel at the
  // centre, or in both of two
  CWriter w{Dts(1, {0x0002, MASK_5_1, MASK_7_1})};
  w.Put(1, 1).Put(0, 1).Put(30, 6).Put(2, 2).Put(7, 3).Put(0, 1);
  w.Put(26, 6).Put(41, 6).Put(51, 6);
  w.Put(0b11, 2).Put(55, 6).Put(55, 6).Put(1, 6).Put(61, 6).Put(1, 8).Put(61, 6);
  const auto levels{ReadDts(w.Data())};
  ASSERT_TRUE(levels);
  ASSERT_EQ(levels->sets.size(), 3u);
  EXPECT_NEAR(Route(*levels, STEREO, 1)[0].film, Db(-20), 1e-5f);
  EXPECT_NEAR(Route(*levels, STEREO, 1)[1].commentary[0], Db(-3), 1e-5f);
  EXPECT_NEAR(Route(*levels, FIVE_ONE, 1)[0].film, Db(-10), 1e-5f);
  EXPECT_NEAR(Route(*levels, FIVE_ONE_BACK, 1)[5].film, Db(-10), 1e-5f);
  EXPECT_NEAR(Route(*levels, SEVEN_ONE, 1)[0].film, Db(-5), 1e-5f);
  EXPECT_NEAR(Route(*levels, SEVEN_ONE, 1)[2].commentary[0], 1.0f, 1e-5f);
}

TEST(TestDiscPipLevels, DtsOfMoreChannels)
{
  // six channels, which are heard as two: the film has its levels, and they go where two go
  CWriter w{Dts(6, {MASK_5_1, MASK_7_1}, true)};
  w.Put(1, 1).Put(0, 1).Put(30, 6).Put(2, 2).Put(7, 3).Put(1, 1);
  for (int n = 0; n < 6 + 8; ++n)
    w.Put(n < 6 ? 49 : 41, 6);
  const Bytes data{w.Data(0)};
  const auto levels{ReadDts(data)};
  ASSERT_TRUE(levels);
  std::vector<Gains> gains{Route(*levels, SEVEN_ONE, 2)};
  EXPECT_NEAR(gains[0].film, Db(-10), 1e-5f);
  EXPECT_EQ(gains[0].commentary[0], 1.0f);
  EXPECT_EQ(gains[1].commentary[1], 1.0f);
  EXPECT_EQ(gains[0].commentary[1] + gains[2].commentary[0], 0.0f);
  EXPECT_NEAR(Route(*levels, FIVE_ONE, 2)[5].film, Db(-6), 1e-5f);
  // cut within the last levels: none of it is taken
  EXPECT_FALSE(ReadDts(std::span(data).first(data.size() - 2)));
}

TEST(TestDiscPipLevels, DtsShortForm)
{
  // each channel to its own speaker, with a scale for the film or for the commentary
  for (const bool ofFilm : {true, false})
  {
    CWriter w{Dts(2, {MASK_5_1})};
    w.Put(0, 1);
    w.Put(2, 2).Put(400, 14).Put(1, 1).Put(1, 2); // DTS Express, of 401 bytes
    w.Put(1, 1).Put(1, 1);
    for (const int code : {41, 49, 51, 41, 41, 41})
      w.Put(static_cast<uint64_t>(code), 6);
    w.Put(ofFilm, 1);
    const auto levels{ReadDts(w.Data())};
    ASSERT_TRUE(levels);
    const std::vector<Gains> gains{Route(*levels, FIVE_ONE, 2)};
    EXPECT_NEAR(gains[0].film, ofFilm ? Db(-6) : 1.0f, 1e-5f);
    EXPECT_NEAR(gains[2].film, ofFilm ? Db(-10) : 1.0f, 1e-5f);
    EXPECT_NEAR(gains[0].commentary[0], ofFilm ? 1.0f : Db(-6), 1e-5f);
    EXPECT_NEAR(gains[1].commentary[1], ofFilm ? 1.0f : Db(-5), 1e-5f);
    EXPECT_EQ(gains[2].commentary[0], 0.0f);
  }
  // nothing of the mix: what was said before holds
  CWriter w{Dts(2, {MASK_5_1})};
  w.Put(0, 1).Put(2, 2).Put(400, 14).Put(0, 1).Put(0, 1);
  EXPECT_FALSE(ReadDts(w.Data()));
  // one channel, with numbers for a film of two alone: in both
  CWriter one{Dts(1, {0x0002})};
  one.Put(0, 1).Put(2, 2).Put(400, 14).Put(0, 1).Put(1, 1).Put(0, 1).Put(49, 6).Put(0, 1);
  const auto levels{ReadDts(one.Data())};
  ASSERT_TRUE(levels);
  EXPECT_NEAR(Route(*levels, STEREO, 1)[1].commentary[0], Db(-3.0103f), 1e-5f);
  EXPECT_NEAR(Route(*levels, FIVE_ONE, 1)[2].commentary[0], 1.0f, 1e-5f);
}

// --------------------------------------------------------------------- where a commentary is heard

TEST(TestDiscPipRoute, OneChannelAroundTheListener)
{
  // tables E.2.13, E.2.14 and E.2.15 of ETSI TS 102 366, for each index of 1.5 degrees
  const auto part{[](int from, int index, int size)
                  {
                    return std::numbers::pi_v<float> / 2 * static_cast<float>(index - from) /
                           static_cast<float>(size);
                  }};
  for (int index = 0; index < 240; ++index)
  {
    Levels levels;
    levels.angle = static_cast<float>(index) * 1.5f;
    float left{0}, right{0};
    if (index < 20 || index >= 220)
    {
      left = std::cos(part(index < 20 ? -20 : 220, index, 40));
      right = std::sin(part(index < 20 ? -20 : 220, index, 40));
    }
    else if (index < 100)
      right = 1;
    else if (index < 140)
    {
      left = std::sin(part(100, index, 40));
      right = std::cos(part(100, index, 40));
    }
    else
      left = 1;
    const std::vector<Gains> two{Route(levels, STEREO, 1)};
    EXPECT_NEAR(two[0].commentary[0], left, 1e-5f) << index;
    EXPECT_NEAR(two[1].commentary[0], right, 1e-5f) << index;

    float centre{0}, leftBack{0}, rightBack{0};
    left = right = 0;
    if (index < 20)
    {
      centre = std::cos(part(0, index, 20));
      right = std::sin(part(0, index, 20));
    }
    else if (index < 73)
    {
      right = std::cos(part(20, index, 53));
      rightBack = std::sin(part(20, index, 53));
    }
    else if (index < 167)
    {
      rightBack = std::cos(part(73, index, 94));
      leftBack = std::sin(part(73, index, 94));
    }
    else if (index < 220)
    {
      leftBack = std::cos(part(167, index, 53));
      left = std::sin(part(167, index, 53));
    }
    else
    {
      left = std::cos(part(220, index, 20));
      centre = std::sin(part(220, index, 20));
    }
    for (const std::vector<AEChannel>& film : {FIVE_ONE, FIVE_ONE_BACK})
    {
      const std::vector<Gains> six{Route(levels, film, 1)};
      EXPECT_NEAR(six[0].commentary[0], left, 1e-5f) << index;
      EXPECT_NEAR(six[1].commentary[0], right, 1e-5f) << index;
      EXPECT_NEAR(six[2].commentary[0], centre, 1e-5f) << index;
      EXPECT_EQ(six[3].commentary[0], 0.0f);
      EXPECT_NEAR(six[4].commentary[0], leftBack, 1e-5f) << index;
      EXPECT_NEAR(six[5].commentary[0], rightBack, 1e-5f) << index;
    }
  }
}

TEST(TestDiscPipRoute, FilmsOfOtherSpeakers)
{
  const Levels levels;
  // one channel in one, two channels in one
  EXPECT_EQ(Route(levels, std::vector{AE_CH_FC}, 1)[0].commentary[0], 1.0f);
  const Gains both{Route(levels, std::vector{AE_CH_FC}, 2)[0]};
  EXPECT_NEAR(both.commentary[0], Db(-3.0103f), 1e-5f);
  EXPECT_NEAR(both.commentary[1], Db(-3.0103f), 1e-5f);
  // 7.1: at the right surround of 5.1 it is in one speaker
  Levels right;
  right.angle = 109.5f;
  EXPECT_NEAR(Route(right, SEVEN_ONE, 1)[7].commentary[0], 1.0f, 1e-6f);
  // nothing that Kodi knows the place of
  EXPECT_EQ(Route(levels, std::vector{AE_CH_UNKNOWN1}, 1)[0].commentary[0], 1.0f);
  EXPECT_TRUE(Route(levels, std::vector<AEChannel>{}, 2).empty());
}

// -------------------------------------------------------------------------------------- the mixer

namespace
{
constexpr size_t FRAME{1536};
} // namespace

TEST(TestDiscPipMixer, EachWhereItIs)
{
  CMixer mixer;
  mixer.Jump();
  const std::vector<Gains> gains{{0.5f, {0.5f, 0.0f}}, {0.5f, {0.0f, 0.5f}}, {0.25f, {0.1f, 0.1f}}};
  std::vector<std::vector<double>> film(3, std::vector<double>(FRAME, 0.4));
  std::vector<float> two(FRAME * 2);
  for (size_t n = 0; n < FRAME; ++n)
  {
    two[2 * n] = 0.2f;
    two[2 * n + 1] = -0.3f;
  }
  mixer.Run(film, gains, FRAME, two, 2, 48000);
  for (const size_t n : {size_t{0}, FRAME - 1})
  {
    EXPECT_NEAR(film[0][n], 0.2 + 0.1, 1e-6);
    EXPECT_NEAR(film[1][n], 0.2 - 0.15, 1e-6);
    EXPECT_NEAR(film[2][n], 0.1 - 0.01, 1e-6);
  }
}

TEST(TestDiscPipMixer, LevelsMoveLittleByLittle)
{
  CMixer mixer;
  const std::vector<Gains> low(2, Gains{0.1f, {0.0f, 0.0f}});
  const std::vector<float> silence(FRAME * 2);
  EXPECT_TRUE(mixer.Idle());
  double before{0.8};
  double most{0};
  size_t samples{0};
  bool there{false};
  for (int frame = 0; frame < 10; ++frame)
  {
    std::vector<std::vector<double>> film(2, std::vector<double>(FRAME, 0.8));
    // the commentary begins, and ends after five of them
    const bool on{frame < 5};
    mixer.Run(film, on ? low : std::vector<Gains>(2), FRAME,
              on ? std::span<const float>(silence) : std::span<const float>(), 2, 48000);
    for (const double sample : film[0])
    {
      most = std::max(most, std::abs(sample - before));
      before = sample;
      there |= std::abs(sample - 0.08) < 1e-6;
      samples += !there;
    }
  }
  // the whole way of 1 in 50 ms: 2400 samples
  EXPECT_NEAR(static_cast<double>(samples), 2160, 3);
  EXPECT_LT(most, 0.8 / 2400 * 1.01);
  EXPECT_NEAR(before, 0.8, 1e-12);
  EXPECT_TRUE(mixer.Idle());
}

TEST(TestDiscPipMixer, ThePlaceMovesLittleByLittle)
{
  // from the centre to the right surround, and from one channel to two
  CMixer mixer;
  Levels levels;
  const std::vector<float> voice(FRAME * 2, 0.5f);
  std::vector<double> centre, right;
  for (int frame = 0; frame < 6; ++frame)
  {
    levels.angle = frame < 3 ? 0.0f : 109.5f;
    std::vector<std::vector<double>> film(6, std::vector<double>(FRAME));
    mixer.Run(film, Route(levels, FIVE_ONE, 1), FRAME, std::span(voice).first(FRAME), 1, 48000);
    centre.insert(centre.end(), film[2].begin(), film[2].end());
    right.insert(right.end(), film[5].begin(), film[5].end());
  }
  // (one that begins does so at its level)
  EXPECT_NEAR(centre.front(), 0.5, 1e-6);
  EXPECT_NEAR(right.back(), 0.5, 1e-6);
  EXPECT_NEAR(centre.back(), 0.0, 1e-6);
  for (size_t n = 1; n < centre.size(); ++n)
  {
    ASSERT_LT(std::abs(centre[n] - centre[n - 1]), 0.5 / 2400 * 1.01) << n;
    ASSERT_LT(std::abs(right[n] - right[n - 1]), 0.5 / 2400 * 1.01) << n;
  }
  EXPECT_FALSE(mixer.Silent());
  std::vector<std::vector<double>> film(6, std::vector<double>(FRAME));
  mixer.Run(film, Route(levels, FIVE_ONE, 2), FRAME, voice, 2, 48000);
  EXPECT_NEAR(film[0][0], 0.5, 1e-6);
  EXPECT_NEAR(film[5][0], 0.0, 1e-6);
  // it goes away
  for (int frame = 0; frame < 2; ++frame)
  {
    film.assign(6, std::vector<double>(FRAME));
    mixer.Run(film, std::vector<Gains>(6), FRAME, voice, 2, 48000);
  }
  EXPECT_TRUE(mixer.Silent());
  // the film has other channels: at once
  film.assign(2, std::vector<double>(FRAME, 0.4));
  mixer.Run(film, std::vector<Gains>(2, Gains{0.5f, {}}), FRAME, voice, 2, 48000);
  EXPECT_NEAR(film[0][0], 0.2, 1e-6);
}

TEST(TestDiscPipMixer, NothingIsCut)
{
  CMixer mixer;
  mixer.Jump();
  double step{0};
  double before{0};
  double last{0};
  for (size_t frame = 0; frame < 40; ++frame)
  {
    // a tone of 0.9 with one of 0.9 over it from the frame 5 to the 9
    std::vector<std::vector<double>> film(1, Tone(FRAME, 0.9, frame * FRAME));
    std::vector<float> loud(FRAME);
    const bool on{frame >= 5 && frame < 10};
    const std::vector<double> tone{Tone(FRAME, 0.9, frame * FRAME)};
    std::ranges::transform(tone, loud.begin(),
                           [&](double v) { return on ? static_cast<float>(v) : 0.0f; });
    const std::vector<double> alone{film[0]};
    mixer.Run(film, std::vector{Gains{1.0f, {1.0f, 0.0f}}}, FRAME, loud, 1, 48000);
    EXPECT_LE(Peak(film[0]), 1.0 + 1e-6);
    if (frame < 4)
    {
      EXPECT_EQ(film[0], alone);
    }
    for (const double sample : film[0])
    {
      step = std::max(step, std::abs(sample - before));
      before = sample;
    }
    last = Peak(film[0]);
  }
  EXPECT_GT(mixer.Limited(), 0u);
  // a sample is never further from the one before than those of the two tones together are
  EXPECT_LT(step, 1.8 * 2 * std::numbers::pi * 1000 / 48000);
  // ... and the film is back at its level
  EXPECT_NEAR(last, 0.9, 1e-6);
}

TEST(TestDiscPipMixer, AFrameThatBeginsLoudHasNoStep)
{
  // it goes up from 4 samples before the frame, where nothing said that it would go beyond the
  // scale
  for (const size_t size : {FRAME, size_t{40}})
  {
    CMixer mixer;
    std::vector<double> out;
    for (size_t frame = 0; frame < 3; ++frame)
    {
      std::vector<std::vector<double>> film(1, std::vector<double>(size));
      for (size_t n = 0; n < size; ++n)
      {
        if (const size_t at{frame * size + n}; at + 4 >= size)
          film[0][n] =
              1.8 * std::sin(2 * std::numbers::pi * static_cast<double>(at + 4 - size) / 48);
      }
      mixer.Run(film, std::vector<Gains>(1), size, {}, 1, 48000);
      EXPECT_LE(Peak(film[0]), 1.0 + 1e-6);
      out.insert(out.end(), film[0].begin(), film[0].end());
    }
    for (size_t n = size - 4; n < size + 8; ++n)
      EXPECT_GE(out[n + 1], out[n] - 1e-6) << n;
    EXPECT_GT(mixer.Limited(), 0u);
  }
}

// ------------------------------------------------------------------- the last pictures of a window

TEST(TestBlurayPipTail, ThoseAfterTheLastOne)
{
  // the last one says its length; or it does not, and its last packet is filled up; or that has
  // just the bytes that a packet takes
  enum class End
  {
    LENGTH,
    FILLED,
    EXACT
  };
  for (const End end : {End::LENGTH, End::FILLED, End::EXACT})
  {
    const bool length{end == End::LENGTH};
    CTail tail;
    uint32_t arrival{0};
    std::vector<Bytes> pictures;
    for (int n = 0; n < 12; ++n)
    {
      const size_t size{300 + 100 * static_cast<size_t>(n)};
      pictures.push_back(
          Picture(static_cast<uint8_t>(n + 1), end == End::EXACT && n == 11 ? 184 * 5 - 14 : size));
      Give(tail, 0x1B00, pictures.back(), 90000 + 3754 * n, arrival, length);
      Give(tail, 0x1B01, Picture(0xEE, 500), 1, arrival, length);
      Give(tail, 0x1011, Picture(0xDD, 500), 1, arrival, length);
    }
    CTail::Picture before;
    auto after{tail.After(0x1B00, pictures[9], before)};
    // what may have more to come is whole once there is nothing for a while
    ASSERT_EQ(after.size(), end == End::EXACT ? 1u : 2u);
    EXPECT_EQ(before.pts, 90000 + 3754 * 9);
    EXPECT_EQ(after[0].data, pictures[10]);
    EXPECT_EQ(after[0].pts, 90000 + 3754 * 10);
    arrival += 2700000;
    Give(tail, 0x1011, Picture(0xDD, 500), 1, arrival, length);
    after = tail.After(0x1B00, pictures[9], before);
    ASSERT_EQ(after.size(), 2u);
    EXPECT_EQ(after[1].data, pictures[11]);

    // the two fields of a picture in one packet of the demuxer
    Bytes both{pictures[8]};
    both.insert(both.end(), pictures[9].begin(), pictures[9].end());
    EXPECT_EQ(tail.After(0x1B00, both, before).size(), 2u);
    EXPECT_EQ(before.pts, 90000 + 3754 * 8);

    EXPECT_TRUE(tail.After(0x1B00, pictures[11], before).empty());
    EXPECT_TRUE(tail.After(0x1B00, pictures[1], before).empty()); // too long ago
    EXPECT_TRUE(tail.After(0x1B02, pictures[9], before).empty());
    EXPECT_TRUE(tail.After(0x1B00, Bytes{}, before).empty());
    tail.Clear();
    EXPECT_TRUE(tail.After(0x1B00, pictures[9], before).empty());
  }
}

TEST(TestBlurayPipTail, WhatIsNoStream)
{
  CTail tail;
  tail.Read(Bytes(6144, 0x47));
  tail.Read(Bytes(6144, 0xFF));
  tail.Read(Bytes(100, 0x47));
  tail.Clear();
  Bytes packet{Packet(0x1B00, true, Bytes(184, 0x01), 0)};
  tail.Read(packet);
  packet[7] = 0x30; // a field of adaptation longer than the packet
  packet[8] = 0xFF;
  tail.Read(packet);
  CTail::Picture before;
  EXPECT_TRUE(tail.After(0x1B00, Bytes(184, 0x01), before).empty());
}

// ------------------------------------------------------------------------- a machine that is slow

namespace
{
namespace
{
constexpr double SECOND{DVD_TIME_BASE};
}

TEST(TestDiscPipClock, FromWhereItIsTurnedOn)
{
  COwnClock clock;
  clock.Start();
  // nothing to show yet, or the film waits: it does neither begin nor go on
  EXPECT_TRUE(clock.Look(100 * SECOND, true, false));
  EXPECT_TRUE(clock.Look(100.1 * SECOND, false, true));
  EXPECT_FALSE(clock.Goes());
  EXPECT_TRUE(clock.Look(100.2 * SECOND, true, true));
  ASSERT_TRUE(clock.Goes());
  EXPECT_DOUBLE_EQ(clock.Player(0.0), 100.2 * SECOND + COwnClock::LEAD);
  EXPECT_DOUBLE_EQ(clock.Path(), 0.0);
  EXPECT_TRUE(clock.Look(100.3 * SECOND, true, true));
  EXPECT_DOUBLE_EQ(clock.Path(), 0.0); // its beginning is still to come
  EXPECT_TRUE(clock.Look(101.2 * SECOND, true, true));
  EXPECT_NEAR(clock.Path(), SECOND - COwnClock::LEAD, 1.0);
  // the player's clock is corrected by a little: this one does not go back
  EXPECT_TRUE(clock.Look(101.1 * SECOND, true, true));
  EXPECT_NEAR(clock.Path(), SECOND - COwnClock::LEAD, 1.0);
  EXPECT_TRUE(clock.Look(101.2 * SECOND, true, true));
  // the clock of the player stands with the film: so does this one, and what was given stays good
  EXPECT_TRUE(clock.Look(101.2 * SECOND, false, true));
  EXPECT_TRUE(clock.Goes());
  EXPECT_NEAR(clock.Path(), SECOND - COwnClock::LEAD, 1.0);
}

TEST(TestDiscPipClock, WhereThePlayerGoesElsewhere)
{
  for (const double to : {99.0, 500.0})
  {
    COwnClock clock;
    clock.Start();
    clock.Look(100 * SECOND, true, true);
    for (int n = 1; n <= 50; ++n)
      EXPECT_TRUE(clock.Look((100 + n * 0.1) * SECOND, true, true));
    const double path{clock.Path()};
    EXPECT_NEAR(path, 5 * SECOND - COwnClock::LEAD, 1.0);
    EXPECT_FALSE(clock.Look(to * SECOND, true, true));
    EXPECT_FALSE(clock.Goes());
    EXPECT_DOUBLE_EQ(clock.Path(), path);
    // it goes on from there
    EXPECT_TRUE(clock.Look((to + 0.1) * SECOND, true, true));
    ASSERT_TRUE(clock.Goes());
    EXPECT_NEAR(clock.Player(path), (to + 0.1) * SECOND + COwnClock::LEAD, 1.0);
    EXPECT_TRUE(clock.Look((to + 0.2) * SECOND, true, true));
    EXPECT_DOUBLE_EQ(clock.Path(), path); // (and never back)
    EXPECT_TRUE(clock.Look((to + 0.9) * SECOND, true, true));
    EXPECT_NEAR(clock.Path(), path + 0.8 * SECOND - COwnClock::LEAD, 1.0);
  }
}

TEST(TestDiscPipClock, WhereItIsHeld)
{
  COwnClock clock;
  clock.Start(7 * SECOND);
  EXPECT_DOUBLE_EQ(clock.Path(), 7 * SECOND);
  clock.Look(10 * SECOND, true, true);
  for (int n = 1; n <= 20; ++n)
    clock.Look((10 + n * 0.1) * SECOND, true, true);
  clock.Stand();
  const double path{clock.Path()};
  EXPECT_NEAR(path, 9 * SECOND - COwnClock::LEAD, 1.0);
  EXPECT_TRUE(clock.Look(400 * SECOND, false, true)); // wherever the player goes meanwhile
  EXPECT_DOUBLE_EQ(clock.Path(), path);
  EXPECT_FALSE(clock.Goes());
}

using Verdict = CCope::Verdict;

//! Seconds of film with the window over it. dropped and skipped: how many are lost each second
Verdict Play(CCope& cope,
             double& now,
             double seconds,
             CCope::Film& film,
             int dropped,
             int skipped,
             bool window = true)
{
  for (const double end{now + seconds}; now < end; now += 0.5)
  {
    film.dropped += dropped * (static_cast<int>(now * 2) % 2);
    film.skipped += skipped * (static_cast<int>(now * 2) % 2);
    for (int n = 0; window && n < 12; ++n)
      cope.Picture(now + n / 24.0, false);
    if (const Verdict verdict{cope.Look(now + 0.49, film)}; verdict != Verdict::COPES)
      return verdict;
  }
  return Verdict::COPES;
}

constexpr CCope::Film FILM{.dropped = 500, .skipped = 80, .fps = 23.976, .displayFps = 23.976};
} // namespace

TEST(TestDiscPipCope, TheWindowIsLate)
{
  CCope cope;
  double now{100};
  // all of them late while it settles: not judged
  for (; now < 105; now += 1 / 24.0)
    cope.Picture(now, true);
  EXPECT_EQ(cope.Look(now, FILM), Verdict::COPES);
  // one of three late: it copes
  for (int n = 0; n < 480; ++n, now += 1 / 24.0)
  {
    cope.Picture(now, n % 3 == 0);
    ASSERT_EQ(cope.Look(now, FILM), Verdict::COPES);
  }
  // two of three
  bool late{false};
  double began{now};
  for (int n = 0; n < 480 && !late; ++n, now += 1 / 24.0)
  {
    cope.Picture(now, n % 3 != 0);
    late = cope.Look(now, FILM) == Verdict::WINDOW_LATE;
  }
  EXPECT_TRUE(late);
  EXPECT_LT(now - began, 10.0);
}

TEST(TestDiscPipCope, TheFilmLosesPictures)
{
  for (const auto& [dropped, skipped] : {std::pair{6, 0}, {0, 6}, {3, 3}})
  {
    CCope cope;
    CCope::Film film{FILM};
    double now{0};
    // not while it settles, nor one now and then
    EXPECT_EQ(Play(cope, now, 5, film, 12 * dropped, 12 * skipped), Verdict::COPES);
    EXPECT_EQ(Play(cope, now, 60, film, dropped / 3, skipped / 3), Verdict::COPES);
    // a count that begins again has lost none
    film.dropped = film.skipped = 0;
    EXPECT_EQ(Play(cope, now, 20, film, 0, 0), Verdict::COPES);
    const double before{now};
    EXPECT_EQ(Play(cope, now, 20, film, dropped, skipped), Verdict::FILM_DROPS);
    EXPECT_LT(now - before, 10.0);
  }
}

TEST(TestDiscPipCope, WhatIsNotOfTheWindow)
{
  // there is no window yet, or not now
  CCope cope;
  CCope::Film film{FILM};
  double now{0};
  EXPECT_EQ(Play(cope, now, 30, film, 12, 12, false), Verdict::COPES);
  EXPECT_EQ(Play(cope, now, 4, film, 12, 12), Verdict::COPES);
  EXPECT_EQ(Play(cope, now, 30, film, 12, 12, false), Verdict::COPES);
  EXPECT_EQ(Play(cope, now, 4, film, 12, 12), Verdict::COPES);
  EXPECT_EQ(Play(cope, now, 10, film, 0, 0), Verdict::COPES);

  // the interface is over the video
  film.covered = true;
  EXPECT_EQ(Play(cope, now, 30, film, 12, 12), Verdict::COPES);
  film.covered = false;
  EXPECT_EQ(Play(cope, now, 30, film, 12, 12), Verdict::FILM_DROPS);

  // the film has more pictures than the display has refreshes: some are skipped always
  cope.Begin();
  film.fps = 59.94;
  EXPECT_EQ(Play(cope, now, 30, film, 0, 36), Verdict::COPES);
  EXPECT_EQ(Play(cope, now, 30, film, 12, 36), Verdict::FILM_DROPS);

  const auto fits{[](double fps, bool interlaced, double display)
                  {
                    return CCope::EveryPictureFits(
                        {.fps = fps, .interlaced = interlaced, .displayFps = display});
                  }};
  EXPECT_TRUE(fits(23.976, false, 23.976));
  EXPECT_TRUE(fits(24.0, false, 23.976));
  EXPECT_TRUE(fits(25.0, true, 50.0));
  EXPECT_FALSE(fits(25.0, true, 25.0));
  EXPECT_FALSE(fits(59.94, false, 50.0));
  EXPECT_FALSE(fits(23.976 * 1.5, false, 23.976));
  EXPECT_FALSE(fits(0.0, false, 60.0));
}

// ------------------------------------------------------------- the player of the film's sound, and
// it

namespace
{
//! CDiscPipSound, as far as the player of the film's sound sees it
struct Commentary
{
  bool leaving{false};
  bool decodesFilm{true};
  int left{2}; //!< the frames that it takes to go away
  int mixed{0};

  bool Leaving() const { return leaving; }
  bool DecodesFilm() const { return decodesFilm; }
  //! \param frame the samples of the frame, which are in the planes from here on
  bool Mix(const uint8_t*& frame, std::vector<std::vector<uint8_t>>& planes)
  {
    ++mixed;
    planes.assign(1, std::vector<uint8_t>(6144, static_cast<uint8_t>(mixed)));
    frame = planes.front().data();
    return !leaving || --left > 0;
  }
};

//! The player: whether the film passes through, and how many times its decoder is another one
struct Player
{
  CDiscPipFilm<Commentary> film;
  bool passes{true};
  int switches{0};

  void Open(auto&& between)
  {
    const bool decoded{film.Decodes()};
    between();
    film.Begin(decoded);
    passes = !decoded;
  }
  void Play(int frames = 5)
  {
    for (int n = 0; n < frames; ++n)
    {
      const uint8_t* frame{nullptr};
      if (film.Any() && film.Mix(frame) && passes == film.Decoded())
      {
        passes = !film.Decoded();
        ++switches;
      }
    }
  }
};
constexpr auto NOTHING{[] {}};
} // namespace

TEST(TestDiscPipFilm, OnAndOff)
{
  Player player;
  player.Open(NOTHING);
  player.Play();
  EXPECT_TRUE(player.passes);
  const auto sound{std::make_shared<Commentary>()};
  player.film.Set(sound);
  player.Play();
  EXPECT_FALSE(player.passes);
  EXPECT_EQ(player.switches, 1);
  sound->leaving = true;
  player.Play();
  EXPECT_TRUE(player.passes);
  EXPECT_EQ(player.switches, 2);
  EXPECT_FALSE(player.film.Any());
  EXPECT_EQ(sound->mixed, 5 + 2);
  EXPECT_EQ(sound.use_count(), 1);

  // the option is off: the film is not touched
  const auto unheard{std::make_shared<Commentary>()};
  unheard->decodesFilm = false;
  player.film.Set(unheard);
  player.Play();
  EXPECT_TRUE(player.passes);
  EXPECT_EQ(player.switches, 2);
}

TEST(TestDiscPipFilm, TheLastFrameOfACommentary)
{
  // the player of the film's sound has let go of it, and nobody else has it, when the frame that it
  // was mixed into is played
  CDiscPipFilm<Commentary> film;
  film.Set(std::make_shared<Commentary>(Commentary{.leaving = true, .left = 1}));
  const uint8_t* frame{nullptr};
  film.Mix(frame);
  EXPECT_FALSE(film.Any());
  EXPECT_EQ(std::vector<uint8_t>(frame, frame + 6144), std::vector<uint8_t>(6144, 1));

  // ... or another one is there by then
  film.Set(std::make_shared<Commentary>());
  film.Mix(frame);
  film.Set(std::make_shared<Commentary>());
  EXPECT_TRUE(film.Any());
  EXPECT_EQ(std::vector<uint8_t>(frame, frame + 6144), std::vector<uint8_t>(6144, 1));
}

TEST(TestDiscPipFilm, TheNextFilm)
{
  // the one before ended with the commentary on: the next one passes through at once, and none of
  // its frames is of the one that goes away
  Player player;
  const auto sound{std::make_shared<Commentary>()};
  player.film.Set(sound);
  player.Open(NOTHING);
  EXPECT_FALSE(player.passes);
  player.Play();
  EXPECT_EQ(player.switches, 0); // it was opened decoded
  sound->leaving = true;
  const int mixed{sound->mixed};
  player.Open(NOTHING);
  EXPECT_TRUE(player.passes);
  player.Play();
  EXPECT_TRUE(player.passes);
  EXPECT_EQ(player.switches, 0);
  EXPECT_EQ(sound->mixed, mixed);
  EXPECT_FALSE(player.film.Any());
}

TEST(TestDiscPipFilm, BetweenTheDecoderAndItsFirstPacket)
{
  // turned on
  Player player;
  const auto sound{std::make_shared<Commentary>()};
  player.Open([&] { player.film.Set(sound); });
  EXPECT_TRUE(player.passes);
  player.Play();
  EXPECT_FALSE(player.passes);
  EXPECT_EQ(player.switches, 1);
  // turned off
  player.Open([&] { sound->leaving = true; });
  EXPECT_FALSE(player.passes);
  player.Play();
  EXPECT_TRUE(player.passes);
  EXPECT_EQ(player.switches, 2);
  EXPECT_FALSE(player.film.Any());
  // ... in the first film that is played
  Player first;
  const auto over{std::make_shared<Commentary>()};
  first.film.Set(over);
  first.Open([&] { over->leaving = true; });
  EXPECT_FALSE(first.passes);
  first.Play();
  EXPECT_TRUE(first.passes);
  EXPECT_EQ(first.switches, 1);
}
