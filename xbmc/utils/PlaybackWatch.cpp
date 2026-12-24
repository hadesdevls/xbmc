/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlaybackWatch.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/TimeFormat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

using namespace KODI::UTILS;
using CONNECTION::Origin;
using CONNECTION::State;
using LEDGER::What;

namespace
{
// What happened, the last first: as many as the page has rows for (HadesPanelEvent), by the names
// that the skins read
struct Row
{
  const char* time;
  const char* text;
};
constexpr std::array<Row, 8> ROWS = {{{"hades.ev.1.time", "hades.ev.1.text"},
                                      {"hades.ev.2.time", "hades.ev.2.text"},
                                      {"hades.ev.3.time", "hades.ev.3.text"},
                                      {"hades.ev.4.time", "hades.ev.4.text"},
                                      {"hades.ev.5.time", "hades.ev.5.text"},
                                      {"hades.ev.6.time", "hades.ev.6.text"},
                                      {"hades.ev.7.time", "hades.ev.7.text"},
                                      {"hades.ev.8.time", "hades.ev.8.text"}}};

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string Mbps(double bytesPerSecond)
{
  return StringUtils::Format("{:.1f} Mb/s", bytesPerSecond * 8.0 / 1e6);
}

std::string Clock(double seconds)
{
  return StringUtils::SecondsToTimeString(std::lround(seconds), TIME_FORMAT_GUESS);
}

std::string EventText(const LEDGER::Entry& entry)
{
  switch (entry.what)
  {
    case What::LOST:
      return StringUtils::Format(Text(66121), entry.count);
    case What::OUT_OF_DATA:
      return Text(66122);
    case What::RESYNC:
      return Text(66123);
    case What::LAYER:
      return Text(66124);
    case What::OUTPUT:
      return entry.text;
  }
  return {};
}
} // namespace

CPlaybackWatch& CPlaybackWatch::Get()
{
  static CPlaybackWatch watch;
  return watch;
}

void CPlaybackWatch::Look(const Facts& facts, std::chrono::steady_clock::time_point now)
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (facts.video != m_video)
  {
    m_video = facts.video;
    m_meter.Reset();
    m_ledger = {};
  }
  if (facts.video == 0 || !player)
    return;
  auto& cache = CServiceBroker::GetDataCacheCore();
  const CDataCacheCore::SSourceRead source = cache.GetSourceRead();
  const double at = std::chrono::duration<double>(now.time_since_epoch()).count();
  const bool playing = !player->IsPaused() && player->GetPlaySpeed() == 1.0f && !cache.IsSeeking();
  m_origin = source.origin;
  m_counted = source.counted;

  LEDGER::Sample happened;
  happened.now = at;
  happened.film = player->GetTime();
  happened.video = facts.video;
  happened.steady = playing;
  happened.buffering = source.waiting;
  happened.seeks = facts.seeks;
  happened.dropped = cache.GetVideoDropped();
  happened.skipped = cache.GetVideoSkipped();
  happened.outOfData = source.outOfData;
  happened.resyncs = source.resyncs;
  happened.layerMissing = facts.layerMissing;
  happened.output = facts.output;
  m_ledger.Take(happened);

  CONNECTION::Sample arrived;
  arrived.now = at;
  arrived.film = happened.film;
  arrived.counted = source.counted;
  arrived.bytes = source.bytes;
  arrived.waitMs = source.waitMs;
  arrived.forward = source.forward;
  arrived.left = source.left;
  arrived.filmRate = static_cast<uint32_t>(std::max<int64_t>(0, cache.GetFileBitRate() / 8));
  arrived.queueMs = source.queueMs;
  arrived.steady = playing && !source.waiting;
  arrived.waiting = source.waiting || cache.IsSeeking();
  arrived.looked = source.looks != m_looks;
  m_looks = source.looks;
  arrived.seeks = facts.seeks;
  m_meter.Take(arrived);
}

void CPlaybackWatch::Declare(Properties& info)
{
  for (const char* key :
       {"hades.conn.from", "hades.conn.code", "hades.conn.state", "hades.conn.arriving",
        "hades.conn.arrivingbar", "hades.conn.takes", "hades.conn.takesbar", "hades.conn.fastest",
        "hades.conn.ahead", "hades.conn.least", "hades.conn.out", "hades.conn.emptyin",
        "hades.conn.room", "hades.conn.note", "hades.ev.lost", "hades.ev.lostearly"})
    info[key] = "";
  for (const Row& row : ROWS)
  {
    info[row.time] = "";
    info[row.text] = "";
  }
}

