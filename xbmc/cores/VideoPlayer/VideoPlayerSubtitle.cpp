/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerSubtitle.h"

#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayCodec.h"
#include "DVDCodecs/Overlay/DVDOverlayLibass.h"
#include "DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDSubtitles/DVDSubtitleParser.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/log.h"

#include <cstring>
#include <mutex>

CVideoPlayerSubtitle::CVideoPlayerSubtitle(CDVDOverlayContainer* pOverlayContainer, CProcessInfo &processInfo)
: IDVDStreamPlayer(processInfo)
{
  m_pOverlayContainer = pOverlayContainer;
  m_lastPts = DVD_NOPTS_VALUE;
}

CVideoPlayerSubtitle::~CVideoPlayerSubtitle()
{
  CloseStream(true);
}


void CVideoPlayerSubtitle::Flush()
{
  SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH), 0);
}

namespace
{
std::shared_ptr<CDVDOverlayGroup> InitialiseNewOverlayGroup(std::shared_ptr<CDVDOverlay>& overlay,
                                                           bool externalPgs)
{
  auto group{std::make_shared<CDVDOverlayGroup>(externalPgs)};
  group->iPTSStartTime = overlay->iPTSStartTime;
  group->iPTSStopTime = overlay->iPTSStopTime;
  group->bForced = overlay->bForced;
  group->replace = overlay->replace;
  group->SetOverlayContainerFlushable(overlay->IsOverlayContainerFlushable());
  group->TakeFileTime(*overlay); // (Hades)
  group->m_overlays.emplace_back(overlay);
  return group;
}

// Hades: the codecs whose Flush() drops every line they were given (CSubtitlesAdapter), so a line
// read before a seek is lost. The ASS codec keeps its libass track on a flush (its Flush() does not
// flush the events, and libass drops a packet read again by its ReadOrder): it does not need this.
// Image subtitles (PGS, VobSub) are not text: a display set can depend on the ones before it.
bool KeepsLinesForSeek(const CDVDStreamInfo& hints)
{
  switch (hints.codec)
  {
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_TEXT:
    case AV_CODEC_ID_MOV_TEXT:
      return true;
    case AV_CODEC_ID_WEBVTT:
      // the cues of FFmpeg's demuxer (it alone sets the flag), timed by their packet; not WebVTT
      // that an add-on sends as one file or as segments (its own timing, maybe never flushed)
      return (hints.flags & FLAG_WEBVTT_DATA_PACKETS) != 0;
    default:
      return false;
  }
}

// Hades: the codecs whose lines a search after a seek may give (SubtitleSeekSearch.h): text decoded
// from the demuxer's packets. ASS too: its codec keeps its libass track on a flush, but a line stored
// before where the demuxer reads again after a seek forward was never read. Not image subtitles.
bool SearchableAfterSeek(const CDVDStreamInfo& hints)
{
  switch (hints.codec)
  {
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_TEXT:
    case AV_CODEC_ID_MOV_TEXT:
    case AV_CODEC_ID_ASS:
    case AV_CODEC_ID_SSA:
      return true;
    case AV_CODEC_ID_WEBVTT:
      return (hints.flags & FLAG_WEBVTT_DATA_PACKETS) != 0;
    default:
      return false;
  }
}
} // namespace

