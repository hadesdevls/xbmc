/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/BlurayPipClip.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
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

void PutTime(Bytes& to, unsigned int mark, int64_t time)
{
  Put(to, static_cast<uint64_t>(mark << 4 | (time >> 30 & 7) << 1 | 1), 1);
  Put(to, static_cast<uint64_t>((time >> 15 & 0x7FFF) << 1 | 1), 2);
  Put(to, static_cast<uint64_t>((time & 0x7FFF) << 1 | 1), 2);
}

//! A unit as packets: what does not fill the last one is an adaptation field
Bytes Packets(uint16_t pid,
              const Bytes& data,
              std::optional<int64_t> pts,
              std::optional<int64_t> dts = std::nullopt,
              bool sized = true)
{
  Bytes unit{0, 0, 1, 0xFD};
  const size_t times{(pts ? 5u : 0u) + (dts ? 5u : 0u)};
  Put(unit, sized ? 3 + times + data.size() : 0, 2);
  Put(unit, 0x80, 1);
  Put(unit, (pts ? 0x80 : 0) | (dts ? 0x40 : 0), 1);
  Put(unit, times, 1);
  if (pts)
    PutTime(unit, dts ? 3 : 2, *pts);
  if (dts)
    PutTime(unit, 1, *dts);
  unit.insert(unit.end(), data.begin(), data.end());

  Bytes b;
  for (size_t at = 0; at < unit.size();)
  {
    const size_t size{std::min<size_t>(unit.size() - at, 184)};
    Put(b, 0, 4);
    Put(b, 0x47, 1);
    Put(b, (at == 0 ? 0x4000 : 0) | pid, 2);
    Put(b, size < 184 ? 0x30 : 0x10, 1);
    if (size < 184)
    {
      Put(b, 183 - size, 1);
      b.resize(b.size() + 183 - size, 0xFF);
    }
    b.insert(b.end(), unit.begin() + static_cast<std::ptrdiff_t>(at),
             unit.begin() + static_cast<std::ptrdiff_t>(at + size));
    at += size;
  }
  return b;
}

Bytes Data(size_t size, uint8_t first)
{
  Bytes b(size);
  std::iota(b.begin(), b.end(), first);
  return b;
}

//! What is given of some bytes, read in pieces
std::vector<CUnits::Unit> Units(const Bytes& bytes,
                                const std::vector<uint16_t>& pids,
                                size_t piece,
                                size_t from = 0)
{
  std::vector<CUnits::Unit> units;
  const auto give{[&](CUnits::Unit&& unit) { units.push_back(std::move(unit)); }};
  CUnits reader{pids};
  for (std::span<const uint8_t> rest{std::span(bytes).subspan(from)}; !rest.empty();)
  {
    const size_t size{std::min(piece, rest.size())};
    reader.Read(rest.first(size), give);
    rest = rest.subspan(size);
  }
  reader.End(give);
  return units;
}

struct Point
{
  uint32_t time; //!< 1/45000 s
  uint32_t packet;
};

//! A CLIPINF file with the entry points of some streams
Bytes Clpi(const std::vector<std::pair<uint16_t, std::vector<Point>>>& streams)
{
  Bytes head;
  Bytes tables;
  Put(head, 0, 1);
  Put(head, streams.size(), 1);
  for (const auto& [pid, points] : streams)
  {
    Bytes coarse;
    Bytes fine;
    std::optional<uint64_t> last;
    for (size_t n = 0; n < points.size(); ++n)
    {
      // one coarse entry for each time and place whose high bits are other ones
      const uint64_t high{static_cast<uint64_t>(points[n].time >> 19) << 32 |
                          points[n].packet >> 17};
      if (high != last)
        Put(coarse,
            static_cast<uint64_t>(n) << 46 |
                static_cast<uint64_t>(points[n].time >> 18 & 0x3FFF) << 32 | points[n].packet,
            8);
      last = high;
      Put(fine, (points[n].time >> 8 & 0x7FF) << 17 | (points[n].packet & 0x1FFFF), 4);
    }
    Put(head, pid, 2);
    Put(head, 1ull << 34 | coarse.size() / 8 << 18 | points.size(), 6);
    Put(head, 2 + 12 * streams.size() + tables.size(), 4);
    Put(tables, 4 + coarse.size(), 4);
    tables.insert(tables.end(), coarse.begin(), coarse.end());
    tables.insert(tables.end(), fine.begin(), fine.end());
  }
  Bytes b{'H', 'D', 'M', 'V', '0', '2', '0', '0'};
  Put(b, 0, 8);
  Put(b, 40, 4); // where it is
  b.resize(40);
  Put(b, 2 + head.size() + tables.size(), 4);
  Put(b, 1, 2);
  b.insert(b.end(), head.begin(), head.end());
  b.insert(b.end(), tables.begin(), tables.end());
  return b;
}
} // namespace

