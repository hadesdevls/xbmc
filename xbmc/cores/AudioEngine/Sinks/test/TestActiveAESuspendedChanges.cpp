/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESuspendedChanges.h"

#include <gtest/gtest.h>

using ActiveAE::INTERNAL::CEldAway;
using ActiveAE::INTERNAL::CSuspendedChanges;
using namespace std::chrono_literals;

// The start of every video on the owner's RTX 4080 SUPER (1.2.3, start-52): the change of mode
// cleared the ELD of the HDMI output and set it again, the same bytes. The outputs were listed again
// (537 and 543 ms, the audio stream not made meanwhile); now they are not.
TEST(TestActiveAESuspendedChanges, EldGoneAndBackAsListed)
{
  CSuspendedChanges changes;
  changes.Eld(false); // cleared: not as listed
  changes.Eld(true); // set again: every ELD as listed
  EXPECT_FALSE(changes.ListAgain());
  EXPECT_TRUE(changes.EldsBackAsListed());
}

// The ELD still away when the display is back: listed again (the event that brings it back comes
// later and is acted on as any other)
TEST(TestActiveAESuspendedChanges, EldStillAway)
{
  CSuspendedChanges changes;
  changes.Eld(false);
  EXPECT_TRUE(changes.ListAgain());
  EXPECT_FALSE(changes.EldsBackAsListed());
}

// Another display, or other audio data (the TV of 2026-10-21, a receiver switched on): listed again
TEST(TestActiveAESuspendedChanges, EldChanged)
{
  CSuspendedChanges changes;
  changes.Eld(true);
  changes.Eld(false);
  EXPECT_TRUE(changes.ListAgain());
}

// Any other device change (a card, a driver, the default device): listed again, whatever the ELDs
TEST(TestActiveAESuspendedChanges, OtherDeviceChange)
{
  CSuspendedChanges changes;
  changes.Eld(true);
  changes.Device();
  EXPECT_TRUE(changes.ListAgain());
  EXPECT_FALSE(changes.EldsBackAsListed());

  CSuspendedChanges before;
  before.Device();
  before.Eld(true);
  EXPECT_TRUE(before.ListAgain());
}

// Nothing came: nothing listed, and nothing said
TEST(TestActiveAESuspendedChanges, Nothing)
{
  CSuspendedChanges changes;
  EXPECT_FALSE(changes.ListAgain());
  EXPECT_FALSE(changes.EldsBackAsListed());
  EXPECT_FALSE(changes.Any());
}

// The display is back: what came is acted on and forgotten
TEST(TestActiveAESuspendedChanges, Reset)
{
  CSuspendedChanges changes;
  changes.Device();
  changes.Eld(false);
  changes.Reset();
  EXPECT_FALSE(changes.Any());
  EXPECT_FALSE(changes.ListAgain());
  changes.Eld(true);
  EXPECT_FALSE(changes.ListAgain());
}

namespace
{
using Event = CEldAway::Event;
using Then = CEldAway::Then;
const CEldAway::Clock::time_point T0{1000s};
} // namespace

// The first HDR metadata on i915: the ELD goes and is back, the same bytes: the output is opened again
// once, and nothing is listed; the wake-up of the wait, which comes later, does nothing
TEST(TestActiveAEEldAway, GoneAndBackAsListed)
{
  CEldAway eld;
  EXPECT_EQ(eld.Take(Event::AWAY, T0), Then::WAIT_FROM_NOW);
  EXPECT_TRUE(eld.Waiting());
  EXPECT_EQ(eld.Take(Event::AS_LISTED, T0 + 400ms), Then::OPEN_AGAIN);
  EXPECT_FALSE(eld.Waiting());
  EXPECT_EQ(eld.Take(Event::OVER, T0 + CEldAway::WAIT), Then::NOTHING);
}

// A display that was turned off: listed again once the wait is over, and once only
TEST(TestActiveAEEldAway, NotBack)
{
  CEldAway eld;
  EXPECT_EQ(eld.Take(Event::AWAY, T0), Then::WAIT_FROM_NOW);
  EXPECT_EQ(eld.Take(Event::AWAY, T0 + 500ms), Then::WAIT_ON);
  EXPECT_EQ(eld.Take(Event::OVER, T0 + CEldAway::WAIT), Then::LIST_AGAIN);
  EXPECT_FALSE(eld.Waiting());
  EXPECT_EQ(eld.Take(Event::OVER, T0 + 2 * CEldAway::WAIT), Then::NOTHING);
}

// Another display, or a device: at once, and the wait is over with it
TEST(TestActiveAEEldAway, SomethingElse)
{
  CEldAway eld;
  EXPECT_EQ(eld.Take(Event::OTHER, T0), Then::LIST_AGAIN);
  eld.Take(Event::AWAY, T0 + 1s);
  EXPECT_EQ(eld.Take(Event::OTHER, T0 + 1200ms), Then::LIST_AGAIN);
  EXPECT_FALSE(eld.Waiting());
  EXPECT_EQ(eld.Take(Event::OVER, T0 + 3s), Then::NOTHING);
}

// Every wait is a whole one, and one whose wake-up went elsewhere does not hold the next event for good
TEST(TestActiveAEEldAway, EachWaitWhole)
{
  CEldAway eld;
  EXPECT_EQ(eld.Take(Event::AWAY, T0), Then::WAIT_FROM_NOW);
  EXPECT_EQ(eld.Take(Event::AS_LISTED, T0 + 100ms), Then::OPEN_AGAIN);
  EXPECT_EQ(eld.Take(Event::AWAY, T0 + 1s), Then::WAIT_FROM_NOW);
  EXPECT_EQ(eld.Take(Event::AWAY, T0 + 1s + CEldAway::WAIT), Then::LIST_AGAIN);
  EXPECT_EQ(eld.Take(Event::AWAY, T0 + 9s), Then::WAIT_FROM_NOW);
  eld.End();
  EXPECT_FALSE(eld.Waiting());
  EXPECT_EQ(eld.Take(Event::AS_LISTED, T0 + 10s), Then::OPEN_AGAIN);
}
