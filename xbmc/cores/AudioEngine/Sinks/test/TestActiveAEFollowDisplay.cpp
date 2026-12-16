/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFollowDisplay.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using ActiveAE::INTERNAL::FollowCandidate;
using ActiveAE::INTERNAL::FollowedDisplayOutput;
using ActiveAE::INTERNAL::OutputForSetting;

namespace
{
constexpr auto PRESENT = FollowCandidate::Display::PRESENT;
constexpr auto ABSENT = FollowCandidate::Display::ABSENT;
constexpr auto UNKNOWN = FollowCandidate::Display::UNKNOWN;

FollowCandidate Output(const char* name, FollowCandidate::Display display, bool usable = true)
{
  FollowCandidate c;
  c.name = name;
  c.display = display;
  c.usable = usable;
  return c;
}

// The outputs of the ALSA driver of a laptop started with its dedicated graphics only, as a
// report of 2026-10-17 lists them: the HDMI output of the integrated graphics
// ("hdmi:CARD=PCH,DEV=0", chosen in an earlier start) is not there; the TV is on the first output
// of the NVIDIA graphics.
std::vector<FollowCandidate> ZBook()
{
  return {Output("@", UNKNOWN), Output("@:CARD=PCH,DEV=0", UNKNOWN),
          Output("hdmi:CARD=NVidia,DEV=0", PRESENT), Output("hdmi:CARD=NVidia,DEV=1", ABSENT),
          Output("hdmi:CARD=NVidia,DEV=2", ABSENT), Output("hdmi:CARD=NVidia,DEV=3", ABSENT)};
}

// Two graphics chips with HDMI outputs, the TV on the NVIDIA one
std::vector<FollowCandidate> TwoChips()
{
  return {Output("hdmi:CARD=NVidia,DEV=0", PRESENT), Output("hdmi:CARD=NVidia,DEV=1", ABSENT),
          Output("hdmi:CARD=Generic,DEV=0", ABSENT), Output("hdmi:CARD=Generic,DEV=1", ABSENT)};
}
} // namespace

TEST(TestActiveAEFollowDisplay, AConfiguredOutputWithADisplayStays)
{
  EXPECT_EQ(-1, FollowedDisplayOutput(TwoChips(), "hdmi:CARD=NVidia,DEV=0", true, ""));
}

TEST(TestActiveAEFollowDisplay, AnOutputWithoutADisplayFollowsTheOnlyOneWithADisplay)
{
  // the setting on the HDMI output of the other graphics chip
  EXPECT_EQ(0, FollowedDisplayOutput(TwoChips(), "hdmi:CARD=Generic,DEV=0", true, ""));
}

TEST(TestActiveAEFollowDisplay, AnOutputWhoseDriverCannotTellStays)
{
  std::vector<FollowCandidate> outputs = TwoChips();
  outputs[2].display = UNKNOWN;
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true, ""));
}

TEST(TestActiveAEFollowDisplay, SeveralDisplaysLeaveTheChoiceToTheUser)
{
  std::vector<FollowCandidate> outputs = TwoChips();
  outputs[1].display = PRESENT;
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true, ""));
  // ... also for an output that is not there
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=PCH,DEV=0", true, ""));
  // ... and an output that was followed before is not kept then
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true,
                                      "hdmi:CARD=Generic,DEV=1"));
}

TEST(TestActiveAEFollowDisplay, OnlyAnOutputThatCanBeUsedCounts)
{
  // passthrough: the output with the display cannot pass through (an analog one, or only PCM)
  std::vector<FollowCandidate> outputs = TwoChips();
  outputs[0].usable = false;
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true, ""));
  // ... and a second display that cannot be used does not make two
  outputs = TwoChips();
  outputs[1].display = PRESENT;
  outputs[1].usable = false;
  EXPECT_EQ(0, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true, ""));
}