TEST(TestBlurayPipClip, UnitsOfTheStreamsThatAreWanted)
{
  // two streams, one packet of each in turns, and one that is not wanted
  const Bytes picture{Data(1000, 1)};
  const Bytes sound{Data(400, 7)};
  const int64_t late{0x1FFFFFF00}; // (all the 33 bits)
  const Bytes a{Packets(0x1B00, picture, late, late - 3003)};
  const Bytes b{Packets(0x1A00, sound, 90000)};
  const Bytes c{Packets(0x1011, Data(300, 3), 90000)};
  Bytes bytes;
  for (size_t at = 0; at < a.size(); at += PACKET)
  {
    for (const Bytes* stream : {&a, &b, &c})
    {
      if (at < stream->size())
        bytes.insert(bytes.end(), stream->begin() + static_cast<std::ptrdiff_t>(at),
                     stream->begin() + static_cast<std::ptrdiff_t>(at + PACKET));
    }
  }
  for (const size_t piece : {size_t{1}, size_t{100}, size_t{192}, size_t{6144}})
  {
    const auto units{Units(bytes, {0x1B00, 0x1A00}, piece)};
    ASSERT_EQ(units.size(), 2u) << piece;
    EXPECT_EQ(units[0].pid, 0x1A00); // it was whole first
    EXPECT_EQ(units[0].data, sound);
    EXPECT_EQ(units[0].pts, 90000);
    EXPECT_FALSE(units[0].dts);
    EXPECT_EQ(units[1].pid, 0x1B00);
    EXPECT_EQ(units[1].data, picture);
    EXPECT_EQ(units[1].pts, late);
    EXPECT_EQ(units[1].dts, late - 3003);
  }
}

TEST(TestBlurayPipClip, UnitsThatDoNotSayTheirSize)
{
  // as pictures are: each one ends where the next one begins, and the last one with the clip
  Bytes bytes{Packets(0x1B00, Data(500, 1), 1000, std::nullopt, false)};
  const size_t second{bytes.size()};
  const Bytes next{Packets(0x1B00, Data(600, 2), 4754, std::nullopt, false)};
  bytes.insert(bytes.end(), next.begin(), next.end());
  auto units{Units(bytes, {0x1B00}, 6144)};
  ASSERT_EQ(units.size(), 2u);
  EXPECT_EQ(units[0].data, Data(500, 1));
  EXPECT_EQ(units[1].data, Data(600, 2));
  EXPECT_EQ(units[1].pts, 4754);
  // from the middle of the first one: only the whole one
  units = Units(bytes, {0x1B00}, 6144, PACKET);
  ASSERT_EQ(units.size(), 1u);
  EXPECT_EQ(units[0].pts, 4754);
  EXPECT_GT(second, PACKET);
}

TEST(TestBlurayPipClip, AUnitThatEndsInsideAPacket)
{
  Bytes bytes{Packets(0x1B00, Data(100, 1), 1000)};
  ASSERT_EQ(bytes.size(), PACKET);
  // its size, after the packet's head, its adaptation field and 00 00 01 and what it is
  bytes[9 + bytes[8] + 5] = 3 + 5 + 60;
  const auto units{Units(bytes, {0x1B00}, 6144)};
  ASSERT_EQ(units.size(), 1u);
  EXPECT_EQ(units[0].data, Data(60, 1));
}

TEST(TestBlurayPipClip, UnitsOfAnotherPlace)
{
  const Bytes a{Packets(0x1B00, Data(500, 1), 1000)};
  const Bytes b{Packets(0x1B00, Data(500, 2), 2000)};
  std::vector<CUnits::Unit> units;
  const auto give{[&](CUnits::Unit&& unit) { units.push_back(std::move(unit)); }};
  CUnits reader{{0x1B00}};
  reader.Read(std::span(a).first(PACKET + 50), give);
  reader.Clear();
  reader.Read(b, give);
  reader.End(give);
  ASSERT_EQ(units.size(), 1u);
  EXPECT_EQ(units[0].data, Data(500, 2));
}

