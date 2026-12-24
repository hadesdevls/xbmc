/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscPip.h"

#include "DVDClock.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDInputStreams/BluraySecondaryStreams.h"
#include "DVDStreamInfo.h"
#include "DiscPipText.h"
#include "DiscPipWindow.h"
#include "IVideoPlayer.h"
#include "PtsOffsetHistory.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

using namespace KODI::BLURAYPIP;
using KODI::DISCPIP::CCope;

namespace
{
constexpr unsigned int NOTICE_MS{10000};
//! What is kept of the streams from before now: a decoder begins at a key picture, and a Blu-ray
//! has one at least every second
constexpr double KEPT{2.5 * DVD_TIME_BASE};
constexpr size_t MOST_KEPT{20000};
//! What is in a file of its own is given this much before the film is read up to it ...
constexpr double WITH_FILM{0.5 * DVD_TIME_BASE};
//! ... and, with a clock of its own, this much before it is due
constexpr double BEFORE_DUE{2.0 * DVD_TIME_BASE};
//! The disc is told where that one is no more often than this
constexpr double TELL{0.25 * DVD_TIME_BASE};

double FromPlaylistTime(int64_t time)
{
  return static_cast<double>(time) * DVD_TIME_BASE / 45000.0;
}

int64_t ToPlaylistTime(double time)
{
  return std::llround(time * 45000.0 / DVD_TIME_BASE);
}

//! The stream of a play item that is on, one of each type at most
const Stream* ChosenOf(const Item& item, const Choice& choice, StreamType type)
{
  switch (type)
  {
    case StreamType::VIDEO:
      return Chosen(item.video, choice.videoOn, choice.video);
    case StreamType::AUDIO:
      return Chosen(item.audio, choice.audioOn, choice.audio);
    case StreamType::SUBTITLE:
      return choice.textOn ? TextOf(item, choice.text) : nullptr;
    default:
      return nullptr;
  }
}

//! Whether a choice is of a stream that there is, somewhere in the playlist
bool Offered(const State& state, StreamType type)
{
  return state.playlist &&
         std::ranges::any_of(state.playlist->items, [&](const Item& item)
                             { return ChosenOf(item, state.choice, type) != nullptr; });
}
} // unnamed namespace

CDiscPip::CDiscPip(CDVDClock& clock,
                   CDVDOverlayContainer& overlays,
                   IDVDStreamPlayerAudio& audio,
                   const KODI::VIDEOPLAYER::PTS_OFFSET::CTitleShift& titleShift,
                   KODI::DISCPIP::Disc disc)
  : m_clock(clock),
    m_overlays(overlays),
    m_audio(audio),
    m_speed(DVD_PLAYSPEED_NORMAL),
    m_titleShift(titleShift),
    m_disc(std::move(disc))
{
}

CDiscPip::~CDiscPip()
{
  m_files.clear();
  EndSound();
  Tell(false, false);
}

void CDiscPip::EndSound()
{
  // (the film's sound has it a moment longer, to go back to its level)
  if (m_sound)
    m_sound->Leave();
  m_sound.reset();
}