bool CVideoPlayerSubtitle::ProcessPacket(CDVDMsgDemuxerPacket& packet)
{
  std::unique_lock lock(m_section);
  DemuxPacket* pPacket = packet.GetPacket();

  if (m_pOverlayCodec)
  {
    if (m_seekMemoryOn)
    {
      // given back after the seek already: read again from the file, it is the same line
      if (m_seekMemory.TakeRecalled(pPacket->pts, pPacket->dts, pPacket->duration,
                                    pPacket->pData, static_cast<size_t>(pPacket->iSize)))
        return false;
    }
    // found after the seek by a search and given already: read from the file, it is the same line
    if (m_searchable && m_seen.SeenOrNote(pPacket->pts, pPacket->duration, pPacket->pData,
                                          static_cast<size_t>(pPacket->iSize)))
      return false;
    if (m_seekMemoryOn)
    {
      m_seekMemory.Remember(pPacket->pts, pPacket->dts, pPacket->duration, pPacket->m_ptsOffset,
                            pPacket->pData, static_cast<size_t>(pPacket->iSize));
    }
    return DecodePacket(pPacket);
  }
  else if (m_streaminfo.codec == AV_CODEC_ID_DVD_SUBTITLE)
  {
    std::shared_ptr<CDVDOverlaySpu> pSPUInfo =
        m_dvdspus.AddData(pPacket->pData, pPacket->iSize, pPacket->pts);
    if (pSPUInfo)
    {
      CLog::Log(LOGDEBUG, "CVideoPlayer::ProcessSubData: Got complete SPU packet");
      // A forced SPU here is a menu button highlight, not a subtitle (FSTA_DSP)
      pSPUInfo->SetBitmapSubtitle(!pSPUInfo->bForced);
      pSPUInfo->SetSubtitleStream(m_subtitleStream);
      m_pOverlayContainer->ProcessAndAddOverlayIfValid(pSPUInfo);
    }
  }
  return false;
}

void CVideoPlayerSubtitle::SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority)
{
  if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
  {
    ProcessPacket(static_cast<CDVDMsgDemuxerPacket&>(*pMsg));
    return;
  }

  std::unique_lock lock(m_section);
  if (pMsg->IsType(CDVDMsg::SUBTITLE_CLUTCHANGE))
  {
    auto pData = std::static_pointer_cast<CDVDMsgSubtitleClutChange>(pMsg);
    for (int i = 0; i < 16; i++)
    {
      uint8_t* color = m_dvdspus.m_clut[i];
      uint8_t* t = (uint8_t*)pData->m_data[i];

// pData->m_data[i] points to an uint32_t
// Byte swapping is needed between big and little endian systems
#ifdef WORDS_BIGENDIAN
      color[0] = t[1]; // Y
      color[1] = t[2]; // Cr
      color[2] = t[3]; // Cb
#else
      color[0] = t[2]; // Y
      color[1] = t[0]; // Cr
      color[2] = t[1]; // Cb
#endif
    }
    m_dvdspus.m_bHasClut = true;
  }
  else if( pMsg->IsType(CDVDMsg::GENERAL_FLUSH)
        || pMsg->IsType(CDVDMsg::GENERAL_RESET) )
  {
    m_dvdspus.Reset();
    if (m_pSubtitleFileParser)
      m_pSubtitleFileParser->Reset();

    // the lines read are kept for RecallAfterSeek(); what the last one gave back is no longer
    // expected from the demuxer
    m_seekMemory.EndRecall();
    m_seen.Clear();

    if (m_pOverlayCodec)
      m_pOverlayCodec->Flush();

    /* We must flush active overlays on flush or if we have a file
     * parser since it will re-populate active items.  */
    if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH) || m_pSubtitleFileParser)
      m_pOverlayContainer->Flush();

    m_lastPts = DVD_NOPTS_VALUE;
  }
}

