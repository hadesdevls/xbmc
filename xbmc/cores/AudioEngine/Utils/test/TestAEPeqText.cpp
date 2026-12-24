/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqText.h"

#include <iterator>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;

constexpr AEChannel SPEAKERS[]{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL,
                               AE_CH_BR, AE_CH_SL, AE_CH_SR, AE_CH_BC,  AE_CH_TFL};
const std::string LEFT_FILTER = "Channel: L\nFilter 1: ON PK Fc 100 Hz Gain -3 dB Q 1\n";

void Reject(const std::string& text, Code code, size_t line)
{
  SCOPED_TRACE(text.substr(0, 200));
  const auto read = Read(text);
  const auto* failure = std::get_if<Failure>(&read);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(code, failure->code);
  EXPECT_EQ(line, failure->line);
}

Profile Accept(std::string_view text)
{
  const auto read = Read(text);
  const auto* failure = std::get_if<Failure>(&read);
  if (!failure)
    return std::get<Profile>(read);
  ADD_FAILURE() << "line " << failure->line << " of " << text.substr(0, 200);
  return {{Channel{AE_CH_NULL}}};
}

std::vector<Band> Bands(const Profile& profile, AEChannel speaker = AE_CH_FL)
{
  return profile.For(speaker).effects;
}

// The files below follow the public format of each program. They were written for this test.
constexpr std::string_view REW = "Filter Settings file\r\n"
                                 "\r\n"
                                 "Room EQ V5.31.3\r\n"
                                 "Dated: 14-Nov-2026 21:05:12\r\n"
                                 "\r\n"
                                 "Notes:Sub at 80 Hz, bar at -3 dB\r\n"
                                 "\r\n"
                                 "Equaliser: Generic\r\n"
                                 "Average L#1 + R\r\n"
                                 "Filter  1: ON  PK       Fc   41.30 Hz  Gain  -7.20 dB  Q  6.514\r\n"
                                 "Filter  2: ON  PK       Fc   138.0 Hz  Gain   2.10 dB  Q  2.000\r\n"
                                 "Filter  3: ON  None   \r\n"
                                 "Filter  4: OFF None   \r\n";

constexpr std::string_view AUTOEQ = "Preamp: -6.6 dB\n"
                                    "Filter 1: ON LSC Fc 105 Hz Gain 6.3 dB Q 0.70\n"
                                    "Filter 2: ON PK Fc 197 Hz Gain -4.0 dB Q 0.61\n"
                                    "Filter 3: ON HSC Fc 10000 Hz Gain -2.4 dB Q 0.70\n";

constexpr std::string_view PEACE = "Channel: all\n"
                                   "Preamp: -4 dB\n"
                                   "Filter 1: ON PK Fc 31 Hz Gain 4 dB Q 1.41\n"
                                   "Filter 2: OFF PK Fc 62 Hz Gain 0 dB Q 1.41\n"
                                   "Filter 3: OFF LPQ Fc 18000 Hz Q 0.707\n"
                                   "Channel: SUB\n"
                                   "Preamp: 1.5 dB\n";

TEST(TestAEPeqText, ReadsWhatTheUsualProgramsWrite)
{
  const auto rew = Bands(Accept(REW));
  ASSERT_EQ(2u, rew.size());
  EXPECT_EQ((Band{Shape::PEAK, 41.3, 6.514, -7.2, true, 10}), rew[0]);
  EXPECT_EQ((Band{Shape::PEAK, 138, 2, 2.1, true, 11}), rew[1]);

  const auto phones = Accept(AUTOEQ);
  EXPECT_EQ(-6.6, phones.For(AE_CH_FR).preDb);
  const auto bands = Bands(phones, AE_CH_FR);
  ASSERT_EQ(3u, bands.size());
  EXPECT_EQ((Band{Shape::LOW_SHELF, 105, 0.7, 6.3, true, 2}), bands[0]);
  EXPECT_EQ((Band{Shape::PEAK, 197, 0.61, -4, true, 3}), bands[1]);
  EXPECT_EQ((Band{Shape::HIGH_SHELF, 10000, 0.7, -2.4, true, 4}), bands[2]);

  const auto peace = Accept(PEACE);
  for (const auto speaker : SPEAKERS)
  {
    EXPECT_EQ(speaker == AE_CH_LFE ? -2.5 : -4, peace.For(speaker).preDb);
    ASSERT_EQ(2u, Bands(peace, speaker).size());
    EXPECT_TRUE(Bands(peace, speaker)[0].on);
    EXPECT_FALSE(Bands(peace, speaker)[1].on);
  }
}