void CDiscPip::Choose(const State& state)
{
  if (state.playlist != m_state.playlist)
  {
    m_kept.clear(); // their times are of the other one
    m_files.clear();
    m_item = 0;
    m_filmElsewhere = true;
    m_anyFile = false;
    m_textPids.clear();
    if (state.playlist)
    {
      for (const Item& item : state.playlist->items)
      {
        for (const auto* streams : {&item.video, &item.audio, &item.text})
          m_anyFile |= std::ranges::any_of(*streams, [](const Stream& s)
                                           { return !s.WithFilm() && s.readable; });
        for (const Stream& text : item.text)
        {
          if (text.WithFilm())
            m_textPids.insert(text.pid);
        }
      }
    }
  }
  m_filesOfFilm.reset();
  m_filesOfOwn.reset();
  const Choice before{std::exchange(m_state, state).choice};
  const Choice& choice{m_state.choice};

  if (!before.videoOn || before.video != choice.video)
    m_fell = false;
  if (before.starts != choice.starts)
  {
    m_own.Start();
    OwnAgain(false);
  }
  else if (before.waits != choice.waits)
    OwnAgain(true);
  if (!Offered(m_state, StreamType::VIDEO))
    m_window.reset();
  else if (!m_fell)
  {
    const bool other{!m_window || before.video != choice.video};
    if (!m_window)
    {
      CLog::Log(LOGINFO, "CDiscPip: the window of the commentary is on (video {})", choice.video);
      m_window = std::make_unique<CDiscPipWindow>(m_clock, m_overlays);
      SetWindowSpeed();
    }
    m_window->Choose(m_state);
    if (other)
      std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveWindow(kept); });
  }

  if (!Offered(m_state, StreamType::AUDIO))
    EndSound();
  else
  {
    const bool other{!m_sound || before.audio != choice.audio};
    if (!m_sound)
    {
      const bool decodeFilm{CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          std::string(SETTING_DECODE))};
      CLog::Log(LOGINFO, "CDiscPip: the sound of the commentary is on (audio {})", choice.audio);
      m_sound = std::make_shared<CDiscPipSound>(decodeFilm);
      m_audio.SetDiscPip(m_sound);
    }
    else if (other)
      m_sound->Flush();
    m_sound->SetGains(choice.filmGain, choice.commentaryGain);
    if (other && m_normal)
      std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveSound(kept); });
  }
  UpdateText(before.text != choice.text);
}

void CDiscPip::UpdateText(bool other)
{
  if (!m_state.On() || m_ownSubtitles || !Offered(m_state, StreamType::SUBTITLE))
  {
    m_text.reset();
    return;
  }
  const bool on{m_text != nullptr};
  if (!m_text)
    m_text = std::make_unique<CDiscPipText>(m_overlays);
  m_textOwn.reset();
  PlaceText();
  if (on && !other)
    return;
  m_text->Flush();
  CLog::Log(LOGINFO, "CDiscPip: the subtitles of the commentary are on (number {})",
            m_state.choice.text);
  std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveText(kept); });
}

void CDiscPip::PlaceText()
{
  const bool own{OwnPlays()};
  if (!m_text || std::exchange(m_textOwn, own) == own)
    return;
  std::vector<std::pair<double, double>> parts;
  for (const Span& span : SpansOf(m_state, own))
    parts.emplace_back(FromPlaylistTime(span.from), FromPlaylistTime(span.to));
  m_text->SetParts(std::move(parts));
}

bool CDiscPip::Takes(int pid) const
{
  return KODI::BLURAYSTREAMS::IsSecondary(pid) || m_textPids.contains(pid);
}

const std::shared_ptr<const CDVDStreamInfo>& CDiscPip::HintsOf(const CDemuxStream& stream)
{
  Known& known{m_known[stream.dvdNavId]};
  if (!known.hints || known.uniqueId != stream.uniqueId || known.changes != stream.changes ||
      known.hints->codec != stream.codec)
    known = {stream.uniqueId, stream.changes, std::make_shared<const CDVDStreamInfo>(stream, true)};
  return known.hints;
}

void CDiscPip::Add(
    const CDemuxStream& stream, DemuxPacket* data, double titleShift, int filmWidth, int filmHeight)
{
  Kept kept{{std::shared_ptr<const DemuxPacket>(data, KODI::DISCPIP::FreePacket()),
             HintsOf(stream),
             stream.dvdNavId,
             titleShift,
             {}},
            data->pts != DVD_NOPTS_VALUE ? data->pts : data->dts,
            filmWidth,
            filmHeight};
  GiveWindow(kept);
  GiveSound(kept);
  GiveText(kept);

  m_kept.push_back(std::move(kept));
  const double from{m_clock.GetClock() - KEPT};
  while (!m_kept.empty() && (m_kept.size() > MOST_KEPT || m_kept.front().time == DVD_NOPTS_VALUE ||
                             m_kept.front().time < from))
    m_kept.pop_front();
}

