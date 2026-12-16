/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/PlaybackMode.h"

#include <gtest/gtest.h>

using namespace KODI::UTILS;

TEST(TestPlaybackMode, Describe)
{
  EXPECT_EQ("", DescribePlaybackMode({}));
  EXPECT_EQ("", DescribePlaybackMode({"hdr10", "", "", "3840x2160 @ 24.000 Hz"}));
  EXPECT_EQ("HDR10", DescribePlaybackMode({"hdr10", "hdr10", "", ""}));
  EXPECT_EQ("Dolby Vision, FEL, 3840x2160 @ 23.976 Hz",
            DescribePlaybackMode({"dolbyvision", "dolbyvision", "FEL", "3840x2160 @ 23.976 Hz"}));
  EXPECT_EQ("Dolby Vision, MEL",
            DescribePlaybackMode({"dolbyvision", "dolbyvision", "MEL", ""}));
  // layers that are not an enhancement layer that is used are not told
  EXPECT_EQ("Dolby Vision", DescribePlaybackMode({"dolbyvision", "dolbyvision", "BL", ""}));
  EXPECT_EQ("Dolby Vision", DescribePlaybackMode({"dolbyvision", "dolbyvision", "FELGAP", ""}));
  // converted: the two, and no layers (they belong to Dolby Vision sent as such)
  EXPECT_EQ("Dolby Vision to HDR10",
            DescribePlaybackMode({"dolbyvision", "hdr10", "FEL", ""}));
  EXPECT_EQ("HDR10 to Dolby Vision",
            DescribePlaybackMode({"hdr10", "dolbyvision", "", ""}));
  EXPECT_EQ("HLG", DescribePlaybackMode({"", "hlg", "", ""}));
}

// the word between two formats is a string of the interface (core #62262): its translation decides the order
TEST(TestPlaybackMode, BetweenTwoFormats)
{
  const PlaybackModeInfo dvAsHdr10{"dolbyvision", "hdr10", "FEL", "3840x2160 @ 23.976 Hz"};
  EXPECT_EQ("de Dolby Vision a HDR10, 3840x2160 @ 23.976 Hz", DescribePlaybackMode(dvAsHdr10, "de {0} a {1}"));
  EXPECT_EQ("HDR10 (Dolby Vision)", DescribePlaybackMode({"dolbyvision", "hdr10", "", ""}, "{1} ({0})"));
  // a translation without either placeholder: the English form, never a text without a format
  EXPECT_EQ("Dolby Vision to HDR10", DescribePlaybackMode({"dolbyvision", "hdr10", "", ""}, "de a"));
  EXPECT_EQ("Dolby Vision to HDR10", DescribePlaybackMode({"dolbyvision", "hdr10", "", ""}, "{0} y"));
  // one format only: the template is not used
  EXPECT_EQ("HDR10", DescribePlaybackMode({"hdr10", "hdr10", "", ""}, "de {0} a {1}"));
  // the announcer passes it on
  CPlaybackModeAnnouncer a;
  EXPECT_EQ("", a.Update(0, true, 1, dvAsHdr10, "de {0} a {1}"));
  EXPECT_EQ("de Dolby Vision a HDR10, 3840x2160 @ 23.976 Hz",
            a.Update(CPlaybackModeAnnouncer::SETTLE_MS, true, 1, dvAsHdr10, "de {0} a {1}"));
}

