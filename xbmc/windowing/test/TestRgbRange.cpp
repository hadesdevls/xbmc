/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/gbm/RgbRange.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using KODI::WINDOWING::GBM::CRgbRange;
using Choice = CRgbRange::Choice;

namespace
{
// The values of "Broadcast RGB" as i915 has them (enum intel_broadcast_rgb)
constexpr uint64_t AUTOMATIC = 0;
constexpr uint64_t FULL = 1;
constexpr uint64_t LIMITED = 2;

// The values of the colour range setting (videoscreen.colorrange)
constexpr Choice AUT = Choice::AUTO;
constexpr Choice FUL = Choice::FULL;
constexpr Choice LIM = Choice::LIMITED;

/*!
 * An HDMI output of i915 at a TV mode, as CWinSystemGbm drives CRgbRange: UseLimitedColor() for the
 * frame that is drawn, then FlipPage() (StageRgbRange(), the commit, RgbRangeCommitted())
 */
struct Output
{
  CRgbRange::Connector connector{AUTOMATIC, FULL, LIMITED, AUTOMATIC};
  CRgbRange::Requests requests;
  std::optional<Choice> settingBefore; //!< m_rgbRangeSetting
  int applied = -1; //!< m_rgbRangeApplied: -1, or the choice
  std::vector<uint64_t> refused; //!< the driver refuses a commit that sets one of these
  bool videoPlays = false;
  int modeSets = 0; //!< the mode sets that Kodi made of its own for the property

  //! UseLimitedColor()
  bool KodiCompresses(Choice setting) const
  {
    return CRgbRange::KodiCompresses(applied < 0 ? setting : CRgbRange::ChoiceOf(applied), connector);
  }

  //! FlipPage() of one frame
  void Flip(Choice setting)
  {
    // StageRgbRange()
    if (settingBefore != setting)
    {
      settingBefore = setting;
      requests.NewSetting();
    }
    if (CRgbRange::Settled(setting, connector, requests))
      applied = static_cast<int>(setting);
    const CRgbRange::Step step =
        CRgbRange::Stage(setting, connector, requests, false, false, false, videoPlays);
    // the commit
    bool refusedNow = false;
    if (step.value)
    {
      if (step.allowModeset)
        ++modeSets;
      if (std::find(refused.begin(), refused.end(), *step.value) != refused.end())
        refusedNow = true;
      else
        connector.kernel = *step.value;
    }
    // RgbRangeCommitted()
    const auto outcome = CRgbRange::AfterCommit(step.value, connector.kernel, refusedNow);
    CRgbRange::Count(outcome, step.value, connector, requests);
    if (CRgbRange::Settled(setting, connector, requests))
      applied = static_cast<int>(setting);
  }

  void Frames(Choice setting, int count)
  {
    for (int i = 0; i < count; ++i)
      Flip(setting);
  }

  //! i915 compresses an RGB output at a TV mode with "Limited 16:235", and at "Automatic"
  //! (intel_hdmi_limited_color_range())
  bool DriverCompresses() const
  {
    return connector.kernel == LIMITED || connector.kernel == AUTOMATIC;
  }

  //! How many times the picture of the next frame is compressed to 16-235
  int Compressions(Choice setting) const
  {
    return (KodiCompresses(setting) ? 1 : 0) + (DriverCompresses() ? 1 : 0);
  }
};
} // namespace

TEST(TestRgbRange, TheDriverMakesTheLimitedRangeOnce)
{
  Output out;
  out.Frames(LIM, 3);
  EXPECT_EQ(out.connector.kernel, LIMITED);
  EXPECT_FALSE(out.KodiCompresses(LIM));
  EXPECT_EQ(out.Compressions(LIM), 1);
  EXPECT_EQ(out.modeSets, 1);
}

// Issue #79 of another build, as Hades had it after REFUSALS refusals: Kodi compressed, and i915 at
// "Automatic" compressed every TV mode again
TEST(TestRgbRange, RefusedLimitedAsksForFullAndTheRangeIsCompressedOnce)
{
  Output out;
  out.refused = {LIMITED};
  out.Frames(LIM, 10);
  EXPECT_TRUE(out.requests.GivenUp());
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_TRUE(out.requests.ownFull);
  EXPECT_TRUE(out.KodiCompresses(LIM));
  EXPECT_EQ(out.Compressions(LIM), 1);
}