bool CDiscPip::IsChosen(const Kept& kept, StreamType type, int& lastPid) const
{
  // by the streams of the play item that it is of; one with no time goes on with the one before it
  if (kept.time == DVD_NOPTS_VALUE)
    return lastPid == kept.packet.pid;
  const std::optional<At> at{
      m_state.playlist
          ? AtTime(*m_state.playlist,
                   std::llround((kept.time + kept.packet.titleShift) * 45000.0 / DVD_TIME_BASE))
          : std::nullopt};
  const Stream* chosen{at ? ChosenOf(m_state.playlist->items[at->item], m_state.choice, type)
                          : nullptr};
  if (!chosen || !chosen->WithFilm() || chosen->pid != kept.packet.pid)
    return false;
  lastPid = kept.packet.pid;
  return true;
}

void CDiscPip::GiveWindow(const Kept& kept)
{
  if (m_window && IsChosen(kept, StreamType::VIDEO, m_videoPid))
    m_window->Add(kept.packet, kept.filmWidth, kept.filmHeight);
}

void CDiscPip::GiveSound(const Kept& kept)
{
  if (m_sound && IsChosen(kept, StreamType::AUDIO, m_audioPid))
    m_sound->Add(kept.packet);
}

void CDiscPip::GiveText(const Kept& kept)
{
  if (m_text && m_film && IsChosen(kept, StreamType::SUBTITLE, m_textPid))
    m_text->Add(kept.packet, *m_film);
}

void CDiscPip::Flush()
{
  m_kept.clear();
  m_filmAgain = m_filmElsewhere = true;
  // (it went on while the player looked for the place)
  if (const double now{m_clock.GetClock()}; m_own.Goes() && m_own.Look(now, true, false))
    m_now = now;
  m_own.Stand();
  m_ownAgain = true;
  if (m_window && IsOwn(StreamType::VIDEO))
    m_window->Hold(m_now); // (it goes on where it was, in a moment)
  else if (m_window)
    m_window->Flush();
  if (m_sound)
    m_sound->Flush();
  if (m_text && IsOwn(StreamType::SUBTITLE))
    m_text->Hold(m_now);
  else if (m_text)
    m_text->Flush();
}

void CDiscPip::SetSpeed(int speed, bool tempo)
{
  const bool before{std::exchange(m_normal, speed == DVD_PLAYSPEED_NORMAL ||
                                                speed == DVD_PLAYSPEED_PAUSE || tempo)};
  const bool back{std::exchange(m_speed, speed) < 0};
  if (m_window && SetWindowSpeed())
    std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveWindow(kept); });
  if (m_sound && before != m_normal)
  {
    m_sound->Flush();
    if (m_normal)
      std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveSound(kept); });
  }
  if (before != m_normal || back != (speed < 0))
  {
    m_filmAgain = true;
    m_own.Stand();
    m_ownAgain = true;
  }
}

bool CDiscPip::SetWindowSpeed()
{
  return m_window->SetSpeed(m_normal                         ? CDiscPipWindow::Speed::NORMAL
                            : m_speed > DVD_PLAYSPEED_NORMAL ? CDiscPipWindow::Speed::FORWARD
                                                             : CDiscPipWindow::Speed::NONE);
}

// ------------------------------------------------------------------ what is in files of its own

bool CDiscPip::File::Has(StreamType type) const
{
  return std::ranges::any_of(streams, [&](const CDiscPipFile::Stream& stream)
                             { return stream.type == type; });
}

bool CDiscPip::HasFiles(Clock clock) const
{
  return std::ranges::any_of(m_files, [&](const File& file) { return file.clock == clock; });
}

bool CDiscPip::IsOwn(StreamType type) const
{
  return std::ranges::any_of(m_files, [&](const File& file)
                             { return file.clock == Clock::OWN && file.Has(type); });
}

void CDiscPip::OwnAgain(bool held)
{
  m_own.Stand();
  m_ownAgain = true;
  if (m_window && IsOwn(StreamType::VIDEO))
    held ? m_window->Hold(m_now) : m_window->Flush();
  if (m_sound && IsOwn(StreamType::AUDIO))
    m_sound->Flush();
  if (m_text && IsOwn(StreamType::SUBTITLE))
    held ? m_text->Hold(m_now) : m_text->Flush();
}

