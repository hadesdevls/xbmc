/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPcmStore.h"
#include "cores/AudioEngine/Utils/AESpeakers.h"

#include <cmath>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace AE::SPEAKERS;
constexpr unsigned int RATE = 48000;
using Sound = std::vector<std::vector<float>>;

const std::vector<AEChannel> FIVE{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR};

SpeakerSet Small(unsigned int front, bool louder = true)
{
  SpeakerSet setup;
  setup.cuts = {front, 0, 0, 0};
  setup.louder = louder;
  return setup;
}

Sound Tone(size_t speakers, size_t which, double frequency, size_t frames, double level = 0.1)
{
  Sound sound(speakers, std::vector<float>(frames));
  for (size_t n = 0; n < frames; ++n)
    sound[which][n] =
        static_cast<float>(level * std::sin(2 * std::numbers::pi * frequency * n / RATE));
  return sound;
}

void Play(Processor& processor, Sound& sound, bool interleaved = false, size_t block = 700)
{
  const size_t frames = sound[0].size();
  for (size_t at = 0; at < frames; at += block)
  {
    const size_t count = std::min(block, frames - at);
    std::vector<float*> planes;
    std::vector<float> together(count * sound.size());
    for (size_t i = 0; i < sound.size(); ++i)
    {
      planes.push_back(&sound[i][at]);
      for (size_t n = 0; n < count; ++n)
        together[n * sound.size() + i] = sound[i][at + n];
    }
    if (interleaved)
      planes = {together.data()};
    processor.MoveBass(planes, count);
    processor.Trim(planes, count);
    for (size_t i = 0; interleaved && i < sound.size(); ++i)
      for (size_t n = 0; n < count; ++n)
        sound[i][at + n] = together[n * sound.size() + i];
  }
}

// Of the last half, in dB of the tone that went in.
double Level(const std::vector<float>& sound, double level = 0.1)
{
  double sum = 0;
  for (size_t n = sound.size() / 2; n < sound.size(); ++n)
    sum += static_cast<double>(sound[n]) * sound[n];
  return 10 * std::log10(sum / (sound.size() / 2.) * 2 / (level * level) + 1.e-30);
}

TEST(TestAESpeakers, NothingToSayLeavesEveryBit)
{
  SpeakerSet setup;
  EXPECT_FALSE(setup.ChangesSound());
  for (const bool fade : {false, true})
    for (const bool interleaved : {false, true})
    {
      Processor processor(setup, FIVE, RATE);
      processor.Follow(nullptr, fade);
      auto sound = Tone(6, 2, 50, 20000);
      sound[1][3] = 1.e-40f;
      const auto same = sound;
      EXPECT_TRUE(processor.Neutral());
      Play(processor, sound, interleaved);
      EXPECT_EQ(same, sound);
      EXPECT_FALSE(processor.Fading());
    }
}

TEST(TestAESpeakers, TheBassGoesToTheSubwoofer)
{
  for (const bool louder : {true, false})
    for (const double frequency : {20., 40., 80., 160., 400.})
    {
      SCOPED_TRACE(testing::Message() << frequency << ' ' << louder);
      Processor processor(Small(80, louder), FIVE, RATE);
      auto sound = Tone(6, 1, frequency, 48000);
      Play(processor, sound);
      // Each filter of fourth order: 6 dB under at the cut, and 24 dB for each octave.
      const double ratio = std::pow(frequency / 80, 4);
      const double lowered = louder ? 0 : -6;
      EXPECT_NEAR(20 * std::log10(ratio / (1 + ratio)) + lowered, Level(sound[1]), 0.05);
      EXPECT_NEAR(20 * std::log10(1 / (1 + ratio)) + (louder ? -10 : 0) + lowered, Level(sound[3]),
                  0.05);
      // Together, once the subwoofer has played its channel as loud as it does, all of it.
      std::vector<float> sum;
      for (size_t n = 0; n < sound[1].size(); ++n)
        sum.push_back(sound[1][n] +
                      static_cast<float>(sound[3][n] * std::pow(10, louder ? 0.5 : 0)));
      EXPECT_NEAR(lowered, Level(sum), 0.02);
      EXPECT_LT(Level(sound[0]), -200);
      EXPECT_LT(Level(sound[4]), -200);
    }
}

