/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqText.h"

#include <iterator>
#include <limits>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;

// These are test limits. The reader must honor those of its caller.
constexpr Limits LIMITS{6, 20, 0.1, 20, 18, -60, 0};
constexpr AEChannel STEREO[]{AE_CH_FL, AE_CH_FR};
constexpr auto LEFT_FILTER = "Channel: L\nFilter 1: ON PK Fc 100 Hz Gain -3 dB Q 1\n";

void Reject(std::string_view text, Code code, size_t line)
{
  const auto read = Read(text, STEREO, 48000, LIMITS);
  const auto* failure = std::get_if<Failure>(&read);
  ASSERT_NE(nullptr, failure);
  EXPECT_EQ(code, failure->code);
  EXPECT_EQ(line, failure->line);
}

TEST(TestAEPeqText, KeepsSectionsInSpeakerOrderAndTheOriginalLineNumbers)
{
  constexpr AEChannel layout[]{AE_CH_BR, AE_CH_FR, AE_CH_FL, AE_CH_SR};
  const auto read = Read("\xef\xbb\xbf# Two front speakers\r\n"
                         "\tChannel: L\r\n"
                         "Preamp: -10.25 dB   # left\r\n"
                         "Filter 1: ON PK Fc 100.5 Hz Gain +2.75 dB Q 0.7\r\n"
                         "Channel: FR\n"
                         "Preamp: -12 dB\n"
                         "Filter 1: OFF PK Fc 50 Hz Gain -2 dB Q 4\n"
                         "Channel: L R\n"
                         "Filter 2: ON PK Fc 100.5 Hz Gain -4 dB Q 2\n"
                         "Channel: RR\n"
                         "Filter:\tON\tPK\tFc  60 Hz Gain -1 dB Q 1",
                         layout, 44100, LIMITS);
  const auto* profile = std::get_if<Profile>(&read);
  ASSERT_NE(nullptr, profile);
  EXPECT_EQ(44100u, profile->sampleRate);
  ASSERT_EQ(4u, profile->channels.size());
  const auto& back = profile->channels[0];
  EXPECT_EQ(AE_CH_BR, back.speaker);
  ASSERT_EQ(1u, back.effects.size());
  EXPECT_EQ(0u, back.effects[0].number);
  EXPECT_EQ(11u, back.effects[0].line);
  EXPECT_EQ(60, back.effects[0].frequency);
  const auto& right = profile->channels[1];
  EXPECT_EQ(AE_CH_FR, right.speaker);
  EXPECT_EQ(-12, right.preDb);
  EXPECT_EQ(6u, right.preampLine);
  ASSERT_EQ(2u, right.effects.size());
  EXPECT_FALSE(right.effects[0].on);
  EXPECT_EQ(-2, right.effects[0].db);
  EXPECT_EQ(7u, right.effects[0].line);
  EXPECT_EQ(-4, right.effects[1].db);
  const auto& left = profile->channels[2];
  EXPECT_EQ(AE_CH_FL, left.speaker);
  EXPECT_EQ(-10.25, left.preDb);
  EXPECT_EQ(3u, left.preampLine);
  ASSERT_EQ(2u, left.effects.size());
  EXPECT_TRUE(left.effects[0].on);
  EXPECT_EQ(100.5, left.effects[0].frequency);
  EXPECT_EQ(2.75, left.effects[0].db);
  EXPECT_EQ(0.7, left.effects[0].q);
  EXPECT_EQ(1u, left.effects[0].number);
  EXPECT_EQ(4u, left.effects[0].line);
  EXPECT_EQ(2u, left.effects[1].number);
  EXPECT_EQ(-4, left.effects[1].db);
  const auto& side = profile->channels[3];
  EXPECT_EQ(AE_CH_SR, side.speaker);
  EXPECT_EQ(0, side.preDb);
  EXPECT_EQ(0u, side.preampLine);
  EXPECT_TRUE(side.effects.empty());
}