TEST(TestRgbRange, FullTakenDoesNotAskForLimitedAgain)
{
  Output out;
  out.refused = {LIMITED};
  out.Frames(LIM, 10);
  const int modeSets = out.modeSets;
  // two refused, then "Full": three mode sets of Kodi's own, and none after
  EXPECT_EQ(modeSets, 3);
  out.Frames(LIM, 50);
  EXPECT_EQ(out.modeSets, modeSets);
  EXPECT_EQ(out.connector.kernel, FULL);
}

TEST(TestRgbRange, RefusedFullTooKodiCompressesAsBefore)
{
  Output out;
  out.refused = {LIMITED, FULL};
  out.Frames(LIM, 20);
  EXPECT_TRUE(out.requests.GivenUp());
  EXPECT_TRUE(out.requests.FullGivenUp());
  EXPECT_EQ(out.modeSets, 4);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  // fail closed: Kodi makes the range itself, as before, and nothing more is asked
  EXPECT_TRUE(out.KodiCompresses(LIM));
  EXPECT_FALSE(
      CRgbRange::Stage(LIM, out.connector, out.requests, false, false, false, false).value);
}

TEST(TestRgbRange, NoFullValueGivesUpAsBefore)
{
  Output out;
  out.connector.full.reset();
  out.refused = {LIMITED};
  out.Frames(LIM, 10);
  EXPECT_EQ(out.modeSets, 2);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_TRUE(out.KodiCompresses(LIM));
}

TEST(TestRgbRange, ARefusalOfFullIsNotOneOfLimited)
{
  CRgbRange::Connector connector{AUTOMATIC, FULL, LIMITED, AUTOMATIC};
  CRgbRange::Requests requests;
  CRgbRange::Count(CRgbRange::Outcome::REFUSED, FULL, connector, requests);
  EXPECT_EQ(requests.refused, 0u);
  EXPECT_EQ(requests.fullRefused, 1u);
  CRgbRange::Count(CRgbRange::Outcome::REFUSED, LIMITED, connector, requests);
  EXPECT_EQ(requests.refused, 1u);
  EXPECT_EQ(requests.fullRefused, 1u);
  requests.NewSetting();
  EXPECT_EQ(requests.refused, 0u);
  EXPECT_EQ(requests.fullRefused, 0u);
}

TEST(TestRgbRange, SettingOffTakesKodisFullBack)
{
  Output out;
  out.refused = {LIMITED};
  out.Frames(LIM, 10);
  ASSERT_EQ(out.connector.kernel, FULL);
  out.Frames(AUT, 3);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.requests.ownFull);
  EXPECT_FALSE(out.KodiCompresses(AUT));
}

TEST(TestRgbRange, SettingOffLeavesAFullKodiDidNotAskFor)
{
  Output out;
  out.connector.kernel = FULL;
  out.Frames(AUT, 3);
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_EQ(out.modeSets, 0);
}

TEST(TestRgbRange, SettingOffTakesKodisLimitedBack)
{
  Output out;
  out.Frames(LIM, 2);
  ASSERT_EQ(out.connector.kernel, LIMITED);
  out.Frames(AUT, 2);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.KodiCompresses(AUT));
}

// While a change of the setting waits for the end of the video, who compresses stays as the kernel
// has it: the menus over the video were compressed twice until it ended (i915, "Automatic")
TEST(TestRgbRange, ASettingTurnedOnDuringAVideoWaitsWithWhoCompresses)
{
  Output out;
  out.Frames(AUT, 2);
  out.videoPlays = true;
  out.Frames(LIM, 5);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_EQ(out.modeSets, 0);
  EXPECT_FALSE(out.KodiCompresses(LIM));
  EXPECT_EQ(out.Compressions(LIM), 1);
  // the video ends: "Limited 16:235" with a mode set, and Kodi draws full range
  out.videoPlays = false;
  out.Frames(LIM, 2);
  EXPECT_EQ(out.connector.kernel, LIMITED);
  EXPECT_EQ(out.modeSets, 1);
  EXPECT_FALSE(out.KodiCompresses(LIM));
  EXPECT_EQ(out.Compressions(LIM), 1);
}

