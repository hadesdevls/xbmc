/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDClock.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDMessageQueue.h"
#include "DVDOverlayContainer.h"
#include "DVDStreamInfo.h"
#include "DeclaredFrameRate.h"
#include "DecoderDrain.h"
#include "DrainProgress.h"
#include "FilmTimer.h"
#include "IVideoPlayer.h"
#include "LiveBitrateGap.h"
#include "MultiviewChoice.h"
#include "PTSTracker.h"
#include "PlayFromPicture.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <atomic>
#include <chrono>

#define DROP_DROPPED 1
#define DROP_VERYLATE 2
#define DROP_BUFFER_LEVEL 4

class CDemuxStreamVideo;

class CDroppingStats
{
public:
  void Reset();
  void AddOutputDropGain(double pts, int frames);
  struct CGain
  {
    int frames;
    double pts;
  };
  std::deque<CGain> m_gain;
  int m_totalGain;
  double m_lastPts;
};

class CVideoPlayerVideo : public CThread, public IDVDStreamPlayerVideo
{
public:
  CVideoPlayerVideo(CDVDClock* pClock,
                    CDVDOverlayContainer* pOverlayContainer,
                    CDVDMessageQueue& parent,
                    CRenderManager& renderManager,
                    CProcessInfo& processInfo,
                    double messageQueueTimeSize);
  ~CVideoPlayerVideo() override;

  bool OpenStream(CDVDStreamInfo hint) override;
  void CloseStream(bool bWaitForBuffers) override;
  void Flush(bool sync) override;
  bool AcceptsData() const override;
  bool HasData() const override;
  bool IsInited() const override;
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override;
  void FlushMessages() override;

  void EnableSubtitle(bool bEnable) override;
  bool IsSubtitleEnabled() override { return m_bRenderSubs; }
  double GetSubtitleDelay() override { return m_iSubtitleDelay; }
  void SetSubtitleDelay(double delay) override;
  bool IsStalled() const override { return m_stalled; }
  bool IsRewindStalled() const override { return m_rewindStalled; }
  double GetCurrentPts() override;
  double GetOutputDelay() override; /* returns the expected delay, from that a packet is put in queue */
  std::string GetPlayerInfo() override;
  double GetDecodePace() const override { return m_decodePace.Best(); }
  int GetVideoBitrate() override;
  void SetSpeed(int iSpeed) override;

  // classes
  CDVDOverlayContainer* m_pOverlayContainer;
  CDVDClock* m_pClock;

protected:

  enum EOutputState
  {
    OUTPUT_NORMAL,
    OUTPUT_ABORT,
    OUTPUT_DROPPED,
    OUTPUT_AGAIN
  };

  void OnExit() override;
  void Process() override;

