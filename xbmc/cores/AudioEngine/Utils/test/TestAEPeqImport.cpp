/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqImport.h"

#include <future>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
constexpr Limits LIMITS{6, 20, 0.1, 20, 18, -60, 0};
const Output OUTPUT{0, 11, 48000, {AE_CH_FL, AE_CH_FR}};
const std::string FIRST = "Channel: R\nPreamp: -10 dB";

Import::Result Load(const Selection::Ticket& ticket, const std::string& text)
{
  std::istringstream input(text);
  return ticket->Load(input, text.size());
}

TEST(TestAEPeqImport, RequiresTheWholeFileIncludingTheLastByte)
{
  Selection selection;
  selection.Bind(OUTPUT);
  auto read = [&](uint64_t length) {
    std::istringstream file(FIRST);
    return selection.Begin(LIMITS)->Load(file, length);
  };
  EXPECT_EQ(InputError::EXTRA_DATA, std::get<InputError>(read(FIRST.size() - 1)));
  EXPECT_EQ(InputError::SHORT_READ, std::get<InputError>(read(FIRST.size() + 1)));
  EXPECT_EQ(InputError::TOO_LARGE, std::get<InputError>(read(UINT64_MAX)));
  std::istringstream bad(FIRST);
  bad.setstate(std::ios::badbit);
  EXPECT_EQ(InputError::UNREADABLE,
            std::get<InputError>(selection.Begin(LIMITS)->Load(bad, FIRST.size())));
  const auto limit = std::string(MAX_BYTES - FIRST.size(), '\n') + FIRST;
  std::istringstream extra(limit + "x");
  EXPECT_EQ(InputError::EXTRA_DATA,
            std::get<InputError>(selection.Begin(LIMITS)->Load(extra, MAX_BYTES)));
  std::istringstream exact(limit);
  exact.exceptions(std::ios::badbit | std::ios::failbit);
  const auto ticket = selection.Begin(LIMITS);
  const auto valid = ticket->Load(exact, MAX_BYTES);
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(valid));
  EXPECT_EQ(InputError::ALREADY_READ, std::get<InputError>(Load(ticket, FIRST)));
  const auto& preview = std::get<Import::Candidate>(valid).Contents();
  EXPECT_EQ(0, preview.profile.channels[0].preDb);
  EXPECT_EQ(-10, preview.profile.channels[1].preDb);
  EXPECT_FALSE(selection.Current());
  EXPECT_FALSE(selection.CanUndo());
}

TEST(TestAEPeqImport, RejectedOrCancelledEditsKeepTheActiveProfileAndUndo)
{
  Selection selection;
  EXPECT_FALSE(selection.Begin(LIMITS));
  selection.Bind(OUTPUT);
  auto first = Load(selection.Begin(LIMITS), FIRST);
  ASSERT_TRUE(selection.Confirm(std::get<Import::Candidate>(first)));
  EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(first)));
  const auto initial = selection.Current();
  ASSERT_TRUE(initial);
  auto broken = Load(selection.Begin(LIMITS), FIRST + "\nUnknown: 1");
  EXPECT_EQ(3u, std::get<Failure>(broken).line);
  auto loud = Load(selection.Begin(LIMITS), "Filter: ON PK Fc 1000 Hz Gain 12 dB Q 1");
  EXPECT_EQ(DesignError::Reason::INSUFFICIENT_HEADROOM, std::get<DesignError>(loud).reason);
  const auto edit = selection.Begin(LIMITS);
  auto candidate = Load(edit, "Preamp: -30 dB");
  EXPECT_TRUE(selection.Cancel(edit));
  EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(candidate)));
  EXPECT_EQ(initial, selection.Current());
  ASSERT_TRUE(selection.Undo());
  EXPECT_FALSE(selection.Current());
  EXPECT_FALSE(selection.Undo());
}

TEST(TestAEPeqImport, APreviewBelongsOnlyToItsOriginalRequest)
{
  Selection first, second;
  first.Bind(OUTPUT);
  second.Bind(OUTPUT);
  const auto old = first.Begin(LIMITS);
  const auto stale = Load(old, FIRST);
  const auto current = first.Begin(LIMITS);
  ASSERT_TRUE(second.Begin(LIMITS));
  EXPECT_FALSE(first.Cancel(old));
  EXPECT_FALSE(first.Confirm(std::get<Import::Candidate>(stale)));
  EXPECT_FALSE(second.Confirm(std::get<Import::Candidate>(stale)));
  first.Bind(OUTPUT);
  EXPECT_TRUE(first.Pending(current));
  const auto ready = Load(current, "Preamp: -3 dB");
  ASSERT_TRUE(first.Confirm(std::get<Import::Candidate>(ready)));
  const auto previous = first.Current();
  const auto other = Load(first.Begin(LIMITS), FIRST);
  ASSERT_TRUE(first.Confirm(std::get<Import::Candidate>(other)));
  EXPECT_NE(previous, first.Current());
  EXPECT_TRUE(first.Undo());
  EXPECT_EQ(previous, first.Current());
  EXPECT_TRUE(first.Disable());
  EXPECT_FALSE(first.Current());
  EXPECT_TRUE(first.Undo());
  EXPECT_EQ(previous, first.Current());
}

TEST(TestAEPeqImport, ChangingTheDestinationDropsThePreviewAndBothSelections)
{
  for (const Output& target : {Output{1, 11, 48000, OUTPUT.layout},
                               Output{0, 12, 48000, OUTPUT.layout},
                               Output{0, 11, 44100, OUTPUT.layout},
                               Output{0, 11, 48000, {AE_CH_FR, AE_CH_FL}}})
  {
    Selection selection;
    selection.Bind(OUTPUT);
    const auto ready = Load(selection.Begin(LIMITS), FIRST);
    ASSERT_TRUE(selection.Confirm(std::get<Import::Candidate>(ready)));
    ASSERT_TRUE(selection.Disable());
    const auto pending = selection.Begin(LIMITS);
    const auto early = Load(pending, FIRST);
    selection.Bind(target);
    EXPECT_FALSE(selection.Pending(pending));
    EXPECT_FALSE(selection.Undo());
    selection.Bind(OUTPUT);
    EXPECT_FALSE(selection.Current());
    ASSERT_TRUE(selection.Begin(LIMITS));
    EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(early)));
  }
  Selection selection;
  selection.Bind(Output{0, 0, 48000, OUTPUT.layout});
  EXPECT_FALSE(selection.Begin(LIMITS));
  selection.Bind(Output{-1, 11, 48000, OUTPUT.layout});
  EXPECT_FALSE(selection.Begin(LIMITS));
}

TEST(TestAEPeqImport, AWorkerCanOutliveTheDialogWithoutPublishingItsResult)
{
  std::future<Import::Result> future;
  std::promise<void> start;
  {
    Selection selection;
    selection.Bind(OUTPUT);
    const auto request = selection.Begin(LIMITS);
    future = std::async(std::launch::async, [request, gate = start.get_future()] {
      gate.wait();
      return Load(request, FIRST);
    });
  }
  start.set_value();
  const auto result = future.get();
  EXPECT_EQ(DesignError::Reason::CANCELLED, std::get<DesignError>(result).reason);
}
} // namespace
