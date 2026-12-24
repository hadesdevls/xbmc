/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayPip.h
 * \brief Hades: what a playlist of a Blu-ray says of its picture-in-picture (the secondary video
 *        and the secondary audio, a commentary shown in a window over the film).
 *
 * libbluray reads all of it and keeps it private: neither BLURAY_TITLE_INFO nor
 * bd_get_playlist_info() has the sub-paths or the picture-in-picture metadata (extension data 1.1:
 * where the window is, how large, which luma is transparent). The playlist is read again here, from
 * the bytes that bd_read_file() gives. Only what the picture-in-picture needs is kept.
 *
 * All times are in the units of the playlist, 1/45000 s.
 */

#include "BlurayPipTail.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::BLURAYPIP
{
//! Whether it is shown (off by default)
inline constexpr std::string_view SETTING = "disc.secondaryvideo";
//! Whether the film's sound is decoded while there is a commentary to hear (off by default: sound
//! that passes through goes out as the disc has it, and nothing can be added to it)
inline constexpr std::string_view SETTING_DECODE = "disc.secondaryaudiodecode";

//! Where a stream of the table of a play item is (the type of its entry)
enum class Where : uint8_t
{
  CLIP = 1, //!< the clip of the play item
  SUB_PATH = 2, //!< a clip of its own, of a sub-path (types 5 and 6)
  SAME_CLIP = 3, //!< the clip of the play item, as a sub-path of type 7 says
};

struct Stream
{
  uint8_t where{0};
  uint8_t subPath{0};
  uint8_t subClip{0};
  uint16_t pid{0};
  uint8_t coding{0};
  std::vector<uint8_t> audio; //!< of a video: the secondary audio streams (from 1) that go with it

  //! Whether it is read with the film, in its clip
  bool WithFilm() const { return where != static_cast<uint8_t>(Where::SUB_PATH); }
};

struct Item
{
  std::string clip;
  uint32_t in{0};
  uint32_t out{0};
  uint64_t start{0}; //!< where it starts in the playlist
  std::vector<Stream> video; //!< the secondary video streams, in the disc's order
  std::vector<Stream> audio; //!< the secondary audio streams
};

struct SubItem
{
  std::string clip;
  uint32_t in{0};
  uint32_t out{0};
  uint16_t syncItem{0};
  uint32_t syncTime{0};
};

struct SubPath
{
  uint8_t type{0};
  bool repeat{false};
  std::vector<SubItem> items;
};

//! How large the window is: the factor of its metadata or of PSR 14
enum class Scale : uint8_t
{
  FULL_SIZE = 1,
  HALF = 2,
  QUARTER = 3,
  ONE_AND_A_HALF = 4,
  FULL_SCREEN = 5,
};

struct Place
{
  uint32_t time{0}; //!< from when (the clock that Block::timeline names)
  uint16_t x{0}; //!< its left edge, in pixels of the film
  uint16_t y{0}; //!< its top edge
  uint8_t scale{0};
};

struct Block
{
  uint16_t item{0};
  uint8_t video{0}; //!< the secondary video stream it is of, from 1
  //! 1: the clock of the play item; 2: of the sub-path; 3: the film's, its own start
  uint8_t timeline{0};
  bool inTrickPlay{false};
  std::optional<uint8_t> lumaKey; //!< that luma or darker is transparent
  std::vector<Place> places;
};

constexpr uint8_t TIMELINE_MAIN = 1;
constexpr uint8_t SUB_PATH_ASYNC_PIP = 6;
constexpr uint8_t SUB_PATH_IN_CLIP_PIP = 7;

struct Playlist
{
  std::vector<Item> items;
  std::vector<SubPath> subPaths;
  std::vector<Block> blocks;

  //! Whether there is anything to show or to hear
  bool Any() const
  {
    return std::ranges::any_of(items,
                               [](const Item& i) { return !i.video.empty() || !i.audio.empty(); });
  }
};

namespace DETAIL
{
class CReader
{
public:
  explicit CReader(std::span<const uint8_t> data) : m_data(data) {}
  bool Seek(size_t pos)
  {
    m_ok = m_ok && pos <= m_data.size();
    if (m_ok)
      m_pos = pos;
    return m_ok;
  }
  void Skip(size_t bytes) { Seek(m_pos + bytes); }
  size_t Pos() const { return m_pos; }
  bool Ok() const { return m_ok; }
  uint32_t Get(size_t bytes)
  {
    if (!m_ok || m_data.size() - m_pos < bytes)
    {
      m_ok = false;
      return 0;
    }
    uint32_t value{0};
    while (bytes--)
      value = value << 8 | m_data[m_pos++];
    return value;
  }
  std::string Text(size_t bytes)
  {
    std::string text;
    while (bytes-- && m_ok)
      text.push_back(static_cast<char>(Get(1)));
    return text;
  }

private:
  std::span<const uint8_t> m_data;
  size_t m_pos{0};
  bool m_ok{true};
};

inline Stream ReadStream(CReader& r)
{
  Stream s;
  size_t end{r.Get(1)};
  end += r.Pos();
  s.where = static_cast<uint8_t>(r.Get(1));
  if (s.where == static_cast<uint8_t>(Where::SUB_PATH))
  {
    s.subPath = static_cast<uint8_t>(r.Get(1));
    s.subClip = static_cast<uint8_t>(r.Get(1));
  }
  else if (s.where != static_cast<uint8_t>(Where::CLIP))
    s.subPath = static_cast<uint8_t>(r.Get(1));
  s.pid = static_cast<uint16_t>(r.Get(2));
  r.Seek(end);
  end = r.Get(1);
  end += r.Pos();
  s.coding = static_cast<uint8_t>(r.Get(1));
  r.Seek(end);
  return s;
}

//! the numbers of the streams that a secondary one is allowed with: a count, a reserved byte, and
//! an even number of bytes
inline std::vector<uint8_t> ReadReferences(CReader& r)
{
  std::vector<uint8_t> numbers(r.Get(1));
  r.Skip(1);
  for (uint8_t& number : numbers)
    number = static_cast<uint8_t>(r.Get(1));
  r.Skip(numbers.size() % 2);
  return numbers;
}

inline Item ReadItem(CReader& r)
{
  Item item;
  const size_t length{r.Get(2)};
  const size_t end{r.Pos() + length};
  item.clip = r.Text(5);
  r.Skip(4); // "M2TS"
  const uint32_t flags{r.Get(2)};
  r.Skip(1); // the clock of the clip
  item.in = r.Get(4);
  item.out = r.Get(4);
  r.Skip(8 + 1 + 1 + 2); // what the user may do, random access, the still
  if (flags & 0x10) // other angles
  {
    const uint32_t angles{r.Get(1)};
    r.Skip(1 + (angles > 1 ? (angles - 1) * 10 : 0));
  }
  r.Skip(2 + 2); // the length of the table and two reserved bytes
  uint32_t count[8];
  for (uint32_t& c : count)
    c = r.Get(1);
  r.Skip(4);
  // video, audio, subtitles with those of the picture-in-picture, menus
  for (uint32_t n = count[0] + count[1] + count[2] + count[6] + count[3]; n > 0 && r.Ok(); --n)
    ReadStream(r);
  for (uint32_t n = 0; n < count[4] && r.Ok(); ++n)
  {
    item.audio.push_back(ReadStream(r));
    ReadReferences(r); // the film's sound that it is heard with
  }
  for (uint32_t n = 0; n < count[5] && r.Ok(); ++n)
  {
    item.video.push_back(ReadStream(r));
    item.video.back().audio = ReadReferences(r);
    ReadReferences(r); // its subtitles
  }
  r.Seek(end);
  return item;
}

inline SubPath ReadSubPath(CReader& r)
{
  SubPath path;
  const size_t length{r.Get(4)};
  const size_t end{r.Pos() + length};
  r.Skip(1);
  path.type = static_cast<uint8_t>(r.Get(1));
  path.repeat = r.Get(2) & 1;
  r.Skip(1);
  for (uint32_t n = r.Get(1); n > 0 && r.Ok(); --n)
  {
    SubItem item;
    const size_t itemLength{r.Get(2)};
    const size_t itemEnd{r.Pos() + itemLength};
    item.clip = r.Text(5);
    r.Skip(4 + 4 + 1);
    item.in = r.Get(4);
    item.out = r.Get(4);
    item.syncItem = static_cast<uint16_t>(r.Get(2));
    item.syncTime = r.Get(4);
    path.items.push_back(std::move(item));
    r.Seek(itemEnd);
  }
  r.Seek(end);
  return path;
}

inline std::vector<Block> ReadBlocks(std::span<const uint8_t> data)
{
  CReader r{data};
  std::vector<Block> blocks;
  r.Skip(4);
  for (uint32_t n = r.Get(2); n > 0 && r.Ok(); --n)
  {
    Block b;
    b.item = static_cast<uint16_t>(r.Get(2));
    b.video = static_cast<uint8_t>(r.Get(1));
    r.Skip(1);
    const uint32_t flags{r.Get(2)};
    b.timeline = static_cast<uint8_t>(flags >> 12);
    b.inTrickPlay = flags & 0x400;
    r.Skip(1);
    const uint32_t luma{r.Get(1)};
    if (flags & 0x800)
      b.lumaKey = static_cast<uint8_t>(luma);
    r.Skip(2);
    CReader at{data};
    at.Seek(r.Get(4));
    for (uint32_t p = at.Get(2); p > 0 && at.Ok(); --p)
    {
      Place place;
      place.time = at.Get(4);
      const uint32_t where{at.Get(4)};
      place.x = static_cast<uint16_t>(where >> 20);
      place.y = static_cast<uint16_t>(where >> 8 & 0xFFF);
      place.scale = static_cast<uint8_t>(where >> 4 & 0xF);
      if (at.Ok())
        b.places.push_back(place);
    }
    if (r.Ok())
      blocks.push_back(std::move(b));
  }
  return blocks;
}
} // namespace DETAIL

//! A playlist (.mpls) of the disc, or nothing where the bytes are not one
inline std::optional<Playlist> Parse(std::span<const uint8_t> data)
{
  DETAIL::CReader r{data};
  if (r.Text(4) != "MPLS")
    return std::nullopt;
  r.Skip(4);
  const uint32_t list{r.Get(4)};
  r.Skip(4);
  const uint32_t extension{r.Get(4)};
  if (!r.Seek(list))
    return std::nullopt;
  r.Skip(4 + 2);

  Playlist playlist;
  const uint32_t items{r.Get(2)};
  const uint32_t subPaths{r.Get(2)};
  uint64_t start{0};
  for (uint32_t n = 0; n < items && r.Ok(); ++n)
  {
    Item item{DETAIL::ReadItem(r)};
    item.start = start;
    start += item.out > item.in ? item.out - item.in : 0;
    playlist.items.push_back(std::move(item));
  }
  for (uint32_t n = 0; n < subPaths && r.Ok(); ++n)
    playlist.subPaths.push_back(DETAIL::ReadSubPath(r));
  if (!r.Ok())
    return std::nullopt;

  // the extension data: only its entry 1.1, the metadata of the picture-in-picture. Broken, the
  // playlist still has its streams (a window with no place is not shown)
  if (extension != 0 && r.Seek(extension))
  {
    r.Skip(4 + 4 + 3);
    for (uint32_t n = r.Get(1); n > 0 && r.Ok(); --n)
    {
      const uint32_t id{r.Get(4)};
      const uint32_t at{r.Get(4)};
      const uint32_t length{r.Get(4)};
      const size_t from{static_cast<size_t>(extension) + at};
      if (r.Ok() && id == 0x00010001 && from <= data.size() && length <= data.size() - from)
        playlist.blocks = DETAIL::ReadBlocks(data.subspan(from, length));
    }
  }
  return playlist;
}

//! Where a time of the playlist (from its start) is: the play item, and the time on the clock of
//! its clip
struct At
{
  size_t item;
  uint32_t time;
};

inline std::optional<At> AtTime(const Playlist& playlist, int64_t time)
{
  for (size_t n = 0; n < playlist.items.size(); ++n)
  {
    const Item& item{playlist.items[n]};
    const int64_t in{time - static_cast<int64_t>(item.start)};
    if (in >= 0 && in < static_cast<int64_t>(item.out) - item.in)
      return At{n, item.in + static_cast<uint32_t>(in)};
  }
  return std::nullopt;
}

//! The metadata of a secondary video stream (from 1) in a play item
inline const Block* BlockOf(const Playlist& playlist, size_t item, unsigned int video)
{
  for (const Block& b : playlist.blocks)
  {
    if (b.item == item && b.video == video)
      return &b;
  }
  return nullptr;
}

//! The place of the window at a time of the clock its block names: nothing before the first one
inline const Place* PlaceAt(const Block& block, uint32_t time)
{
  const Place* place{nullptr};
  for (const Place& p : block.places)
  {
    if (p.time <= time)
      place = &p;
  }
  return place;
}

struct Rect
{
  int x{0};
  int y{0};
  int width{0};
  int height{0};

  bool operator==(const Rect&) const = default;
};

/*!
 * \brief What a picture of width by height covers of a film of filmWidth by filmHeight
 * \param size the one of PSR 14: a Scale goes before that of the metadata, 0xF is the whole screen,
 *        and any other (0: a picture in the picture) leaves it to the metadata
 */
inline std::optional<Rect> Window(
    const Place& place, unsigned int size, int width, int height, int filmWidth, int filmHeight)
{
  Rect r{place.x, place.y, width, height};
  const Scale scale{static_cast<Scale>(size == 0xF ? static_cast<unsigned int>(Scale::FULL_SCREEN)
                                       : size >= 1 && size <= 5 ? size
                                                                : place.scale)};
  switch (scale)
  {
    case Scale::FULL_SIZE:
      break;
    case Scale::HALF:
      r.width = width / 2;
      r.height = height / 2;
      break;
    case Scale::QUARTER:
      r.width = width / 4;
      r.height = height / 4;
      break;
    case Scale::ONE_AND_A_HALF:
      r.width = width * 3 / 2;
      r.height = height * 3 / 2;
      break;
    case Scale::FULL_SCREEN:
      r = {0, 0, filmWidth, filmHeight};
      break;
    default:
      return std::nullopt;
  }
  if (r.width <= 0 || r.height <= 0 || r.x >= filmWidth || r.y >= filmHeight)
    return std::nullopt;
  return r;
}

//! What the disc has chosen (PSR 14, told by the events of libbluray)
struct Choice
{
  bool videoOn{false};
  bool audioOn{false};
  unsigned int video{0}; //!< from 1
  unsigned int audio{0}; //!< from 1
  unsigned int size{0}; //!< see Window()
  Rect part; //!< the part of the picture that a Java program shows, in its pixels; empty: all of it
  float filmGain{1.0f}; //!< what a Java program sets of the mix, as amplitudes
  float commentaryGain{1.0f};

  bool operator==(const Choice&) const = default;
};

//! The secondary stream that a choice names in a play item, where it is one that comes with the
//! film
inline const Stream* Chosen(const std::vector<Stream>& streams, bool on, unsigned int number)
{
  if (!on || number < 1 || number > streams.size())
    return nullptr;
  const Stream& s{streams[number - 1]};
  return s.WithFilm() ? &s : nullptr;
}

//! A commentary that can be turned on in a play item: a window, a sound (0: none), from 1
struct Offer
{
  unsigned int video{0};
  unsigned int audio{0};

  bool operator==(const Offer&) const = default;
};

//! Those of a play item that can be shown: each window with the sound that goes with it (the one
//! that the disc chose, where it is one of them), or the sounds where there is no window
inline std::vector<Offer> Offers(const Item& item, unsigned int chosenAudio)
{
  std::vector<Offer> offers;
  for (size_t v = 0; v < item.video.size(); ++v)
  {
    if (!item.video[v].WithFilm())
      continue;
    Offer offer{static_cast<unsigned int>(v + 1), 0};
    for (const uint8_t number : item.video[v].audio)
    {
      if (Chosen(item.audio, true, number) && (offer.audio == 0 || number == chosenAudio))
        offer.audio = number;
    }
    offers.push_back(offer);
  }
  const bool soundAlone{offers.empty()};
  for (size_t a = 0; a < item.audio.size(); ++a)
  {
    if (soundAlone && item.audio[a].WithFilm())
      offers.push_back({0, static_cast<unsigned int>(a + 1)});
  }
  return offers;
}

//! What the player is told: BD_EVENT_SECONDARY_VIDEO of IVideoPlayer::OnDiscNavResult()
struct State
{
  std::shared_ptr<const Playlist> playlist;
  std::shared_ptr<const CTail> tail; //!< the last pictures of the streams that come with the film
  Choice choice;
  size_t item{0}; //!< the play item that is read

  bool On() const { return playlist && (choice.videoOn || choice.audioOn); }

  //! What can be turned on now
  std::vector<Offer> OffersNow() const
  {
    if (!playlist || item >= playlist->items.size())
      return {};
    return Offers(playlist->items[item], choice.audio);
  }

  //! Which of them is on, from 1; 0: none
  unsigned int ChosenNow() const
  {
    const std::vector<Offer> offers{OffersNow()};
    for (size_t n = 0; n < offers.size(); ++n)
    {
      if (offers[n].video != 0 ? choice.videoOn && offers[n].video == choice.video
                               : choice.audioOn && offers[n].audio == choice.audio)
        return static_cast<unsigned int>(n + 1);
    }
    return 0;
  }
};
} // namespace KODI::BLURAYPIP
