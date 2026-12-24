/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBeyondEld.h"
#include "cores/AudioEngine/Utils/AEChannelsBeyondEld.h"

#include <string>

#include <gtest/gtest.h>

using namespace AE::PCM;
using namespace ActiveAE::INTERNAL;

namespace
{
KODI::UTILS::DisplayIdentity Display(uint16_t maker, uint16_t product, const char* model)
{
  KODI::UTILS::DisplayIdentity identity;
  identity.maker = maker;
  identity.product = product;
  identity.model = model;
  return identity;
}
// the adaptor of issue #41 is not known by name: two displays of the reports stand for it
const KODI::UTILS::DisplayIdentity LG = Display(0x1E6D, 0xC0A0, "LG TV SSCR2");
const KODI::UTILS::DisplayIdentity OTHER = Display(0x3E8D, 0x0001, "HISENSE");
} // namespace

TEST(TestActiveAEBeyondEld, TheValueOfTheControl)
{
  // the kernel takes 0 and 3 to 8
  EXPECT_EQ(0u, BeyondEldValue(0));
  EXPECT_EQ(0u, BeyondEldValue(1));
  EXPECT_EQ(0u, BeyondEldValue(2));
  for (unsigned int c = 3; c <= 8; ++c)
    EXPECT_EQ(c, BeyondEldValue(c));
  EXPECT_EQ(0u, BeyondEldValue(9));
}

TEST(TestActiveAEBeyondEld, TheStepsOfAnOpen)
{
  // asked: written before (open again), and 0 back once open
  EXPECT_EQ((BeyondEldSteps{true, 6, true}), StepsForOpen(true, 0, 6));
  // already held (an open right after another): not written again, 0 back once open
  EXPECT_EQ((BeyondEldSteps{false, 6, true}), StepsForOpen(true, 6, 6));
  // nothing asked, and 0 held: nothing done (every output, every day)
  EXPECT_EQ((BeyondEldSteps{false, 0, false}), StepsForOpen(true, 0, 0));
  // nothing asked, and something held (Kodi stopped in between): 0, and open again
  EXPECT_EQ((BeyondEldSteps{true, 0, false}), StepsForOpen(true, 8, 0));
  // stereo asked: nothing beyond any display
  EXPECT_EQ((BeyondEldSteps{false, 0, false}), StepsForOpen(true, 0, 2));
  // no control (another kernel, a card that is not HDMI): nothing
  EXPECT_EQ((BeyondEldSteps{}), StepsForOpen(false, 0, 6));
}

TEST(TestActiveAEBeyondEld, WhatTheEngineAsks)
{
  CChannelsBeyondEld::Clear();
  EXPECT_EQ(0u, CChannelsBeyondEld::Get("hdmi:CARD=NVidia,DEV=1"));
  CChannelsBeyondEld::Set("hdmi:CARD=NVidia,DEV=1", 6);
  EXPECT_EQ(6u, CChannelsBeyondEld::Get("hdmi:CARD=NVidia,DEV=1"));
  EXPECT_EQ(0u, CChannelsBeyondEld::Get("hdmi:CARD=NVidia,DEV=0"));
  CChannelsBeyondEld::Set("hdmi:CARD=NVidia,DEV=1", 0);
  EXPECT_EQ(0u, CChannelsBeyondEld::Get("hdmi:CARD=NVidia,DEV=1"));
  CChannelsBeyondEld::Set("hdmi:CARD=NVidia,DEV=1", 8);
  CChannelsBeyondEld::Clear();
  EXPECT_EQ(0u, CChannelsBeyondEld::Get("hdmi:CARD=NVidia,DEV=1"));
}

TEST(TestActiveAEBeyondEld, TheOutputItIsKeptFor)
{
  // with its display, and without one
  const BeyondEldOutput withDisplay{"ALSA:hdmi:CARD=NVidia,DEV=1", LG};
  const std::optional<BeyondEldOutput> read = ParseBeyondEld(BeyondEldText(withDisplay));
  ASSERT_TRUE(read);
  EXPECT_EQ(withDisplay.device, read->device);
  EXPECT_TRUE(KODI::UTILS::SameDisplay(LG, read->identity));
  const BeyondEldOutput bare{"ALSA:hdmi:CARD=NVidia,DEV=1", {}};
  EXPECT_EQ("@ALSA:hdmi:CARD=NVidia,DEV=1", BeyondEldText(bare));
  const std::optional<BeyondEldOutput> readBare = ParseBeyondEld(BeyondEldText(bare));
  ASSERT_TRUE(readBare);
  EXPECT_EQ(bare.device, readBare->device);
  EXPECT_FALSE(readBare->identity.Known());
  // nothing kept
  EXPECT_FALSE(ParseBeyondEld(""));
  EXPECT_FALSE(ParseBeyondEld("@"));
  EXPECT_FALSE(ParseBeyondEld("not a kept output"));
}

TEST(TestActiveAEBeyondEld, OnlyForThatOutputAndItsDisplay)
{
  const std::string nvidia = "ALSA:hdmi:CARD=NVidia,DEV=1";
  const BeyondEldOutput kept{nvidia, LG};
  EXPECT_EQ(BeyondEldWhy::APPLIES, BeyondEldApplies(kept, nvidia, LG));
  // its display away for a moment (a change of display mode): the same output
  EXPECT_EQ(BeyondEldWhy::APPLIES, BeyondEldApplies(kept, nvidia, {}));
  // another output, or another display on it
  EXPECT_EQ(BeyondEldWhy::OTHER_OUTPUT, BeyondEldApplies(kept, "ALSA:hdmi:CARD=NVidia,DEV=0", LG));
  EXPECT_EQ(BeyondEldWhy::OTHER_DISPLAY, BeyondEldApplies(kept, nvidia, OTHER));
  // kept without a display: that output, whatever display
  EXPECT_EQ(BeyondEldWhy::APPLIES, BeyondEldApplies({nvidia, {}}, nvidia, OTHER));
  // no output in use
  EXPECT_EQ(BeyondEldWhy::NO_OUTPUT, BeyondEldApplies(kept, ":", LG));
  EXPECT_EQ(BeyondEldWhy::NO_OUTPUT, BeyondEldApplies(kept, "", LG));
}