std::vector<CDiscPip::File> CDiscPip::FilesOf(size_t item, Clock clock) const
{
  std::vector<File> files;
  if (!m_state.playlist || item >= m_state.playlist->items.size() ||
      (clock == Clock::OWN && m_state.choice.stopped))
    return files;
  const Playlist& playlist{*m_state.playlist};
  const Item& now{playlist.items[item]};
  // (all of the subtitles that are in a file which is read are read with it: another one is chosen,
  // or none, with nothing else begun again)
  std::vector<std::pair<StreamType, const Stream*>> streams;
  if (m_window)
    streams.emplace_back(StreamType::VIDEO, ChosenOf(now, m_state.choice, StreamType::VIDEO));
  if (m_sound)
    streams.emplace_back(StreamType::AUDIO, ChosenOf(now, m_state.choice, StreamType::AUDIO));
  const Stream* chosen{m_text ? ChosenOf(now, m_state.choice, StreamType::SUBTITLE) : nullptr};
  for (const Stream& text : now.text)
  {
    if (text.coding == 0x90)
      streams.emplace_back(StreamType::SUBTITLE, &text);
  }
  for (const auto& [type, stream] : streams)
  {
    if (!stream || stream->WithFilm() || ClockOf(playlist, item, *stream) != clock)
      continue;
    std::vector<Segment> segments{SegmentsOf(playlist, *stream, clock)};
    if (segments.empty())
      continue;
    const CDiscPipFile::Stream wanted{type, stream->pid, stream->coding, stream->format};
    const auto same{
        std::ranges::find_if(files, [&](const File& file) { return file.segments == segments; })};
    if (same != files.end())
      same->streams.push_back(wanted);
    else if (type != StreamType::SUBTITLE || stream == chosen)
      files.push_back({clock,
                       std::move(segments),
                       clock == Clock::OWN && playlist.subPaths[stream->subPath].repeat,
                       {wanted},
                       nullptr});
  }
  return files;
}

bool CDiscPip::Change(std::vector<File> files, Clock clock)
{
  const auto have{[&](const std::vector<File>& in, const File& file)
                  { return std::ranges::any_of(in, [&](const File& f) { return f.Same(file); }); }};
  bool other{false};
  std::erase_if(m_files,
                [&](const File& file)
                {
                  const bool gone{file.clock == clock && !have(files, file)};
                  other |= gone;
                  return gone;
                });
  for (File& file : files)
  {
    if (have(m_files, file))
      continue;
    file.reader = std::make_unique<CDiscPipFile>(m_disc, file.segments, file.repeat, file.streams);
    m_files.push_back(std::move(file));
    other = true;
  }
  return other;
}

double CDiscPip::PlayerTime(double title, double read) const
{
  // the shift is known by the time of the player: that of what was read last, or, across a jump of
  // the player's clock between the two, the one of before it
  double shift{m_titleShift.At(read)};
  if (const double then{m_titleShift.At(title - shift)}; then != shift)
    shift = then;
  return title - shift;
}

void CDiscPip::Give(File& file, double until, const Film& film)
{
  CDiscPipFile::Part part;
  while (file.reader->Take(until, part))
  {
    const bool own{file.clock == Clock::OWN};
    const double player{own ? m_own.Player(part.time) : PlayerTime(part.time, film.read)};
    const double shift{player - part.time};
    DemuxPacket& data{*part.data};
    for (double* time : {&data.pts, &data.dts})
    {
      if (*time != DVD_NOPTS_VALUE)
        *time += shift;
    }
    const std::optional<double> clip{own ? std::optional<double>(part.clip - (part.from + shift))
                                         : std::nullopt};
    KODI::DISCPIP::Packet packet{
        std::shared_ptr<const DemuxPacket>(part.data.release(), KODI::DISCPIP::FreePacket()),
        std::move(part.hints), part.pid, own ? m_titleShift.At(player) : -shift,
        KODI::DISCPIP::Packet::Part{part.from + shift, part.to + shift, clip}};
    if (packet.hints->type == StreamType::VIDEO)
    {
      if (m_window)
        m_window->Add(std::move(packet), film.video.width, film.video.height);
    }
    else if (packet.hints->type == StreamType::SUBTITLE)
    {
      const size_t item{own ? m_filesOfOwn.value_or(m_item) : m_item};
      const Stream* text{
          ChosenOf(m_state.playlist->items[item], m_state.choice, StreamType::SUBTITLE)};
      if (m_text && text && !text->WithFilm() && text->pid == packet.pid)
        m_text->Add(packet, film.video);
    }
    else if (m_sound && m_normal)
      m_sound->Add(std::move(packet));
  }
}