bool CVideoPlayerSubtitle::OpenStream(CDVDStreamInfo &hints, std::string &filename)
{
  std::unique_lock lock(m_section);

  m_processInfo.ResetSubtitleCodecInfo();
  CloseStream(false);
  m_streaminfo = hints;
  ++m_subtitleStream;
  m_seekMemory.Clear();
  m_seekMemoryOn = false;
  m_seen.Clear();
  m_searchable = false;

  // okey check if this is a filesubtitle
  if (!filename.empty() && filename != "dvd")
  {
    m_pSubtitleFileParser.reset(CDVDFactorySubtitle::CreateParser(filename));
    if (!m_pSubtitleFileParser)
    {
      CLog::Log(LOGERROR, "{} - Unable to create subtitle parser", __FUNCTION__);
      CloseStream(true);
      return false;
    }

    CLog::Log(LOGDEBUG, "Created subtitles parser: {}", m_pSubtitleFileParser->GetName());

    if (!m_pSubtitleFileParser->Open(hints))
    {
      CLog::Log(LOGERROR, "{} - Unable to init subtitle parser", __FUNCTION__);
      CloseStream(true);
      return false;
    }
    // Hades: the lines of a text file are in one libass track, which its one overlay holds
    if (const std::shared_ptr<CDVDOverlay> overlay = m_pSubtitleFileParser->Parse(0.0);
        overlay && (overlay->IsOverlayType(DVDOVERLAY_TYPE_TEXT) ||
                    overlay->IsOverlayType(DVDOVERLAY_TYPE_SSA)))
      m_fileLibass = std::static_pointer_cast<CDVDOverlayLibass>(overlay)->GetLibassHandler();
    m_pSubtitleFileParser->Reset();
    return true;
  }

  // dvd's use special subtitle decoder
  if(hints.codec == AV_CODEC_ID_DVD_SUBTITLE && filename == "dvd")
    return true;

  m_pOverlayCodec = CDVDFactoryCodec::CreateOverlayCodec(hints);
  if (m_pOverlayCodec)
  {
    const std::string& name = m_pOverlayCodec->GetName();
    CLog::Log(LOGDEBUG, "Created subtitles overlay codec: {}", name);
    m_processInfo.SetSubtitleDecoderName(name);
    m_seekMemoryOn = m_seekMemoryAllowed && KeepsLinesForSeek(hints);
    m_searchable = SearchableAfterSeek(hints);
    return true;
  }

  CLog::Log(LOGERROR, "{} - Unable to init overlay codec", __FUNCTION__);
  return false;
}

void CVideoPlayerSubtitle::CloseStream(bool bWaitForBuffers)
{
  std::unique_lock lock(m_section);

  m_pSubtitleFileParser.reset();
  m_fileLibass.reset();
  m_pOverlayCodec.reset();
  m_seekMemory.Clear();
  m_seekMemoryOn = false;
  m_seen.Clear();
  m_searchable = false;

  m_dvdspus.FlushCurrentPacket();

  if (!bWaitForBuffers)
    m_pOverlayContainer->ClearSubtitles();
}

void CVideoPlayerSubtitle::Process(double pts, double offset, double titleShift)
{
  std::unique_lock lock(m_section);

  // Hades: the lines of the file are timed to the title, and libass is asked with the player's time
  // of each picture (CRenderer::Render())
  if (m_fileLibass)
    m_fileLibass->SetTimeShift(titleShift);

  if (m_pSubtitleFileParser)
  {
    if(pts == DVD_NOPTS_VALUE)
      return;

    if (pts + DVD_SEC_TO_TIME(1) < m_lastPts)
    {
      m_pOverlayContainer->ClearSubtitles();
      m_pSubtitleFileParser->Reset();
    }

    if (m_pOverlayContainer->GetSubtitleSize() >= 5)
      return;

    std::shared_ptr<CDVDOverlay> pOverlay = m_pSubtitleFileParser->Parse(pts);
    // add all overlays which fit the pts
    while(pOverlay)
    {
      pOverlay->iPTSStartTime -= offset;
      if(pOverlay->iPTSStopTime != 0.0)
        pOverlay->iPTSStopTime -= offset;

      m_pOverlayContainer->ProcessAndAddOverlayIfValid(pOverlay);
      pOverlay = m_pSubtitleFileParser->Parse(pts);
    }

    m_lastPts = pts;
  }
}

bool CVideoPlayerSubtitle::DecodePacket(DemuxPacket* pPacket)
{
  OverlayMessage result = m_pOverlayCodec->Decode(pPacket);

  bool forcedPgs = false;
  if (result == OverlayMessage::OC_OVERLAY)
  {
    // A single display set may include both ordinary and forced objects, in
    // either order. Inspect the decoded pictures before they are grouped.
    const auto nextOverlay = [&]()
    {
      auto picture = m_pOverlayCodec->GetOverlay();
      if (picture && picture->bForced && picture->IsOverlayType(DVDOVERLAY_TYPE_IMAGE) &&
          m_streaminfo.codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE)
        forcedPgs = true;
      return picture;
    };
    if (auto overlay = nextOverlay())
    {
      overlay->SetSubtitleStream(m_subtitleStream);
      // Hades: a line of a subtitle file is kept on the file's time
      // (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME)
      if (m_fromFile)
        overlay->ToFileTime(pPacket->m_ptsOffset);
      const bool externalPgs = m_fromFile && m_streaminfo.codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE;
      auto group{InitialiseNewOverlayGroup(overlay, externalPgs)};
      while ((overlay = nextOverlay()) != nullptr)
      {
        overlay->SetSubtitleStream(m_subtitleStream);
        if (m_fromFile)
          overlay->ToFileTime(pPacket->m_ptsOffset);
        if (*group->m_overlays.back() == *overlay)
          group->m_overlays.emplace_back(overlay);
        else
        {
          m_pOverlayContainer->ProcessAndAddOverlayIfValid(group);
          group = InitialiseNewOverlayGroup(overlay, externalPgs);
        }
      }
      m_pOverlayContainer->ProcessAndAddOverlayIfValid(group);
    }
  }
  return forcedPgs;
}

