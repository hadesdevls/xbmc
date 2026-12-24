/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDOverlayContainer.h"

#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDInputStreams/DVDInputStreamNavigator.h"
#include "SubtitleFileTime.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

CDVDOverlayContainer::~CDVDOverlayContainer()
{
  Clear();
}

void CDVDOverlayContainer::ProcessAndAddOverlayIfValid(const std::shared_ptr<CDVDOverlay>& pOverlay)
{
  std::unique_lock lock(*this);

  // markup any non ending overlays, to finish
  // when this new one starts, there can be
  // multiple overlays queued at same start
  // point so only stop them when we get a
  // new startpoint
  for(int i = m_overlays.size();i>0;)
  {
    i--;
    if (m_overlays[i]->IsDiscMenu() != pOverlay->IsDiscMenu())
      continue;
    if(m_overlays[i]->iPTSStopTime)
    {
      if(!m_overlays[i]->replace)
        break;
      if(m_overlays[i]->iPTSStopTime <= pOverlay->iPTSStartTime)
        break;
    }

    if (m_overlays[i]->iPTSStartTime != pOverlay->iPTSStartTime)
      m_overlays[i]->iPTSStopTime = pOverlay->iPTSStartTime;
  }

  // Overlays are drawn in container order, and disc menus belong above subtitles
  auto position = m_overlays.end();
  if (!pOverlay->IsDiscMenu())
    position =
        std::ranges::find_if(m_overlays, [](const auto& overlay) { return overlay->IsDiscMenu(); });
  m_overlays.insert(position, pOverlay);
  ++m_changes; // (Hades: Changes())
}

void CDVDOverlayContainer::ShowPipText(bool on)
{
  std::unique_lock lock(*this);
  if (on == (m_pipText != nullptr))
    return;
  m_pipText = on ? std::make_unique<CDVDOverlayContainer>() : nullptr;
  m_pipTextParts.reset();
  NewGeneration();
}

void CDVDOverlayContainer::SetPipTextParts(std::vector<std::pair<double, double>> parts)
{
  std::unique_lock lock(*this);
  if (!m_pipText || m_pipTextParts == parts)
    return;
  m_pipTextParts = std::move(parts);
  NewGeneration();
}

const VecOverlays* CDVDOverlayContainer::GetPipTextAt(double pts) const
{
  const double title{pts + m_titleShift};
  if (m_pipText && m_pipTextParts && !std::isnan(title) &&
      std::ranges::none_of(*m_pipTextParts, [title](const auto& part)
                           { return title >= part.first && title < part.second; }))
    return nullptr;
  return GetPipText();
}

void CDVDOverlayContainer::AddPipText(const std::shared_ptr<CDVDOverlay>& overlay)
{
  std::unique_lock lock(*this);
  if (!m_pipText)
    return;
  m_pipText->ProcessAndAddOverlayIfValid(overlay);
  ++m_changes;
}

void CDVDOverlayContainer::FlushPipText()
{
  std::unique_lock lock(*this);
  if (!m_pipText || m_pipText->GetSize() == 0)
    return;
  m_pipText->Clear();
  NewGeneration();
}

void CDVDOverlayContainer::HoldPipText(double pts)
{
  std::unique_lock lock(*this);
  if (!m_pipText || m_pipText->GetSize() == 0)
    return;
  VecOverlays& held{*m_pipText->GetOverlays()};
  std::erase_if(held,
                [pts](const auto& overlay)
                {
                  return overlay->iPTSStartTime > pts ||
                         (overlay->iPTSStopTime != 0 && overlay->iPTSStopTime <= pts);
                });
  // (the player's clock may go back: they are on the screen wherever that goes)
  for (const auto& overlay : held)
  {
    overlay->iPTSStartTime = std::numeric_limits<double>::lowest();
    overlay->iPTSStopTime = 0;
  }
  NewGeneration();
}

VecOverlays* CDVDOverlayContainer::GetOverlays()
{
  return &m_overlays;
}

VecOverlays::iterator CDVDOverlayContainer::Remove(VecOverlays::iterator itOverlay)
{
  std::unique_lock lock(*this);
  ++m_changes; // (Hades: Changes())
  return m_overlays.erase(itOverlay);
}

