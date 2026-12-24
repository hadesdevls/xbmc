/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/BlurayPip.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::BLURAYPIP;

namespace
{
using Bytes = std::vector<uint8_t>;

void Put(Bytes& to, uint64_t value, size_t bytes)
{
  while (bytes--)
    to.push_back(static_cast<uint8_t>(value >> (8 * bytes)));
}

void Put(Bytes& to, std::string_view text)
{
  to.insert(to.end(), text.begin(), text.end());
}

void Put(Bytes& to, const Bytes& what)
{
  to.insert(to.end(), what.begin(), what.end());
}

//! what, after its length
Bytes Sized(const Bytes& what, size_t bytes)
{
  Bytes b;
  Put(b, what.size(), bytes);
  Put(b, what);
  return b;
}

Bytes StreamEntry(uint8_t where,
                  uint16_t pid,
                  uint8_t coding,
                  uint8_t subPath = 0,
                  uint8_t subClip = 0,
                  const Bytes& more = {})
{
  Bytes entry;
  Put(entry, where, 1);
  if (where != 1)
    Put(entry, subPath, 1);
  if (where == 2)
    Put(entry, subClip, 1);
  Put(entry, pid, 2);
  entry.resize(9);
  Bytes attributes;
  Put(attributes, coding, 1);
  Put(attributes, more);
  attributes.resize(5);
  Bytes b{Sized(entry, 1)};
  Put(b, Sized(attributes, 1));
  return b;
}

//! Two play items; the second one has a window inside its clip (1) and one in a clip of its own
//! (2), the second one of its sub-path, with subtitles
Bytes Mpls()
{
  Bytes items;
  for (const bool pip : {false, true})
  {
    Bytes streams;
    for (const int count : {1, 1, pip ? 1 : 0, 0, pip ? 1 : 0, pip ? 2 : 0, pip ? 2 : 0, 0})
      Put(streams, count, 1);
    Put(streams, 0, 4);
    Put(streams, StreamEntry(1, 0x1011, 0x1B));
    Put(streams, StreamEntry(1, 0x1100, 0x83));
    if (pip)
    {
      Put(streams, StreamEntry(1, 0x1200, 0x90, 0, 0, {'e', 'n', 'g'}));
      Put(streams, StreamEntry(2, 0x1201, 0x90, 1, 1, {'s', 'p', 'a'}));
      Put(streams, StreamEntry(2, 0x1202, 0x90, 1, 1, {'e', 'n', 'g'}));
      Put(streams, StreamEntry(3, 0x1A00, 0xA1, 0));
      Put(streams, 0x01000100, 4); // with the first sound of the film, and a byte to make them even
      Put(streams, StreamEntry(3, 0x1B00, 0x1B, 0));
      Put(streams, 0x01000100, 4); // with the first commentary
      Put(streams, 0x0000, 2); // with no subtitles
      Put(streams, StreamEntry(2, 0x1B01, 0xEA, 1, 1, {0x34}));
      Put(streams, 0x01000100, 4);
      Put(streams, 0x02000203, 4); // with those, after the ones of the film
    }
    Bytes item;
    Put(item, pip ? "00002" : "00001");
    Put(item, "M2TS");
    Put(item, 1, 2);
    Put(item, 0, 1);
    Put(item, pip ? 90000 : 45000, 4);
    Put(item, pip ? 90000 + 45000 * 60 : 45000 * 11, 4);
    item.resize(item.size() + 12);
    Bytes table;
    Put(table, 0, 2);
    Put(table, streams);
    Put(item, Sized(table, 2));
    Put(items, Sized(item, 2));
  }
  for (const uint8_t type : {uint8_t{7}, uint8_t{6}})
  {
    Bytes sub;
    Put(sub, "00003");
    Put(sub, "M2TS");
    Put(sub, type == 6 ? 1 : 0, 4); // whether there are more clips
    Put(sub, 0, 1);
    Put(sub, 1000, 4);
    Put(sub, 2000, 4);
    Put(sub, 1, 2);
    Put(sub, 123456, 4);
    if (type == 6)
    {
      Put(sub, 2, 1);
      Put(sub, 0, 1);
      Put(sub, "00004");
      Put(sub, "M2TS");
      Put(sub, 0, 1);
    }
    Bytes path;
    Put(path, 0, 1);
    Put(path, type, 1);
    Put(path, type == 6 ? 1 : 0, 2);
    Put(path, 0, 1);
    Put(path, 1, 1);
    Put(path, Sized(sub, 2));
    Put(items, Sized(path, 4));
  }
  Bytes list;
  Put(list, 0, 2);
  Put(list, 2, 2);
  Put(list, 2, 2);
  Put(list, items);
  list = Sized(list, 4);

  Bytes blocks;
  Put(blocks, 2, 2);
  Put(blocks, 1, 2); // the second play item
  Put(blocks, 1, 1);
  Put(blocks, 0, 1);
  Put(blocks, 1 << 12 | 0x800, 2);
  Put(blocks, 0, 1);
  Put(blocks, 32, 1);
  Put(blocks, 0, 2);
  Put(blocks, 4 + 2 + 2 * 14, 4);
  Put(blocks, 1, 2);
  Put(blocks, 2, 1);
  Put(blocks, 0, 1);
  Put(blocks, 2 << 12 | 0x400, 2);
  Put(blocks, 0, 4);
  Put(blocks, 4 + 2 + 2 * 14 + 2 + 2 * 8, 4);
  Put(blocks, 2, 2);
  Put(blocks, 90000 + 45000 * 5, 4);
  Put(blocks, 1200u << 20 | 60u << 8 | 2u << 4, 4);
  Put(blocks, 90000 + 45000 * 9, 4);
  Put(blocks, 100u << 20 | 600u << 8 | 1u << 4, 4);
  Put(blocks, 1, 2);
  Put(blocks, 0, 4);
  Put(blocks, 0u << 20 | 0u << 8 | 5u << 4, 4);
  blocks = Sized(blocks, 4);

  Bytes extension;
  Put(extension, 24, 4);
  Put(extension, 1, 4);
  Put(extension, 0x00010001, 4);
  Put(extension, 28, 4);
  Put(extension, blocks.size(), 4);
  Put(extension, 0, 4);
  Put(extension, blocks);

  Bytes b;
  Put(b, "MPLS0200");
  Put(b, 40, 4);
  Put(b, 40 + list.size(), 4);
  Put(b, 40 + list.size(), 4);
  b.resize(40);
  Put(b, list);
  Put(b, extension.size(), 4);
  Put(b, extension);
  return b;
}
} // namespace