void CDiscPip::FollowFilm(const Film& film)
{
  // (nothing was read since a seek, or it is read backwards: there is nothing to go with)
  if (film.read == DVD_NOPTS_VALUE || m_speed < 0)
    return;
  const double title{film.read + m_titleShift.At(film.read)};
  const std::optional<At> at{AtTime(*m_state.playlist, ToPlaylistTime(title))};
  if (!at)
    return;
  const Item& item{m_state.playlist->items[at->item]};
  const double begins{FromPlaylistTime(static_cast<int64_t>(item.start))};
  const double ends{begins + FromPlaylistTime(static_cast<int64_t>(item.out) - item.in)};

  // another playlist, or another part of this one, with no flush between the two
  if (title < m_title - 1.0 * DVD_TIME_BASE || title > m_title + 10.0 * DVD_TIME_BASE)
    m_filmAgain = m_filmElsewhere = true;
  m_title = title;

  // what is shown now
  const double now{m_clock.GetClock()};
  double from{now + m_titleShift.At(now)};
  if (std::exchange(m_filmElsewhere, false) || from > title)
    from = title;

  const bool next{at->item != m_item};
  if (next && !m_filmAgain)
  {
    // what is left of the play item before this one
    for (File& file : m_files)
    {
      if (file.clock == Clock::FILM)
        Give(file, begins, film);
    }
    from = std::max(from, begins);
  }
  m_item = at->item;
  if (std::exchange(m_filesOfFilm, m_item) != m_item)
    Change(FilesOf(m_item, Clock::FILM), Clock::FILM);
  for (File& file : m_files)
  {
    if (file.clock != Clock::FILM || (file.begun && !m_filmAgain))
      continue;
    // (what they were given may be of the same file, and comes again)
    if (!next || m_filmAgain)
    {
      if (m_window && file.Has(StreamType::VIDEO))
        m_window->Flush();
      if (m_sound && file.Has(StreamType::AUDIO))
        m_sound->Flush();
      if (m_text && file.Has(StreamType::SUBTITLE))
        m_text->Flush();
    }
    file.reader->Begin(from);
    file.begun = true;
  }
  m_filmAgain = false;
  for (File& file : m_files)
  {
    if (file.clock == Clock::FILM)
      Give(file, std::min(title + WITH_FILM, ends), film);
  }
}

void CDiscPip::FollowOwn(const Film& film)
{
  const double now{m_clock.GetClock()};
  const std::optional<At> at{AtTime(*m_state.playlist, ToPlaylistTime(now + m_titleShift.At(now)))};
  // (between two play items, or while the player's clock is elsewhere: as it was)
  if (at && film.inSync && std::exchange(m_filesOfOwn, at->item) != at->item)
  {
    std::vector<File> files{FilesOf(at->item, Clock::OWN)};
    // the same one with or without its sound or its window goes on, another one begins
    const bool same{std::ranges::any_of(
        files,
        [&](const File& file)
        {
          return std::ranges::any_of(
              m_files, [&](const File& before)
              { return before.clock == Clock::OWN && before.segments == file.segments; });
        })};
    const bool window{IsOwn(StreamType::VIDEO)};
    const bool sound{IsOwn(StreamType::AUDIO)};
    const bool text{IsOwn(StreamType::SUBTITLE)};
    if (Change(std::move(files), Clock::OWN))
    {
      if (!same)
        m_own.Start();
      if (m_window && window && !IsOwn(StreamType::VIDEO))
        m_window->Flush();
      if (m_sound && sound && !IsOwn(StreamType::AUDIO))
        m_sound->Flush();
      if (m_text && text && !IsOwn(StreamType::SUBTITLE))
        m_text->Flush();
      OwnAgain(same);
    }
  }
  if (!HasFiles(Clock::OWN))
  {
    TellTime();
    return;
  }

  bool ready{true};
  for (const File& file : m_files)
    ready &= file.clock != Clock::OWN || (!m_ownAgain && file.reader->Ready());
  const bool goes{film.inSync && m_normal && m_speed != DVD_PLAYSPEED_PAUSE &&
                  !m_state.choice.waits};
  if (!m_own.Look(now, goes, ready))
    OwnAgain(true);
  for (File& file : m_files)
  {
    if (file.clock != Clock::OWN)
      continue;
    if (m_ownAgain)
      file.reader->Begin(m_own.Path());
    if (m_own.Goes())
      Give(file, m_own.Path() + BEFORE_DUE, film);
  }
  m_ownAgain = false;
  TellTime();
}