// the notice is written in plain characters, as the public texts of the project: commas and a word
// between the parts, never a middle dot, an arrow or any other character outside ASCII
TEST(TestPlaybackMode, PlainCharacters)
{
  const char* kinds[] = {"", "dolbyvision", "hdr10", "hdr10plus", "hlg", "sdr", "other"};
  const char* layers[] = {"", "FEL", "MEL", "BL", "FELGAP"};
  const char* modes[] = {"", "3840x2160 @ 23.976 Hz", "1920x1080i @ 50.000 Hz"};
  int told = 0;
  for (const char* source : kinds)
    for (const char* output : kinds)
      for (const char* layer : layers)
        for (const char* mode : modes)
        {
          const std::string text = DescribePlaybackMode({source, output, layer, mode});
          if (!text.empty())
            told++;
          for (const unsigned char c : text)
            EXPECT_TRUE(c >= 0x20 && c < 0x7F) << "'" << text << "' (" << source << ", " << output
                                               << ", " << layer << ", " << mode << ")";
        }
  // every combination with an output that has a name is told: 5 outputs, 7 sources, 5 layers, 3 modes
  EXPECT_EQ(5 * 7 * 5 * 3, told);
}

TEST(TestPlaybackMode, ModeText)
{
  // 3840x2160 at 23.976 Hz (CTA-861 VIC 93 at 1000/1001)
  EXPECT_EQ("3840x2160 @ 23.976 Hz", ModeText(3840, 2160, 296703, 5500, 2250, false, false, 0));
  // interlaced: the rate in fields, as 1080i50 and 1080i59.94 are named (VIC 20, VIC 5 at 1000/1001)
  EXPECT_EQ("1920x1080i @ 50.000 Hz", ModeText(1920, 1080, 74250, 2640, 1125, true, false, 0));
  EXPECT_EQ("1920x1080i @ 59.940 Hz", ModeText(1920, 1080, 74176, 2200, 1125, true, false, 0));
  EXPECT_EQ(50.0, ModeRefresh(74250, 2640, 1125, true, false, 0));
  // double scan and vscan: fewer frames than lines drawn
  EXPECT_EQ("720x240 @ 30.000 Hz", ModeText(720, 240, 27000, 900, 500, false, true, 0));
  EXPECT_EQ(30.0, ModeRefresh(27000, 900, 500, false, true, 0));
  EXPECT_EQ(30.0, ModeRefresh(27000, 900, 500, false, false, 2));
  EXPECT_EQ(15.0, ModeRefresh(27000, 900, 500, false, true, 2));
  // no timing: nothing
  EXPECT_EQ("", ModeText(1920, 1080, 148500, 0, 1125, false, false, 0));
  EXPECT_EQ("", ModeText(1920, 1080, 148500, 2200, 0, false, false, 0));
}

TEST(TestPlaybackMode, TellsOnceAfterTheOutputSettles)
{
  CPlaybackModeAnnouncer announcer;
  const PlaybackModeInfo hdr10{"hdr10", "hdr10", "", "3840x2160 @ 23.976 Hz"};
  uint32_t now = 5000;
  // before a video began, nothing
  EXPECT_EQ("", announcer.Update(now, true, 0, hdr10));
  now += 2000;
  EXPECT_EQ("", announcer.Update(now, true, 0, hdr10));
  // it begins: nothing known yet
  EXPECT_EQ("", announcer.Update(now, true, 1, {}));
  now += 500;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 1000;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 500;
  EXPECT_EQ("HDR10, 3840x2160 @ 23.976 Hz", announcer.Update(now, true, 1, hdr10));
  // once
  now += 500;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  // a stop and a play again without a new video: nothing
  EXPECT_EQ("", announcer.Update(now, false, 1, {}));
  now += 2000;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  // the next video, after a stop
  EXPECT_EQ("", announcer.Update(now, false, 1, {}));
  now += 100;
  EXPECT_EQ("", announcer.Update(now, true, 2, hdr10));
  now += 1500;
  EXPECT_EQ("HDR10, 3840x2160 @ 23.976 Hz", announcer.Update(now, true, 2, hdr10));
}

