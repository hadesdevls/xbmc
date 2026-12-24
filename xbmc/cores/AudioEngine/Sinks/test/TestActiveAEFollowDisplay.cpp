/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFollowDisplay.h"
#include "cores/AudioEngine/Utils/AECardPlace.h"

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

// Hades: the output that the sound of a configured HDMI output goes to, by the displays: the one
// it was chosen with (OutputForDisplayInUse(), RememberedDisplay), the one in use; decided as
// CActiveAESink::FollowDisplay() does, with FollowedDisplayOutput() after it

namespace
{
using ActiveAE::INTERNAL::DisplayInUseChoice;
using ActiveAE::INTERNAL::OutputForDisplayInUse;
using ActiveAE::INTERNAL::ParseRemembered;
using ActiveAE::INTERNAL::RememberedDisplay;
using ActiveAE::INTERNAL::RememberedText;
using ActiveAE::INTERNAL::SoundDisplays;

DisplayIdentity Display(const char* maker, uint16_t product, const char* model)
{
  DisplayIdentity id;
  id.maker = static_cast<uint16_t>(((maker[0] - 'A' + 1) << 10) | ((maker[1] - 'A' + 1) << 5) |
                                   (maker[2] - 'A' + 1));
  id.product = product;
  id.model = model;
  return id;
}

// The three displays of the session of 2026-11-12 (RTX 4080 SUPER): the LG C5 (its ELD, with the
// sound bar on its eARC, names the TV), the Samsung Odyssey G60SD, the LG UltraGear
const DisplayIdentity LG_C5 = Display("GSM", 0x83CD, "LG TV SSCR2");
const DisplayIdentity ODYSSEY = Display("SAM", 0x7377, "Odyssey G60SD");
const DisplayIdentity ULTRAGEAR = Display("GSM", 0x7798, "LG ULTRAGEAR");
const DisplayIdentity RECEIVER = Display("DON", 0x0041, "AVR-X3800H");

FollowCandidate Hdmi(const char* name, FollowCandidate::Display display,
                     const DisplayIdentity& identity = {}, bool usable = true)
{
  FollowCandidate c = Output(name, display, usable);
  c.family = "hdmi:NVidia";
  c.identity = display == PRESENT ? identity : DisplayIdentity{};
  return c;
}

// As CActiveAESink::FollowDisplay(): the displays first, then FollowedDisplayOutput()
int Decide(const std::vector<FollowCandidate>& outputs,
           const char* configured,
           const SoundDisplays& displays,
           DisplayInUseChoice& choice,
           const char* followed = "")
{
  const int byDisplays = OutputForDisplayInUse(outputs, configured, true, displays.remembered,
                                               displays.driven, displays.lightOthers, choice);
  return byDisplays >= 0 ? byDisplays
                         : FollowedDisplayOutput(outputs, configured, true, followed,
                                                 "hdmi:NVidia");
}

SoundDisplays Displays(const DisplayIdentity& remembered,
                       const DisplayIdentity& driven,
                       bool lightOthers = false)
{
  SoundDisplays d;
  d.remembered = remembered;
  d.driven = driven;
  d.lightOthers = lightOthers;
  return d;
}
} // namespace

