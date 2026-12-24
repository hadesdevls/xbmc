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
#include "DVDStreamInfo.h"
#include "DiscPipWindow.h"
#include "IVideoPlayer.h"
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

//! Whether a choice is of a stream that comes with the film, somewhere in the playlist
bool Offered(const State& state, bool on, unsigned int number, std::vector<Stream> Item::* streams)
{
  return state.playlist &&
         std::ranges::any_of(state.playlist->items, [&](const Item& item)
                             { return Chosen(item.*streams, on, number) != nullptr; });
}
} // unnamed namespace

CDiscPip::CDiscPip(CDVDClock& clock, CDVDOverlayContainer& overlays, IDVDStreamPlayerAudio& audio)
  : m_clock(clock),
    m_overlays(overlays),
    m_audio(audio),
    m_speed(DVD_PLAYSPEED_NORMAL)
{
}

CDiscPip::~CDiscPip()
{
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
    m_kept.clear(); // their times are of the other one
  const Choice before{std::exchange(m_state, state).choice};
  const Choice& choice{m_state.choice};

  if (!before.videoOn || before.video != choice.video)
    m_fell = false;
  if (!Offered(m_state, choice.videoOn, choice.video, &Item::video))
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

  if (!Offered(m_state, choice.audioOn, choice.audio, &Item::audio))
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
  Kept kept{{std::shared_ptr<const DemuxPacket>(data, KODI::DISCPIP::FreePacket()), HintsOf(stream),
             stream.dvdNavId, titleShift},
            data->pts != DVD_NOPTS_VALUE ? data->pts : data->dts,
            filmWidth,
            filmHeight};
  GiveWindow(kept);
  GiveSound(kept);

  m_kept.push_back(std::move(kept));
  const double from{m_clock.GetClock() - KEPT};
  while (!m_kept.empty() && (m_kept.size() > MOST_KEPT || m_kept.front().time == DVD_NOPTS_VALUE ||
                             m_kept.front().time < from))
    m_kept.pop_front();
}

bool CDiscPip::IsChosen(const Kept& kept,
                        const std::vector<Stream> Item::* streams,
                        bool on,
                        unsigned int number,
                        int& lastPid) const
{
  // by the streams of the play item that it is of; one with no time goes on with the one before it
  if (kept.time == DVD_NOPTS_VALUE)
    return lastPid == kept.packet.pid;
  const std::optional<At> at{
      m_state.playlist
          ? AtTime(*m_state.playlist,
                   std::llround((kept.time + kept.packet.titleShift) * 45000.0 / DVD_TIME_BASE))
          : std::nullopt};
  const Stream* chosen{at ? Chosen(m_state.playlist->items[at->item].*streams, on, number)
                          : nullptr};
  if (!chosen || chosen->pid != kept.packet.pid)
    return false;
  lastPid = kept.packet.pid;
  return true;
}

void CDiscPip::GiveWindow(const Kept& kept)
{
  if (m_window &&
      IsChosen(kept, &Item::video, m_state.choice.videoOn, m_state.choice.video, m_videoPid))
    m_window->Add(kept.packet, kept.filmWidth, kept.filmHeight);
}

void CDiscPip::GiveSound(const Kept& kept)
{
  if (m_sound &&
      IsChosen(kept, &Item::audio, m_state.choice.audioOn, m_state.choice.audio, m_audioPid))
    m_sound->Add(kept.packet);
}

void CDiscPip::Flush()
{
  m_kept.clear();
  if (m_window)
    m_window->Flush();
  if (m_sound)
    m_sound->Flush();
}

void CDiscPip::SetSpeed(int speed, bool tempo)
{
  const bool before{std::exchange(m_normal, speed == DVD_PLAYSPEED_NORMAL ||
                                                speed == DVD_PLAYSPEED_PAUSE || tempo)};
  m_speed = speed;
  if (m_window && SetWindowSpeed())
    std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveWindow(kept); });
  if (m_sound && before != m_normal)
  {
    m_sound->Flush();
    if (m_normal)
      std::ranges::for_each(m_kept, [&](const Kept& kept) { GiveSound(kept); });
  }
}

bool CDiscPip::SetWindowSpeed()
{
  return m_window->SetSpeed(m_normal                         ? CDiscPipWindow::Speed::NORMAL
                            : m_speed > DVD_PLAYSPEED_NORMAL ? CDiscPipWindow::Speed::FORWARD
                                                             : CDiscPipWindow::Speed::NONE);
}

void CDiscPip::Look()
{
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