TEST(TestAEPeqText, KeepsSectionsPerSpeakerAndTheOriginalLineNumbers)
{
  const auto profile = Accept("\xef\xbb\xbf# Two front speakers\r\n"
                              "\tChannel: L\r\n"
                              "Preamp: -10.25 dB   # left\r\n"
                              "Filter 1: ON PK Fc 100.5 Hz Gain +2.75 dB Q 0.7\r\n"
                              "Channel: FR\n"
                              "Preamp: -12 dB\n"
                              "Filter 1: OFF PK Fc 50 Hz Gain -2 dB Q 4\n"
                              "Channel: L R\n"
                              "Filter 2: ON PK Fc 100.5 Hz Gain -4 dB Q 2\n"
                              "Channel: RR\n"
                              "Filter:\tON\tPK\tFc  60 Hz Gain -1 dB Q 1\n"
                              "Channel: BC");
  EXPECT_EQ(std::vector{(Band{Shape::PEAK, 60, 1, -1, true, 11})}, Bands(profile, AE_CH_BR));
  const auto& right = profile.For(AE_CH_FR);
  EXPECT_EQ(-12, right.preDb);
  EXPECT_EQ(6u, right.preampLine);
  ASSERT_EQ(2u, right.effects.size());
  EXPECT_EQ((Band{Shape::PEAK, 50, 4, -2, false, 7}), right.effects[0]);
  EXPECT_EQ((Band{Shape::PEAK, 100.5, 2, -4, true, 9}), right.effects[1]);
  const auto& left = profile.For(AE_CH_FL);
  EXPECT_EQ(-10.25, left.preDb);
  EXPECT_EQ(3u, left.preampLine);
  ASSERT_EQ(2u, left.effects.size());
  EXPECT_EQ((Band{Shape::PEAK, 100.5, 0.7, 2.75, true, 4}), left.effects[0]);
  EXPECT_EQ(right.effects[1], left.effects[1]);
  for (const auto speaker : SPEAKERS)
  {
    const auto& channel = profile.For(speaker);
    const bool named = speaker == AE_CH_FL || speaker == AE_CH_FR || speaker == AE_CH_BR ||
                       speaker == AE_CH_BC;
    EXPECT_EQ(named, channel.named);
    if (named && speaker != AE_CH_BC)
      continue;
    // A section that is still empty leaves its speaker as it was.
    EXPECT_EQ(0, channel.preDb);
    EXPECT_EQ(0u, channel.preampLine);
    EXPECT_TRUE(channel.effects.empty());
  }
}

TEST(TestAEPeqText, AddsEachPreampAndFilterToTheSelectedSpeakersOnly)
{
  const auto profile = Accept("Preamp: +0.75 dB\n"
                              "Channel: RC SL\n"
                              "Preamp: -2 dB\n"
                              "Filter 1: ON PEQ Fc 100 Hz Gain 2 dB Q 1\n"
                              "Channel: ALL\n"
                              "Preamp: -10 dB\n"
                              "Filter 1: ON Modal Fc 120 Hz Gain 2 dB Q 2\n"
                              "Channel: C SUB\nPreamp: -1 dB\n"
                              "Channel: RL RR\nPreamp: -3 dB\n");
  constexpr double preamps[]{-9.25,  -9.25,  -10.25, -10.25, -12.25,
                             -12.25, -11.25, -9.25,  -11.25, -9.25};
  for (size_t i = 0; i < std::size(SPEAKERS); ++i)
  {
    const auto& channel = profile.For(SPEAKERS[i]);
    EXPECT_EQ(preamps[i], channel.preDb);
    const bool rear = SPEAKERS[i] == AE_CH_SL || SPEAKERS[i] == AE_CH_BC;
    ASSERT_EQ(rear ? 2u : 1u, channel.effects.size());
    EXPECT_EQ(rear ? 4u : 7u, channel.effects.front().line);
    EXPECT_EQ(7u, channel.effects.back().line);
  }
}

TEST(TestAEPeqText, IgnoresTheCaseAndTheBlankBeforeAUnit)
{
  const auto expected = Accept("Channel: L SUB\nPreamp: -4 dB\n"
                               "Filter 1: ON LSC Fc 100 Hz Gain -3 dB Q 1");
  const auto read = Accept("CHANNEL: l Sub\npreamp: -4dB\n"
                           "FILTER 1: on lsc fc 100hz GAIN -3DB q 1");
  for (const auto speaker : SPEAKERS)
  {
    EXPECT_EQ(expected.For(speaker).preDb, read.For(speaker).preDb);
    EXPECT_EQ(expected.For(speaker).effects, read.For(speaker).effects);
  }
}

