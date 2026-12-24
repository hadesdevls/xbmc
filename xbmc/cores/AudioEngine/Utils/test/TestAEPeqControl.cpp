/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqControl.h"
#include "cores/AudioEngine/Utils/AEPeqOutput.h"

#include <chrono>
#include <cmath>
#include <future>
#include <semaphore>
#include <string>
#include <thread>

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

  // The same if it is chosen while that output plays.
  const Choice choice = control.Get().choice;
  ASSERT_TRUE(control.Set(Session(), {choice.filters, false}));
  control.Open(Output{96000, STEREO.speakers}, active);
  EXPECT_EQ(0.5f, Play());
  ASSERT_TRUE(control.Set(Session(), choice));
  EXPECT_EQ(first[1], Play());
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

TEST_F(TestAEPeqControl, AFilterOutOfReachKeepsTheVolume)
{
  // Half of 32 kHz has no sound at 18 kHz. The next song must not be 6 dB louder.
  ASSERT_TRUE(control.Set(Session(), On("Preamp: -6 dB\nFilter: ON PK Fc 18000 Hz Gain -3 dB Q 1")));
  control.Open(Output{32000, STEREO.speakers}, active);
  EXPECT_EQ(Lowered(-6), Play());
  control.Open(STEREO, active);
  EXPECT_NE(Lowered(-6), Play());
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

// An output with its own plays it, and the others the general one. Where nobody
// asked for a separate one, there is nothing new.
TEST_F(TestAEPeqControl, EachOutputCanHaveItsOwn)
{
  const Place tv{"tv", "TV"}, phones{"phones", "Headphones"};
  const auto general = On("Preamp: -6 dB"), own = On("Preamp: -20 dB");
  ASSERT_TRUE(control.Set(Session(), general));
  control.Open(STEREO, active, tv);
  EXPECT_EQ(Lowered(-6), Play());
  EXPECT_FALSE(control.Get().own || control.Get().others);
  EXPECT_EQ("", control.Get().Whose());

  auto change = control.Set(Session(), phones.key, own);
  ASSERT_TRUE(change);
  EXPECT_EQ(phones.key, change->whose);
  EXPECT_EQ(own, change->choice);
  // Another output is not touched, and it knows that there are two.
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(Lowered(-6), Play());
  EXPECT_FALSE(control.Get().own);
  EXPECT_TRUE(control.Get().others);

  // The same rate and the same speakers, on another output: not one block of the old one.
  control.Open(STEREO, active, phones);
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(Lowered(-20), Play());
  auto state = control.Get();
  EXPECT_TRUE(state.own && state.others);
  EXPECT_EQ(own, state.choice);
  EXPECT_EQ(phones, state.place);
  EXPECT_EQ(phones.key, state.Whose());
  // It stays after a pause without an output, as during passthrough.
  control.Open({}, active);
  EXPECT_EQ(own, control.Get().choice);
  control.Open(STEREO, active);
  EXPECT_EQ(Lowered(-20), Play());

  // Off is off for this one only.
  change = control.Set(Session(), {own.filters, false});
  ASSERT_TRUE(change);
  EXPECT_EQ(phones.key, change->whose);
  EXPECT_EQ(0.5f, Play());
  // The general one changes unheard.
  ASSERT_TRUE(control.Set(Session(), "", On("Preamp: -12 dB")));
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(0.5f, Play());
  control.Open(STEREO, active, tv);
  EXPECT_EQ(Lowered(-12), Play());
  // An output that is not known plays the general one.
  control.Open(STEREO, active, Place{});
  EXPECT_EQ(Lowered(-12), Play());

  // Back to the general one: there is nothing to keep of its own.
  control.Open(STEREO, active, phones);
  change = control.Set(Session(), phones.key, {});
  ASSERT_TRUE(change);
  EXPECT_EQ(phones.key, change->whose);
  EXPECT_EQ(Choice{}, change->choice);
  EXPECT_EQ(Lowered(-12), Play());
  EXPECT_FALSE(control.Get().own || control.Get().others);
}

TEST_F(TestAEPeqControl, UndoIsOfTheOutputInUse)
{
  const Place tv{"tv", "TV"}, phones{"phones", "Headphones"};
  const auto general = On("Preamp: -6 dB"), own = On("Preamp: -20 dB");
  ASSERT_TRUE(control.Restore(Session(), general));
  control.Open(STEREO, active, phones);
  // The first of its own goes, and what is left is the general one.
  ASSERT_TRUE(control.Set(Session(), phones.key, own));
  EXPECT_EQ(general, control.Get().previous);
  auto change = control.Undo(Session());
  ASSERT_TRUE(change);
  EXPECT_EQ(phones.key, change->whose);
  EXPECT_EQ(Choice{}, change->choice);
  EXPECT_EQ(general, control.Get().choice);
  EXPECT_FALSE(control.Get().previous);
  EXPECT_EQ(Lowered(-6), Play());

  // Its own filters come back after a wrong key.
  ASSERT_TRUE(control.Set(Session(), phones.key, own));
  ASSERT_TRUE(control.Set(Session(), phones.key, {}));
  EXPECT_EQ(Lowered(-6), Play());
  EXPECT_EQ(own, control.Get().previous);
  // Not for the one who looks at another output.
  EXPECT_FALSE(control.Undo(Session(), tv.key));
  // The newest first: a change of the general one came after it.
  const auto later = On("Preamp: -12 dB");
  ASSERT_TRUE(control.Set(Session(), later));
  change = control.Undo(Session());
  ASSERT_TRUE(change);
  EXPECT_EQ("", change->whose);
  EXPECT_EQ(general, change->choice);
  change = control.Undo(Session());
  ASSERT_TRUE(change);
  EXPECT_EQ(phones.key, change->whose);
  EXPECT_EQ(own, change->choice);
  EXPECT_EQ(Lowered(-20), Play());

  // While it plays its own, a change of the general one is not its last change.
  ASSERT_TRUE(control.Set(Session(), "", later));
  EXPECT_FALSE(control.Get().previous);
  EXPECT_FALSE(control.Undo(Session()));
  control.Open(STEREO, active, tv);
  EXPECT_EQ(general, control.Get().previous);
}

// The display of an HDMI output says who it is after the output opened.
TEST_F(TestAEPeqControl, AnotherPlaceWhileItPlaysIsAShortFade)
{
  const Place hdmi{"hdmi", "HDMI 0"}, tv{"tv", "TV"};
  control.Open(STEREO, active, hdmi);
  ASSERT_TRUE(control.Restore(Session(), On("Preamp: -6 dB"), {{tv.key, On("Preamp: -20 dB")}}));
  EXPECT_EQ(Lowered(-6), Play());
  const auto* playing = active.get();
  // Another name for the same filters changes nothing.
  control.Move({"hdmi", "HDMI 1"});
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(playing, active.get());
  control.Move(tv);
  ASSERT_TRUE(control.Pending());
  control.Exchange(active, true);
  EXPECT_TRUE(active->Fading());
  std::vector<float> sound(2 * 961, 0.5f);
  float* const planes[]{sound.data()};
  active->Process(planes, 2, 961);
  EXPECT_NEAR(Lowered(-6), sound[2], 1.e-3);
  EXPECT_NEAR(Lowered(-20), sound.back(), 1.e-5);
  EXPECT_EQ(tv, control.Get().place);
}

TEST_F(TestAEPeqControl, TheOutputsOfOneUserAreNotOfTheNext)
{
  const Place tv{"tv", "TV"};
  control.Open(STEREO, active, tv);
  const auto old = Session();
  ASSERT_TRUE(control.Restore(old, {}, {{tv.key, On("Preamp: -20 dB")}}));
  EXPECT_EQ(Lowered(-20), Play());
  control.Leave();
  EXPECT_EQ(0.5f, Play());
  EXPECT_FALSE(control.Get().own || control.Get().others);
  EXPECT_EQ(tv, control.Get().place);
  EXPECT_FALSE(control.Set(old, tv.key, On("Preamp: -20 dB")));
  EXPECT_FALSE(control.Restore(old, {}, {{tv.key, On("Preamp: -20 dB")}}));
  EXPECT_EQ(0.5f, Play());
  // A user without any of its own starts with none, whatever was there.
  ASSERT_TRUE(control.Restore(Session(), On("Preamp: -6 dB"), {{tv.key, On("Preamp: -20 dB")}}));
  ASSERT_TRUE(control.Restore(Session(), On("Preamp: -6 dB")));
  EXPECT_EQ(Lowered(-6), Play());
}

// Something that takes long to get ready, as the correction of a room does.
struct Slow
{
  struct Content
  {
    int value;
    std::binary_semaphore* started{nullptr};
    std::binary_semaphore* go{nullptr};
  };
  struct Processor
  {
    int value;
    bool Fading() const { return false; }
    std::unique_ptr<Processor> Follow(std::unique_ptr<Processor> previous, bool)
    {
      return previous;
    }
  };
  static std::unique_ptr<Processor> Make(const Content* content, const Output&)
  {
    if (content && content->go)
    {
      content->started->release();
      // (never for good: what is wrong fails, and does not hang)
      EXPECT_TRUE(content->go->try_acquire_for(std::chrono::seconds(10)));
    }
    return std::make_unique<Processor>(content ? content->value : 0);
  }
};

struct TestAEPcmControlSlow : testing::Test
{
  using Control = AE::SOUND::Control<Slow>;
  static Control::Choice Quick(int value)
  {
    return {std::make_shared<const Slow::Content>(value), true};
  }
  Control::Choice Long(int value)
  {
    return {std::make_shared<const Slow::Content>(value, &started, &go), true};
  }
  int Play()
  {
    if (control.Pending())
      control.Exchange(active, false);
    return active ? active->value : 0;
  }
  // Nobody waits for `go` here: true if it comes back by itself.
  bool Answers()
  {
    auto asked = std::async(std::launch::async, [this] { return control.Get().choice.on; });
    const bool ready = asked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    go.release();
    return ready && asked.get();
  }

  void Starts() { EXPECT_TRUE(started.try_acquire_for(std::chrono::seconds(10))); }

  std::binary_semaphore started{0}, go{0};
  Control control;
  std::unique_ptr<Slow::Processor> active;
};

TEST_F(TestAEPcmControlSlow, NobodyWaitsForItToBeReady)
{
  control.Open(STEREO, active);
  std::thread chosen([&] { EXPECT_TRUE(control.Set(1, "", Long(7))); });
  Starts();
  EXPECT_FALSE(control.Pending());
  EXPECT_TRUE(Answers());
  chosen.join();
  EXPECT_EQ(7, Play());

  // The same for an output that opens with it.
  std::thread opened([&] { control.Open(Output{96000, STEREO.speakers}, active); });
  Starts();
  EXPECT_TRUE(Answers());
  opened.join();
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(7, Play());
}

TEST_F(TestAEPcmControlSlow, AnOldOneThatEndsLateIsNotHeard)
{
  control.Open(STEREO, active);
  std::thread old([&] { EXPECT_TRUE(control.Set(1, "", Long(7))); });
  Starts();
  // The user goes on meanwhile.
  EXPECT_TRUE(control.Set(1, "", Quick(8)));
  EXPECT_EQ(8, Play());
  go.release();
  old.join();
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(8, Play());

  // Or the output closes, and another user comes.
  std::thread gone([&] { EXPECT_TRUE(control.Set(1, "", Long(9))); });
  Starts();
  control.Open({}, active);
  control.Leave();
  control.Open(STEREO, active);
  go.release();
  gone.join();
  EXPECT_FALSE(control.Pending());
  EXPECT_EQ(0, Play());
}

TEST_F(TestAEPcmControlSlow, WhoeverCannotWaitLeavesItForLater)
{
  control.Open(STEREO, active);
  Control::Later later;
  ASSERT_TRUE(control.Set(1, "", Quick(7), false, &later));
  EXPECT_EQ(7, control.Get().choice.filters->value);
  EXPECT_FALSE(control.Pending());
  ASSERT_TRUE(later);
  control.Offer(later);
  EXPECT_EQ(7, Play());

  Control::Later back;
  ASSERT_TRUE(control.Set(1, "", Quick(8), false, &later));
  ASSERT_TRUE(control.Undo(1, "", &back));
  control.Offer(back);
  control.Offer(later); // In whichever order they end.
  EXPECT_EQ(7, Play());
  // Of an output that is closed there is nothing to do.
  control.Open({}, active);
  ASSERT_TRUE(control.Set(1, "", Quick(9), false, &later));
  EXPECT_FALSE(later);
}

TEST(TestAEPeqOutput, KnowsAnOutputAgain)
{
  using KODI::UTILS::DisplayIdentity;
  const DisplayIdentity lg{0x1E6D, 0xC0A0, "LG TV SSCR2 ", "HDMI-A-1"};
  const auto tv = PlaceOf("ALSA:hdmi:CARD=NVidia,DEV=0", "HDA NVidia, LG TV SSCR2", lg);
  EXPECT_EQ("LG TV SSCR2", tv.name);
  // A file is named by it.
  ASSERT_EQ(16u, tv.key.size());
  EXPECT_EQ(std::string::npos, tv.key.find_first_not_of("0123456789abcdef"));
  // The same television on another connector, or on another graphics card.
  const DisplayIdentity moved{0x1E6D, 0xC0A0, "LG TV SSCR2", "HDMI-A-2"};
  EXPECT_EQ(tv, PlaceOf("ALSA:hdmi:CARD=HDMI,DEV=1", "HD-Audio", moved));
  // Another display on the same connector.
  for (const DisplayIdentity& other :
       {DisplayIdentity{0x1E6E, 0xC0A0, "LG TV SSCR2", ""}, DisplayIdentity{0x1E6D, 0xC0A1, "LG TV SSCR2", ""},
        DisplayIdentity{0x1E6D, 0xC0A0, "LG TV", ""}, DisplayIdentity{}})
    EXPECT_NE(tv.key, PlaceOf("ALSA:hdmi:CARD=NVidia,DEV=0", "", other).key);

  // Bluetooth: always the same device, and not always the same headphones.
  const auto phones = PlaceOf("PULSE:Default", "Bluetooth Audio (PULSEAUDIO)", {},
                              "bluez_sink.00_11_22_33_44_55.a2dp_sink", "Headphones");
  const auto speaker = PlaceOf("PULSE:Default", "Bluetooth Audio (PULSEAUDIO)", {},
                               "bluez_sink.00_11_22_33_44_66.a2dp_sink", "Speaker");
  EXPECT_EQ("Headphones", phones.name);
  EXPECT_EQ("Speaker", speaker.name);
  EXPECT_NE(phones.key, speaker.key);
  // Chosen by its own name in the settings, it is the same one.
  EXPECT_EQ(phones.key,
            PlaceOf("PULSE:bluez_sink.00_11_22_33_44_55.a2dp_sink", "Headphones", {}).key);

  const auto dac = PlaceOf("ALSA:sysdefault:CARD=DAC", "USB DAC", {});
  EXPECT_EQ("USB DAC", dac.name);
  EXPECT_NE(dac.key, PlaceOf("ALSA:sysdefault:CARD=PCH", "USB DAC", {}).key);
  EXPECT_EQ("ALSA:sysdefault:CARD=DAC", PlaceOf("ALSA:sysdefault:CARD=DAC", "", {}).name);
  EXPECT_EQ(Place{}, PlaceOf("", "", lg));
}
} // namespace
