/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPcmChain.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

using namespace AE;
using namespace AE::SOUND;

namespace
{
constexpr unsigned int RATE = 48000;
constexpr size_t BLOCK = 480;
const Output STEREO{RATE, {AE_CH_FL, AE_CH_FR}};
const Place HERE{"tv", "TV"};
using Sound = std::vector<float>; // Interleaved, of two speakers.

Sound Tone(double level, double frequency, size_t frames)
{
  Sound sound(frames * 2);
  for (size_t n = 0; n < frames; ++n)
    sound[2 * n] = static_cast<float>(
        level * std::sin(2 * std::numbers::pi * frequency * static_cast<double>(n) / RATE));
  for (size_t n = 0; n < frames; ++n)
    sound[2 * n + 1] = sound[2 * n] / 2;
  return sound;
}

Sound Play(Chain& chain, const Sound& in, float volume = 1)
{
  Sound out;
  std::vector<float> block(BLOCK * 2);
  float* planes[]{block.data()};
  for (size_t at = 0; at < in.size(); at += block.size())
  {
    chain.Exchange(true);
    while (chain.Surplus() > 0)
    {
      const size_t frames = chain.Release(planes, BLOCK, volume);
      out.insert(out.end(), block.begin(), block.begin() + frames * 2);
    }
    std::copy_n(in.begin() + at, block.size(), block.begin());
    const size_t frames = chain.Process(planes, BLOCK, BLOCK, volume);
    out.insert(out.end(), block.begin(), block.begin() + frames * 2);
  }
  return out;
}

double Peak(const Sound& sound, size_t speaker, size_t from, size_t to)
{
  double most = 0;
  for (size_t n = from; n < to; ++n)
    most = std::max(most, std::abs(static_cast<double>(sound[2 * n + speaker])));
  return most;
}

PEQ::Choice Equalizer(double db)
{
  auto result = PEQ::Import("Preamp: " + std::to_string(db) +
                            " dB\nFilter 1: ON PK Fc 9000 Hz Gain -1 dB Q 30\n");
  return {std::make_shared<const PEQ::Filters>(std::get<PEQ::Filters>(std::move(result))), true};
}

ROOM::Choice Room(std::vector<float> taps)
{
  auto room = std::make_shared<ROOM::Room>();
  room->name = "test";
  room->versions = {{RATE, {std::move(taps)}, {{AE_CH_NULL, AE_CH_NULL, 0}}}};
  return {room, true};
}

std::vector<float> Beat(size_t length, size_t at, float level = 1)
{
  std::vector<float> taps(length);
  taps[at] = level;
  return taps;
}

SPEAKERS::Choice Right(double db)
{
  SPEAKERS::SpeakerSet set;
  set.Put(AE_CH_FR, {db, SPEAKERS::USUAL_METRES});
  return {std::make_shared<const SPEAKERS::SpeakerSet>(set), true};
}

template<class Kind>
void Set(Control<Kind>& control, typename Control<Kind>::Choice choice)
{
  ASSERT_TRUE(control.Set(control.Get().session, HERE.key, std::move(choice)));
}
} // namespace

TEST(TestAEPcmChain, NothingChosenLeavesEveryBit)
{
  Chain chain;
  chain.Open(STEREO, HERE);
  // More than full scale as well: it is the business of whoever made it.
  const auto in = Tone(1.7, 300, 100 * BLOCK);
  EXPECT_EQ(in, Play(chain, in));
  EXPECT_FALSE(chain.Delays());
  EXPECT_EQ(0, chain.Rest());

  // What was turned on and off again leaves nothing behind.
  Set(chain.Room(), Room(Beat(3000, 1000)));
  Set(chain.Speakers(), Right(-6));
  Set(chain.Equalizer(), Equalizer(-6));
  EXPECT_NE(in, Play(chain, in));
  EXPECT_TRUE(chain.Delays());
  Set(chain.Room(), {});
  Set(chain.Speakers(), {});
  Set(chain.Equalizer(), {});
  // (the filter gives what it still had, while it fades out)
  const auto after = Play(chain, in);
  ASSERT_EQ(in.size() + 2 * 1000, after.size());
  EXPECT_TRUE(std::equal(in.end() - 80 * BLOCK, in.end(), after.end() - 80 * BLOCK));
  EXPECT_FALSE(chain.Delays());
  EXPECT_EQ(in, Play(chain, in));
}