  bool ProcessDecoderOutput(double &frametime, double &pts);
  KODI::VIDEOPLAYER::DECODER_DRAIN::Result DrainDecoder(double& frametime, double& pts);
  void DrainOver();
  void HandBack();
  void UpdatePlayerInfo();
  void SendMessageBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);
  MsgQueueReturnCode GetMessage(std::shared_ptr<CDVDMsg>& pMsg,
                                std::chrono::milliseconds timeout,
                                int& priority);

  EOutputState OutputPicture(const VideoPicture* src);
  void ProcessOverlays(const VideoPicture* pSource, double pts);
  void OpenStream(CDVDStreamInfo& hint, std::unique_ptr<CDVDVideoCodec> codec);

  void ResetFrameRateCalc();
  void CalcFrameRate();
  void TakeDeclaredFrameRate(double pts);
  int CalcDropRequirement(double pts);
  void ResetSeekDrop();

  double m_iSubtitleDelay;

  int m_iLateFrames;
  int m_iDroppedFrames;
  int m_iDroppedRequest;

  double m_fFrameRate;       //framerate of the video currently playing
  double m_fStableFrameRate; //place to store calculated framerates
  int m_iFrameRateCount;     //how many calculated framerates we stored in m_fStableFrameRate
  bool m_bAllowDrop;         //we can't drop frames until we've calculated the framerate
  int m_iFrameRateErr;       //how many frames we couldn't calculate the framerate, we give up after a while
  int m_iFrameRateLength;    //how many seconds we should measure the framerate
                             //this is increased exponentially from CVideoPlayerVideo::CalcFrameRate()

  bool m_bFpsInvalid;        // needed to ignore fps (e.g. dvd stills)
  bool m_bRenderSubs;
  float m_fForcedAspectRatio;
  int m_speed;
  std::atomic_bool m_stalled = false;
  std::atomic_bool m_rewindStalled;
  //! Hades: when the first picture was out and the clock began to be waited for (SYNC_WAITSYNC)
  std::chrono::steady_clock::time_point m_waitSyncSince;
  bool m_paused;
  IDVDStreamPlayer::ESyncState m_syncState;
  std::atomic_bool m_bAbortOutput;

  // Pictures of packets dropped to reach a seek target, see ProcessDecoderOutput()
  bool m_awaitingFirstKeptPacket{true};
  bool m_seekDropping{false};
  //! Hades: the size of a full frame of two views was corrected (StereoEyeSize.h) and said in the
  //! log, once a stream
  bool m_fullFrameEyeSaid{false};
  //! Hades: the crop of the file (ContainerCrop.h) was said in kodi.log, once a stream
  bool m_cropSaid{false};
  //! Hades: the aspect ratio of the player's information was set to that of the part shown
  //! (ContainerCrop.h), and is set back when a picture is shown whole
  bool m_cropAspectSet{false};
  double m_seekDropBeforePts{DVD_NOPTS_VALUE};
  int m_seekDroppedPictures{0};
  //! Hades: one of every so many pictures of two views, where the graphics do not draw them all;
  //! whether the one that came is shown
  bool ShowPair();
  KODI::MULTIVIEW::CPairPace m_pairPace;

  BitstreamStats m_videoStats;
  //! Hades: when the window of the bitrate "now" starts again (LiveBitrateGap.h)
  KODI::VIDEOPLAYER::CLiveBitrateGap m_liveBitrateGap;
  //! Hades: for the way from fast forward to play (PlayFromPicture.h)
  KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::CPace m_decodePace;

  CDVDMessageQueue m_messageQueue;
  CDVDMessageQueue& m_messageParent;
  CDVDStreamInfo m_hints;
  std::unique_ptr<CDVDVideoCodec> m_pVideoCodec;
  CPtsTracker m_ptsTracker;
  //! Hades: the stream is a film with soft telecine (CDemuxStreamVideo::softTelecine): each of its
  //! pictures is shown once, at the times that FilmTimer.h gives
  bool m_softTelecine{false};
  //! Hades: the stream is a film whose pictures the decoder puts back together from its fields
  //! (CDemuxStreamVideo::filmCadence): those it marks (DVP_FLAG_FILM) go at the times that
  //! FilmTimer.h gives, at the pace of the film
  bool m_filmCadence{false};
  //! Hades: the video whose picture profile was decided (settings/HadesProfilesKodi.h), once a video with
  //! its first picture
  bool m_profilesDecided{false};
  bool m_profileRateFallback{false}; //!< A rejected rate cannot select a picture profile
  unsigned int m_profilesVideo{0};
  KODI::VIDEOPLAYER::CFilmTimer m_filmTimer;
  CDeclaredFrameRate m_declaredFrameRate; //!< Hades: see TakeDeclaredFrameRate()
  std::list<DVDMessageListItem> m_packets;
  CDroppingStats m_droppingStats;
  double m_longPictureSaid = DVD_NOPTS_VALUE; //!< Hades: what waits for one that lasts (BufferWait.h)
  CRenderManager& m_renderManager;
  VideoPicture m_picture;

  EOutputState m_outputSate{OUTPUT_NORMAL};
  //! Hades: a drain asked for (VIDEO_DRAIN), until its last picture has gone out
  //! (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
  KODI::VIDEOPLAYER::DRAIN_PROGRESS::CDrainProgress m_drainProgress;
  //! Hades: the thread drains the decoder for a VIDEO_DRAIN (in the message or, once the
  //! drain kept a picture for the renderer, in its loop)
  bool m_drainRunning{false};
};