void CDVDOverlayContainer::CleanUp(double pts)
{
  std::unique_lock lock(*this);
  if (m_pipText) // (Hades)
    m_pipText->CleanUp(pts);

  auto it = m_overlays.begin();
  while (it != m_overlays.end())
  {
    const std::shared_ptr<CDVDOverlay>& pOverlay = *it;

    // never delete forced overlays, they are used in menu's
    // clear takes care of removing them
    // also if stoptime = 0, it means the next subtitles will use its starttime as the stoptime
    // which means we cannot delete overlays with stoptime 0
    if (!pOverlay->bForced && pOverlay->iPTSStopTime <= TimeFor(*pOverlay, pts) &&
        pOverlay->iPTSStopTime != 0)
    {
      //CLog::Log(LOGDEBUG,"CDVDOverlay::CleanUp, removing {}", (int)(pts / 1000));
      //CLog::Log(LOGDEBUG,"CDVDOverlay::CleanUp, remove, start : {}, stop : {}", (int)(pOverlay->iPTSStartTime / 1000), (int)(pOverlay->iPTSStopTime / 1000));
      it = Remove(it);
      continue;
    }
    else if (pOverlay->bForced)
    {
      //Check for newer replacements
      auto it2 = it;
      bool bNewer = false;
      while (!bNewer && ++it2 != m_overlays.end())
      {
        const std::shared_ptr<CDVDOverlay>& pOverlay2 = *it2;
        // There can be multiple overlays queued at same start point.
        // Skip them to find a new start point.
        if (pOverlay2->bForced && pOverlay2->IsDiscMenu() == pOverlay->IsDiscMenu() &&
            pOverlay2->iPTSStartTime <= TimeFor(*pOverlay2, pts))
          bNewer = true;
      }

      if (bNewer)
      {
        it = Remove(it);
        continue;
      }
    }
    ++it;
  }

}

void CDVDOverlayContainer::SetTitleShift(std::optional<double> shift)
{
  m_titleShift = shift ? *shift : std::numeric_limits<double>::quiet_NaN();
}

double CDVDOverlayContainer::TimeFor(const CDVDOverlay& overlay,
                                     double pts,
                                     std::optional<double>* usedTitleShift) const
{
  if (usedTitleShift)
    usedTitleShift->reset();
  if (!overlay.OnFileTime() || pts == DVD_NOPTS_VALUE)
    return pts;
  const double shift{m_titleShift};
  const std::optional<double> titleShift = std::isnan(shift) ? std::nullopt : std::optional<double>(shift);
  if (usedTitleShift)
    *usedTitleShift = titleShift;
  return KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME::TimeFor(pts, titleShift, overlay.FileOffset());
}

void CDVDOverlayContainer::ClearFileLines()
{
  std::unique_lock lock(*this);
  std::erase_if(m_overlays, [](const auto& overlay) { return overlay->OnFileTime(); });
  NewGeneration(); // (Hades)
}

void CDVDOverlayContainer::Flush()
{
  std::unique_lock lock(*this);

  // Flush only the overlays marked as flushable
  m_overlays.erase(std::remove_if(m_overlays.begin(), m_overlays.end(),
                                  [](const std::shared_ptr<CDVDOverlay>& ov) {
                                    return ov->IsOverlayContainerFlushable();
                                  }),
                   m_overlays.end());
  NewGeneration(); // (Hades)
}

void CDVDOverlayContainer::Clear()
{
  std::unique_lock lock(*this);
  m_overlays.clear();
  m_pip.clear(); // (Hades)
  if (m_pipText)
    m_pipText->Clear();
  NewGeneration(); // (Hades)
}

void CDVDOverlayContainer::ClearSubtitles()
{
  std::unique_lock lock(*this);
  std::erase_if(m_overlays,
                [](const std::shared_ptr<CDVDOverlay>& ov) { return !ov->IsDiscMenu(); });
  NewGeneration(); // (Hades)
}