TEST(TestBlurayPip, StreamsAndSubPaths)
{
  const auto playlist{Parse(Mpls())};
  ASSERT_TRUE(playlist);
  EXPECT_TRUE(playlist->Any());
  ASSERT_EQ(playlist->items.size(), 2u);
  EXPECT_TRUE(playlist->items[0].video.empty());
  EXPECT_EQ(playlist->items[1].clip, "00002");
  EXPECT_EQ(playlist->items[1].start, 450000u);
  ASSERT_EQ(playlist->items[1].video.size(), 2u);
  ASSERT_EQ(playlist->items[1].audio.size(), 1u);
  EXPECT_EQ(playlist->items[1].audio[0].pid, 0x1A00);
  EXPECT_EQ(playlist->items[1].audio[0].coding, 0xA1);
  EXPECT_EQ(playlist->items[1].video[0].pid, 0x1B00);
  EXPECT_EQ(playlist->items[1].video[1].pid, 0x1B01);
  EXPECT_EQ(playlist->items[1].video[1].subPath, 1);
  ASSERT_EQ(playlist->subPaths.size(), 2u);
  EXPECT_EQ(playlist->subPaths[0].type, SUB_PATH_IN_CLIP_PIP);
  EXPECT_FALSE(playlist->subPaths[0].repeat);
  EXPECT_EQ(playlist->subPaths[1].type, SUB_PATH_ASYNC_PIP);
  EXPECT_TRUE(playlist->subPaths[1].repeat);
  ASSERT_EQ(playlist->subPaths[1].items.size(), 1u);
  EXPECT_EQ(playlist->subPaths[1].items[0].syncItem, 1);
  EXPECT_EQ(playlist->subPaths[1].items[0].syncTime, 123456u);
  EXPECT_EQ(playlist->subPaths[0].items[0].clips, std::vector<std::string>{"00003"});
  EXPECT_EQ(playlist->subPaths[1].items[0].clips, (std::vector<std::string>{"00003", "00004"}));
  EXPECT_EQ(playlist->items[1].video[1].format, 0x34);
  EXPECT_EQ(playlist->items[1].video[1].coding, 0xEA);
  ASSERT_EQ(playlist->items[1].filmText.size(), 1u);
  EXPECT_EQ(playlist->items[1].filmText[0].pid, 0x1200);
  ASSERT_EQ(playlist->items[1].text.size(), 2u);
  EXPECT_EQ(playlist->items[1].text[0].pid, 0x1201);
  EXPECT_EQ(playlist->items[1].text[0].language, "spa");
}

