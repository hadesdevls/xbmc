/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFollowDisplay.h"

#include <cstdint>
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

// Hades: the audio output of the display that Kodi uses, while the user has chosen none
// (OutputOfTheDisplay(), ChosenByUser(), and the identities of KODI::UTILS that it compares)

namespace
{
using ActiveAE::INTERNAL::ChosenByUser;
using ActiveAE::INTERNAL::DisplayOutputCandidate;
using ActiveAE::INTERNAL::DisplayOutputFound;
using ActiveAE::INTERNAL::OutputOfTheDisplay;
using KODI::UTILS::DisplayIdentity;

// The base blocks of the EDIDs of the two displays of a diagnostic of 2026-10-17 (an RX 7600 and
// an integrated AMD graphics chip): a Panasonic TV on card0 HDMI-A-1, and an "ISP Elite MK2" on
// card1 HDMI-A-2, the one of the two with audio data (/proc/asound/card0/eld#2.20 of the same
// diagnostic: "monitor_name ISP Elite MK2", "manufacture_id 0xa625", "product_id 0x1")
const std::vector<uint8_t> PANASONIC = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x34, 0xa9, 0x96, 0xa2, 0x02, 0x01, 0x01, 0x01,
    0x00, 0x20, 0x01, 0x03, 0x80, 0x80, 0x48, 0x78, 0x0a, 0xda, 0xff, 0xa3, 0x58, 0x4a, 0xa2, 0x29,
    0x17, 0x49, 0x4b, 0x20, 0x00, 0x00, 0x31, 0x40, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x08, 0xe8, 0x00, 0x30, 0xf2, 0x70, 0x5a, 0x80, 0xb0, 0x58,
    0x8a, 0x00, 0xba, 0x88, 0x21, 0x00, 0x00, 0x1e, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40,
    0x58, 0x2c, 0x45, 0x00, 0xba, 0x88, 0x21, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x50,
    0x61, 0x6e, 0x61, 0x73, 0x6f, 0x6e, 0x69, 0x63, 0x2d, 0x54, 0x56, 0x0a, 0x00, 0x00, 0x00, 0xfd,
    0x00, 0x17, 0x3d, 0x0f, 0x88, 0x3c, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0xc0};
const std::vector<uint8_t> ISP = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x25, 0xa6, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x1e, 0x01, 0x03, 0x80, 0x00, 0x00, 0x78, 0x0a, 0xe6, 0x95, 0xa3, 0x54, 0x4a, 0x99, 0x26,
    0x0f, 0x50, 0x54, 0xa1, 0x08, 0x00, 0x31, 0x40, 0x45, 0x40, 0x61, 0x40, 0x71, 0x40, 0x81, 0x80,
    0x01, 0x00, 0x01, 0x00, 0x01, 0x01, 0x04, 0x74, 0x00, 0x30, 0xf2, 0x70, 0x5a, 0x80, 0xb0, 0x58,
    0x8a, 0x00, 0x50, 0x1d, 0x74, 0x00, 0x00, 0x1e, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40,
    0x58, 0x2c, 0x45, 0x00, 0x50, 0x1d, 0x74, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x0f,
    0x90, 0x1e, 0x55, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfc,
    0x00, 0x49, 0x53, 0x50, 0x20, 0x45, 0x6c, 0x69, 0x74, 0x65, 0x20, 0x4d, 0x4b, 0x32, 0x01, 0xb8};

// An ELD as the HDA driver builds it from an EDID (HDA 1.0a, 7.3.3.34.1): version 2, CEA-861-D,
// the monitor name, one SAD, HDMI; bytes 16 to 19 are bytes 8 to 11 of the EDID
std::vector<uint8_t> EldOf(const std::vector<uint8_t>& edid, const std::string& name)
{
  std::vector<uint8_t> eld(20, 0);
  eld[0] = 2 << 3;
  eld[4] = static_cast<uint8_t>((3 << 5) | name.size());
  eld[5] = (1 << 4) | 0x02;
  eld[7] = 0x4f;
  for (int i = 0; i < 4; ++i)
    eld[16 + i] = edid[8 + i];
  eld.insert(eld.end(), name.begin(), name.end());
  for (const uint8_t sad : {0x09, 0x7f, 0x07})
    eld.push_back(sad);
  eld[2] = static_cast<uint8_t>((eld.size() - 4 + 3) / 4);
  return eld;
}

DisplayIdentity Edid(const std::vector<uint8_t>& edid, const std::string& model)
{
  DisplayIdentity id = KODI::UTILS::IdentityOfEdid(edid);
  id.model = model; // (the windowing system reads the name: EdidDisplayName())
  return id;
}