TEST(TestActiveAEFollowDisplay, WithoutADisplayTheOutputThatWasFollowedStays)
{
  std::vector<FollowCandidate> outputs = TwoChips();
  outputs[0].display = ABSENT; // the TV is off
  EXPECT_EQ(0, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true,
                                     "hdmi:CARD=NVidia,DEV=0"));
  // nothing was followed: the configured one
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true, ""));
  // what was followed is the configured one, or not there, or cannot be used: the configured one
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true,
                                      "hdmi:CARD=Generic,DEV=0"));
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true,
                                      "hdmi:CARD=NVidia,DEV=9"));
  outputs[0].usable = false;
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=Generic,DEV=0", true,
                                      "hdmi:CARD=NVidia,DEV=0"));
}

TEST(TestActiveAEFollowDisplay, AnHdmiOutputThatIsNotThereFollowsTheOnlyDisplay)
{
  // the report of 2026-10-17: the TV's output, not the analog one that Kodi validated it to
  EXPECT_EQ(2, FollowedDisplayOutput(ZBook(), "hdmi:CARD=PCH,DEV=0", true, ""));
}

TEST(TestActiveAEFollowDisplay, AnHdmiOutputThatIsNotThereWithoutADisplayAnywhere)
{
  std::vector<FollowCandidate> outputs = ZBook();
  outputs[2].display = ABSENT;
  // nothing followed before: the configured one (Kodi validates it, as before)
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=PCH,DEV=0", true, ""));
  // followed before: that one, while the TV is off
  EXPECT_EQ(2, FollowedDisplayOutput(outputs, "hdmi:CARD=PCH,DEV=0", true,
                                     "hdmi:CARD=NVidia,DEV=0"));
}

TEST(TestActiveAEFollowDisplay, AnOutputThatIsNotThereAndIsNoDisplayOutputStays)
{
  // a USB sound card that is unplugged: Kodi's own validation, as before
  EXPECT_EQ(-1, FollowedDisplayOutput(ZBook(), "@:CARD=Device,DEV=0", false, ""));
  EXPECT_EQ(-1, FollowedDisplayOutput(ZBook(), "@:CARD=Device,DEV=0", false,
                                      "hdmi:CARD=NVidia,DEV=0"));
}

TEST(TestActiveAEFollowDisplay, ADriverWithoutOutputs)
{
  EXPECT_EQ(-1, FollowedDisplayOutput({}, "hdmi:CARD=PCH,DEV=0", true, ""));
}

using ActiveAE::INTERNAL::FamilyListed;
using ActiveAE::INTERNAL::OutputFamily;

namespace
{
// The outputs of the ALSA driver as they are listed on the PC of the user (session of
// 2026-10-17): the TV on the first HDMI output of the NVIDIA card, monitors on the second and
// third, the fourth without a display; the analog output of a USB headset
std::vector<FollowCandidate> Nvidia(bool tvListed)
{
  std::vector<FollowCandidate> outputs;
  if (tvListed)
    outputs.push_back(Output("hdmi:CARD=NVidia,DEV=0", PRESENT));
  outputs.push_back(Output("hdmi:CARD=NVidia,DEV=1", PRESENT));
  outputs.push_back(Output("hdmi:CARD=NVidia,DEV=2", PRESENT));
  outputs.push_back(Output("hdmi:CARD=NVidia,DEV=3", ABSENT));
  outputs.push_back(Output("@:CARD=G,DEV=0", UNKNOWN));
  for (auto& output : outputs)
    output.family = OutputFamily(output.name, "");
  return outputs;
}

const std::string TV = "ALSA:hdmi:CARD=NVidia,DEV=0|HDA NVidia";
const std::string MONITOR = "ALSA:hdmi:CARD=NVidia,DEV=1|HDA NVidia";
// The setting of that session, started with the dedicated graphics only: the HDMI output of the
// integrated graphics (the card "HDMI") is not there; the sink fell back to the first output of the
// list, the TV
const std::string NOT_THERE = "ALSA:hdmi:CARD=HDMI,DEV=0|HDA ATI";
} // namespace