TEST(TestBlurayPip, OnlyTheStreamsThatCanBeReadAreChosen)
{
  const auto playlist{Parse(Mpls())};
  ASSERT_TRUE(playlist);
  const auto& video{playlist->items[1].video};
  ASSERT_NE(Chosen(video, true, 1), nullptr);
  EXPECT_EQ(Chosen(video, true, 1)->pid, 0x1B00);
  EXPECT_EQ(Chosen(video, false, 1), nullptr);
  ASSERT_NE(Chosen(video, true, 2), nullptr); // in a file of its own
  EXPECT_FALSE(Chosen(video, true, 2)->WithFilm());
  EXPECT_EQ(Chosen(video, true, 0), nullptr);
  EXPECT_EQ(Chosen(video, true, 3), nullptr);

  Playlist other{*playlist};
  Stream stream{video[1]};
  EXPECT_TRUE(DETAIL::Readable(other.subPaths, stream));
  stream.subClip = 2; // the sub-path has two
  EXPECT_FALSE(DETAIL::Readable(other.subPaths, stream));
  stream.subClip = 1;
  stream.subPath = 2;
  EXPECT_FALSE(DETAIL::Readable(other.subPaths, stream));
  stream.subPath = 1;
  other.subPaths[1].type = 5;
  EXPECT_TRUE(DETAIL::Readable(other.subPaths, stream));
  other.subPaths[1].type = 2; // of something else
  EXPECT_FALSE(DETAIL::Readable(other.subPaths, stream));
}

TEST(TestBlurayPip, TheClockOfEach)
{
  Playlist playlist{*Parse(Mpls())};
  const Stream with{playlist.items[1].video[0]};
  const Stream apart{playlist.items[1].video[1]};
  EXPECT_EQ(ClockOf(playlist, 1, with), Clock::FILM);
  EXPECT_EQ(ClockOf(playlist, 1, apart), Clock::OWN);
  // the places of its window go by the film: so does it
  playlist.blocks[1].timeline = TIMELINE_MAIN;
  EXPECT_EQ(ClockOf(playlist, 1, apart), Clock::FILM);
  playlist.blocks[1].timeline = TIMELINE_SUB_PATH;
  playlist.subPaths[1].type = SUB_PATH_SYNC_PIP;
  EXPECT_EQ(ClockOf(playlist, 1, apart), Clock::FILM);
}

TEST(TestBlurayPip, PartsOfAFileOfItsOwn)
{
  Playlist playlist{*Parse(Mpls())};
  const Stream apart{playlist.items[1].video[1]};
  EXPECT_TRUE(SegmentsOf(playlist, playlist.items[1].video[0], Clock::FILM).empty());
  std::vector<SubItem>& items{playlist.subPaths[1].items};
  items.push_back({{"00005", "00006"}, 5000, 9000, 1, 90000 + 45000 * 3});
  items.push_back({{"00007"}, 5000, 9000, 1, 90000 + 45000 * 9}); // not in the clip it wants
  items[0].syncTime = 90000 + 45000;

  // with the film: where the moment of the film that each one goes with is, on the playlist
  EXPECT_EQ(SegmentsOf(playlist, apart, Clock::FILM),
            (std::vector<Segment>{{"00004", 1000, 2000, 450000 + 45000},
                                  {"00006", 5000, 9000, 450000 + 45000 * 3}}));
  // with a clock of its own: one after another
  EXPECT_EQ(SegmentsOf(playlist, apart, Clock::OWN),
            (std::vector<Segment>{{"00004", 1000, 2000, 0}, {"00006", 5000, 9000, 1000}}));
  items[1].syncItem = 7;
  EXPECT_EQ(SegmentsOf(playlist, apart, Clock::FILM).size(), 1u);
}