bool CDiscPip::OwnPlays() const
{
  return std::ranges::any_of(m_files,
                             [&](const File& file)
                             {
                               return file.clock == Clock::OWN &&
                                      (file.repeat ||
                                       m_own.Path() < FromPlaylistTime(file.segments.back().End()));
                             });
}

void CDiscPip::TellTime()
{
  const bool over{!OwnPlays()};
  if (over ? !m_timeTold : m_timeTold && std::abs(m_own.Path() - *m_timeTold) < TELL)
    return;
  m_timeTold = over ? std::nullopt : std::optional<double>(m_own.Path());
  m_disc.tell(m_timeTold);
}

void CDiscPip::Look(const Film& film)
{
  if (!m_film || m_film->colorTransferCharacteristic != film.video.colorTransferCharacteristic)
    m_film = std::make_shared<const CDVDStreamInfo>(film.video);
  if (std::exchange(m_ownSubtitles, film.ownSubtitles) != film.ownSubtitles)
  {
    UpdateText(false);
    m_filesOfFilm.reset();
    m_filesOfOwn.reset();
  }
  if (m_anyFile && m_state.playlist)
  {
    FollowFilm(film);
    FollowOwn(film);
    if (std::ranges::any_of(m_files, [](const File& file) { return file.reader->TakeFailed(); }) &&
        !std::exchange(m_failedTold, true))
    {
      const auto& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(66664),
                                            strings.Get(66677));
    }
  }
  PlaceText();
  m_now = m_clock.GetClock();
  if (m_window)
  {
    auto& cache{CServiceBroker::GetDataCacheCore()};
    const auto& gfx{CServiceBroker::GetWinSystem()->GetGfxContext()};
    const CCope::Verdict verdict{m_window->Look(
        {.dropped = cache.GetVideoDropped(),
         .skipped = cache.GetVideoSkipped(),
         .fps = static_cast<double>(cache.GetVideoFps()) * m_speed / DVD_PLAYSPEED_NORMAL,
         .interlaced = cache.IsVideoInterlaced(),
         .displayFps = static_cast<double>(gfx.GetFPS()),
         .covered = gfx.GuiOverVideo()})};
    if (verdict != CCope::Verdict::COPES)
    {
      m_fell = true;
      m_window.reset();
      m_filesOfFilm.reset();
      m_filesOfOwn.reset();
      CLog::Log(LOGWARNING,
                "CDiscPip: the window of the commentary goes, so that the film plays as "
                "it should: in the last seconds {}. It comes back when it is turned on "
                "again",
                verdict == CCope::Verdict::WINDOW_LATE
                    ? "more than half of its pictures were not ready in time"
                    : "the film lost pictures");
    }
  }
  if (m_sound && m_sound->TakeUnheard() && !m_sound->DecodesFilm() &&
      !std::exchange(m_noticed, true))
  {
    const auto& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(66666),
                                          strings.Get(66665), NOTICE_MS, false);
  }
  Tell(m_window && m_window->Shown(), m_sound && m_sound->Heard());
}

void CDiscPip::Tell(bool shown, bool heard)
{
  auto commentary{CServiceBroker::GetDataCacheCore().GetDiscCommentary()};
  commentary.window = shown;
  commentary.sound = heard;
  commentary.soundPasses = shown && m_sound && !heard && !m_sound->DecodesFilm();
  commentary.windowFell = m_fell && heard;
  CServiceBroker::GetDataCacheCore().SetDiscCommentary(commentary);
}