TEST(TestBlurayPipClip, WhereToReadFrom)
{
  // some of them after 2^19 of time and 2^17 packets, where only the coarse entries say it
  const std::vector<Point> video{{45000 * 1, 0},
                                 {45000 * 2, 5000},
                                 {45000 * 12, 100000},
                                 {45000 * 13, 140000},
                                 {45000 * 32, 300000}};
  const CIndex index{CIndex::Parse(Clpi({{0x1B00, video}, {0x1B01, {{45000 * 3, 77}}}}))};
  EXPECT_EQ(index.Find(0x1B00, 0), 0);
  for (size_t n = 0; n < video.size(); ++n)
  {
    // (their times are kept in 256ths)
    const uint32_t until{n + 1 < video.size() ? video[n + 1].time - 256 : video[n].time + 900000};
    EXPECT_EQ(index.Find(0x1B00, video[n].time), int64_t{video[n].packet} * 192) << n;
    EXPECT_EQ(index.Find(0x1B00, video[n].time & ~0xFFu), int64_t{video[n].packet} * 192) << n;
    EXPECT_EQ(index.Find(0x1B00, until), int64_t{video[n].packet} * 192) << n;
  }
  EXPECT_EQ(index.Find(0x1B01, 45000 * 9), 77 * 192);
  EXPECT_EQ(index.Find(0x1A00, 45000 * 2), 5000 * 192); // sound: with the pictures
  EXPECT_EQ(CIndex{}.Find(0x1B00, 45000), 0);
}

TEST(TestBlurayPipClip, AnIndexThatIsCut)
{
  const Bytes whole{Clpi({{0x1B00, {{45000, 0}, {90000, 5000}, {900000, 200000}}}})};
  // (with the address sanitizer: nothing is read out of the bytes)
  for (size_t n = 0; n < whole.size(); ++n)
  {
    const CIndex index{CIndex::Parse(std::span(whole).first(n))};
    EXPECT_LE(index.Find(0x1B00, 0xFFFFFFFF), 200000 * 192);
  }
  for (size_t n = 40; n < whole.size(); ++n)
  {
    Bytes broken{whole};
    broken[n] = 0xFF;
    CIndex::Parse(broken);
  }
}

TEST(TestBlurayPipClip, AnIndexThatGoesBack)
{
  // the last one of the coarse entries says that its fine ones are from the first on
  Bytes broken{Clpi({{0x1B00,
                      {{45000 * 1, 0},
                       {45000 * 2, 5000},
                       {45000 * 12, 100000},
                       {45000 * 13, 140000},
                       {45000 * 25, 300000}}}})};
  const auto get{[&broken](size_t at)
                 {
                   return static_cast<size_t>(broken[at]) << 24 |
                          static_cast<size_t>(broken[at + 1]) << 16 |
                          static_cast<size_t>(broken[at + 2]) << 8 | broken[at + 3];
                 }};
  const size_t map{get(16) + 6};
  const size_t last{map + get(map + 10) + 4 + 8 * 3};
  ASSERT_EQ(get(last) >> 14, 4u);
  broken[last] = broken[last + 1] = 0;
  broken[last + 2] &= 0x3F;
  // each of them is read once: those of before are not read with its time
  const CIndex index{CIndex::Parse(broken)};
  EXPECT_EQ(index.Find(0x1B00, (4u << 18) + 50000), 100000 * 192);
  EXPECT_EQ(index.Find(0x1B00, 45000 * 25), 300000 * 192);
}

TEST(TestBlurayPipClip, HeadersOfTheDecoder)
{
  const Bytes unit{0, 0, 1, 0x0F, 0xC1, 0x02, 0, 0, 1, 0x0E, 0x55, 0, 0, 1, 0x0D, 0x99, 0x98};
  EXPECT_EQ(HeadersOfVc1(unit), Bytes(unit.begin(), unit.begin() + 11));
  EXPECT_TRUE(HeadersOfVc1(std::span(unit).subspan(11)).empty()); // a picture without them
  EXPECT_TRUE(HeadersOfVc1({}).empty());
}