TEST(TestBlurayPip, WhereTheCommentaryIs)
{
  Playlist playlist{*Parse(Mpls())};
  const auto spans{[&playlist](unsigned int video, unsigned int audio, bool own)
                   {
                     State state;
                     state.playlist = std::make_shared<const Playlist>(playlist);
                     state.choice.videoOn = video != 0;
                     state.choice.audioOn = audio != 0;
                     state.choice.video = video;
                     state.choice.audio = audio;
                     return SpansOf(state, own);
                   }};
  const Item& item{playlist.items[1]};
  const int64_t from{static_cast<int64_t>(item.start)};
  const Span all{from, from + item.out - item.in};
  EXPECT_TRUE(SpansOf({}, true).empty());
  EXPECT_TRUE(spans(0, 0, true).empty());
  // with the film: the whole play item, and none of the one before it
  EXPECT_EQ(spans(1, 0, false), std::vector<Span>{all});
  // with a clock of its own: while it plays
  EXPECT_EQ(spans(2, 0, true), std::vector<Span>{all});
  EXPECT_TRUE(spans(2, 0, false).empty());
  // in a file of its own that goes with the film: its parts
  playlist.subPaths[1].type = SUB_PATH_SYNC_PIP;
  std::vector<SubItem>& items{playlist.subPaths[1].items};
  items = {{{"00005", "00006"}, 5000, 9000, 1, 90000 + 45000},
           {{"00005", "00006"}, 9000, 9000 + 45000 * 9999, 1, 90000 + 45000 * 2}};
  EXPECT_EQ(spans(2, 0, false),
            (std::vector<Span>{{from + 45000, from + 45000 + 4000}, {from + 90000, all.to}}));
}

TEST(TestBlurayPip, SubtitlesOfTheWindow)
{
  const auto playlist{Parse(Mpls())};
  ASSERT_TRUE(playlist);
  const Item& item{playlist->items[1]};
  ASSERT_NE(TextOf(item, 2), nullptr);
  EXPECT_EQ(TextOf(item, 2)->pid, 0x1201);
  EXPECT_EQ(TextOf(item, 3)->pid, 0x1202);
  EXPECT_EQ(TextOf(item, 1)->pid, 0x1201); // the number is one of the film's: as if only of these
  EXPECT_EQ(TextOf(item, 4), nullptr);
  EXPECT_EQ(TextOf(item, 0), nullptr);
  EXPECT_EQ(TextFor(item, 2, "eng"), 3u);
  EXPECT_EQ(TextFor(item, 2, "spa"), 2u);
  EXPECT_EQ(TextFor(item, 2, "fra"), 0u);
  EXPECT_EQ(TextFor(item, 1, "eng"), 0u); // they do not go with that window
  EXPECT_EQ(TextFor(item, 3, "eng"), 0u);
}

TEST(TestBlurayPip, WhatCanBeTurnedOn)
{
  State state;
  EXPECT_EQ(state.TextWith(2, 0x1200), 0u);
  EXPECT_TRUE(state.OffersNow().empty());
  state.playlist = std::make_shared<const Playlist>(*Parse(Mpls()));
  EXPECT_TRUE(state.OffersNow().empty()); // nothing in the first play item
  state.item = 1;
  // the one in a file of its own is one of them
  EXPECT_EQ(state.playlist->items[1].video[1].audio, std::vector<uint8_t>{1});
  EXPECT_EQ(state.OffersNow(), (std::vector<Offer>{{1, 1}, {2, 1}}));
  EXPECT_EQ(state.ChosenNow(), 0u);
  // with subtitles in the language of those of the film
  const Stream& english{state.playlist->items[1].filmText.at(0)};
  EXPECT_EQ(state.TextWith(2, english.pid), TextFor(state.playlist->items[1], 2, english.language));
  EXPECT_NE(state.TextWith(2, english.pid), 0u);
  EXPECT_EQ(state.TextWith(1, english.pid), 0u);
  EXPECT_EQ(state.TextWith(2, -1), 0u);
  state.choice.video = 1;
  EXPECT_EQ(state.ChosenNow(), 0u);
  state.choice.videoOn = true;
  EXPECT_EQ(state.ChosenNow(), 1u);

  // each window with a sound of those that go with it: the one that is chosen, where it is one
  Item item;
  const uint8_t with{static_cast<uint8_t>(Where::SAME_CLIP)};
  const auto video{[&](uint16_t pid, std::vector<uint8_t> audio)
                   {
                     Stream s;
                     s.where = with;
                     s.pid = pid;
                     s.audio = std::move(audio);
                     return s;
                   }};
  item.video = {video(0x1B00, {1, 3}), video(0x1B01, {2}), video(0x1B02, {})};
  item.audio = {video(0x1A00, {}), video(0x1A01, {}), video(0x1A02, {})};
  item.audio[1].readable = false;
  EXPECT_EQ(Offers(item, 0), (std::vector<Offer>{{1, 1}, {2, 0}, {3, 0}}));
  EXPECT_EQ(Offers(item, 3), (std::vector<Offer>{{1, 3}, {2, 0}, {3, 0}}));
  // a commentary of sound alone
  item.video.clear();
  EXPECT_EQ(Offers(item, 0), (std::vector<Offer>{{0, 1}, {0, 3}}));
}