void CDVDOverlayContainer::AddPip(const std::shared_ptr<CDVDOverlay>& picture)
{
  std::unique_lock lock(*this);
  // a picture lasts until the next one, however long the stream says that it lasts
  constexpr double GAP{0.25 * DVD_TIME_BASE};
  if (!m_pip.empty() && picture->iPTSStartTime > m_pip.back()->iPTSStartTime &&
      picture->iPTSStartTime - m_pip.back()->iPTSStopTime < GAP)
    m_pip.back()->iPTSStopTime = picture->iPTSStartTime;
  m_pip.push_back(picture);
  ++m_changes;
}

void CDVDOverlayContainer::CleanUpPip(double pts)
{
  std::unique_lock lock(*this);
  std::erase_if(m_pip, [pts](const auto& picture) { return picture->iPTSStopTime <= pts; });
}

void CDVDOverlayContainer::ClearPip()
{
  std::unique_lock lock(*this);
  if (m_pip.empty())
    return;
  m_pip.clear();
  NewGeneration();
}

void CDVDOverlayContainer::HoldPip(double pts)
{
  std::unique_lock lock(*this);
  std::erase_if(m_pip, [pts](const auto& picture)
                { return picture->iPTSStartTime > pts || picture->iPTSStopTime <= pts; });
  if (m_pip.empty())
    return;
  m_pip.erase(m_pip.begin(), std::prev(m_pip.end()));
  // (the player's clock may go back: it is on the screen wherever that goes)
  m_pip.back()->iPTSStartTime = std::numeric_limits<double>::lowest();
  m_pip.back()->iPTSStopTime = std::numeric_limits<double>::max();
  NewGeneration();
}

size_t CDVDOverlayContainer::GetSize()
{
  return m_overlays.size();
}

size_t CDVDOverlayContainer::GetSubtitleSize()
{
  std::unique_lock lock(*this);
  return static_cast<size_t>(std::ranges::count_if(
      m_overlays, [](const std::shared_ptr<CDVDOverlay>& ov) { return !ov->IsDiscMenu(); }));
}

std::shared_ptr<CDVDOverlay> CDVDOverlayContainer::GetLatestDiscMenu()
{
  std::unique_lock lock(*this);
  for (auto it = m_overlays.rbegin(); it != m_overlays.rend(); ++it)
  {
    if ((*it)->IsDiscMenu() && (*it)->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
      return *it;
  }
  return nullptr;
}

bool CDVDOverlayContainer::ContainsOverlayType(DVDOverlayType type)
{
  bool result = false;

  std::unique_lock lock(*this);

  auto it = m_overlays.begin();
  while (!result && it != m_overlays.end())
  {
    if ((*it)->IsOverlayType(type)) result = true;
    ++it;
  }

  return result;
}

/*
 * iAction should be LIBDVDNAV_BUTTON_NORMAL or LIBDVDNAV_BUTTON_CLICKED
 */
void CDVDOverlayContainer::UpdateOverlayInfo(
    const std::shared_ptr<CDVDInputStreamNavigator>& pStream, CDVDDemuxSPU* pSpu, int iAction)
{
  std::unique_lock lock(*this);

  pStream->CheckButtons();

  //Update any forced overlays.
  for(VecOverlays::iterator it = m_overlays.begin(); it != m_overlays.end(); ++it )
  {
    if ((*it)->IsOverlayType(DVDOVERLAY_TYPE_SPU))
    {
      auto pOverlaySpu = std::static_pointer_cast<CDVDOverlaySpu>(*it);

      // make sure its a forced (menu) overlay
      // set menu spu color and alpha data if there is a valid menu overlay
      if (pOverlaySpu->bForced)
      {
        if (pOverlaySpu.use_count() > 1)
        {
          pOverlaySpu = std::make_shared<CDVDOverlaySpu>(*pOverlaySpu);
          (*it) = pOverlaySpu;
          NewGeneration(); // (Hades: the button drawn anew in another overlay)
        }

        if (pStream->GetCurrentButtonInfo(*pOverlaySpu, pSpu, iAction))
        {
          pOverlaySpu->m_textureid = 0;
        }

      }
    }
  }
}
