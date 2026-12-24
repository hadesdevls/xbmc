/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AERoomProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace AE::ROOM;
constexpr unsigned int RATE = 48000;
constexpr size_t FADE = 960;
using Sound = std::vector<std::vector<float>>; // One for each speaker.

std::vector<float> Noise(size_t frames, unsigned int seed, float level = 0.5f)
{
  std::mt19937 random(seed);
  std::vector<float> noise(frames);
  for (auto& value : noise)
    value = level * (static_cast<float>(random() >> 8) / static_cast<float>(1 << 23) - 1);
  return noise;
}

Sound Noises(size_t speakers, size_t frames)
{
  Sound sound;
  for (size_t i = 0; i < speakers; ++i)
    sound.push_back(Noise(frames, 100 + static_cast<unsigned int>(i)));
  return sound;
}

// Some samples all along a filter, and its main sound at one place.
std::vector<float> Filter(size_t taps, size_t main, unsigned int seed)
{
  const auto noise = Noise(taps, seed, 0.02f);
  std::vector<float> filter(taps);
  for (size_t i = 0; i < taps; i += 1 + taps / 200 + (i & 1))
    filter[i] = noise[i];
  filter[taps - 1] = 0.01f;
  filter[main] = 0.7f;
  return filter;
}

Plan One(size_t speakers, std::vector<float> filter, size_t delay)
{
  Plan plan{std::vector<Plan::Plain>(speakers, {delay, 1}), {std::move(filter)}, {}, delay, 0};
  plan.length = plan.filters[0].size();
  for (size_t i = 0; i < speakers; ++i)
    plan.paths.push_back({i, i, 0});
  return plan;
}

Plan Untouched(size_t speakers)
{
  return {std::vector<Plan::Plain>(speakers)};
}

// What a plan has to give, the long way.
Sound Expected(const Plan& plan, const Sound& in, size_t frames)
{
  Sound out(in.size(), std::vector<float>(frames));
  std::vector<bool> filtered(in.size());
  std::vector<std::vector<double>> sum(in.size(), std::vector<double>(frames));
  for (const auto& path : plan.paths)
  {
    filtered[path.to] = true;
    const auto& taps = plan.filters[path.filter];
    for (size_t k = 0; k < taps.size(); ++k)
      for (size_t n = k; taps[k] != 0 && n < std::min(frames, k + in[0].size()); ++n)
        sum[path.to][n] += static_cast<double>(taps[k]) * in[path.from][n - k];
  }
  for (size_t i = 0; i < in.size(); ++i)
    for (size_t n = 0; n < frames; ++n)
    {
      const auto& [delay, gain] = plan.speakers[i];
      if (filtered[i])
        out[i][n] = static_cast<float>(sum[i][n]);
      else if (n >= delay && n - delay < in[i].size())
        out[i][n] = in[i][n - delay] * gain;
    }
  return out;
}

struct Player
{
  explicit Player(size_t speakers) : out(speakers) {}

  void Take(Plan plan, bool fade = true)
  {
    auto next = std::make_unique<Processor>(std::move(plan), RATE);
    processor.swap(next);
    processor->Follow(std::move(next), fade);
  }
  // As the engine does: what the processor still has goes out before more comes in.
  void Play(const Sound& in, size_t from, size_t frames, size_t block, bool interleaved = false)
  {
    const size_t speakers = in.size();
    while (frames > 0)
    {
      const bool held = processor && processor->Surplus() > 0;
      const size_t count = std::min(held ? block : frames, block);
      std::vector<float> samples(speakers * count);
      std::vector<float*> planes;
      if (interleaved)
        planes.push_back(samples.data());
      for (size_t i = 0; i < speakers; ++i)
      {
        if (!interleaved)
          planes.push_back(&samples[i * count]);
        for (size_t n = 0; n < count && !held; ++n)
          samples[interleaved ? n * speakers + i : i * count + n] = in[i][from + n];
      }
      size_t given = count;
      if (held)
        given = processor->Release(planes, count);
      else
      {
        if (processor)
          given = processor->Process(planes, count);
        from += count;
        frames -= count;
        taken += count;
      }
      for (size_t i = 0; i < speakers; ++i)
        for (size_t n = 0; n < given; ++n)
          out[i].push_back(samples[interleaved ? n * speakers + i : i * count + n]);
      // What the engine tells the players is always what really happens.
      if (processor)
        latencies.push_back(static_cast<long>(processor->Latency()) -
                            static_cast<long>(taken - out[0].size()));
    }
  }