TEST(TestAEPeqText, ACommaIsDecimalOnlyWhereItCannotSeparateThousands)
{
  const auto profile = Accept("Preamp: -6,5 dB\n"
                              "Filter 1: ON PK Fc 63,80 Hz Gain -2,125 dB Q 5,000\n"
                              "Filter 2: ON PK Fc 1234,500 Hz Gain +0,5 dB Q 0,707");
  EXPECT_EQ(-6.5, profile.For(AE_CH_FL).preDb);
  const auto bands = Bands(profile);
  ASSERT_EQ(2u, bands.size());
  EXPECT_EQ((Band{Shape::PEAK, 63.8, 5, -2.125, true, 2}), bands[0]);
  EXPECT_EQ((Band{Shape::PEAK, 1234.5, 0.707, 0.5, true, 3}), bands[1]);
  for (const auto* word : {"1,000", "12,500", "125,000", "1,000.5", "1,0,0", "1.000,5", "63,"})
    Reject(std::string("Filter: ON PK Fc ") + word + " Hz Gain -3 dB Q 1", Code::FREQUENCY, 1);
}

TEST(TestAEPeqText, AFilterThatIsOffNeedsNoSupport)
{
  const auto profile = Accept(LEFT_FILTER + "Filter 2: OFF LP Fc 120 Hz\n"
                                            "Filter 3: OFF PK Fc 100 Hz Gain 90 dB Q 0\n"
                                            "Filter 4: OFF\n"
                                            "Filter 5: off none\n"
                                            "Filter 6: ON None\n");
  EXPECT_EQ(1u, Bands(profile).size());
  EXPECT_TRUE(Bands(profile, AE_CH_FR).empty());
  Reject(LEFT_FILTER + "Filter 2: ON LP Fc 120 Hz", Code::UNSUPPORTED_FILTER, 3);
  Reject(LEFT_FILTER + "Filter 2: ON", Code::UNSUPPORTED_FILTER, 3);
  Reject(LEFT_FILTER + "Filter 2: ON PK Fc 100 Hz Gain 90 dB Q 1", Code::GAIN, 3);
}

TEST(TestAEPeqText, PassesOverAHeadingButNeverOverASetting)
{
  for (const auto* line : {"My room", "Filter Settings file", "Avg 20-200 Hz", "[Preset]",
                           "Channel L sweep", "Equalizer: Generic", "Left 3: 14 May 10:22"})
    EXPECT_EQ(-3, Accept(std::string(line) + "\nPreamp: -3 dB").For(AE_CH_FL).preDb) << line;
  for (const auto* line :
       {"Preamp -6 dB", "Pre-amp: -6 dB", "Gain -6dB", "Low pass: 80 Hz", "Filtre 1: ON PK Fc 60 Hz",
        "GraphicEQ 20 -3; 40 -2", "GraphicEQ: 20 -3; 40 -2", "Filter 1 ON PK", "Filter ON PK",
        "Include: others.txt", "include: others.txt", "Device: any", "Copy: L=R", "Delay: 5 ms",
        "Stage: post-mix", "Convolution: room.wav", "If: sampleRate == 48000",
        "VSTPlugin: Library x.dll", "LoudnessCorrection: State 1"})
    Reject(std::string(line) + "\nPreamp: -3 dB", Code::UNKNOWN_DIRECTIVE, 1);
  // Text after the first setting is not a heading any more.
  Reject("Preamp: -3 dB\nMy room", Code::UNKNOWN_DIRECTIVE, 2);
  Reject("Preamp: -3 dB\nNotes: none", Code::UNKNOWN_DIRECTIVE, 2);
  Reject("Channel: L\nMy room", Code::UNKNOWN_DIRECTIVE, 2);
}