DisplayIdentity Eld(const std::vector<uint8_t>& edid, const std::string& name)
{
  const std::vector<uint8_t> eld = EldOf(edid, name);
  return KODI::UTILS::IdentityOfEld(eld.data(), eld.size());
}

DisplayOutputCandidate Out(FollowCandidate::Display display,
                           const DisplayIdentity& identity = {},
                           bool usable = true)
{
  DisplayOutputCandidate c;
  c.display = display;
  c.usable = usable;
  c.identity = identity;
  return c;
}

// The report of issue #6 (2026-10-25): an RTX 3090 with an LG C3 on its first HDMI output, the
// analog output of the sound chip of the board first in the list (Kodi's default). The LG's
// codes here are the ISP's: any display does.
std::vector<DisplayOutputCandidate> Issue6()
{
  return {Out(UNKNOWN), Out(UNKNOWN), Out(PRESENT, Eld(ISP, "ISP Elite MK2")), Out(ABSENT),
          Out(ABSENT), Out(ABSENT)};
}

// The diagnostic of 2026-10-17: two graphics chips, a display with audio data on each
std::vector<DisplayOutputCandidate> TwoDisplays()
{
  return {Out(UNKNOWN), Out(PRESENT, Eld(PANASONIC, "Panasonic-TV")), Out(ABSENT),
          Out(PRESENT, Eld(ISP, "ISP Elite MK2"))};
}
} // namespace

TEST(TestActiveAEFollowDisplay, TheEdidAndTheEldOfADisplayNameTheSameDisplay)
{
  const DisplayIdentity edid = Edid(ISP, "ISP Elite MK2");
  const DisplayIdentity eld = Eld(ISP, "ISP Elite MK2");
  EXPECT_EQ(0x25A6, edid.maker);
  EXPECT_EQ(0x0001, edid.product);
  // what ALSA read of the same display: the two bytes of the maker in the order of the ELD
  EXPECT_EQ(0xa625, static_cast<uint16_t>((eld.maker >> 8) | (eld.maker << 8)));
  EXPECT_EQ(0x1, eld.product);
  EXPECT_EQ(std::string("ISP Elite MK2"), eld.model);
  EXPECT_TRUE(KODI::UTILS::SameDisplay(edid, eld));
  EXPECT_EQ(std::string("MEI"), Edid(PANASONIC, "").MakerLetters());
  EXPECT_EQ(0xA296, Edid(PANASONIC, "").product);
  EXPECT_FALSE(KODI::UTILS::SameDisplay(edid, Eld(PANASONIC, "Panasonic-TV")));
  // the same codes with another name are another display; a name that one of them lacks is no
  // difference; spaces around a name are none either
  EXPECT_FALSE(KODI::UTILS::SameDisplay(edid, Eld(ISP, "ISP Elite MK3")));
  EXPECT_TRUE(KODI::UTILS::SameDisplay(Edid(ISP, ""), eld));
  EXPECT_TRUE(KODI::UTILS::SameDisplay(edid, Eld(ISP, " ISP Elite MK2 ")));
  DisplayIdentity onItsOutput = edid;
  onItsOutput.output = "HDMI-A-2";
  EXPECT_EQ(std::string("IMF ISP Elite MK2 (product 0x0001) on HDMI-A-2"),
            onItsOutput.Describe());
}

TEST(TestActiveAEFollowDisplay, AnEdidOrEldThatCannotBeTrustedNamesNoDisplay)
{
  std::vector<uint8_t> edid = ISP;
  edid[20] ^= 1; // the checksum no longer adds up
  EXPECT_FALSE(KODI::UTILS::IdentityOfEdid(edid).Known());
  const std::vector<uint8_t> half(ISP.begin(), ISP.begin() + 64);
  EXPECT_FALSE(KODI::UTILS::IdentityOfEdid(half).Known());
  std::vector<uint8_t> eld = EldOf(ISP, "ISP Elite MK2");
  eld[0] = 3 << 3; // a version that is not read
  EXPECT_FALSE(KODI::UTILS::IdentityOfEld(eld.data(), eld.size()).Known());
  EXPECT_FALSE(KODI::UTILS::IdentityOfEld(eld.data(), 19).Known());
  // an unknown display is no display that matches
  EXPECT_FALSE(KODI::UTILS::SameDisplay(DisplayIdentity{}, DisplayIdentity{}));
}

TEST(TestActiveAEFollowDisplay, TheOutputOfTheDisplayIsUsedInPlaceOfKodisDefault)
{
  DisplayOutputFound found = DisplayOutputFound::NONE;
  // Kodi's display known (GBM): the output whose ELD names it
  EXPECT_EQ(2, OutputOfTheDisplay(Issue6(), Edid(ISP, "ISP Elite MK2"), found));
  EXPECT_TRUE(found == DisplayOutputFound::ONE);
  // not known (another windowing system): the only output with a display
  EXPECT_EQ(2, OutputOfTheDisplay(Issue6(), DisplayIdentity{}, found));
  EXPECT_TRUE(found == DisplayOutputFound::ONE);
}