  std::unique_ptr<Processor> processor;
  Sound out;
  size_t taken{0};
  std::vector<long> latencies;
};

// Between what a filter gives and what came out, that starts with the start of the sound.
double Difference(const std::vector<float>& given, size_t delay, const std::vector<float>& out)
{
  double most = 0;
  for (size_t n = 0; n < out.size(); ++n)
  {
    if (!std::isfinite(out[n]))
      return INFINITY;
    most = std::max(most, std::abs(static_cast<double>(given.at(n + delay)) - out[n]));
  }
  return most;
}

TEST(TestAERoomProcessor, FiltersOfAnyLengthInBlocksOfAnySize)
{
  const auto in = Noises(2, 9000);
  for (const size_t taps : {1, 7, 256, 257, 1025, 5000, 8193, 40000})
  {
    auto plan = One(2, Filter(taps, taps / 3, 5), taps / 3);
    plan.filters.push_back(Filter(taps / 2 + 1, 0, 6));
    plan.paths = {{0, 0, 0}, {1, 0, 1}, {1, 1, 1}};
    const auto expected = Expected(plan, in, 9000);
    for (const size_t block : {size_t{61}, size_t{441}, size_t{1024}, size_t{2048}, size_t{6000}})
    {
      SCOPED_TRACE(testing::Message() << taps << " taps, blocks of " << block);
      Player player(2);
      player.Take(plan, false);
      player.Play(in, 0, 9000, block, block == 1024);
      // (nothing comes out of one that needs more than all that came in)
      const size_t delay = std::min<size_t>(taps / 3, 9000);
      ASSERT_EQ(9000 - delay, player.out[0].size());
      for (size_t i = 0; i < 2; ++i)
        EXPECT_LT(Difference(expected[i], delay, player.out[i]), 2.e-6);
      EXPECT_EQ(delay, player.processor->Latency());
      EXPECT_EQ(taps / 3 - delay, player.processor->Needs());
    }
  }
}

TEST(TestAERoomProcessor, AllItsWorkIsKeptUntilTheSoundEnds)
{
  const size_t taps = 9000;
  const auto in = Noises(1, 5000);
  const auto plan = One(1, Filter(taps, 4000, 5), 4000);
  const auto expected = Expected(plan, in, 5000 + taps);
  Player player(1);
  player.Take(plan, false);
  player.Play(in, 0, 5000, 1024);
  const size_t rest = player.processor->Rest();
  EXPECT_EQ(taps - 1, rest);
  player.Play({std::vector<float>(rest)}, 0, rest, 1024);
  EXPECT_EQ(0, player.processor->Rest());
  EXPECT_EQ(1000 + rest, player.out[0].size());
  EXPECT_LT(Difference(expected[0], 4000, player.out[0]), 2.e-6);
}

TEST(TestAERoomProcessor, NothingToDoLeavesEveryBit)
{
  auto in = Noises(3, 5000);
  in[1][20] = 1.e-40f; // Too small to be a normal number, and it stays.
  in[2][30] = 7;
  for (const bool fade : {false, true})
  {
    Player player(3);
    player.Take(Untouched(3), fade);
    player.Play(in, 0, FADE + 40, 500);
    player.Play(in, FADE + 40, 5000 - FADE - 40, 777);
    EXPECT_EQ(in, player.out);
    EXPECT_EQ(1.e-40f, player.out[1][20]);
    EXPECT_EQ(0, player.processor->Latency());
    EXPECT_FALSE(player.processor->Fading());
  }
}

TEST(TestAERoomProcessor, SpeakersWithoutAFilterWaitForTheOthers)
{
  const auto in = Noises(2, 9000);
  auto plan = One(2, Filter(6000, 3000, 5), 3000);
  plan.paths = {{0, 0, 0}};
  plan.speakers[1].gain = 0.25f;
  const auto expected = Expected(plan, in, 9000);
  Player player(2);
  player.Take(plan, false);
  player.Play(in, 0, 9000, 1024);
  EXPECT_LT(Difference(expected[0], 3000, player.out[0]), 2.e-6);
  EXPECT_EQ(std::vector<float>(expected[1].begin() + 3000, expected[1].end()), player.out[1]);
}