TEST(TestAESpeakers, EachKindOfSpeakerHasItsOwn)
{
  SpeakerSet setup;
  setup.cuts = {0, 60, 120, 200};
  const std::vector<AEChannel> speakers{AE_CH_FL, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_BR};
  const double bass[]{-200, -10 - 1.566, -10 - 0.107, -10 - 0.014};
  const size_t places[]{0, 1, 3, 4};
  for (size_t i = 0; i < 4; ++i)
  {
    Processor processor(setup, speakers, RATE);
    auto sound = Tone(5, places[i], 40, 48000);
    Play(processor, sound);
    if (i == 0)
    {
      EXPECT_NEAR(0, Level(sound[0]), 0.01);
      EXPECT_LT(Level(sound[2]), -200);
    }
    else
      EXPECT_NEAR(bass[i], Level(sound[2]), 0.02) << i;
  }
  // What the subwoofer already had stays in it.
  Processor processor(setup, speakers, RATE);
  auto sound = Tone(5, 2, 40, 48000);
  Play(processor, sound);
  EXPECT_NEAR(0, Level(sound[2]), 0.001);
}

TEST(TestAESpeakers, WithoutASubwooferTheyKeepTheirBass)
{
  Processor processor(Small(80), std::vector<AEChannel>{AE_CH_FL, AE_CH_FR}, RATE);
  auto sound = Tone(2, 0, 40, 9000);
  const auto same = sound;
  Play(processor, sound);
  EXPECT_EQ(same, sound);
  EXPECT_TRUE(processor.Neutral());
}

TEST(TestAESpeakers, LevelsNeverGoUp)
{
  SpeakerSet setup;
  setup.Put(AE_CH_FC, {4, USUAL_METRES});
  setup.Put(AE_CH_SL, {-2.5, USUAL_METRES});
  EXPECT_EQ(4, setup.LoweredDb());
  const double wanted[]{-4, -4, 0, -4, -6.5, -4};
  for (size_t i = 0; i < 6; ++i)
  {
    Processor processor(setup, FIVE, RATE);
    auto sound = Tone(6, i, 1000, 9600);
    Play(processor, sound);
    EXPECT_NEAR(wanted[i], Level(sound[i]), 0.001);
  }
  // The same in stereo, where nobody hears the centre: the volume does not jump.
  Processor processor(setup, std::vector<AEChannel>{AE_CH_FL, AE_CH_FR}, RATE);
  auto sound = Tone(2, 0, 1000, 9600);
  Play(processor, sound);
  EXPECT_NEAR(-4, Level(sound[0]), 0.001);
  setup.Put(AE_CH_FC, {});
  EXPECT_EQ(0, setup.LoweredDb());
  EXPECT_EQ(1U, setup.speakers.size());
}

TEST(TestAESpeakers, NearerSpeakersWait)
{
  SpeakerSet setup;
  setup.Put(AE_CH_FC, {0, 2.314}); // 2 ms nearer than the others.
  setup.Put(AE_CH_SL, {0, 4.029}); // The farthest one, by 3 ms.
  Processor processor(setup, FIVE, RATE);
  Sound sound(6, std::vector<float>(3000));
  for (auto& speaker : sound)
    speaker[1000] = 1;
  Play(processor, sound);
  const size_t waits[]{144, 144, 240, 144, 0, 144};
  for (size_t i = 0; i < 6; ++i)
    for (size_t n = 0; n < 3000; ++n)
      ASSERT_EQ(n == 1000 + waits[i] ? 1 : 0, sound[i][n]) << i << ' ' << n;
}

TEST(TestAESpeakers, AsOnePlaneOrAsMany)
{
  SpeakerSet setup = Small(80);
  setup.Put(AE_CH_FR, {-3, 2});
  Sound results[2];
  for (const bool interleaved : {false, true})
  {
    Processor processor(setup, FIVE, RATE);
    processor.Follow(nullptr, true);
    auto& sound = results[interleaved];
    sound = Tone(6, 1, 90, 20000);
    Play(processor, sound, interleaved, interleaved ? 1500 : 311);
  }
  EXPECT_EQ(results[0], results[1]);
}