TEST(TestRgbRange, ASettingTurnedOffDuringAVideoWaitsWithWhoCompresses)
{
  Output out;
  out.Frames(LIM, 2);
  ASSERT_EQ(out.connector.kernel, LIMITED);
  out.videoPlays = true;
  out.Frames(AUT, 5);
  EXPECT_EQ(out.connector.kernel, LIMITED);
  EXPECT_FALSE(out.KodiCompresses(AUT));
  out.videoPlays = false;
  out.Frames(AUT, 2);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.KodiCompresses(AUT));
}

TEST(TestRgbRange, KodisFullTakenBackAfterAVideoKeepsKodiCompressingUntilThen)
{
  Output out;
  out.refused = {LIMITED};
  out.Frames(LIM, 10);
  ASSERT_EQ(out.connector.kernel, FULL);
  out.videoPlays = true;
  out.Frames(AUT, 5);
  // the driver sends Kodi's picture as it is: Kodi goes on compressing it until "Automatic"
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_TRUE(out.KodiCompresses(AUT));
  out.videoPlays = false;
  out.Frames(AUT, 2);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.KodiCompresses(AUT));
}

TEST(TestRgbRange, WithoutThePropertyKodiFollowsTheSettingAtOnce)
{
  Output out;
  out.connector = {};
  out.Frames(AUT, 2);
  out.videoPlays = true;
  out.Flip(LIM);
  EXPECT_TRUE(out.KodiCompresses(LIM));
  out.Flip(AUT);
  EXPECT_FALSE(out.KodiCompresses(AUT));
}

TEST(TestRgbRange, KodiCompressesWhereTheKernelDoesNot)
{
  EXPECT_TRUE(CRgbRange::KodiCompresses(LIM, {AUTOMATIC, FULL, LIMITED, FULL}));
  EXPECT_TRUE(CRgbRange::KodiCompresses(LIM, {AUTOMATIC, FULL, LIMITED, AUTOMATIC}));
  EXPECT_FALSE(CRgbRange::KodiCompresses(LIM, {AUTOMATIC, FULL, LIMITED, LIMITED}));
  EXPECT_FALSE(CRgbRange::KodiCompresses(AUT, {AUTOMATIC, FULL, LIMITED, FULL}));
}

// Native Dolby Vision: its transport sets "Full" (TransportSpecs.h), so that the tunnel goes out as
// its bytes are; nothing of the range is asked while it has the output, whatever came before
TEST(TestRgbRange, NativeDolbyVisionKeepsItsFull)
{
  const CRgbRange::Connector transport{AUTOMATIC, FULL, LIMITED, FULL};
  for (const Choice setting : {AUT, FUL, LIM})
    for (const unsigned int refused : {0u, CRgbRange::REFUSALS})
      for (const unsigned int fullRefused : {0u, CRgbRange::REFUSALS})
        for (const bool ownFull : {false, true})
          for (const bool pending : {false, true})
          {
            CRgbRange::Requests requests;
            requests.refused = refused;
            requests.fullRefused = fullRefused;
            requests.ownFull = ownFull;
            EXPECT_FALSE(
                CRgbRange::Stage(setting, transport, requests, true, false, pending, true).value);
            EXPECT_FALSE(
                CRgbRange::Stage(setting, transport, requests, true, false, pending, false).value);
          }
}

TEST(TestRgbRange, TheEndOfDolbyVisionGivesTheRangeOfTheSettingNow)
{
  CRgbRange::Requests fresh;
  CRgbRange::Requests limitedRefused;
  limitedRefused.refused = CRgbRange::REFUSALS;
  CRgbRange::Requests bothRefused = limitedRefused;
  bothRefused.fullRefused = CRgbRange::REFUSALS;
  CRgbRange::Requests ownFull = limitedRefused;
  ownFull.ownFull = true;
  const CRgbRange::Connector foundAutomatic{AUTOMATIC, FULL, LIMITED, AUTOMATIC};
  const CRgbRange::Connector foundFull{AUTOMATIC, FULL, LIMITED, FULL};
  const CRgbRange::Connector foundLimited{AUTOMATIC, FULL, LIMITED, LIMITED};

  EXPECT_EQ(CRgbRange::AtHandBack(LIM, foundAutomatic, fresh), LIMITED);
  EXPECT_EQ(CRgbRange::AtHandBack(LIM, foundAutomatic, limitedRefused), FULL);
  EXPECT_FALSE(CRgbRange::AtHandBack(LIM, foundAutomatic, bothRefused));
  EXPECT_FALSE(CRgbRange::AtHandBack(LIM, foundFull, ownFull));
  EXPECT_FALSE(CRgbRange::AtHandBack(LIM, foundLimited, fresh));
  EXPECT_FALSE(CRgbRange::AtHandBack(AUT, foundAutomatic, fresh));
  EXPECT_EQ(CRgbRange::AtHandBack(AUT, foundLimited, fresh), AUTOMATIC);
  CRgbRange::Requests ownFullSettingOff;
  ownFullSettingOff.ownFull = true;
  EXPECT_EQ(CRgbRange::AtHandBack(AUT, foundFull, ownFullSettingOff), AUTOMATIC);
  EXPECT_FALSE(CRgbRange::AtHandBack(AUT, foundFull, fresh));
}