// The heart of it: a film goes on at the same moment while the filter changes.
TEST(TestAERoomProcessor, AChangeStaysAtTheSameMomentOfTheProgram)
{
  struct Case
  {
    size_t before;
    size_t after;
  };
  for (const auto& [before, after] : {Case{0, 4000}, Case{4000, 0}, Case{300, 9000},
                                      Case{9000, 300}, Case{2000, 2000}, Case{0, 1}})
  {
    SCOPED_TRACE(testing::Message() << before << " to " << after);
    const auto in = Noises(2, 40000);
    const auto plan = [&](size_t delay, unsigned int seed)
    { return delay ? One(2, Filter(2 * delay, delay, seed), delay) : Untouched(2); };
    const auto first = plan(before, 5);
    const auto second = plan(after, 6);
    Player player(2);
    player.Take(first, false);
    player.Play(in, 0, 15000, 1024);
    player.Take(second);
    EXPECT_TRUE(player.processor->Fading());
    player.Play(in, 15000, 25000, 1024);
    EXPECT_FALSE(player.processor->Fading());
    EXPECT_EQ(after, player.processor->Latency());
    EXPECT_EQ(0, player.processor->Surplus());
    for (const long wrong : player.latencies)
      ASSERT_EQ(0, wrong);

    // By the moment of the program: the first thing that comes out is its start, and it goes
    // on without a jump whatever each filter takes.
    const auto a = Expected(first, in, 50000);
    const auto b = Expected(second, in, 50000);
    const size_t change = 15000 - before; // The first moment that both can play.
    for (size_t i = 0; i < 2; ++i)
    {
      const auto& out = player.out[i];
      const size_t end = out.size();
      ASSERT_EQ(40000 - after, end);
      double most = 0;
      for (size_t n = 0; n < end; ++n)
      {
        const double now = out[n];
        const double old = a[i][before + n];
        const double fresh = b[i][after + n];
        double wrong = 0;
        if (n < change)
          wrong = now - old;
        // (a filter that comes in after nothing has none of the sound before it)
        else if (n >= change + FADE && (before || n >= change + FADE + 2 * after))
          wrong = now - fresh;
        else if (n < change + FADE && before)
        {
          const double t = static_cast<double>(n - change) / FADE;
          wrong = now - (old + t * t * (3 - 2 * t) * (fresh - old));
        }
        most = std::max(most, std::abs(wrong));
      }
      EXPECT_LT(most, 3.e-6);
    }
  }
}

TEST(TestAERoomProcessor, ChangesOnTopOfOneAnother)
{
  const auto in = Noises(1, 90000);
  Player player(1);
  size_t at = 0;
  const auto play = [&](size_t frames)
  {
    player.Play(in, at, frames, 700);
    at += frames;
  };
  play(3000);
  const size_t delays[]{5000, 200, 0, 7000, 0, 3000};
  Plan last;
  for (const size_t delay : delays)
  {
    // The engine lets one end before the next: each one still has sound to give then.
    while (player.processor && player.processor->Fading())
      play(100);
    last = delay ? One(1, Filter(2 * delay, delay, 9), delay) : Untouched(1);
    player.Take(last);
    play(1500);
  }
  play(90000 - at);
  for (const long wrong : player.latencies)
    ASSERT_EQ(0, wrong);
  const auto expected = Expected(last, in, 90000);
  ASSERT_EQ(90000 - 3000, player.out[0].size());
  double most = 0;
  for (size_t n = 60000; n < 87000; ++n)
    most = std::max(most, std::abs(static_cast<double>(expected[0][n + 3000]) - player.out[0][n]));
  EXPECT_LT(most, 2.e-6);
}

TEST(TestAERoomProcessor, AfterAJumpNothingOfTheLastSoundIsLeft)
{
  const auto in = Noises(1, 20000);
  const auto plan = One(1, Filter(6000, 3000, 5), 3000);
  Player player(1);
  player.Take(plan, false);
  player.Play(in, 0, 7000, 1024);
  EXPECT_GT(player.processor->Rest(), 0);
  player.processor->Discontinuity();
  EXPECT_EQ(0, player.processor->Rest());
  EXPECT_EQ(0, player.processor->Latency());
  EXPECT_EQ(3000, player.processor->Needs());
  player.out[0].clear();
  player.Play(in, 7000, 9000, 1024);
  const auto expected = Expected(plan, {{in[0].begin() + 7000, in[0].begin() + 16000}}, 9000);
  EXPECT_EQ(6000, player.out[0].size());
  EXPECT_LT(Difference(expected[0], 3000, player.out[0]), 2.e-6);

  // Also in the middle of a change, in both directions.
  for (const bool longer : {false, true})
  {
    player.Take(longer ? One(1, Filter(9000, 8000, 7), 8000) : Untouched(1));
    player.Play(in, 0, 300, 100);
    player.processor->Discontinuity();
    EXPECT_EQ(longer ? 8000 : 0, player.processor->Needs());
    EXPECT_EQ(0, player.processor->Latency());
    EXPECT_EQ(0, player.processor->Surplus());
  }
}