TEST(TestAEPeqText, AllSpeakersAndExplicitGroups)
{
  constexpr AEChannel layout[]{AE_CH_SL, AE_CH_FL, AE_CH_BR,  AE_CH_SR, AE_CH_BC,
                               AE_CH_FR, AE_CH_BL, AE_CH_LFE, AE_CH_FC};
  const auto read = Read("Filter 1: OFF PK Fc 20 Hz Gain +18 dB Q 0.1\n"
                         "Channel: C SUB\nPreamp: -1 dB\n"
                         "Channel: RL RR BC\nPreamp: -2 dB\n"
                         "Channel: SL SR\nPreamp: -3 dB\n"
                         "Channel: all\nFilter 2: ON PK Fc 23999.5 Hz Gain -18 dB Q 20",
                         layout, 48000, LIMITS);
  const auto* profile = std::get_if<Profile>(&read);
  ASSERT_NE(nullptr, profile);
  constexpr double preamps[]{-3, 0, -2, -3, -2, 0, -2, -1, -1};
  ASSERT_EQ(std::size(preamps), profile->channels.size());
  for (size_t i = 0; i < std::size(preamps); ++i)
  {
    const auto& channel = profile->channels[i];
    EXPECT_EQ(layout[i], channel.speaker);
    EXPECT_EQ(preamps[i], channel.preDb);
    ASSERT_EQ(2u, channel.effects.size());
    EXPECT_FALSE(channel.effects.front().on);
    EXPECT_EQ(1u, channel.effects.front().line);
    EXPECT_TRUE(channel.effects.back().on);
    EXPECT_EQ(9u, channel.effects.back().line);
  }
}