TEST(TestActiveAEFollowDisplay, WithTwoDisplaysTheOneKodiUsesDecides)
{
  DisplayOutputFound found = DisplayOutputFound::NONE;
  EXPECT_EQ(3, OutputOfTheDisplay(TwoDisplays(), Edid(ISP, "ISP Elite MK2"), found));
  EXPECT_TRUE(found == DisplayOutputFound::ONE);
  EXPECT_EQ(1, OutputOfTheDisplay(TwoDisplays(), Edid(PANASONIC, "Panasonic-TV"), found));
  EXPECT_TRUE(found == DisplayOutputFound::ONE);
  // Kodi's display not known: no guess between two
  EXPECT_EQ(-1, OutputOfTheDisplay(TwoDisplays(), DisplayIdentity{}, found));
  EXPECT_TRUE(found == DisplayOutputFound::SEVERAL);
  // two displays of one model: neither is known to be Kodi's
  std::vector<DisplayOutputCandidate> twins = TwoDisplays();
  twins[1] = Out(PRESENT, Eld(ISP, "ISP Elite MK2"));
  EXPECT_EQ(-1, OutputOfTheDisplay(twins, Edid(ISP, "ISP Elite MK2"), found));
  EXPECT_TRUE(found == DisplayOutputFound::SEVERAL);
}

TEST(TestActiveAEFollowDisplay, NoOtherDisplaysOutputIsTakenForKodisDisplay)
{
  DisplayOutputFound found = DisplayOutputFound::NONE;
  // Kodi on a monitor without audio, a TV with audio on another output: the TV's is not taken
  EXPECT_EQ(-1, OutputOfTheDisplay(Issue6(), Edid(PANASONIC, "Panasonic-TV"), found));
  EXPECT_TRUE(found == DisplayOutputFound::NOT_THIS_DISPLAY);
  // no display at all (the TV is off): nothing
  std::vector<DisplayOutputCandidate> off = Issue6();
  off[2].display = ABSENT;
  EXPECT_EQ(-1, OutputOfTheDisplay(off, Edid(ISP, "ISP Elite MK2"), found));
  EXPECT_TRUE(found == DisplayOutputFound::NONE);
  EXPECT_EQ(-1, OutputOfTheDisplay(off, DisplayIdentity{}, found));
  EXPECT_TRUE(found == DisplayOutputFound::NONE);
  // a driver that cannot tell is no display
  off[2].display = UNKNOWN;
  EXPECT_EQ(-1, OutputOfTheDisplay(off, DisplayIdentity{}, found));
  EXPECT_TRUE(found == DisplayOutputFound::NONE);
}

TEST(TestActiveAEFollowDisplay, OnlyAnOutputThatCanBeUsedIsTheDisplaysOutput)
{
  DisplayOutputFound found = DisplayOutputFound::NONE;
  // passthrough, and the display's output only takes PCM
  std::vector<DisplayOutputCandidate> outputs = TwoDisplays();
  outputs[3].usable = false;
  EXPECT_EQ(-1, OutputOfTheDisplay(outputs, Edid(ISP, "ISP Elite MK2"), found));
  EXPECT_TRUE(found == DisplayOutputFound::NOT_THIS_DISPLAY);
  // ... and with Kodi's display not known, it does not make two
  EXPECT_EQ(1, OutputOfTheDisplay(outputs, DisplayIdentity{}, found));
  EXPECT_TRUE(found == DisplayOutputFound::ONE);
}

TEST(TestActiveAEFollowDisplay, WhatTheUserChoseIsTheUsers)
{
  // Kodi's default is no choice, in any case
  EXPECT_FALSE(ChosenByUser("Default", ""));
  EXPECT_FALSE(ChosenByUser("default", ""));
  EXPECT_FALSE(ChosenByUser("", ""));
  // what was put there without the user, while the user has not changed it
  EXPECT_FALSE(ChosenByUser("ALSA:hdmi:CARD=NVidia,DEV=0", "ALSA:hdmi:CARD=NVidia,DEV=0"));
  // the user changed it after that
  EXPECT_TRUE(ChosenByUser("ALSA:@:CARD=PCH,DEV=0", "ALSA:hdmi:CARD=NVidia,DEV=0"));
  // a value from before this was kept (an earlier version): the user's, whatever it is
  EXPECT_TRUE(ChosenByUser("ALSA:@", ""));
  EXPECT_TRUE(ChosenByUser("ALSA:hdmi:CARD=NVidia,DEV=0", ""));
}