TEST(TestAESpeakers, AChangeIsNotHeardAsAClick)
{
  const auto tone = Tone(6, 0, 45, 60000, 0.5);
  double usual = 0;
  for (size_t n = 1; n < tone[0].size(); ++n)
    usual = std::max(usual, std::abs(static_cast<double>(tone[0][n]) - tone[0][n - 1]));
  auto sound = tone;
  std::unique_ptr<Processor> processor;
  size_t at = 0;
  const auto play = [&](size_t frames)
  {
    Sound part(6);
    for (size_t i = 0; i < 6; ++i)
      part[i].assign(sound[i].begin() + at, sound[i].begin() + at + frames);
    if (processor)
      Play(*processor, part);
    for (size_t i = 0; i < 6; ++i)
      std::copy(part[i].begin(), part[i].end(), sound[i].begin() + at);
    at += frames;
  };
  play(10000);
  SpeakerSet louder = Small(120);
  louder.Put(AE_CH_FR, {-6, USUAL_METRES});
  bool neutral = true;
  for (const auto& setup : {Small(80), louder, Small(0), Small(0), Small(60)})
  {
    auto next = std::make_unique<Processor>(setup, FIVE, RATE);
    next->Follow(std::move(processor), true);
    processor = std::move(next);
    // (from nothing to nothing there is nothing to do)
    EXPECT_EQ(!neutral || !processor->Neutral(), processor->Fading());
    neutral = processor->Neutral();
    play(10000);
    EXPECT_FALSE(processor->Fading());
  }
  for (const size_t speaker : {0, 3})
    for (size_t n = 1; n < sound[speaker].size(); ++n)
      ASSERT_LT(std::abs(static_cast<double>(sound[speaker][n]) - sound[speaker][n - 1]),
                usual * 1.6)
          << speaker << ' ' << n;
}

TEST(TestAESpeakers, ADamagedSampleDoesNotStay)
{
  Processor processor(Small(80), FIVE, RATE);
  auto sound = Tone(6, 0, 50, 20000);
  sound[0][100] = std::nanf("");
  sound[1][200] = INFINITY;
  Play(processor, sound);
  for (const auto& speaker : sound)
    for (size_t n = 0; n < speaker.size(); ++n)
      ASSERT_TRUE(std::isfinite(speaker[n]));
}

// A level that follows the remote is one change, however many steps it takes.
TEST(TestAESpeakers, TheStepsOfAChangeAreUndoneTogether)
{
  const auto level = [](double db)
  {
    SpeakerSet setup;
    setup.Put(AE_CH_FL, {db, USUAL_METRES});
    return Choice{std::make_shared<const SpeakerSet>(setup), true};
  };
  Control control;
  const auto session = control.Get().session;
  const auto first = level(-1);
  ASSERT_TRUE(control.Set(session, "tv", first));
  const auto last = level(-4);
  ASSERT_TRUE(control.Set(session, "tv", level(-2)));
  ASSERT_TRUE(control.Set(session, "tv", level(-3), true));
  ASSERT_TRUE(control.Set(session, "tv", last, true));
  EXPECT_EQ(last, control.For("tv"));
  EXPECT_FALSE(control.For("phones").filters);
  const auto undone = control.Undo(session, "tv");
  ASSERT_TRUE(undone);
  EXPECT_EQ(first, undone->choice);
  EXPECT_EQ(first, control.For("tv"));
  // The first step of all has something to go back to as well.
  ASSERT_TRUE(control.Set(session, "bar", last, true));
  ASSERT_TRUE(control.Undo(session, "bar"));
  EXPECT_FALSE(control.For("bar").filters);
}

TEST(TestAESpeakers, InATextAndBack)
{
  SpeakerSet setup;
  setup.cuts = {80, 0, 100, 0};
  setup.louder = false;
  setup.Put(AE_CH_FL, {-2.5, 3.1});
  setup.Put(AE_CH_LFE, {6, USUAL_METRES});
  for (const bool on : {true, false})
  {
    const Choice choice{std::make_shared<const SpeakerSet>(setup), on};
    const auto text = Trimmed::Write(choice);
    const auto back = Trimmed::Parse(text);
    ASSERT_TRUE(back) << text;
    EXPECT_EQ(on, back->on);
    EXPECT_EQ(setup, *back->filters);
  }
  EXPECT_EQ(" on\nlevel FL -2.5\nmetres FL 3.1\nlevel LFE 6\nmetres LFE 3\nsmall front 80\n"
            "small side 100\nsubwoofer 0\n",
            Trimmed::Write({std::make_shared<const SpeakerSet>(setup), true}));
  for (const char* text : {"", " on", "on\n", " on\nlevel FL 13\n", " on\nlevel XX 1\n",
                           " on\nmetres FL 0\n", " on\nmetres FL 30\n", " on\nlevel FL nan\n",
                           " on\nsmall front 300\n", " on\nsmall top 80\n", " on\nlevel FL 1",
                           " on\nlevel FL 1 2\n", " on\nsubwoofer 1\n", " on\n\n"})
    EXPECT_FALSE(Trimmed::Parse(text)) << text;
}
} // namespace