TEST(TestAEPcmChain, EachPartDoesItsOwn)
{
  Chain chain;
  chain.Open(STEREO, HERE);
  Set(chain.Equalizer(), Equalizer(-6));
  Set(chain.Room(), Room(Beat(3000, 1000, 0.5f)));
  Set(chain.Speakers(), Right(-6));
  const auto out = Play(chain, Tone(0.8, 300, 100 * BLOCK));
  const double half = std::pow(10., -6. / 20);
  EXPECT_NEAR(0.8 * half / 2, Peak(out, 0, 20000, 40000), 1.e-3);
  EXPECT_NEAR(0.4 * half / 2 * half, Peak(out, 1, 20000, 40000), 1.e-3);
  EXPECT_EQ(1000, chain.Latency());
  EXPECT_EQ(1000, chain.Rest()); // (what is silent at the end of a filter is no filter)
}

// The room and the speakers of one output are not those of another.
TEST(TestAEPcmChain, EachOutputPlaysItsOwn)
{
  Chain chain;
  chain.Open(STEREO, HERE);
  Set(chain.Room(), Room(Beat(3000, 1000, 0.5f)));
  Set(chain.Speakers(), Right(-6));
  const auto in = Tone(0.5, 300, 60 * BLOCK);
  EXPECT_NEAR(0.25, Peak(Play(chain, in), 0, 10000, 20000), 1.e-3);
  for (const bool opened : {false, true})
  {
    const Place phones{"phones", "Headphones"};
    opened ? chain.Open(STEREO, phones) : chain.Move(phones);
    Play(chain, in); // (a short fade)
    EXPECT_EQ(in, Play(chain, in));
    opened ? chain.Open(STEREO, HERE) : chain.Move(HERE);
    Play(chain, in);
    const auto out = Play(chain, in);
    EXPECT_NEAR(0.25, Peak(out, 0, 10000, 20000), 1.e-3);
    EXPECT_NEAR(0.125 * std::pow(10., -6. / 20), Peak(out, 1, 10000, 20000), 1.e-3);
    EXPECT_EQ(1000, chain.Latency());
  }
}

// Two samples that come together are more than full scale for a moment, though no
// frequency gets louder than what the user was told.
TEST(TestAEPcmChain, NothingOverTheTopGetsOut)
{
  std::vector<float> two(200);
  two[0] = two[80] = 0.9f; // (300 Hz: in step again after 160)
  for (const float volume : {1.f, 0.4f})
  {
    Chain chain;
    chain.Open(STEREO, HERE);
    auto taps = two;
    taps[80] = 0;
    taps[160] = 0.9f;
    Set(chain.Room(), Room(taps));
    const auto in = Tone(1, 300, 100 * BLOCK);
    const auto out = Play(chain, in, volume);
    const double most = Peak(out, 0, 5000, 40000) * volume;
    if (volume == 1)
    {
      EXPECT_LE(most, 1.0001);
      EXPECT_GT(most, 0.8);
      // Both speakers go down together: the picture of the sound does not move.
      EXPECT_NEAR(2, Peak(out, 0, 5000, 40000) / Peak(out, 1, 5000, 40000), 1.e-4);
    }
    else // With the volume down there is room for it.
      EXPECT_NEAR(1.8 * volume, most, 1.e-3);
  }
}

