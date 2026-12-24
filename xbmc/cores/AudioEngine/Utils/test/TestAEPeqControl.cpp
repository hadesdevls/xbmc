/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqControl.h"

#include <cmath>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
const Output STEREO{48000, {AE_CH_FL, AE_CH_FR}};

Choice On(const std::string& text)
{
  return {std::make_shared<const Filters>(std::get<Filters>(Import(text))), true};
}

struct TestAEPeqControl : testing::Test
{
  // The level that a block has after the engine takes what waits for it.
  float Play()
  {
    if (control.Pending())
      control.Exchange(active, false);
    float sound[2]{0.5f, 0.5f};
    float* const planes[]{sound};
    if (active)
      active->Process(planes, 2, 1);
    return sound[0];
  }
  uint64_t Session() const { return control.Get().session; }
  static float Lowered(double db) { return static_cast<float>(0.5 * std::pow(10., db / 20)); }

  Control control;
  std::unique_ptr<Processor> active;
};

TEST_F(TestAEPeqControl, OneChoiceServesEveryOutput)
{
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(0.5f, Play());
  // Chosen without any PCM output, for instance during passthrough.
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB\nFilter: ON PK Fc 1000 Hz Gain -3 dB Q 1")));
  EXPECT_EQ(0.5f, Play());
  EXPECT_FALSE(control.Get().output);

  std::vector<float> first;
  for (const auto& output : {STEREO, Output{96000, STEREO.speakers},
                             Output{48000, {AE_CH_FR, AE_CH_FL, AE_CH_FC}}, STEREO})
  {
    control.Open(output, active);
    EXPECT_EQ(output, control.Get().output);
    first.push_back(Play());
    // An output without PCM has none, and the choice stays for the next one.
    control.Open({}, active);
    EXPECT_FALSE(control.Get().output);
    EXPECT_FALSE(active);
    EXPECT_TRUE(control.Get().choice.on);
  }
  EXPECT_EQ(first[0], first[3]);
  EXPECT_EQ(first[0], first[2]);
  // The same curve needs other numbers at another rate.
  EXPECT_NE(first[0], first[1]);
  EXPECT_NE(0.5f, first[1]);
}

TEST_F(TestAEPeqControl, TheSameOutputKeepsWhatPlays)
{
  control.Open(STEREO, active);
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB")));
  EXPECT_EQ(Lowered(-6), Play());
  const auto* playing = active.get();
  control.Open(STEREO, active);
  EXPECT_EQ(playing, active.get());
}

TEST_F(TestAEPeqControl, UndoGoesBackOnce)
{
  control.Open(STEREO, active);
  EXPECT_FALSE(control.Undo(Session()));
  const auto first = On("Preamp: -6 dB");
  ASSERT_TRUE(control.Set(Session(), first));
  EXPECT_EQ(Lowered(-6), Play());
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -10 dB")));
  EXPECT_EQ(Lowered(-10), Play());
  ASSERT_TRUE(control.Undo(Session()));
  EXPECT_EQ(first, control.Get().choice);
  EXPECT_EQ(Lowered(-6), Play());
  EXPECT_FALSE(control.Undo(Session()));
  ASSERT_TRUE(control.Set(Session(), {first.filters, false}));
  EXPECT_EQ(0.5f, Play());
  EXPECT_EQ(first.filters, control.Get().choice.filters);
  ASSERT_TRUE(control.Undo(Session()));
  EXPECT_EQ(Lowered(-6), Play());
}

TEST_F(TestAEPeqControl, NothingFromOneUserReachesTheNext)
{
  control.Open(STEREO, active);
  const auto old = Session();
  ASSERT_TRUE(control.Set(old, On("Preamp: -20 dB")));
  ASSERT_TRUE(control.Set(old, On("Preamp: -10 dB")));
  EXPECT_EQ(Lowered(-10), Play());
  control.Leave();
  EXPECT_EQ(0.5f, Play());
  // A dialog or a file that the previous user left open ends too late.
  EXPECT_FALSE(control.Set(old, On("Preamp: -10 dB")));
  EXPECT_FALSE(control.Undo(old));
  EXPECT_FALSE(control.Undo(Session()));
  EXPECT_EQ(Choice{}, control.Get().choice);
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(0.5f, Play());
  // What the next one had saved is no change of today.
  EXPECT_FALSE(control.Restore(old, On("Preamp: -10 dB")));
  ASSERT_TRUE(control.Restore(Session(), On("Preamp: -3 dB")));
  EXPECT_EQ(Lowered(-3), Play());
  EXPECT_FALSE(control.Get().previous);
}

TEST_F(TestAEPeqControl, AnOutputThatCannotUseThemPlaysWithoutFilters)
{
  // Above half of 32 kHz there is no sound to filter.
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB\nFilter: ON PK Fc 18000 Hz Gain -3 dB Q 1")));
  control.Open(Output{32000, STEREO.speakers}, active);
  EXPECT_EQ(2u, control.Get().unusable);
  EXPECT_TRUE(control.Get().choice.on);
  EXPECT_EQ(0.5f, Play());
  control.Open(STEREO, active);
  EXPECT_EQ(0u, control.Get().unusable);
  EXPECT_NE(0.5f, Play());
}

TEST_F(TestAEPeqControl, AFinishedExchangeKeepsWhatPlays)
{
  control.Open(STEREO, active);
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB")));
  control.Exchange(active, true);
  const auto* playing = active.get();
  ASSERT_TRUE(playing);
  control.Exchange(active, true);
  EXPECT_EQ(playing, active.get());
}

TEST_F(TestAEPeqControl, AChangeWaitsForTheOneThatIsHeard)
{
  const auto frames = [&](int count) {
    std::vector<float> sound(2 * count, 0.5f);
    float* const planes[]{sound.data()};
    active->Process(planes, 2, count);
    return sound.back();
  };
  control.Open(STEREO, active);
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB")));
  control.Exchange(active, true);
  ASSERT_TRUE(active && active->Fading());
  EXPECT_GT(frames(480), Lowered(-6) + 0.1f);
  // The user goes on meanwhile. Only the last of these is ever heard.
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -30 dB")));
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -12 dB")));
  control.Exchange(active, true);
  EXPECT_TRUE(control.Pending());
  EXPECT_NEAR(Lowered(-6), frames(480), 1.e-5);
  control.Exchange(active, true);
  EXPECT_FALSE(control.Pending());
  EXPECT_NEAR(Lowered(-6), frames(1), 1.e-5);
  EXPECT_NEAR(Lowered(-12), frames(959), 1.e-5);
  EXPECT_EQ(Lowered(-12), frames(1));
  // Without a program there is nothing to join.
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -20 dB")));
  control.Exchange(active, false);
  EXPECT_EQ(Lowered(-20), frames(1));
}
} // namespace