TEST(TestBlurayPip, PlacesByTime)
{
  const auto playlist{Parse(Mpls())};
  ASSERT_TRUE(playlist);
  ASSERT_EQ(playlist->blocks.size(), 2u);
  EXPECT_EQ(BlockOf(*playlist, 0, 1), nullptr);
  const Block* block{BlockOf(*playlist, 1, 1)};
  ASSERT_NE(block, nullptr);
  EXPECT_EQ(block->timeline, TIMELINE_MAIN);
  EXPECT_FALSE(block->inTrickPlay);
  EXPECT_EQ(block->lumaKey, 32);
  EXPECT_EQ(BlockOf(*playlist, 1, 2)->timeline, 2);
  EXPECT_TRUE(BlockOf(*playlist, 1, 2)->inTrickPlay);
  EXPECT_FALSE(BlockOf(*playlist, 1, 2)->lumaKey);

  // the time of the title, on the clock of the clip of its play item
  const auto at{AtTime(*playlist, 450000 + 45000 * 5)};
  ASSERT_TRUE(at);
  EXPECT_EQ(at->item, 1u);
  EXPECT_EQ(at->time, 90000u + 45000 * 5);
  EXPECT_EQ(PlaceAt(*block, at->time - 1), nullptr);
  ASSERT_NE(PlaceAt(*block, at->time), nullptr);
  EXPECT_EQ(PlaceAt(*block, at->time)->x, 1200);
  EXPECT_EQ(PlaceAt(*block, at->time)->y, 60);
  EXPECT_EQ(PlaceAt(*block, 90000 + 45000 * 9 - 1)->x, 1200);
  EXPECT_EQ(PlaceAt(*block, 90000 + 45000 * 9)->x, 100);

  // by the film where the block says so, and otherwise by its own clip, from when it is turned on
  EXPECT_EQ(PlaceOf(*block, at->time), PlaceAt(*block, at->time));
  EXPECT_EQ(PlaceOf(*block, at->time - 1), nullptr);
  Block own{*block};
  own.timeline = TIMELINE_SUB_PATH;
  EXPECT_EQ(PlaceOf(own, at->time, 90000 + 45000 * 9), &own.places[1]);
  EXPECT_EQ(PlaceOf(own, at->time, 0), &own.places[0]);
  EXPECT_EQ(PlaceOf(own, at->time), &own.places[0]);
  own.places.clear();
  EXPECT_EQ(PlaceOf(own, at->time, 0), nullptr);
  EXPECT_FALSE(AtTime(*playlist, -1));
  EXPECT_FALSE(AtTime(*playlist, 450000 + 45000 * 60));
}

TEST(TestBlurayPip, SizeOfTheWindow)
{
  const Place half{0, 1200, 60, 2};
  auto r{Window(half, 0, 720, 480, 1920, 1080)};
  ASSERT_TRUE(r);
  EXPECT_EQ(r->x, 1200);
  EXPECT_EQ(r->y, 60);
  EXPECT_EQ(r->width, 360);
  EXPECT_EQ(r->height, 240);
  // the size that the disc's commands ask for goes first
  r = Window(half, 4, 720, 480, 1920, 1080);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->width, 1080);
  r = Window(half, 5, 720, 480, 1920, 1080);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->x, 0);
  EXPECT_EQ(r->width, 1920);
  // 0xF is the whole screen for them, also where the metadata has no size
  EXPECT_EQ(Window(half, 0xF, 720, 480, 1920, 1080), r);
  EXPECT_EQ(Window({0, 0, 0, 0}, 0xF, 720, 480, 1920, 1080), r);
  EXPECT_FALSE(Window({0, 0, 0, 0}, 0, 720, 480, 1920, 1080));
  EXPECT_FALSE(Window({0, 1920, 0, 1}, 0, 720, 480, 1920, 1080));
}

TEST(TestBlurayPip, WhatIsCutOrIsNoPlaylist)
{
  const Bytes whole{Mpls()};
  EXPECT_FALSE(Parse(Bytes{}));
  EXPECT_FALSE(Parse(Bytes(64, 0xFF)));
  // (with the address sanitizer: nothing is read out of the bytes)
  for (size_t n = 0; n < whole.size(); ++n)
  {
    const auto playlist{
        Parse(Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n)))};
    if (playlist)
    {
      EXPECT_LE(playlist->blocks.size(), 2u);
    }
  }
  // counts that say more than there is
  for (size_t n = 40; n < whole.size(); ++n)
  {
    Bytes broken{whole};
    broken[n] = 0xFF;
    Parse(broken);
  }
}