TEST(TestActiveAEFollowDisplay, ThreeDisplaysTheSoundStaysWithTheDisplayInUse)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // When Kodi starts, all three are lit (the console): DEV=0, the number in the settings, is the
  // Odyssey that day. The sound goes to the LG C5, the display in use, not to the Odyssey.
  const std::vector<FollowCandidate> start = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY), Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT,
                                                              ULTRAGEAR),
      Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5), Hdmi("hdmi:CARD=NVidia,DEV=3", ABSENT)};
  EXPECT_EQ(2, Decide(start, "hdmi:CARD=NVidia,DEV=0", Displays(ODYSSEY, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // ... also before the setting was kept with its display (the first start of this version)
  EXPECT_EQ(2, Decide(start, "hdmi:CARD=NVidia,DEV=0", Displays({}, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // The monitors are off: the LG C5 is the only display
  const std::vector<FollowCandidate> on = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", ABSENT), Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT),
      Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5), Hdmi("hdmi:CARD=NVidia,DEV=3", ABSENT)};
  EXPECT_EQ(2, Decide(on, "hdmi:CARD=NVidia,DEV=0", Displays(ODYSSEY, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // An instant of a change of the display mode (no ELD anywhere): the output followed to stays,
  // never the Odyssey's number
  const std::vector<FollowCandidate> instant = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", ABSENT), Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT),
      Hdmi("hdmi:CARD=NVidia,DEV=2", ABSENT), Hdmi("hdmi:CARD=NVidia,DEV=3", ABSENT)};
  EXPECT_EQ(2, Decide(instant, "hdmi:CARD=NVidia,DEV=0", Displays(ODYSSEY, LG_C5), choice,
                      "hdmi:CARD=NVidia,DEV=2"));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  // The user moves the picture to the Odyssey in the settings: its sound goes there
  std::vector<FollowCandidate> moved = on;
  moved[0] = Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY);
  moved[2] = Hdmi("hdmi:CARD=NVidia,DEV=2", ABSENT);
  EXPECT_EQ(-1, Decide(moved, "hdmi:CARD=NVidia,DEV=0", Displays(ODYSSEY, ODYSSEY), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  // ... and with the TV's number in the settings, to the Odyssey all the same
  EXPECT_EQ(0, Decide(moved, "hdmi:CARD=NVidia,DEV=2", Displays(LG_C5, ODYSSEY), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
}

TEST(TestActiveAEFollowDisplay, ANumberThatIsAnotherDisplayTodayFollowsTheDisplay)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // Chosen as DEV=0 with the LG C5; in this start DEV=0 is the Odyssey, still lit, and the TV is
  // DEV=2
  const std::vector<FollowCandidate> outputs = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY), Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT),
      Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5)};
  EXPECT_EQ(2, Decide(outputs, "hdmi:CARD=NVidia,DEV=0", Displays(LG_C5, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // ... and with the display of the audio output kept on (Expert), the same
  EXPECT_EQ(2, Decide(outputs, "hdmi:CARD=NVidia,DEV=0", Displays(LG_C5, LG_C5, true), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // the number is that display today: nothing to change
  EXPECT_EQ(-1, Decide(outputs, "hdmi:CARD=NVidia,DEV=2", Displays(LG_C5, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, AReceiverOnItsOwnOutputOnlyWithTheExpertSetting)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // A receiver on DEV=1 of the card, in a setting that the user did not choose (Hades: a setting
  // the user chose keeps it, AChosenReceiverOnItsOwnOutputKeepsItsSound); the picture on the TV
  // on DEV=0
  const std::vector<FollowCandidate> outputs = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, LG_C5),
      Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, RECEIVER)};
  // the Expert setting on: the receiver stays the output (the windowing system keeps it lit)
  EXPECT_EQ(-1, Decide(outputs, "hdmi:CARD=NVidia,DEV=1", Displays(RECEIVER, LG_C5, true), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  // ... also while the receiver is off: the windowing system lights it, nothing is taken for it
  std::vector<FollowCandidate> receiverOff = outputs;
  receiverOff[1] = Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT);
  EXPECT_EQ(-1, OutputForDisplayInUse(receiverOff, "hdmi:CARD=NVidia,DEV=1", true, RECEIVER,
                                      LG_C5, true, choice));
  // ... and under another number now: that number
  const std::vector<FollowCandidate> swapped = {
      Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, RECEIVER),
      Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, LG_C5)};
  EXPECT_EQ(0, Decide(swapped, "hdmi:CARD=NVidia,DEV=1", Displays(RECEIVER, LG_C5, true), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // the Expert setting off (the default): only the TV is lit, and the sound goes to it
  EXPECT_EQ(0, Decide(outputs, "hdmi:CARD=NVidia,DEV=1", Displays(RECEIVER, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
}

TEST(TestActiveAEFollowDisplay, OneDisplayIsLeftAsItWas)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  const std::vector<FollowCandidate> one = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, LG_C5),
                                            Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT)};
  EXPECT_EQ(-1, Decide(one, "hdmi:CARD=NVidia,DEV=0", Displays(LG_C5, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  EXPECT_EQ(-1, Decide(one, "hdmi:CARD=NVidia,DEV=0", Displays({}, LG_C5), choice));
  // a number without a display: the display's output, as before
  EXPECT_EQ(0, Decide(one, "hdmi:CARD=NVidia,DEV=1", Displays({}, LG_C5), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
}

TEST(TestActiveAEFollowDisplay, NothingIsDecidedWithoutWhatItNeeds)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  const std::vector<FollowCandidate> two = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY),
                                            Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, LG_C5)};
  // the display in use not known (another windowing system)
  EXPECT_EQ(-1, OutputForDisplayInUse(two, "hdmi:CARD=NVidia,DEV=0", true, ODYSSEY, {}, false,
                                      choice));
  // the display in use has no output of its own (a monitor without audio): no other display's
  EXPECT_EQ(-1, OutputForDisplayInUse(two, "hdmi:CARD=NVidia,DEV=0", true, ODYSSEY, ULTRAGEAR,
                                      false, choice));
  // two displays of one model: neither is known to be the one in use
  const std::vector<FollowCandidate> twins = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY),
                                              Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, LG_C5),
                                              Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5)};
  EXPECT_EQ(-1, OutputForDisplayInUse(twins, "hdmi:CARD=NVidia,DEV=0", true, ODYSSEY, LG_C5,
                                      false, choice));
  // an output that is no HDMI or DisplayPort one (analog, USB)
  EXPECT_EQ(-1, OutputForDisplayInUse(two, "@:CARD=PCH,DEV=0", false, {}, LG_C5, false, choice));
  // an output of the display in use that cannot be used for this kind (passthrough)
  std::vector<FollowCandidate> pcmOnly = two;
  pcmOnly[1].usable = false;
  EXPECT_EQ(-1, OutputForDisplayInUse(pcmOnly, "hdmi:CARD=NVidia,DEV=0", true, ODYSSEY, LG_C5,
                                      false, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, TheRememberedDisplayIsKeptAsText)
{
  RememberedDisplay r;
  r.device = "ALSA:hdmi:CARD=NVidia,DEV=2";
  r.identity = LG_C5;
  const std::string text = RememberedText(r);
  EXPECT_EQ(std::string("1E6D 83CD 11 LG TV SSCR2ALSA:hdmi:CARD=NVidia,DEV=2"), text);
  const auto back = ParseRemembered(text);
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(r.device, back->device);
  EXPECT_TRUE(back->identity == LG_C5);
  // a name with spaces at its ends, or none
  r.identity.model = " LG ";
  EXPECT_EQ(std::string(" LG "), ParseRemembered(RememberedText(r))->identity.model);
  EXPECT_EQ(r.device, ParseRemembered(RememberedText(r))->device);
  r.identity.model = "";
  EXPECT_EQ(r.device, ParseRemembered(RememberedText(r))->device);
  EXPECT_EQ(std::string(""), ParseRemembered(RememberedText(r))->identity.model);
  // kept as the user chose it: a "+" first; the text from before is not
  EXPECT_FALSE(back->chosen);
  r.identity.model = "LG TV SSCR2";
  r.chosen = true;
  EXPECT_EQ(std::string("+1E6D 83CD 11 LG TV SSCR2ALSA:hdmi:CARD=NVidia,DEV=2"), RememberedText(r));
  const auto chosen = ParseRemembered(RememberedText(r));
  ASSERT_TRUE(chosen.has_value());
  EXPECT_TRUE(chosen->chosen);
  EXPECT_EQ(r.device, chosen->device);
  EXPECT_TRUE(chosen->identity == LG_C5);
  EXPECT_FALSE(ParseRemembered("+").has_value());
  EXPECT_FALSE(ParseRemembered("++1E6D 83CD 11 LG TV SSCR2ALSA:x").has_value());
  // what is not of that form names nothing
  EXPECT_FALSE(ParseRemembered("").has_value());
  EXPECT_FALSE(ParseRemembered("ALSA:hdmi:CARD=NVidia,DEV=2").has_value());
  EXPECT_FALSE(ParseRemembered("0000 83CD 0 ALSA:x").has_value());
  EXPECT_FALSE(ParseRemembered("1E6D 83CD 40 LG TV SSCR2").has_value());
  EXPECT_FALSE(ParseRemembered("1E6D 83CD 11 LG TV SSCR2").has_value());
}

// Hades: what the user chose wins while its device is there (issue #24, a report of 2026-11-26):
// the PC of that issue, an Intel board (its HDMI audio "HDA Intel PCH") with an AV receiver on
// its DisplayPort output, and an RTX 3050 with the LG TV. The audio setting names the Intel
// output; it was chosen when the TV was on that output, and the TV is on the NVIDIA card now.

namespace
{
using ActiveAE::INTERNAL::ChosenPortHasItsOwnDevice;
using ActiveAE::INTERNAL::OnlyOutputWith;
using ActiveAE::INTERNAL::RelearnedDisplay;

const DisplayIdentity PIONEER = Display("PIO", 0x1097, "AV Receiver");
const DisplayIdentity LG_B7 = Display("GSM", 0x0001, "LG TV");

FollowCandidate Card(const char* name,
                     const char* family,
                     FollowCandidate::Display display,
                     const DisplayIdentity& identity = {})
{
  FollowCandidate c = Output(name, display);
  c.family = family;
  c.identity = display == PRESENT ? identity : DisplayIdentity{};
  return c;
}

// The ALSA outputs of that PC as its kodi.log lists them (20:33:23), the analog ones left out
std::vector<FollowCandidate> Issue24(FollowCandidate::Display receiver = PRESENT)
{
  return {Card("hdmi:CARD=PCH,DEV=0", "hdmi:PCH", receiver, PIONEER),
          Card("hdmi:CARD=PCH,DEV=1", "hdmi:PCH", ABSENT),
          Card("hdmi:CARD=PCH,DEV=2", "hdmi:PCH", ABSENT),
          Card("hdmi:CARD=NVidia,DEV=0", "hdmi:NVidia", PRESENT, LG_B7),
          Card("hdmi:CARD=NVidia,DEV=1", "hdmi:NVidia", ABSENT),
          Card("hdmi:CARD=NVidia,DEV=2", "hdmi:NVidia", ABSENT),
          Card("hdmi:CARD=NVidia,DEV=3", "hdmi:NVidia", ABSENT)};
}

// A setting that the user chose; remembered kept when the user chose it (deliberate), or kept for
// a setting from before, the display its number had when it was first seen
int User(const std::vector<FollowCandidate>& outputs,
         const char* configured,
         const DisplayIdentity& remembered,
         const DisplayIdentity& driven,
         DisplayInUseChoice& choice,
         bool lightOthers = false,
         bool deliberate = true)
{
  return OutputForDisplayInUse(outputs, configured, true, remembered, driven, lightOthers, choice,
                               true, deliberate);
}
} // namespace

TEST(TestActiveAEFollowDisplay, Issue24TheChosenIntelOutputKeepsTheReceiver)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // 1.2.2: chosen with the TV, which is on the NVIDIA card now: the sound went to the TV
  EXPECT_EQ(-1, User(Issue24(), "hdmi:CARD=PCH,DEV=0", LG_B7, LG_B7, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
  // ... the same where the TV was kept for a setting from before
  EXPECT_EQ(-1, User(Issue24(), "hdmi:CARD=PCH,DEV=0", LG_B7, LG_B7, choice, false, false));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
  // ... as it still does for a setting that the user did not choose
  EXPECT_EQ(3, OutputForDisplayInUse(Issue24(), "hdmi:CARD=PCH,DEV=0", true, LG_B7, LG_B7, false,
                                     choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // the setting is kept with the receiver from now on, and then the receiver keeps it
  const auto relearned = RelearnedDisplay(Issue24(), "hdmi:CARD=PCH,DEV=0", LG_B7);
  ASSERT_TRUE(relearned.has_value());
  EXPECT_TRUE(KODI::UTILS::SameDisplay(*relearned, PIONEER));
  EXPECT_EQ(-1, User(Issue24(), "hdmi:CARD=PCH,DEV=0", PIONEER, LG_B7, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
  // the Expert setting on: the same output (the windowing system lights it for that setting)
  EXPECT_EQ(-1, User(Issue24(), "hdmi:CARD=PCH,DEV=0", PIONEER, LG_B7, choice, true));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, Issue24ThePassthroughSettingKeepsTheTv)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // the passthrough setting names the NVIDIA output, chosen when the receiver was on it: the TV
  // is there now, and it is the display in use
  EXPECT_EQ(-1, User(Issue24(), "hdmi:CARD=NVidia,DEV=0", PIONEER, LG_B7, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  const auto relearned = RelearnedDisplay(Issue24(), "hdmi:CARD=NVidia,DEV=0", PIONEER);
  ASSERT_TRUE(relearned.has_value());
  EXPECT_TRUE(KODI::UTILS::SameDisplay(*relearned, LG_B7));
}

TEST(TestActiveAEFollowDisplay, AChosenDeviceThatIsNotThereFollowsTheDisplayInUse)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // the receiver is off, or the output of the Intel card is off (no ELD): the TV's output, until
  // the receiver is there again
  EXPECT_EQ(3, User(Issue24(ABSENT), "hdmi:CARD=PCH,DEV=0", PIONEER, LG_B7, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // ... nothing is relearned without a device on the chosen output
  EXPECT_FALSE(RelearnedDisplay(Issue24(ABSENT), "hdmi:CARD=PCH,DEV=0", LG_B7).has_value());
  // ... and the display it was chosen with, alone on another card, is followed to (a laptop
  // started with its dedicated graphics only)
  EXPECT_EQ(3, User(Issue24(ABSENT), "hdmi:CARD=PCH,DEV=0", LG_B7, LG_B7, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // the Expert setting on: the chosen output stays meanwhile
  EXPECT_EQ(-1, User(Issue24(ABSENT), "hdmi:CARD=PCH,DEV=0", PIONEER, LG_B7, choice, true));
}

TEST(TestActiveAEFollowDisplay, AnotherNumberOfTheSameCardIsStillTheDisplayFollowed)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // the numbers of one card are given in the order the displays came: the user's choice is the
  // display, not the number (the session of 2026-11-12)
  const std::vector<FollowCandidate> outputs = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY),
                                                Hdmi("hdmi:CARD=NVidia,DEV=1", ABSENT),
                                                Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5)};
  EXPECT_EQ(2, User(outputs, "hdmi:CARD=NVidia,DEV=0", LG_C5, LG_C5, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  EXPECT_FALSE(RelearnedDisplay(outputs, "hdmi:CARD=NVidia,DEV=0", LG_C5).has_value());
  // ... also where that display is not the one in use: it is the user's choice
  EXPECT_EQ(2, User(outputs, "hdmi:CARD=NVidia,DEV=0", LG_C5, ODYSSEY, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // ... but a display kept for a setting from before, not the one in use, is not known to be the
  // user's: as before (the display in use is the Odyssey on the configured number)
  EXPECT_EQ(-1, User(outputs, "hdmi:CARD=NVidia,DEV=0", LG_C5, ODYSSEY, choice, false, false));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, ASettingFromBeforeKeptWithAMonitorStaysWithTheDisplayInUse)
{
  // the session of 2026-11-12, with the setting the user's: kept with the Odyssey (its number when
  // it was first seen), chosen for the TV. The sound goes to the TV, the display in use, and the
  // Odyssey is not lit for it
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  const std::vector<FollowCandidate> start = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, ODYSSEY),
                                              Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, ULTRAGEAR),
                                              Hdmi("hdmi:CARD=NVidia,DEV=2", PRESENT, LG_C5),
                                              Hdmi("hdmi:CARD=NVidia,DEV=3", ABSENT)};
  EXPECT_EQ(2, User(start, "hdmi:CARD=NVidia,DEV=0", ODYSSEY, LG_C5, choice, false, false));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // chosen so by the user since (the output chosen again): the Odyssey keeps it
  EXPECT_EQ(-1, User(start, "hdmi:CARD=NVidia,DEV=0", ODYSSEY, LG_C5, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
}

TEST(TestActiveAEFollowDisplay, AChosenReceiverOnItsOwnOutputKeepsItsSound)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // as AReceiverOnItsOwnOutputOnlyWithTheExpertSetting, chosen by the user: the receiver keeps
  // the sound with the Expert setting off too
  const std::vector<FollowCandidate> outputs = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, LG_C5),
                                                Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, RECEIVER)};
  EXPECT_EQ(-1, User(outputs, "hdmi:CARD=NVidia,DEV=1", RECEIVER, LG_C5, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
  // ... kept for a setting from before: as before, until the output is chosen again
  EXPECT_EQ(0, User(outputs, "hdmi:CARD=NVidia,DEV=1", RECEIVER, LG_C5, choice, false, false));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // ... under another number now: that number
  const std::vector<FollowCandidate> swapped = {Hdmi("hdmi:CARD=NVidia,DEV=0", PRESENT, RECEIVER),
                                                Hdmi("hdmi:CARD=NVidia,DEV=1", PRESENT, LG_C5)};
  EXPECT_EQ(0, User(swapped, "hdmi:CARD=NVidia,DEV=1", RECEIVER, LG_C5, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  // the chosen display is the one in use: nothing to say
  EXPECT_EQ(-1, User(outputs, "hdmi:CARD=NVidia,DEV=0", LG_C5, LG_C5, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, ThePortOfTheUserIsJudgedOnlyWhereItIsKnown)
{
  const std::vector<FollowCandidate> outputs = Issue24();
  const int tv = OnlyOutputWith(outputs, LG_B7);
  EXPECT_EQ(3, tv);
  EXPECT_TRUE(ChosenPortHasItsOwnDevice(outputs, 0, tv));
  // the same card: another number of the same port
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(outputs, 0, 1));
  // the configured output not there, or the display not found, or the same output
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(outputs, -1, tv));
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(outputs, 0, -1));
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(outputs, 3, 3));
  // a family that is not known, a display not known, an output that cannot be used
  std::vector<FollowCandidate> unknown = outputs;
  unknown[0].family.clear();
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(unknown, 0, tv));
  unknown = outputs;
  unknown[3].family.clear();
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(unknown, 0, tv));
  unknown = outputs;
  unknown[0].identity = DisplayIdentity{};
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(unknown, 0, tv));
  unknown = outputs;
  unknown[0].usable = false;
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(unknown, 0, tv));
  unknown = outputs;
  unknown[0].display = UNKNOWN;
  EXPECT_FALSE(ChosenPortHasItsOwnDevice(unknown, 0, tv));
  // two TVs of one model: neither is the one it was chosen with
  std::vector<FollowCandidate> twins = outputs;
  twins[4] = Card("hdmi:CARD=NVidia,DEV=1", "hdmi:NVidia", PRESENT, LG_B7);
  EXPECT_EQ(-1, OnlyOutputWith(twins, LG_B7));
  EXPECT_FALSE(RelearnedDisplay(twins, "hdmi:CARD=PCH,DEV=0", LG_B7).has_value());
  // nothing remembered, or the output has the display it was chosen with: nothing relearned
  EXPECT_FALSE(RelearnedDisplay(outputs, "hdmi:CARD=PCH,DEV=0", {}).has_value());
  EXPECT_FALSE(RelearnedDisplay(outputs, "hdmi:CARD=PCH,DEV=0", PIONEER).has_value());
  EXPECT_FALSE(RelearnedDisplay(outputs, "hdmi:CARD=PCH,DEV=7", LG_B7).has_value());
}

namespace
{
// Issue #43: an RX 7800 XT, an AV receiver on DEV=1 and a projector, the display in use, on DEV=3
const DisplayIdentity MARANTZ = Display("MJI", 0x0001, "marantz-AVR");
const DisplayIdentity XGIMI = Display("XGM", 0x0002, "XGIMI TV");
const char* AVR = "hdmi:CARD=HDMI,DEV=1";

std::vector<FollowCandidate> Issue43(FollowCandidate::Display receiver = PRESENT)
{
  return {Card(AVR, "hdmi:HDMI", receiver, MARANTZ),
          Card("hdmi:CARD=HDMI,DEV=3", "hdmi:HDMI", PRESENT, XGIMI)};
}

// the passthrough setting as the report's log is reached: DEV=1, the user's choice, kept with the
// projector (the display its number had when it was first seen), the display of the audio output
// kept on
SoundDisplays Passthrough43(bool lightOthers = true)
{
  SoundDisplays d;
  d.remembered = XGIMI;
  d.rememberedChosen = false;
  d.driven = XGIMI;
  d.lightOthers = lightOthers;
  d.chosenByUser = true;
  return d;
}

// the audio output setting: DEV=1, kept with the receiver as the user chose it
RememberedDisplay Audio43()
{
  RememberedDisplay r;
  r.device = std::string("ALSA:") + AVR;
  r.identity = MARANTZ;
  r.chosen = true;
  return r;
}

int Decide43(const std::vector<FollowCandidate>& outputs,
             const SoundDisplays& d,
             DisplayInUseChoice& choice)
{
  return OutputForDisplayInUse(outputs, AVR, true, d.remembered, d.driven, d.lightOthers, choice,
                               d.chosenByUser, d.rememberedChosen);
}
} // namespace

TEST(TestActiveAEFollowDisplay, Issue43TheLogOfTheReport)
{
  // the only state in which both displays are there and the passthrough output in use is DEV=3
  // while the audio output, on the same setting, is DEV=1
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  EXPECT_EQ(1, Decide43(Issue43(), Passthrough43(), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::REMEMBERED);
  SoundDisplays audio = Passthrough43();
  audio.remembered = MARANTZ;
  audio.rememberedChosen = true;
  EXPECT_EQ(-1, Decide43(Issue43(), audio, choice));
  // with nothing kept, or the receiver kept, the passthrough output would have stayed too
  SoundDisplays none = Passthrough43();
  none.remembered = {};
  EXPECT_EQ(-1, Decide43(Issue43(), none, choice));
  SoundDisplays receiver = Passthrough43();
  receiver.remembered = MARANTZ;
  EXPECT_EQ(-1, Decide43(Issue43(), receiver, choice));
}

TEST(TestActiveAEFollowDisplay, Issue43ThePassthroughSettingTakesTheChoiceOfTheAudioOutput)
{
  using ActiveAE::INTERNAL::TakeTheOtherSettingsChoice;
  const std::string device = std::string("ALSA:") + AVR;
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  for (const bool lightOthers : {true, false})
  {
    SoundDisplays d = Passthrough43(lightOthers);
    EXPECT_TRUE(TakeTheOtherSettingsChoice(d, device, Audio43(), true, true));
    EXPECT_TRUE(KODI::UTILS::SameDisplay(d.remembered, MARANTZ));
    EXPECT_TRUE(d.rememberedChosen);
    EXPECT_EQ(-1, Decide43(Issue43(), d, choice)) << lightOthers;
  }
  // (without it, with the setting off too, the passthrough output went to the projector)
  EXPECT_EQ(1, Decide43(Issue43(), Passthrough43(false), choice));
  // not taken: this setting's own display is the user's choice
  SoundDisplays own = Passthrough43();
  own.rememberedChosen = true;
  EXPECT_FALSE(TakeTheOtherSettingsChoice(own, device, Audio43(), true, true));
  EXPECT_TRUE(KODI::UTILS::SameDisplay(own.remembered, XGIMI));
  // ... the other setting names another output, is not the user's, keeps no display or one that
  // was not chosen, or keeps it for another output
  SoundDisplays d = Passthrough43();
  EXPECT_FALSE(TakeTheOtherSettingsChoice(d, device, Audio43(), false, true));
  EXPECT_FALSE(TakeTheOtherSettingsChoice(d, device, Audio43(), true, false));
  EXPECT_FALSE(TakeTheOtherSettingsChoice(d, device, std::nullopt, true, true));
  RememberedDisplay firstSeen = Audio43();
  firstSeen.chosen = false;
  EXPECT_FALSE(TakeTheOtherSettingsChoice(d, device, firstSeen, true, true));
  RememberedDisplay elsewhere = Audio43();
  elsewhere.device = "ALSA:hdmi:CARD=HDMI,DEV=3";
  EXPECT_FALSE(TakeTheOtherSettingsChoice(d, device, elsewhere, true, true));
  EXPECT_TRUE(KODI::UTILS::SameDisplay(d.remembered, XGIMI));
  EXPECT_FALSE(d.rememberedChosen);
}

TEST(TestActiveAEFollowDisplay, Issue43TheChosenOutputStaysWhileItsDisplayIsAway)
{
  using ActiveAE::INTERNAL::KeptWhileItsDisplayIsAway;
  const std::vector<FollowCandidate> away = Issue43(ABSENT);
  SoundDisplays d = Passthrough43();
  d.remembered = MARANTZ;
  d.rememberedChosen = true;
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // nothing decided by the displays (the receiver is on no output now) ...
  EXPECT_EQ(-1, Decide43(away, d, choice));
  // ... and the old rule took the projector, the only output with a display
  EXPECT_EQ(1, FollowedDisplayOutput(away, AVR, true, "", "hdmi:HDMI"));
  // chosen and kept on for its sound: it stays
  EXPECT_TRUE(KeptWhileItsDisplayIsAway(away, AVR, d));
  // not so without the setting that keeps it on, for a setting that the user did not choose, with
  // its display there, or for an output that is not listed at all (a graphics chip that is off)
  SoundDisplays dark = d;
  dark.lightOthers = false;
  EXPECT_FALSE(KeptWhileItsDisplayIsAway(away, AVR, dark));
  SoundDisplays automatic = d;
  automatic.chosenByUser = false;
  EXPECT_FALSE(KeptWhileItsDisplayIsAway(away, AVR, automatic));
  EXPECT_FALSE(KeptWhileItsDisplayIsAway(Issue43(), AVR, d));
  EXPECT_FALSE(KeptWhileItsDisplayIsAway(away, "hdmi:CARD=HDMI,DEV=5", d));
}

namespace
{
// Hades: a report of 2026-12-04 (1.3.1, AR glasses on USB-C, an Xreal Air 1): the EDID of the glasses
// declares no audio, and their sound is a USB sound card named "Air"; the setting named an HDMI output
// of the Radeon, kept with the TV it was first seen with (a Philips), which was away
DisplayIdentity Identity(uint16_t maker, uint16_t product, const char* model)
{
  DisplayIdentity d;
  d.maker = maker;
  d.product = product;
  d.model = model;
  return d;
}
const DisplayIdentity XREAL_AIR = Identity(0x3647, 0x3132, "Air"); // MRG
const DisplayIdentity PHILIPS_FTV = Identity(0x410C, 0x0000, "PHILIPS FTV"); // PHL

FollowCandidate Usb(const char* name, const char* card, bool usb = true)
{
  FollowCandidate c = Output(name, UNKNOWN);
  c.usbCard = usb;
  c.cardName = card;
  return c;
}

std::vector<FollowCandidate> Glasses()
{
  return {Output("hdmi:CARD=HDMI,DEV=0", ABSENT), Output("hdmi:CARD=NVidia,DEV=0", ABSENT),
          Usb("@:CARD=Generic_1,DEV=0", "HD-Audio Generic", false), Usb("@:CARD=Air,DEV=0", "Air")};
}

int Glasses(const std::vector<FollowCandidate>& outputs,
            const DisplayIdentity& driven,
            DisplayInUseChoice& choice)
{
  return OutputForDisplayInUse(outputs, "hdmi:CARD=NVidia,DEV=0", true, {}, driven, false, choice);
}
} // namespace

TEST(TestActiveAEFollowDisplay, ArGlassesOnUsbHaveTheSoundOfTheDisplayInUse)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // the setting from before, kept with the TV that is away (not the user's choice)
  EXPECT_EQ(3, OutputForDisplayInUse(Glasses(), "hdmi:CARD=HDMI,DEV=2", true, PHILIPS_FTV,
                                     XREAL_AIR, false, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // ... and the output with nothing on it that Kodi fell back to
  EXPECT_EQ(3, Glasses(Glasses(), XREAL_AIR, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // the names compared with the case aside
  EXPECT_EQ(3, Glasses(Glasses(), Identity(0x3647, 0x3132, "AIR"), choice));
}

TEST(TestActiveAEFollowDisplay, OnlyTheUsbCardOfTheNameOfTheDisplayIsItsSound)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // a card of that name that is not a USB one
  std::vector<FollowCandidate> outputs = Glasses();
  outputs[3].usbCard = false;
  EXPECT_EQ(-1, Glasses(outputs, XREAL_AIR, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  // a USB card of another name
  outputs = Glasses();
  outputs[3].cardName = "USB Audio";
  EXPECT_EQ(-1, Glasses(outputs, XREAL_AIR, choice));
  // another output of the card than its default one
  outputs = Glasses();
  outputs[3].name = "surround21:CARD=Air,DEV=0";
  EXPECT_EQ(-1, Glasses(outputs, XREAL_AIR, choice));
  // two such cards
  outputs = Glasses();
  outputs.push_back(Usb("@:CARD=Air_1,DEV=0", "Air"));
  EXPECT_EQ(-1, Glasses(outputs, XREAL_AIR, choice));
  // a display that gives itself no name
  EXPECT_EQ(-1, Glasses(Glasses(), Identity(0x3647, 0x3132, ""), choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
}

TEST(TestActiveAEFollowDisplay, ADisplayWithSoundOnItsOwnOutputKeepsIt)
{
  DisplayInUseChoice choice = DisplayInUseChoice::NONE;
  // its output by its ELD
  std::vector<FollowCandidate> outputs = Glasses();
  outputs[0] = Card("hdmi:CARD=HDMI,DEV=0", "hdmi:HDMI", PRESENT, XREAL_AIR);
  EXPECT_EQ(0, Glasses(outputs, XREAL_AIR, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::DISPLAY_IN_USE);
  // two outputs that have it by their ELD: neither, and not the USB card either
  outputs[1] = Card("hdmi:CARD=NVidia,DEV=0", "hdmi:NVidia", PRESENT, XREAL_AIR);
  EXPECT_EQ(-1, OutputForDisplayInUse(outputs, "hdmi:CARD=HDMI,DEV=2", true, {}, XREAL_AIR, false,
                                      choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::NONE);
  // the output that the user chose, its display there: kept
  outputs = Glasses();
  outputs[0] = Card("hdmi:CARD=HDMI,DEV=0", "hdmi:HDMI", PRESENT, PHILIPS_FTV);
  EXPECT_EQ(-1, User(outputs, "hdmi:CARD=HDMI,DEV=0", PHILIPS_FTV, XREAL_AIR, choice));
  EXPECT_TRUE(choice == DisplayInUseChoice::USER_OUTPUT);
}

// Where a sound card is, by the way of its device in sysfs (CAESinkALSA::EnumerateDevice() reads it
// for each card): what tells the USB sound card of AR glasses from the others
TEST(TestActiveAEFollowDisplay, ASoundCardOnUsbIsKnownByTheBusOnItsWay)
{
  using AE::CARD_PLACE::PlaceOf;
  // glasses on the USB controller of a Ryzen APU (the way of their interfaces in the dmesg of a
  // report with 1.3.1: ".../0000:66:00.3/usb5/5-1/5-1:1.6")
  AE::CARD_PLACE::Place place =
      PlaceOf("/sys/devices/pci0000:00/0000:00:08.3/0000:66:00.3/usb5/5-1/5-1:1.0");
  EXPECT_TRUE(place.onUsb);
  EXPECT_EQ("/sys/devices/pci0000:00/0000:00:08.3/0000:66:00.3", place.pciDevice);
  // behind a hub
  place = PlaceOf("/sys/devices/pci0000:00/0000:00:14.0/usb3/3-2/3-2.4/3-2.4:1.0");
  EXPECT_TRUE(place.onUsb);
  EXPECT_EQ("/sys/devices/pci0000:00/0000:00:14.0", place.pciDevice);
  // on a USB controller that is no PCI device
  place = PlaceOf("/sys/devices/platform/soc/dwc3.0/usb1/1-1/1-1:1.0");
  EXPECT_TRUE(place.onUsb);
  EXPECT_EQ("", place.pciDevice);
}

TEST(TestActiveAEFollowDisplay, ASoundCardOfTheGraphicsOrOfTheBoardIsNoUsbOne)
{
  using AE::CARD_PLACE::PlaceOf;
  // the HD Audio controller of an NVIDIA card: the nearest PCI device, not the port above it
  AE::CARD_PLACE::Place place = PlaceOf("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.1");
  EXPECT_FALSE(place.onUsb);
  EXPECT_EQ("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.1", place.pciDevice);
  // a SOF machine driver: a platform device under the controller
  place = PlaceOf("/sys/devices/pci0000:00/0000:00:1f.3/skl_hda_dsp_generic");
  EXPECT_FALSE(place.onUsb);
  EXPECT_EQ("/sys/devices/pci0000:00/0000:00:1f.3", place.pciDevice);
}

TEST(TestActiveAEFollowDisplay, OnlyTheRootHubOfABusNamesAUsbBus)
{
  using AE::CARD_PLACE::IsUsbBus;
  EXPECT_TRUE(IsUsbBus("usb3"));
  EXPECT_TRUE(IsUsbBus("usb12"));
  EXPECT_FALSE(IsUsbBus("usb"));
  EXPECT_FALSE(IsUsbBus("usb3-port1"));
  EXPECT_FALSE(IsUsbBus("usbmisc"));
  EXPECT_FALSE(IsUsbBus("3-2.4"));
}