TEST(TestAEPeqText, RejectsAmbiguousOrUnsupportedInstructionsEvenAfterValidOnes)
{
  Reject("", Code::EMPTY, 1);
  Reject("# Title\n \t\r\n", Code::EMPTY, 1);
  const std::string first = LEFT_FILTER;
  Reject(first + "Channel: 1", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: L FL", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: ALL R", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: R SR", Code::MISSING_CHANNEL, 3);
  Reject(first + "Channel:", Code::INVALID_CHANNEL, 3);
  Reject(first + "Channel: R\n# unfinished", Code::EMPTY_SECTION, 3);
  Reject(first + "Channel: R\nChannel: L\nPreamp: -6 dB", Code::EMPTY_SECTION, 3);
  Reject(first + "Include: others.txt", Code::UNKNOWN_DIRECTIVE, 3);
  Reject(first + "[Preset]", Code::UNKNOWN_DIRECTIVE, 3);
  Reject(first + "Filter 0: ON PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 1 2: ON PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 4294967296: ON PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 2: AUTO PK", Code::INVALID_FILTER, 3);
  Reject(first + "Filter 2: OFF LP Fc 120 Hz", Code::UNSUPPORTED_FILTER, 3);
  Reject(first + "Filter 2: ON PK Fc 100 Hz Gain 0 dB Q 1 BW 2", Code::QUALITY, 3);
  Reject(first + "Filter 2: ON PK Fc 100 Hz Gain 0 dB BW 2", Code::QUALITY, 3);
  Reject(first + "Channel: ALL\nFilter 01: OFF PK Fc 100 Hz Gain 0 dB Q 1",
         Code::DUPLICATE_FILTER, 4);
  Reject("Preamp: -1 dB\nChannel: R\nPreamp: -2 dB", Code::DUPLICATE_PREAMP, 3);
  Reject("Preamp: 0 dB\nPreamp: 0 dB", Code::DUPLICATE_PREAMP, 2);
  Reject("Preamp: -1 dB\n\t# ok\nPreamp", Code::UNKNOWN_DIRECTIVE, 3);
  Reject("Preamp: -1 dB#extra", Code::INVALID_TEXT, 1);
  Reject("Preamp: -1 dB\r", Code::INVALID_TEXT, 1);
  Reject(first + "# " + '\0' + " text", Code::INVALID_TEXT, 3);
  Reject(first + "\xef\xbb\xbfPreamp: -1 dB", Code::UNKNOWN_DIRECTIVE, 3);
}

TEST(TestAEPeqText, ChecksTheEntireValueAndItsUnits)
{
  for (const auto* word : {"", "+", "-", "++1", "+-1", "--1", "-1,5", "-1e1", "-1.0x", ".",
                           "-0xA", "-nan", "inf", "1", "-60.01"})
    Reject(std::string("Preamp: ") + word + " dB", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4", Code::INVALID_PREAMP, 1);
  Reject("Preamp: -4 dB extra", Code::INVALID_PREAMP, 1);
  Reject("Filter: OFF PK Fc 19.99 Hz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 24000 Hz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 100 kHz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 1,000 Hz Gain 0 dB Q 1", Code::FREQUENCY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain -18.01 dB Q 1", Code::GAIN, 1);
  Reject("Filter: OFF PK Fc 100 Hz Gain 19 dB Q 1", Code::GAIN, 1);
  Reject("Filter: OFF PK Fc 100 Hz Gain 0 dB Q 0", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q 20.01", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q 1.1.2", Code::QUALITY, 1);
  Reject("Filter: ON PK Fc 100 Hz Gain 0 dB Q", Code::QUALITY, 1);
}

TEST(TestAEPeqText, RevalidatesTheActualOutputAndCallerLimits)
{
  constexpr AEChannel twice[]{AE_CH_FL, AE_CH_FL};
  constexpr AEChannel raw[]{AE_CH_RAW};
  constexpr AEChannel unknown[]{AE_CH_UNKNOWN1};
  for (const auto& result : {Read(LEFT_FILTER, {}, 48000, LIMITS),
                             Read(LEFT_FILTER, raw, 48000, LIMITS),
                             Read(LEFT_FILTER, twice, 48000, LIMITS),
                             Read(LEFT_FILTER, unknown, 48000, LIMITS),
                             Read(LEFT_FILTER, STEREO, 0, LIMITS)})
  {
    const auto* fail = std::get_if<Failure>(&result);
    ASSERT_NE(nullptr, fail);
    EXPECT_EQ(Code::INVALID_SETUP, fail->code);
    EXPECT_EQ(0u, fail->line);
  }
  constexpr auto edge = "Filter: ON PK Fc 22050 Hz Gain +18 dB Q 1";
  EXPECT_TRUE(std::holds_alternative<Profile>(Read(edge, STEREO, 48000, LIMITS)));
  EXPECT_TRUE(std::holds_alternative<Failure>(Read(edge, STEREO, 44100, LIMITS)));
  auto limits = LIMITS;
  limits.maxAbsGain = 17;
  EXPECT_TRUE(std::holds_alternative<Failure>(Read(edge, STEREO, 48000, limits)));
  limits.maxQ = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(std::holds_alternative<Failure>(Read(LEFT_FILTER, STEREO, 48000, limits)));
}

TEST(TestAEPeqText, KeepsEachPreampAndFilterInTheSelectedSpeakersOnly)
{
  constexpr AEChannel layout[]{AE_CH_SL, AE_CH_BC, AE_CH_BL};
  constexpr auto text = "Preamp: +0.75 dB\n"
                        "Channel: RC SL\n"
                        "Preamp: -2 dB\n"
                        "Filter 1: ON PEQ Fc 100 Hz Gain 2 dB Q 1\n"
                        "Channel: ALL\n"
                        "Preamp: -10 dB\n"
                        "Filter 1: OFF Modal Fc 120 Hz Gain 2 dB Q 2\n";
  const auto read = Read(text, layout, 48000, LIMITS, Syntax::EQUALIZER_APO);
  const auto* profile = std::get_if<Profile>(&read);
  ASSERT_NE(nullptr, profile);
  ASSERT_EQ(3u, profile->channels.size());
  for (const auto& channel : profile->channels)
  {
    const bool rearLeft = channel.speaker == AE_CH_BL;
    EXPECT_EQ(rearLeft ? -9.25 : -11.25, channel.preDb);
    ASSERT_EQ(rearLeft ? 2u : 3u, channel.adjustments.size());
    EXPECT_EQ(1u, channel.adjustments.front().line);
    EXPECT_EQ(0.75, channel.adjustments.front().db);
    EXPECT_EQ(6u, channel.adjustments.back().line);
    EXPECT_EQ(-10, channel.adjustments.back().db);
    ASSERT_EQ(rearLeft ? 1u : 2u, channel.effects.size());
    if (!rearLeft)
    {
      EXPECT_EQ(3u, channel.adjustments[1].line);
      EXPECT_EQ(-2, channel.adjustments[1].db);
      EXPECT_TRUE(channel.effects.front().on);
      EXPECT_EQ(1u, channel.effects.front().number);
      EXPECT_EQ(4u, channel.effects.front().line);
    }
    EXPECT_FALSE(channel.effects.back().on);
    EXPECT_EQ(1u, channel.effects.back().number);
    EXPECT_EQ(7u, channel.effects.back().line);
  }
}

TEST(TestAEPeqText, ChecksEverySpeakerAndEveryLineInAnApoImport)
{
  auto reject = [](std::string_view text, Code code, size_t line) {
    const auto read = Read(text, STEREO, 48000, LIMITS, Syntax::EQUALIZER_APO);
    const auto* error = std::get_if<Failure>(&read);
    ASSERT_NE(nullptr, error) << text;
    EXPECT_EQ(code, error->code);
    EXPECT_EQ(line, error->line);
  };
  reject("Preamp: -2 dB\nChannel: R\nPreamp: 2.1 dB", Code::INVALID_PREAMP, 3);
  reject("Preamp: -60 dB\nChannel: L\nPreamp: -0.1 dB", Code::INVALID_PREAMP, 3);
  reject("Preamp: 0.5 dB\nChannel: L\nPreamp: -2 dB", Code::INVALID_PREAMP, 1);
  reject("Preamp: -60 dB\nPreamp: 61 dB\nPreamp: -2 dB", Code::INVALID_PREAMP, 2);
  reject("Preamp: -2 dB\nChannel: RC\nPreamp: -1 dB", Code::MISSING_CHANNEL, 2);
  reject("Preamp: -2 dB\nChannel: 1\nPreamp: -1 dB", Code::INVALID_CHANNEL, 2);
  reject("Preamp: -2 dB\nInclude: more.txt", Code::UNKNOWN_DIRECTIVE, 2);
  reject("Preamp: -2 dB\nDevice: any", Code::UNKNOWN_DIRECTIVE, 2);
  reject("Preamp: -2 dB\nFilter: ON PEQ Fc 60 Hz Gain 3 dB BW Oct 2", Code::QUALITY, 2);
  reject("Preamp: -2 dB\nFilter: ON LS Fc 60 Hz Gain 3 dB", Code::UNSUPPORTED_FILTER, 2);
  std::string text;
  for (unsigned int i = 0; i <= LIMITS.maxBands; ++i)
    text += "Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 2\n";
  reject(text, Code::TOO_MANY_FILTERS, LIMITS.maxBands + 1);
}

TEST(TestAEPeqText, NeverAcceptsATruncatedProfile)
{
  const std::string line = "Filter: OFF PK Fc 100 Hz Gain 1 dB Q 1\n";
  std::string text;
  for (size_t i = 0; i < LIMITS.maxBands; ++i)
    text += line;
  EXPECT_TRUE(std::holds_alternative<Profile>(Read(text, STEREO, 48000, LIMITS)));
  Reject(text + line, Code::TOO_MANY_FILTERS, LIMITS.maxBands + 1);
  Reject(std::string(LEFT_FILTER) + "#" + std::string(MAX_LINE_BYTES, ' '), Code::LINE_TOO_LONG, 3);
  const std::string comment = "#" + std::string(MAX_LINE_BYTES - 1, ' ') + "\r\n";
  text.assign(2000, '\n');
  text += comment;
  Reject(text + "Device: other", Code::UNKNOWN_DIRECTIVE, 2002);
  constexpr std::string_view last = "Channel: R\nPreamp: -60 dB";
  text.append(MAX_BYTES - text.size() - last.size(), '\n');
  text += last;
  const auto result = Read(text, STEREO, 48000, LIMITS);
  const auto* profile = std::get_if<Profile>(&result);
  ASSERT_NE(nullptr, profile);
  ASSERT_EQ(2u, profile->channels.size());
  EXPECT_EQ(0, profile->channels[0].preDb);
  EXPECT_EQ(-60, profile->channels[1].preDb);
  Reject(text + "x", Code::TOO_LARGE, profile->channels[1].preampLine);
}
} // namespace