// The colour range of Kodi's b4fd1ce: "Full" asked of the driver, the range drawn and said full
TEST(TestRgbRange, FullAsksTheDriverForFull)
{
  Output out;
  out.Frames(FUL, 3);
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_EQ(out.modeSets, 1);
  EXPECT_TRUE(out.requests.ownFull);
  EXPECT_FALSE(out.KodiCompresses(FUL));
  // i915 sends the picture as it is at "Full": never compressed
  EXPECT_EQ(out.Compressions(FUL), 0);
}

TEST(TestRgbRange, FullRefusedKodiDrawsFullAndAsksNoMore)
{
  Output out;
  out.refused = {FULL};
  out.Frames(FUL, 10);
  EXPECT_TRUE(out.requests.FullGivenUp());
  EXPECT_EQ(out.modeSets, static_cast<int>(CRgbRange::REFUSALS));
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.KodiCompresses(FUL));
  EXPECT_FALSE(
      CRgbRange::Stage(FUL, out.connector, out.requests, false, false, false, false).value);
}

TEST(TestRgbRange, WithoutAFullValueFullAsksNothing)
{
  Output out;
  out.connector.full.reset();
  out.Frames(FUL, 3);
  EXPECT_EQ(out.modeSets, 0);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.KodiCompresses(FUL));
}

TEST(TestRgbRange, AutoTakesKodisFullBack)
{
  Output out;
  out.Frames(FUL, 2);
  ASSERT_EQ(out.connector.kernel, FULL);
  out.Frames(AUT, 2);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_FALSE(out.requests.ownFull);
  EXPECT_EQ(out.modeSets, 2);
}

TEST(TestRgbRange, AFullKodiDidNotAskForStaysWithFullAndWithAuto)
{
  Output out;
  out.connector.kernel = FULL;
  out.Frames(FUL, 3);
  EXPECT_EQ(out.modeSets, 0);
  EXPECT_FALSE(out.requests.ownFull);
  out.Frames(AUT, 3);
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_EQ(out.modeSets, 0);
}

TEST(TestRgbRange, FromLimitedToFullAndBack)
{
  Output out;
  out.Frames(LIM, 2);
  ASSERT_EQ(out.connector.kernel, LIMITED);
  out.Frames(FUL, 2);
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_FALSE(out.KodiCompresses(FUL));
  out.Frames(LIM, 2);
  EXPECT_EQ(out.connector.kernel, LIMITED);
  EXPECT_FALSE(out.KodiCompresses(LIM));
  EXPECT_EQ(out.Compressions(LIM), 1);
  EXPECT_EQ(out.modeSets, 3);
}

TEST(TestRgbRange, FullChosenDuringAVideoWaitsForItsEnd)
{
  Output out;
  out.Frames(AUT, 2);
  out.videoPlays = true;
  out.Frames(FUL, 5);
  EXPECT_EQ(out.connector.kernel, AUTOMATIC);
  EXPECT_EQ(out.modeSets, 0);
  out.videoPlays = false;
  out.Frames(FUL, 2);
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_EQ(out.modeSets, 1);
}