TEST(TestActiveAEFollowDisplay, AnOutputFamilyIsItsKindOnItsCard)
{
  EXPECT_EQ("hdmi:NVidia", OutputFamily("hdmi:CARD=NVidia,DEV=3", "HDA NVidia"));
  EXPECT_EQ("@:PCH", OutputFamily("@:CARD=PCH,DEV=0", "HDA Intel PCH"));
  EXPECT_EQ("iec958:Audio", OutputFamily("iec958:CARD=Audio,DEV=1", "USB Audio"));
  // (no card in the name: the friendly name, which is the card's)
  EXPECT_EQ("Default", OutputFamily("Default", "Default"));
  EXPECT_EQ("Bluetooth", OutputFamily("bluez_sink.00_11.a2dp_sink", "Bluetooth"));
  EXPECT_EQ("", OutputFamily("@", ""));
  // ("CARD=" only as a parameter of its own)
  EXPECT_EQ("HDA", OutputFamily("hdmi:XCARD=NVidia,DEV=0", "HDA"));
}

TEST(TestActiveAEFollowDisplay, AnEmptyFamilyIsNeverListed)
{
  std::vector<FollowCandidate> outputs = ZBook();
  EXPECT_FALSE(FamilyListed(outputs, ""));
  EXPECT_TRUE(FamilyListed(Nvidia(false), "hdmi:NVidia"));
  EXPECT_FALSE(FamilyListed(Nvidia(false), "hdmi:HDMI"));
}

TEST(TestActiveAEFollowDisplay, APortMissingBesideItsCardIsNotFollowed)
{
  // The output of the TV was not listed (it could not be opened then), and a monitor is on another
  // output of the same card, the only one with a display: that is another display
  std::vector<FollowCandidate> outputs = Nvidia(false);
  outputs[1].display = ABSENT;
  EXPECT_EQ(-1, FollowedDisplayOutput(outputs, "hdmi:CARD=NVidia,DEV=0", true, "", "hdmi:NVidia"));
  // (the same outputs, with the HDMI output of a card that is not there: followed)
  EXPECT_EQ(0, FollowedDisplayOutput(outputs, "hdmi:CARD=HDMI,DEV=0", true, "", "hdmi:HDMI"));
}

TEST(TestActiveAEFollowDisplay, TheHDMIOfAChipThatIsOffIsFollowedBesideTheAnalogOfItsCard)
{
  // The laptop of 2026-10-17: the analog output of the sound chip ("@:CARD=PCH") is there, the
  // HDMI output of the integrated graphics on that chip is not
  std::vector<FollowCandidate> outputs = ZBook();
  for (auto& output : outputs)
    output.family = OutputFamily(output.name, "");
  EXPECT_EQ(2, FollowedDisplayOutput(outputs, "hdmi:CARD=PCH,DEV=0", true, "", "hdmi:PCH"));
}

TEST(TestActiveAEFollowDisplay, AConfiguredOutputThatIsNotThereIsTheOneTheSinkFellBackTo)
{
  EXPECT_EQ(TV, OutputForSetting(NOT_THERE, NOT_THERE, true, false, TV));
}

TEST(TestActiveAEFollowDisplay, APortMissingBesideItsCardStaysTheOutput)
{
  // the sink would fall back to the monitor: the TV's output stays, and is tried as it is
  EXPECT_EQ(TV, OutputForSetting(TV, TV, true, true, MONITOR));
}

TEST(TestActiveAEFollowDisplay, AConfiguredOutputThatIsThereStays)
{
  EXPECT_EQ(TV, OutputForSetting(TV, TV, false, false, MONITOR));
}

TEST(TestActiveAEFollowDisplay, AnOutputFollowedToIsKept)
{
  EXPECT_EQ(MONITOR, OutputForSetting(NOT_THERE, MONITOR, true, false, TV));
}

TEST(TestActiveAEFollowDisplay, NoOutputListedKeepsTheConfiguredOne)
{
  // (no output listed at all: the engine opens what it can, as before)
  EXPECT_EQ(NOT_THERE, OutputForSetting(NOT_THERE, NOT_THERE, true, false, ""));
}
