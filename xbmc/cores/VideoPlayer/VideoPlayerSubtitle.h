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
class CDVDSubtitlesLibass;

class CVideoPlayerSubtitle : public IDVDStreamPlayer
{
public:
  CVideoPlayerSubtitle(CDVDOverlayContainer* pOverlayContainer, CProcessInfo &processInfo);
  ~CVideoPlayerSubtitle() override;

  /*!
   * \param titleShift Hades: the time of the title less the player's, of the picture shown now
   *        (DemuxPacket::titleShift): the lines of a subtitle file are drawn on the title's time
   */
  void Process(double pts, double offset, double titleShift = 0.0);
  void Flush();
  void FindSubtitles(const char* strFilename);
  int GetSubtitleCount();

  void UpdateOverlayInfo(const std::shared_ptr<CDVDInputStreamNavigator>& pStream, int iAction)
  {
    m_pOverlayContainer->UpdateOverlayInfo(pStream, &m_dvdspus, iAction);
  }

  bool AcceptsData() const override;
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override;
  //! Process the packet now. Return true if a forced PGS picture was decoded.
  bool ProcessPacket(CDVDMsgDemuxerPacket& packet);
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
  /*!
   * \brief Hades: whether the stream opened next is a subtitle file (STREAM_SOURCE_DEMUX_SUB): its
   *        lines are kept on the file's time (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME)
   */
  void SetFromFile(bool fromFile);
  /*!
   * \brief Hades: the subtitle file is read again from elsewhere: its lines kept, and what the codec
   *        and the search after a seek hold of them, are dropped
   */
  void ReadFileAgain();
  /*!
   * \brief Hades: whether a search after a seek (SubtitleSeekSearch.h) may give lines of the stream
   *        that is open: a text codec that decodes the demuxer's packets (SubRip, text, ASS, WebVTT)
   */
  bool SearchesAfterSeek();
  /*!
   * \brief Hades: a line that a search after a seek found in the file: decoded, and kept by the
   *        memory, unless the same packet was decoded since the seek
   * \return true if it was decoded
   */
  bool GiveFound(DemuxPacket* pPacket);

  /*!
   * \brief Hades: the libass track of the text file of the stream open (SRT, ASS, WebVTT and the
   *        other text formats), for the speech sync of subtitles; none for other subtitles
   */
  std::shared_ptr<CDVDSubtitlesLibass> GetFileLibass();

  bool IsInited() const override { return true; }
  bool IsStalled() const override { return m_pOverlayContainer->GetSize() == 0; }
private:
  bool DecodePacket(DemuxPacket* pPacket);

  CDVDOverlayContainer* m_pOverlayContainer;

  std::unique_ptr<CDVDSubtitleParser> m_pSubtitleFileParser;
  std::shared_ptr<CDVDSubtitlesLibass> m_fileLibass; // Hades: the track of that file's lines
  std::unique_ptr<CDVDOverlayCodec> m_pOverlayCodec;
  CDVDDemuxSPU        m_dvdspus;

  CDVDStreamInfo      m_streaminfo;
  double              m_lastPts;

  // Hades: the text lines read, to give back after a seek (only the codecs that flush them)
  CSubtitleSeekMemory m_seekMemory;
  bool m_seekMemoryAllowed{false};
  bool m_seekMemoryOn{false};
  // Hades: what was decoded since the flush, for the lines a search after a seek finds
  CSubtitleSeekSeen m_seen;
  bool m_searchable{false};
  bool m_fromFile{false}; // Hades: SetFromFile()

  CCriticalSection    m_section;
  unsigned int m_subtitleStream{0};
};


//typedef struct SubtitleInfo
//{

//
//} SubtitleInfo;