void CPlaybackWatch::Publish(Properties& info) const
{
  if (m_video == 0)
    return;
  auto& cache = CServiceBroker::GetDataCacheCore();

  info["hades.conn.from"] = m_origin == Origin::DEVICE     ? Text(66100)
                            : m_origin == Origin::HOME     ? Text(66101)
                            : m_origin == Origin::INTERNET ? Text(443)
                                                           : "";
  const auto state = [&info](const char* code, uint32_t id)
  {
    info["hades.conn.code"] = code;
    info["hades.conn.state"] = Text(id);
  };
  switch (m_meter.Now())
  {
    case State::PLENTY:
      state("plenty", 66102);
      break;
    case State::TIGHT:
      state("tight", 66103);
      break;
    case State::SHORT:
      state("short", 66104);
      break;
    case State::COMPLETE:
      state("complete", 66105);
      break;
    case State::WAITING:
      state("waiting", 15107);
      break;
    case State::UNKNOWN:
      break;
  }
  if (const auto rate = m_meter.Arriving())
    info["hades.conn.arriving"] = Mbps(*rate);
  if (const auto rate = m_meter.Fastest())
    info["hades.conn.fastest"] = Mbps(*rate);
  const double average = static_cast<double>(cache.GetFileBitRate()) / 8.0;
  const double current = cache.GetVideoLiveBitRate() / 8.0;
  const double takes = average > 0.0 ? average : current;
  if (takes > 0.0)
    info["hades.conn.takes"] = Mbps(takes);
  // (what arrives is only what was asked for: the connection gives more. A cache that is full takes less
  // than the video for a while, which is no lack of anything)
  const bool room = m_meter.RoomLeft();
  info["hades.conn.room"] = room ? "yes" : "";
  // (the two as bars of the same scale: the longer one fills its place, and so does what arrives where
  // the source gives more than that)
  if (const auto arriving = m_meter.Arriving(); arriving && takes > 0.0)
  {
    const double all = std::max(*arriving, takes);
    info["hades.conn.arrivingbar"] =
        room ? "100" : std::to_string(std::lround(100.0 * *arriving / all));
    info["hades.conn.takesbar"] = std::to_string(std::lround(100.0 * takes / all));
  }
  if (const auto ahead = m_meter.Ahead())
    info["hades.conn.ahead"] = Clock(*ahead);
  if (const auto least = m_meter.LeastAhead())
    info["hades.conn.least"] =
        StringUtils::Format(Text(66112), Clock(least->seconds), Clock(least->film / 1000.0));
  if (const auto empty = m_meter.EmptyIn())
    info["hades.conn.emptyin"] = Clock(*empty);
  if (!m_counted && m_origin != Origin::DEVICE)
    info["hades.conn.note"] = Text(66118);

  const auto& entries = m_ledger.Entries();
  const auto last = std::find_if(entries.rbegin(), entries.rend(),
                                 [](const auto& e) { return e.what == What::OUT_OF_DATA; });
  if (last != entries.rend())
    info["hades.conn.out"] = StringUtils::Format(Text(m_ledger.OutOfData() == 1 ? 66116 : 66115),
                                                 Clock(last->film / 1000.0), m_ledger.OutOfData());
  else if (m_ledger.Played() > 0.0)
    info["hades.conn.out"] = Text(13170);

  // (how many, and in how long: one in two hours is not one in ten seconds; and how many of them
  // were at the start or after a jump, which are no fault of anything)
  const int played = static_cast<int>(m_ledger.Played());
  info["hades.ev.lost"] =
      StringUtils::Format(Text(67439), m_ledger.LostInAll(),
                          played < 60 ? StringUtils::Format(Text(14045), played)
                                      : StringUtils::Format(Text(14044), played / 60));
  if (m_ledger.Early() > 0)
    info["hades.ev.lostearly"] = StringUtils::Format(Text(67440), m_ledger.Early());
  // (the last one first)
  auto entry = entries.rbegin();
  for (const Row& row : ROWS)
  {
    if (entry == entries.rend())
      break;
    info[row.time] = Clock(entry->film / 1000.0);
    info[row.text] = EventText(*entry);
    ++entry;
  }
}

std::vector<std::string> CPlaybackWatch::EventsInEnglish() const
{
  std::vector<std::string> lines;
  for (const LEDGER::Entry& entry : m_ledger.Entries())
  {
    const std::string what = entry.what == What::LOST ? StringUtils::Format("lost {}", entry.count)
                             : entry.what == What::OUT_OF_DATA ? "out of data"
                             : entry.what == What::RESYNC      ? "sound resync"
                             : entry.what == What::LAYER       ? "layer missing"
                                                               : entry.text;
    lines.push_back(Clock(entry.film / 1000.0) + " " + what);
  }
  return lines;
}

std::string CPlaybackWatch::OriginInEnglish() const
{
  return m_origin == Origin::DEVICE     ? "this device"
         : m_origin == Origin::HOME     ? "home network"
         : m_origin == Origin::INTERNET ? "internet"
                                        : "";
}

std::optional<double> CPlaybackWatch::Mbits() const
{
  // (a cache that is full takes what is played: what arrives says nothing then of a file at hand)
  if (const auto rate = m_meter.Arriving(); rate && m_origin != Origin::DEVICE)
    return *rate * 8.0 / 1e6;
  if (const int rate = CServiceBroker::GetDataCacheCore().GetVideoLiveBitRate(); rate > 0)
    return rate / 1e6;
  return std::nullopt;
}