// A start that knows its place in time: what the filter needs goes in first, and what is late
// by then is left out.
TEST(TestAERoomProcessor, TakesInAheadAndLeavesOutWhatIsLate)
{
  const auto in = Noises(1, 20000);
  const auto plan = One(1, Filter(6000, 3000, 5), 3000);
  const auto expected = Expected(plan, in, 20000);
  Processor room(plan, RATE);
  room.Follow(nullptr, false);
  std::vector<float> block(1024);
  std::vector<float*> planes{block.data()};
  size_t at = 0;
  const auto take = [&](size_t frames)
  {
    std::copy_n(in[0].begin() + at, frames, block.begin());
    room.Take(planes, frames);
    at += frames;
  };
  room.Skip(500); // Nothing came in: there is nothing to leave out.
  EXPECT_EQ(3000, room.Needs());
  while (room.Needs() > 0)
    take(1024);
  EXPECT_EQ(3072, room.Latency());
  ASSERT_EQ(72, room.Surplus());
  ASSERT_EQ(50, room.Release(planes, 50));
  EXPECT_LT(Difference(expected[0], 3000, {block.begin(), block.begin() + 50}), 2.e-6);

  room.Skip(1000);
  EXPECT_EQ(2022, room.Latency());
  EXPECT_EQ(978, room.Needs());
  take(1000);
  ASSERT_EQ(22, room.Release(planes, 1024));
  EXPECT_LT(Difference(expected[0], 4050, {block.begin(), block.begin() + 22}), 2.e-6);
  // Everything that it has, at most: the next frame to come in is the next one to be heard.
  room.Skip(100000);
  EXPECT_EQ(0, room.Latency());
  EXPECT_EQ(3000, room.Needs());
  while (room.Needs() > 0)
    take(1000);
  take(500);
  ASSERT_EQ(500, room.Release(planes, 1024));
  EXPECT_LT(Difference(expected[0], 7072, {block.begin(), block.begin() + 500}), 2.e-6);
}

// Another filter before anything was heard of the last one: there is nothing to fade out.
TEST(TestAERoomProcessor, AChangeBeforeTheFirstSound)
{
  const auto in = Noises(1, 20000);
  for (const size_t delay : {500, 6000})
  {
    const auto plan = One(1, Filter(2 * delay, delay, 6), delay);
    Player player(1);
    player.Take(One(1, Filter(6000, 3000, 5), 3000), false);
    player.Play(in, 0, 2000, 500);
    ASSERT_TRUE(player.out[0].empty());
    player.Take(plan);
    player.Play(in, 2000, 18000, 1024);
    for (const long wrong : player.latencies)
      ASSERT_EQ(0, wrong);
    ASSERT_EQ(20000 - delay, player.out[0].size());
    EXPECT_LT(Difference(Expected(plan, in, 20000)[0], delay, player.out[0]), 2.e-6);
  }
}

TEST(TestAERoomProcessor, ADamagedSampleDoesNotStay)
{
  auto in = Noises(1, 9000);
  const auto plan = One(1, Filter(2000, 100, 5), 100);
  auto clean = in;
  clean[0][500] = clean[0][501] = clean[0][502] = 0;
  in[0][500] = std::nanf("");
  in[0][501] = INFINITY;
  in[0][502] = -3.e35f;
  const auto expected = Expected(plan, clean, 9000);
  Player player(1);
  player.Take(plan, false);
  player.Play(in, 0, 9000, 1024);
  EXPECT_LT(Difference(expected[0], 100, player.out[0]), 2.e-6);
}

TEST(TestAERoomProcessor, MeasuresItsCostWithoutATrace)
{
  const auto in = Noises(1, 9000);
  const auto plan = One(1, Filter(6000, 3000, 5), 3000);
  Processor measured(plan, RATE);
  EXPECT_GT(measured.Cost(), 0);
  EXPECT_EQ(0, measured.Rest());
  EXPECT_EQ(0, Processor(Untouched(2), RATE).Cost());
  Player player(1);
  player.processor = std::make_unique<Processor>(plan, RATE);
  player.processor->Cost();
  player.Play(in, 0, 9000, 1024);
  EXPECT_LT(Difference(Expected(plan, in, 9000)[0], 3000, player.out[0]), 2.e-6);
}
} // namespace
