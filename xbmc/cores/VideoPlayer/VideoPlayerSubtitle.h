/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDDemuxSPU.h"
#include "DVDMessageQueue.h"
#include "DVDOverlayContainer.h"
#include "DVDStreamInfo.h"
#include "DVDSubtitles/DVDFactorySubtitle.h"
#include "IVideoPlayer.h"
#include "SubtitleSeekMemory.h"

class CDVDInputStream;
class CDVDSubtitleStream;
class CDVDSubtitleParser;
class CDVDInputStreamNavigator;
class CDVDOverlayCodec;

class CVideoPlayerSubtitle : public IDVDStreamPlayer
{
public:
  CVideoPlayerSubtitle(CDVDOverlayContainer* pOverlayContainer, CProcessInfo &processInfo);
  ~CVideoPlayerSubtitle() override;

  void Process(double pts, double offset);
  void Flush();
  void FindSubtitles(const char* strFilename);
  int GetSubtitleCount();

  void UpdateOverlayInfo(const std::shared_ptr<CDVDInputStreamNavigator>& pStream, int iAction)
  {
    m_pOverlayContainer->UpdateOverlayInfo(pStream, &m_dvdspus, iAction);
  }

  bool AcceptsData() const override;
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override;
  void FlushMessages() override {}
  bool OpenStream(CDVDStreamInfo hints) override { return OpenStream(hints, hints.filename); }
  bool OpenStream(CDVDStreamInfo &hints, std::string& filename);
  void CloseStream(bool bWaitForBuffers) override;

  /*!
   * \brief Hades: after a seek, give back the lines read before it that are on screen at pts
   *
   * pts is the time the subtitles are looked up at (the video time less the subtitle delay).
   */
  void RecallAfterSeek(double pts);
  /*!
   * \brief Hades: whether the next stream opened may remember its packets (CSubtitleSeekMemory)
   *
   * VideoPlayer allows it for sources that are not realtime.
   */
  void AllowSeekMemory(bool allow) { m_seekMemoryAllowed = allow; }

  bool IsInited() const override { return true; }
  bool IsStalled() const override { return m_pOverlayContainer->GetSize() == 0; }
private:
  void DecodePacket(DemuxPacket* pPacket);

  CDVDOverlayContainer* m_pOverlayContainer;

  std::unique_ptr<CDVDSubtitleParser> m_pSubtitleFileParser;
  std::unique_ptr<CDVDOverlayCodec> m_pOverlayCodec;
  CDVDDemuxSPU        m_dvdspus;

  CDVDStreamInfo      m_streaminfo;
  double              m_lastPts;

  // Hades: the text lines read, to give back after a seek (only the codecs that flush them)
  CSubtitleSeekMemory m_seekMemory;
  bool m_seekMemoryAllowed{false};
  bool m_seekMemoryOn{false};


  CCriticalSection    m_section;
  unsigned int m_subtitleStream{0};
};


//typedef struct SubtitleInfo
//{

//
//} SubtitleInfo;

