/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscPipText.h"

#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayCodec.h"
#include "DVDOverlayContainer.h"
#include "DVDStreamInfo.h"
#include "utils/log.h"

#include <utility>

CDiscPipText::CDiscPipText(CDVDOverlayContainer& overlays) : m_overlays(overlays)
{
  m_overlays.ShowPipText(true);
}

CDiscPipText::~CDiscPipText()
{
  m_overlays.ShowPipText(false);
}

void CDiscPipText::Add(const KODI::DISCPIP::Packet& packet, const CDVDStreamInfo& film)
{
  if (m_hints != packet.hints)
  {
    m_hints = packet.hints;
    CDVDStreamInfo hints{*m_hints};
    hints.colorSpace = film.colorSpace;
    hints.colorPrimaries = film.colorPrimaries;
    hints.colorTransferCharacteristic = film.colorTransferCharacteristic;
    m_decoder = CDVDFactoryCodec::CreateOverlayCodec(hints);
    CLog::Log(m_decoder ? LOGINFO : LOGERROR, "CDiscPipText: the subtitles of the commentary: {}",
              m_decoder ? "shown in the place of the film's" : "no decoder");
    if (!m_decoder)
      m_overlays.ShowPipText(false);
  }
  // (the decoder reads the packet and no more, but does not say so)
  if (!m_decoder ||
      m_decoder->Decode(const_cast<DemuxPacket*>(packet.data.get())) != OverlayMessage::OC_OVERLAY)
    return;

  // what is on the screen at the same time, as CVideoPlayerSubtitle has those of the film
  std::shared_ptr<CDVDOverlayGroup> group;
  while (const std::shared_ptr<CDVDOverlay> overlay{m_decoder->GetOverlay()})
  {
    if (!group || !(*group->m_overlays.back() == *overlay))
    {
      if (group)
        m_overlays.AddPipText(group);
      group = std::make_shared<CDVDOverlayGroup>();
      group->iPTSStartTime = overlay->iPTSStartTime;
      group->iPTSStopTime = overlay->iPTSStopTime;
      group->bForced = overlay->bForced;
      group->replace = overlay->replace;
    }
    group->m_overlays.push_back(overlay);
  }
  if (group)
    m_overlays.AddPipText(group);
}

void CDiscPipText::Flush()
{
  if (m_decoder)
    m_decoder->Flush();
  m_overlays.FlushPipText();
}

void CDiscPipText::SetParts(std::vector<std::pair<double, double>> parts)
{
  m_overlays.SetPipTextParts(std::move(parts));
}

void CDiscPipText::Hold(double now)
{
  if (m_decoder)
    m_decoder->Flush();
  m_overlays.HoldPipText(now);
}