TEST(TestRgbRange, TheEndOfDolbyVisionGivesFullWhereFullIsChosen)
{
  CRgbRange::Requests fresh;
  CRgbRange::Requests fullRefused;
  fullRefused.fullRefused = CRgbRange::REFUSALS;
  const CRgbRange::Connector foundAutomatic{AUTOMATIC, FULL, LIMITED, AUTOMATIC};
  const CRgbRange::Connector foundFull{AUTOMATIC, FULL, LIMITED, FULL};
  const CRgbRange::Connector foundLimited{AUTOMATIC, FULL, LIMITED, LIMITED};
  EXPECT_EQ(CRgbRange::AtHandBack(FUL, foundAutomatic, fresh), FULL);
  EXPECT_EQ(CRgbRange::AtHandBack(FUL, foundLimited, fresh), FULL);
  EXPECT_FALSE(CRgbRange::AtHandBack(FUL, foundFull, fresh));
  EXPECT_FALSE(CRgbRange::AtHandBack(FUL, foundAutomatic, fullRefused));
}

// Native Dolby Vision has "Full" from its transport whatever the choice: no value of the colour
// range goes to the driver while it has the output, also where the request has the property
TEST(TestRgbRange, NativeDolbyVisionIsFullWhateverTheChoice)
{
  const CRgbRange::Connector transport{AUTOMATIC, FULL, LIMITED, FULL};
  for (const Choice choice : {AUT, FUL, LIM})
    for (const bool inRequest : {false, true})
    {
      CRgbRange::Requests requests;
      EXPECT_FALSE(
          CRgbRange::Stage(choice, transport, requests, true, inRequest, true, false).value);
      // and who compresses: nobody, at "Full" (Kodi draws full range unless the choice is Limited
      // and the kernel does not limit; the DV bridge draws its own bytes either way)
      EXPECT_FALSE(CRgbRange::KernelLimits(transport));
    }
}

// Kodi's boolean "Use limited colour range" becomes the colour range once (Kodi's b4fd1ce)
TEST(TestRgbRange, TheBooleanSettingBecomesTheColourRange)
{
  EXPECT_EQ(CRgbRange::Migrated(true, true, AUT), LIM);
  // a colour range chosen already wins
  EXPECT_EQ(CRgbRange::Migrated(true, false, FUL), FUL);
  EXPECT_EQ(CRgbRange::Migrated(true, false, AUT), AUT);
  // the boolean off changes nothing
  EXPECT_EQ(CRgbRange::Migrated(false, true, AUT), AUT);
  EXPECT_EQ(CRgbRange::Migrated(false, false, LIM), LIM);
}

TEST(TestRgbRange, AValueThatIsNoChoiceIsAuto)
{
  EXPECT_EQ(CRgbRange::ChoiceOf(-1), AUT);
  EXPECT_EQ(CRgbRange::ChoiceOf(0), AUT);
  EXPECT_EQ(CRgbRange::ChoiceOf(1), FUL);
  EXPECT_EQ(CRgbRange::ChoiceOf(2), LIM);
  EXPECT_EQ(CRgbRange::ChoiceOf(3), AUT);
}

namespace
{
using HdrChoice = CRgbRange::HdrChoice;

/*!
 * The same output with the colour range of HDR (videoscreen.hadeshdrrange): the commits that start and
 * end the signalling of HDR allow a mode set, and those of the video between them do not
 */
struct HdrOutput : Output
{
  Choice sdr = AUT;
  HdrChoice hdrChoice = HdrChoice::SAME;
  bool hdr = false;
  int range = 0; //!< the values of the property that Kodi put in a request

  bool Compresses() const
  {
    return CRgbRange::KodiCompresses(applied < 0 ? sdr : CRgbRange::ChoiceOf(applied), connector);
  }

  void Commit(bool mayModeset)
  {
    // StageRgbRange()
    const auto now = CRgbRange::ChoiceNow(hdr, hdrChoice, sdr, connector, requests);
    if (CRgbRange::Settled(now.choice, connector, requests))
      applied = static_cast<int>(now.Applied());
    const auto step =
        CRgbRange::Stage(now.choice, connector, requests, false, false, mayModeset, videoPlays);
    bool refusedNow = false;
    if (step.value)
    {
      ++range;
      refusedNow = std::find(refused.begin(), refused.end(), *step.value) != refused.end();
      if (!refusedNow)
        connector.kernel = *step.value;
    }
    // RgbRangeCommitted()
    CRgbRange::Count(CRgbRange::AfterCommit(step.value, connector.kernel, refusedNow), step.value,
                     connector, requests, now.ofHdr);
    const auto after = CRgbRange::ChoiceNow(hdr, hdrChoice, sdr, connector, requests);
    if (CRgbRange::Settled(after.choice, connector, requests))
      applied = static_cast<int>(after.Applied());
  }