// the next video of a playlist: the player opens it without stopping, and a video plays all along
TEST(TestPlaybackMode, TheNextVideoOfAPlaylistIsTold)
{
  CPlaybackModeAnnouncer announcer;
  const PlaybackModeInfo first{"hdr10", "hdr10", "", "3840x2160 @ 23.976 Hz"};
  const PlaybackModeInfo next{"dolbyvision", "dolbyvision", "FEL", "3840x2160 @ 23.976 Hz"};
  uint32_t now = 100;
  EXPECT_EQ("", announcer.Update(now, true, 1, first));
  now += 1500;
  EXPECT_EQ("HDR10, 3840x2160 @ 23.976 Hz", announcer.Update(now, true, 1, first));
  now += 30000;
  EXPECT_EQ("", announcer.Update(now, true, 1, first));
  // the next one begins
  EXPECT_EQ("", announcer.Update(now, true, 2, next));
  now += 1500;
  EXPECT_EQ("Dolby Vision, FEL, 3840x2160 @ 23.976 Hz",
            announcer.Update(now, true, 2, next));
  // even where it plays in the same mode as the one before
  now += 30000;
  EXPECT_EQ("", announcer.Update(now, true, 3, next));
  now += 1500;
  EXPECT_EQ("Dolby Vision, FEL, 3840x2160 @ 23.976 Hz",
            announcer.Update(now, true, 3, next));
}

TEST(TestPlaybackMode, NothingIsToldWhileNoVideoPlays)
{
  CPlaybackModeAnnouncer announcer;
  // the output of the menus says SDR, in a mode
  const PlaybackModeInfo menus{"", "sdr", "", "3840x2160 @ 60.000 Hz"};
  uint32_t now = 100;
  EXPECT_EQ("", announcer.Update(now, false, 1, menus));
  now += 2000;
  EXPECT_EQ("", announcer.Update(now, false, 1, menus));
  now += 2000;
  EXPECT_EQ("", announcer.Update(now, false, 1, menus));
  // ... and a video that plays is told
  const PlaybackModeInfo hdr10{"hdr10", "hdr10", "", ""};
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 1500;
  EXPECT_EQ("HDR10", announcer.Update(now, true, 1, hdr10));
}

TEST(TestPlaybackMode, ATextThatChangesRestartsTheWait)
{
  CPlaybackModeAnnouncer announcer;
  const PlaybackModeInfo hdr10{"dolbyvision", "hdr10", "", ""};
  const PlaybackModeInfo dv{"dolbyvision", "dolbyvision", "FEL", ""};
  uint32_t now = 100;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 1400;
  // the output became Dolby Vision just before the wait was over: the wait starts again
  EXPECT_EQ("", announcer.Update(now, true, 1, dv));
  now += 1000;
  EXPECT_EQ("", announcer.Update(now, true, 1, dv));
  now += 600;
  EXPECT_EQ("Dolby Vision, FEL", announcer.Update(now, true, 1, dv));
}

TEST(TestPlaybackMode, GivesUpWhenTheOutputIsNeverKnown)
{
  CPlaybackModeAnnouncer announcer;
  uint32_t now = 0;
  EXPECT_EQ("", announcer.Update(now, true, 1, {}));
  for (; now < CPlaybackModeAnnouncer::GIVE_UP_MS + 500; now += 500)
    EXPECT_EQ("", announcer.Update(now, true, 1, {}));
  // too late to be news: nothing is told for this video
  EXPECT_EQ("", announcer.Update(now, true, 1, {"hdr10", "hdr10", "", ""}));
  now += 5000;
  EXPECT_EQ("", announcer.Update(now, true, 1, {"hdr10", "hdr10", "", ""}));
}

TEST(TestPlaybackMode, TheClockMayWrap)
{
  CPlaybackModeAnnouncer announcer;
  const PlaybackModeInfo hdr10{"hdr10", "hdr10", "", ""};
  uint32_t now = 0xFFFFFE00u;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 1000;
  EXPECT_EQ("", announcer.Update(now, true, 1, hdr10));
  now += 1000;
  EXPECT_EQ("HDR10", announcer.Update(now, true, 1, hdr10));
}