void CVideoPlayerSubtitle::RecallAfterSeek(double pts)
{
  std::unique_lock lock(m_section);

  if (!m_pOverlayCodec || !m_seekMemoryOn || pts == DVD_NOPTS_VALUE)
    return;

  const std::vector<CSubtitleSeekMemory::Packet> packets{m_seekMemory.Recall(pts)};
  if (packets.empty())
    return;

  for (const CSubtitleSeekMemory::Packet& packet : packets)
  {
    DemuxPacket* pkt = CDVDDemuxUtils::AllocateDemuxPacket(static_cast<int>(packet.data.size()));
    if (!pkt)
      break;
    std::memcpy(pkt->pData, packet.data.data(), packet.data.size());
    pkt->iSize = static_cast<int>(packet.data.size());
    pkt->pts = packet.pts;
    pkt->dts = packet.dts;
    pkt->duration = packet.duration;
    if (m_searchable)
      m_seen.SeenOrNote(pkt->pts, pkt->duration, pkt->pData, static_cast<size_t>(pkt->iSize));
    DecodePacket(pkt);
    CDVDDemuxUtils::FreeDemuxPacket(pkt);
  }

  CLog::Log(LOGINFO,
            "CVideoPlayerSubtitle: after the seek to {:.3f} s, {} subtitle packet(s) read before "
            "it given back (they start from {:.3f} s to {:.3f} s; {} kept, {} bytes)",
            pts / DVD_TIME_BASE, packets.size(), packets.front().Start() / DVD_TIME_BASE,
            packets.back().Start() / DVD_TIME_BASE, m_seekMemory.Size(), m_seekMemory.Bytes());
}

bool CVideoPlayerSubtitle::SearchesAfterSeek()
{
  std::unique_lock lock(m_section);
  return m_pOverlayCodec && m_searchable;
}

bool CVideoPlayerSubtitle::GiveFound(DemuxPacket* pPacket)
{
  std::unique_lock lock(m_section);

  if (!m_pOverlayCodec || !m_searchable || !pPacket)
    return false;
  const size_t size = static_cast<size_t>(pPacket->iSize);
  if (m_seen.SeenOrNote(pPacket->pts, pPacket->duration, pPacket->pData, size))
    return false;
  if (m_seekMemoryOn)
    m_seekMemory.Remember(pPacket->pts, pPacket->dts, pPacket->duration, pPacket->m_ptsOffset,
                          pPacket->pData, size);
  DecodePacket(pPacket);
  return true;
}

void CVideoPlayerSubtitle::SetFromFile(bool fromFile)
{
  std::unique_lock lock(m_section);
  m_fromFile = fromFile;
}

void CVideoPlayerSubtitle::ReadFileAgain()
{
  std::unique_lock lock(m_section);
  m_seen.Clear();
  if (m_pOverlayCodec)
    m_pOverlayCodec->Flush();
  m_pOverlayContainer->ClearFileLines();
}

std::shared_ptr<CDVDSubtitlesLibass> CVideoPlayerSubtitle::GetFileLibass()
{
  std::unique_lock lock(m_section);
  return m_fileLibass;
}

bool CVideoPlayerSubtitle::AcceptsData() const
{
  // FIXME : This may still be causing problems + magic number :(
  return m_pOverlayContainer->GetSubtitleSize() < 5;
}