  void Signal(bool on)
  {
    hdr = on;
    videoPlays = on;
    Commit(true);
    Commit(false);
  }
};
} // namespace

TEST(TestRgbRange, HdrHasTheRangeOfSdrByDefault)
{
  for (const Choice sdr : {AUT, FUL, LIM})
  {
    HdrOutput out;
    out.sdr = sdr;
    out.Commit(true);
    const auto kernel = out.connector.kernel;
    const int range = out.range;
    out.Signal(true);
    out.Signal(false);
    EXPECT_EQ(out.connector.kernel, kernel);
    EXPECT_EQ(out.range, range);
    EXPECT_FALSE(out.Compresses());
  }
}

TEST(TestRgbRange, HdrHasItsOwnRange)
{
  for (const Choice sdr : {AUT, FUL, LIM})
    for (const HdrChoice choice : {HdrChoice::FULL, HdrChoice::LIMITED})
    {
      HdrOutput out;
      out.sdr = sdr;
      out.hdrChoice = choice;
      out.Commit(true);
      const auto kernel = out.connector.kernel;
      for (int video = 0; video < 2; ++video)
      {
        out.Signal(true);
        EXPECT_EQ(out.connector.kernel, choice == HdrChoice::FULL ? FULL : LIMITED);
        // the driver makes the range that it tells the display: Kodi draws full range
        EXPECT_FALSE(out.Compresses());
        // nor while a transport has "Full" on the connector meanwhile
        const auto held = std::exchange(out.connector.kernel, FULL);
        EXPECT_FALSE(out.Compresses() && choice == HdrChoice::LIMITED && sdr != LIM);
        out.connector.kernel = held;
        out.Signal(false);
        EXPECT_EQ(out.connector.kernel, kernel);
        EXPECT_FALSE(out.Compresses());
      }
      EXPECT_EQ(out.modeSets, 0); // both went with the commits of HDR
    }
}

TEST(TestRgbRange, ARefusedRangeOfHdrLeavesThatOfSdr)
{
  // the driver takes no "Limited 16:235": HDR goes out as SDR does, and what SDR asks is not touched
  HdrOutput out;
  out.sdr = FUL;
  out.hdrChoice = HdrChoice::LIMITED;
  out.refused = {LIMITED};
  out.Commit(true);
  for (int video = 0; video < 3; ++video)
  {
    out.Signal(true);
    EXPECT_FALSE(out.Compresses());
    out.Signal(false);
  }
  EXPECT_TRUE(out.requests.HdrGivenUp());
  EXPECT_FALSE(out.requests.GivenUp());
  EXPECT_EQ(out.connector.kernel, FULL);
  EXPECT_EQ(CRgbRange::ChoiceNow(true, HdrChoice::LIMITED, FUL, out.connector, out.requests),
            (CRgbRange::InEffect{FUL, false}));
  // another choice asks again
  out.requests.NewSetting();
  EXPECT_FALSE(out.requests.HdrGivenUp());

  // where Kodi compresses the range of SDR itself, the video opens with that and HDR keeps it
  HdrOutput own;
  own.sdr = LIM;
  own.hdrChoice = HdrChoice::FULL;
  own.refused = {LIMITED};
  own.Commit(true);
  own.Commit(true);
  own.Commit(true);
  EXPECT_TRUE(own.Compresses());
  own.Signal(true);
  EXPECT_TRUE(own.Compresses());
  EXPECT_EQ(own.connector.kernel, FULL);

  // and a connector without the property, or without one of its values, has no such setting
  CRgbRange::Connector none;
  EXPECT_FALSE(CRgbRange::HdrChoiceMade(none));
  CRgbRange::Connector noFull{AUTOMATIC, std::nullopt, LIMITED, AUTOMATIC};
  EXPECT_FALSE(CRgbRange::HdrChoiceMade(noFull));
  EXPECT_EQ(CRgbRange::ChoiceNow(true, HdrChoice::LIMITED, AUT, noFull, {}),
            (CRgbRange::InEffect{AUT, false}));
  EXPECT_EQ(CRgbRange::HdrChoiceOf(7), HdrChoice::SAME);
}