// A start that waits for its place: what goes in is not heard, and it is there when it is.
TEST(TestAEPcmChain, TakesInAheadAsItPlays)
{
  const auto in = Tone(0.5, 300, 40 * BLOCK);
  Chain chain;
  Set(chain.Room(), Room(Beat(3000, 1000)));
  Set(chain.Equalizer(), Equalizer(-6));
  chain.Open(STEREO, HERE);
  const auto plain = Play(chain, in);
  Chain ahead;
  Set(ahead.Room(), Room(Beat(3000, 1000)));
  Set(ahead.Equalizer(), Equalizer(-6));
  ahead.Open(STEREO, HERE);
  EXPECT_TRUE(ahead.Delays());
  size_t at = 0;
  std::vector<float> block(BLOCK * 2);
  float* planes[]{block.data()};
  while (ahead.Needs() > 0)
  {
    std::copy_n(in.begin() + at, block.size(), block.begin());
    ahead.Take(planes, BLOCK, BLOCK);
    at += block.size();
  }
  ahead.Skip(100);
  EXPECT_EQ(at / 2 - 100, ahead.Latency());
  const auto out = Play(ahead, {in.begin() + at, in.end()});
  ASSERT_EQ(plain.size() - 200, out.size());
  for (size_t n = 0; n < out.size(); ++n)
    ASSERT_NEAR(plain[n + 200], out[n], 1.e-6) << n;
}

namespace
{
int refused = 0;
unsigned int refusedRate = 0;
void Heard(Chain::Trouble trouble, unsigned int rate)
{
  refused += trouble == Chain::Trouble::REFUSED;
  refusedRate = rate;
}
} // namespace

TEST(TestAEPcmChain, SaysOnceThatARateIsTooMuch)
{
  Chain chain;
  chain.OnTrouble(&Heard);
  // A filter for each pair of speakers, of the longest there is, at the highest rate: no
  // computer that is under this test today can do it.
  auto room = std::make_shared<ROOM::Room>();
  room->name = "test";
  const std::vector<AEChannel> eight{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE,
                                     AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR};
  ROOM::Version version{768000, {}, {}};
  for (const auto from : eight)
    for (const auto to : eight)
    {
      version.routes.push_back({from, to, version.filters.size()});
      version.filters.push_back(Beat(1 << 18, 5));
    }
  room->versions = {version};
  Set(chain.Room(), {room, true});
  refused = 0;
  chain.Open(Output{768000, eight}, HERE);
  if (chain.Delays())
    GTEST_SKIP() << "this computer can do it";
  EXPECT_EQ(1, refused);
  EXPECT_EQ(768000U, refusedRate);
  chain.Open(std::nullopt, HERE);
  chain.Open(Output{768000, eight}, HERE);
  EXPECT_EQ(1, refused);
  // The sound goes on without it.
  std::vector<float> block(BLOCK * 8, 0.25f);
  float* planes[]{block.data()};
  EXPECT_EQ(BLOCK, chain.Process(planes, BLOCK, BLOCK, 1));
  EXPECT_EQ(std::vector<float>(BLOCK * 8, 0.25f), block);
}

TEST(TestAEPcmChain, KnowsWhenItDoesNotKeepUp)
{
  // Ten milliseconds of sound at a time.
  const auto after = [](double busy)
  {
    Load load;
    for (int blocks = 1; blocks <= 1000; ++blocks)
      if (load.Add(busy * 0.01, 0.01))
        return blocks * 0.01;
    return 0.;
  };
  EXPECT_EQ(0, after(ROOM::MAX_COST * 0.9));
  EXPECT_NEAR(1, after(ROOM::MAX_COST * 1.1), 0.05);
  EXPECT_NEAR(0.25, after(0.9), 0.02);
  // One moment is not a reason.
  Load load;
  for (int blocks = 0; blocks < 1000; ++blocks)
    EXPECT_FALSE(load.Add(blocks % 100 < 60 ? 0.0065 : 0.0001, 0.01)) << blocks;
}