TEST(TestAEPeqText, RejectsAmbiguousOrUnsupportedInstructionsEvenAfterValidOnes)
{
  Reject("", Code::EMPTY, 1);
  Reject("# Title\n \t\r\nMy room", Code::EMPTY, 1);
  const std::string& first = LEFT_FILTER;
  Reject(first + "Channel: 1", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: L FL", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: ALL R", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: L,R", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel:", Code::INVALID_CHANNEL, 3);
  Reject(first + "Include: others.txt", Code::UNKNOWN_DIRECTIVE, 3);
  Reject(first + "Device: any", Code::UNKNOWN_DIRECTIVE, 3);
  Reject(first + "[Preset]", Code::UNKNOWN_DIRECTIVE, 3);
  Reject(first + "Filter 1a: ON PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 1 2: ON PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 2: AUTO PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 2: ON LS Fc 60 Hz Gain 3 dB", Code::UNSUPPORTED_FILTER, 3);
  Reject(first + "Filter 2: ON LSC 12 dB Fc 60 Hz Gain 3 dB", Code::UNSUPPORTED_FILTER, 3);
  Reject(first + "Filter 2: ON LSC Fc 60 Hz Gain 3 dB", Code::QUALITY, 3);
  Reject(first + "Filter 2: ON PEQ Fc 60 Hz Gain 3 dB BW Oct 2", Code::QUALITY, 3);
  Reject(first + "Filter 2: ON PK Fc 100 Hz Gain 0 dB Q 1 BW 2", Code::QUALITY, 3);
  Reject("Preamp: -1 dB\n\t# ok\nPreamp", Code::UNKNOWN_DIRECTIVE, 3);
  Reject("Preamp: -1 dB#extra", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -1 dB\r", Code::INVALID_TEXT, 1);
  Reject(first + "# " + '\0' + " text", Code::INVALID_TEXT, 3);
  Reject(first + "\xef\xbb\xbfPreamp: -1 dB", Code::UNKNOWN_DIRECTIVE, 3);
}

TEST(TestAEPeqText, ChecksTheEntireValueAndItsUnits)
{
  for (const auto* word : {"", "+", "-", "++1", "+-1", "--1", "-1e1", "-1.0x", ".", "-0xA", "-nan",
                           "inf", "1.", "-60.01", "60.01"})
    Reject(std::string("Preamp: ") + word + " dB", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4 dB extra", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4 dBFS", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4." + std::string(40, '0') + " dB", Code::INVALID_PREAMP, 1);
  Reject("Filter: ON PK Fc 9.99 Hz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 96000 Hz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 10 kHz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain -30.01 dB Q 1", Code::GAIN, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q 0", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q 100.01", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q 1.1.2", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q", Code::QUALITY, 1);
}

TEST(TestAEPeqText, BoundsTheNetPreampOfEverySpeaker)
{
  Reject("Preamp: 30 dB\nChannel: R\nPreamp: 0.1 dB", Code::INVALID_PREAMP, 3);
  Reject("Preamp: -60 dB\nChannel: L\nPreamp: -0.1 dB", Code::INVALID_PREAMP, 3);
  Reject("Preamp: -60 dB\nPreamp: 61 dB\nPreamp: -2 dB", Code::INVALID_PREAMP, 2);
  EXPECT_EQ(-58, Accept("Preamp: 60 dB\nPreamp: -58 dB\nPreamp: -60 dB").For(AE_CH_FL).preDb);
}

TEST(TestAEPeqText, NeverAcceptsATruncatedProfile)
{
  const std::string line = "Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\n";
  std::string text = "Filter 1: OFF PK Fc 100 Hz Gain 1 dB Q 1\n";
  for (size_t i = 0; i < MAX_BANDS; ++i)
    text += line;
  EXPECT_EQ(MAX_BANDS + 1, Bands(Accept(text)).size());
  Reject(text + line, Code::TOO_MANY_FILTERS, MAX_BANDS + 2);
  Reject(LEFT_FILTER + "#" + std::string(MAX_LINE_BYTES, ' '), Code::LINE_TOO_LONG, 3);
  const std::string comment = "#" + std::string(MAX_LINE_BYTES - 1, ' ') + "\r\n";
  text.assign(2000, '\n');
  text += comment;
  Reject(text + "Device: other", Code::UNKNOWN_DIRECTIVE, 2002);
  constexpr std::string_view last = "Channel: R\nPreamp: -60 dB";
  text.append(MAX_BYTES - text.size() - last.size(), '\n');
  text += last;
  const auto profile = Accept(text);
  EXPECT_EQ(0, profile.For(AE_CH_FL).preDb);
  EXPECT_EQ(-60, profile.For(AE_CH_FR).preDb);
  Reject(text + "x", Code::TOO_LARGE, profile.For(AE_CH_FR).preampLine);
}
} // namespace
