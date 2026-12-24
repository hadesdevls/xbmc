/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerVideo.h"

#include "DVDCodecs/DVDCodecUtils.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Video/DVDVideoCodecFFmpeg.h"
#include "LiveBitrateGap.h"
#include "OverlayFrameMatch.h"
#include "OverlaySelection.h"
#include "PendingPicture.h"
#include "RepeatedField.h"
#include "ServiceBroker.h"
#include "StereoEyeSize.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "guilib/GUIComponent.h"
#include "guilib/StereoscopicsManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DisplayIdentity.h"
#include "utils/MathUtils.h"
#include "utils/Stereo3DVideo.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#ifdef HAVE_DVBRIDGE
#include "DVDCodecs/Video/DVPlaybackPolicy.h"
#endif

#include <algorithm>
#include <iomanip>
#include <iterator>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <thread>

using namespace std::chrono_literals;

namespace
{
//! Hades: the time of a steady clock, in seconds
double SteadySeconds()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

class CDVDMsgVideoCodecChange : public CDVDMsg
{
public:
  CDVDMsgVideoCodecChange(const CDVDStreamInfo& hints, std::unique_ptr<CDVDVideoCodec> codec)
    : CDVDMsg(GENERAL_STREAMCHANGE), m_codec(std::move(codec)), m_hints(hints)
  {}
  ~CDVDMsgVideoCodecChange() override = default;

  std::unique_ptr<CDVDVideoCodec> m_codec;
  CDVDStreamInfo  m_hints;
};

CVideoPlayerVideo::CVideoPlayerVideo(CDVDClock* pClock,
                                     CDVDOverlayContainer* pOverlayContainer,
                                     CDVDMessageQueue& parent,
                                     CRenderManager& renderManager,
                                     CProcessInfo& processInfo,
                                     double messageQueueTimeSize)
  : CThread("VideoPlayerVideo"),
    IDVDStreamPlayerVideo(processInfo),
    m_messageQueue("video"),
    m_messageParent(parent),
    m_renderManager(renderManager)
{
  m_pClock = pClock;
  m_pOverlayContainer = pOverlayContainer;
  m_speed = DVD_PLAYSPEED_NORMAL;

  m_bRenderSubs = false;
  m_paused = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_iSubtitleDelay = 0;
  m_iLateFrames = 0;
  m_iDroppedRequest = 0;
  m_fForcedAspectRatio = 0;

  const int sizeMB = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUEDATASIZE);

  m_messageQueue.SetMaxDataSize(sizeMB * 1024 * 1024);
  m_messageQueue.SetMaxTimeSize(messageQueueTimeSize);

  m_iDroppedFrames = 0;
  m_fFrameRate = 25;
  m_fStableFrameRate = 0.0;
  m_iFrameRateCount = 0;
  m_bAllowDrop = false;
  m_iFrameRateErr = 0;
  m_iFrameRateLength = 0;
  m_bFpsInvalid = false;

  // Hades: the render manager picks the overlays again for the pictures it holds while the clock
  // stands (OverlaySelection.h): from these overlays, subtitles hidden and not delayed, as here
  m_renderManager.SetOverlayContainer(m_pOverlayContainer);
  m_renderManager.SetSubtitlesShown(m_bRenderSubs);
  m_renderManager.SetSubtitleDelay(m_iSubtitleDelay);
}

CVideoPlayerVideo::~CVideoPlayerVideo()
{
  m_bAbortOutput = true;
  StopThread();
}

double CVideoPlayerVideo::GetOutputDelay()
{
  double time = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET);
  if( m_fFrameRate )
    time = (time * DVD_TIME_BASE) / m_fFrameRate;
  else
    time = 0.0;

  if( m_speed != 0 )
    time = time * DVD_PLAYSPEED_NORMAL / abs(m_speed);

  return time;
}

bool CVideoPlayerVideo::OpenStream(CDVDStreamInfo hint)
{
  if (hint.flags & AV_DISPOSITION_ATTACHED_PIC)
    return false;
  // Hades: a film whose pictures are put back together from its fields (FieldCadence.h) is
  // decoded by FFmpeg on the processor, where its filters have the fields of every frame; a
  // hardware decoder deinterlaces in its own way (the display mode is the film's already)
  if (hint.filmCadence != KODI::FIELDCADENCE::Cadence::UNKNOWN)
    hint.codecOptions |= CODEC_FORCE_SOFTWARE;
  if (!hint.extradata)
  {
    // codecs which require extradata
    // clang-format off
    if (hint.codec == AV_CODEC_ID_NONE ||
        hint.codec == AV_CODEC_ID_MPEG1VIDEO ||
        hint.codec == AV_CODEC_ID_MPEG2VIDEO ||
        (hint.codec == AV_CODEC_ID_H264 && (hint.codec_tag == 0 || hint.codec_tag == MKTAG('a','v','c','1') || hint.codec_tag == MKTAG('a','v','c','2'))) ||
        hint.codec == AV_CODEC_ID_HEVC ||
        hint.codec == AV_CODEC_ID_MPEG4 ||
        hint.codec == AV_CODEC_ID_WMV3 ||
        hint.codec == AV_CODEC_ID_VC1)
    {
      CLog::LogF(LOGERROR, "Codec id {} require extradata.", hint.codec);
      return false;
    }
    // clang-format on
  }

  CLog::Log(LOGINFO, "Creating video codec: {}", avcodec_get_name(hint.codec));

  if (m_messageQueue.IsInited())
  {
    if (m_pVideoCodec && !m_processInfo.IsVideoHwDecoder())
    {
      hint.codecOptions |= CODEC_ALLOW_FALLBACK;
    }

    std::unique_ptr<CDVDVideoCodec> codec = CDVDFactoryCodec::CreateVideoCodec(hint, m_processInfo);
    if (!codec)
    {
      CLog::Log(LOGINFO, "CVideoPlayerVideo::OpenStream - could not open video codec");
    }

    SendMessage(std::make_shared<CDVDMsgVideoCodecChange>(hint, std::move(codec)), 0);
  }
  else
  {
    m_processInfo.ResetVideoCodecInfo();
    hint.codecOptions |= CODEC_ALLOW_FALLBACK;

    std::unique_ptr<CDVDVideoCodec> codec = CDVDFactoryCodec::CreateVideoCodec(hint, m_processInfo);
    if (!codec)
    {
      CLog::Log(LOGERROR, "CVideoPlayerVideo::OpenStream - could not open video codec");
      return false;
    }

    OpenStream(hint, std::move(codec));
    CLog::Log(LOGINFO, "Creating video thread");
    m_messageQueue.Init();
    m_processInfo.SetLevelVQ(0);
    Create();
  }
  return true;
}

void CVideoPlayerVideo::OpenStream(CDVDStreamInfo& hint, std::unique_ptr<CDVDVideoCodec> codec)
{
  CLog::Log(LOGDEBUG, "CVideoPlayerVideo::OpenStream - open stream with codec: {}",
            avcodec_get_name(hint.codec));

  m_processInfo.GetVideoBufferManager().ReleasePools();

  //reported fps is usually not completely correct
  if (hint.fpsrate && hint.fpsscale)
  {
    m_fFrameRate = DVD_TIME_BASE / CDVDCodecUtils::NormalizeFrameduration(
                                       (double)DVD_TIME_BASE * hint.fpsscale / hint.fpsrate);

    m_bFpsInvalid = false;
    m_processInfo.SetVideoFps(static_cast<float>(m_fFrameRate));
  }
  else
  {
    m_fFrameRate = 25;
    m_bFpsInvalid = true;
    m_processInfo.SetVideoFps(0);
  }

  m_ptsTracker.ResetVFRDetection();
  ResetFrameRateCalc();
  m_decodePace.Reset(); // (Hades: that of another video, or of another decoder)
  m_softTelecine = hint.softTelecine;
  // (Hades: a film put back together from its fields, FieldCadence.h: the decoder marks the
  // pictures it put back together, DVP_FLAG_FILM)
  m_filmCadence = hint.filmCadence != KODI::FIELDCADENCE::Cadence::UNKNOWN && hint.fpsrate > 0 &&
                  hint.fpsscale > 0 && hint.codedFpsRate > 0 && hint.codedFpsScale > 0;
  m_filmTimer.Reset();
  // (Hades: the film is at the rate that the stream says: 24000/1001, or 24 in a sequence at 30)
  m_filmTimer.SetDuration(hint.softTelecine && hint.fpsrate > 0 && hint.fpsscale > 0
                              ? static_cast<double>(DVD_TIME_BASE) * hint.fpsscale / hint.fpsrate
                              : KODI::VIDEOPLAYER::CFilmTimer::DURATION);
  if (m_filmCadence)
    m_filmTimer.SetFilmPace(static_cast<double>(DVD_TIME_BASE) * hint.fpsscale / hint.fpsrate,
                            static_cast<double>(DVD_TIME_BASE) * hint.codedFpsScale /
                                hint.codedFpsRate);

  m_iDroppedRequest = 0;
  m_iLateFrames = 0;

  // Do not match a profile on the fallback 25 fps.
  m_profileRateFallback = false;
  if( m_fFrameRate > 120 || m_fFrameRate < 5 )
  {
    CLog::Log(LOGERROR,
              "CVideoPlayerVideo::OpenStream - Invalid framerate {}, using forced 25fps and just "
              "trust timestamps",
              (int)m_fFrameRate);
    m_fFrameRate = 25;
    m_profileRateFallback = true;
  }

  // use aspect in stream if available
  if (hint.forced_aspect)
    m_fForcedAspectRatio = static_cast<float>(hint.aspect);
  else
    m_fForcedAspectRatio = 0.0f;
  m_fullFrameEyeSaid = false;
  m_cropSaid = false;

  if (m_pVideoCodec && m_pVideoCodec->Reconfigure(hint))
  {
    // reuse old decoder
    codec = std::move(m_pVideoCodec);
  }

  m_pVideoCodec.reset();

  if (!codec)
  {
    CLog::Log(LOGINFO, "Creating video codec: {}", avcodec_get_name(hint.codec));
    hint.codecOptions |= CODEC_ALLOW_FALLBACK;
    codec = CDVDFactoryCodec::CreateVideoCodec(hint, m_processInfo);
    if (!codec)
    {
      CLog::Log(LOGERROR, "CVideoPlayerVideo::OpenStream - could not open video codec");
      m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
      StopThread();
    }
  }

  m_pVideoCodec = std::move(codec);
  m_hints = hint;
  m_stalled = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0;
  m_rewindStalled = false;
  m_packets.clear();
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  ResetSeekDrop();
  m_pairPace = {}; // (Hades)
  m_renderManager.ShowVideo(false);
}

void CVideoPlayerVideo::ResetSeekDrop()
{
  m_awaitingFirstKeptPacket = true;
  m_seekDropping = false;
  m_seekDropBeforePts = DVD_NOPTS_VALUE;
  m_seekDroppedPictures = 0;
}

void CVideoPlayerVideo::CloseStream(bool bWaitForBuffers)
{
  // wait until buffers are empty
  if (bWaitForBuffers && m_speed > 0)
  {
    SendMessage(std::make_shared<CDVDMsg>(CDVDMsg::VIDEO_DRAIN), 0);
    m_messageQueue.WaitUntilEmpty();

    // Hades: and for the drain, which the wait for the queue does not cover: the thread answers
    // that wait while a drain that kept a picture for the renderer still goes on in its loop
    // (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
    if (m_drainProgress.Outstanding())
    {
      namespace DP = KODI::VIDEOPLAYER::DRAIN_PROGRESS;
      const auto start = std::chrono::steady_clock::now();
      const bool over = DP::WaitWhilePending(
          m_drainProgress, [] { return std::chrono::steady_clock::now(); },
          [](std::chrono::milliseconds step) { std::this_thread::sleep_for(step); },
          [this] { return m_bStop || !m_renderManager.IsConfigured(); });
      const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start);
      if (over)
        CLog::Log(LOGINFO,
                  "CVideoPlayerVideo - the last pictures of the decoder went out {} ms after "
                  "its queue was empty",
                  waited.count());
      else
        CLog::Log(LOGWARNING,
                  "CVideoPlayerVideo - the drain of the decoder handed no picture to the "
                  "renderer for {} ms: its last pictures are let go ({} ms after its queue was "
                  "empty)",
                  DP::MAX_STALL.count(), waited.count());
    }
  }

  m_messageQueue.Abort();

  // wait for decode_video thread to end
  CLog::Log(LOGINFO, "waiting for video thread to exit");

  m_bAbortOutput = true;
  StopThread();

  m_messageQueue.End();

  CLog::Log(LOGINFO, "deleting video codec");
  m_pVideoCodec.reset();

  if (m_picture.videoBuffer)
  {
    m_picture.videoBuffer->Release();
    m_picture.videoBuffer = nullptr;
  }
}

bool CVideoPlayerVideo::AcceptsData() const
{
  bool full = m_messageQueue.IsFull();
  return !full;
}

bool CVideoPlayerVideo::HasData() const
{
  // Hades: and a drain that is not over: the decoder still has pictures for the renderer
  // (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
  return m_messageQueue.GetDataSize() > 0 ||
         m_drainProgress.Pending(std::chrono::steady_clock::now());
}

bool CVideoPlayerVideo::IsInited() const
{
  return m_messageQueue.IsInited();
}

inline void CVideoPlayerVideo::SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority)
{
  // Hades: a drain is outstanding from when it is asked for (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
  if (pMsg->IsType(CDVDMsg::VIDEO_DRAIN))
    m_drainProgress.Asked(std::chrono::steady_clock::now());
  m_messageQueue.Put(pMsg, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
}

inline void CVideoPlayerVideo::SendMessageBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  m_messageQueue.PutBack(pMsg, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
}

inline void CVideoPlayerVideo::FlushMessages()
{
  m_messageQueue.Flush();
  // Hades: and a drain asked for at the end of the input (VIDEO_DRAIN): it is for the end of what the
  // flush throws away. Left in the queue, it drained the decoder at the start of what came after it
  // (a seek back from the end of a file), and the decoder started again at the next packet.
  m_messageQueue.Flush(CDVDMsg::VIDEO_DRAIN);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
}

inline MsgQueueReturnCode CVideoPlayerVideo::GetMessage(std::shared_ptr<CDVDMsg>& pMsg,
                                                        std::chrono::milliseconds timeout,
                                                        int& priority)
{
  MsgQueueReturnCode ret = m_messageQueue.Get(pMsg, timeout, priority);
  m_processInfo.SetLevelVQ(m_messageQueue.GetLevel());
  return ret;
}

void CVideoPlayerVideo::Process()
{
  CLog::Log(LOGINFO, "running thread: video_thread");

  double pts = 0;
  double frametime = (double)DVD_TIME_BASE / m_fFrameRate;

  bool bRequestDrop = false;
  int iDropDirective;
  bool onlyPrioMsgs = false;

  m_videoStats.Start();
  m_droppingStats.Reset();
  m_iDroppedFrames = 0;
  CServiceBroker::GetDataCacheCore().SetVideoDropSkip(0, 0);
  m_rewindStalled = false;
  m_outputSate = OUTPUT_NORMAL;

  while (!m_bStop)
  {
    const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double, std::micro>(m_stalled ? frametime : frametime * 10));
    // Hades: a picture kept for the renderer goes out before another packet is taken, whatever messages
    // come meanwhile (PendingPicture.h); otherwise as before
    auto take = KODI::VIDEOPLAYER::PENDING_PICTURE::NextMessage(
        m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC, m_paused, onlyPrioMsgs,
        m_outputSate == OUTPUT_AGAIN && m_picture.videoBuffer, timeout);

    std::shared_ptr<CDVDMsg> pMsg;
    MsgQueueReturnCode ret = GetMessage(pMsg, take.timeout, take.priority);

    onlyPrioMsgs = false;

    if (MSGQ_IS_ERROR(ret))
    {
      if (!m_messageQueue.ReceivedAbortRequest())
        CLog::Log(LOGERROR, "MSGQ_IS_ERROR returned true ({})", ret);

      break;
    }
    else if (ret == MSGQ_TIMEOUT)
    {
      // Hades: the first picture is out and the player is about to start the clock (WAITSYNC): only
      // its message is waited for. Asking the decoder for the next picture here, or waiting up to
      // 500 ms for a buffer of the renderer to put it in (OutputPicture()), held the thread when the
      // clock's message came, and the video began behind the clock that it had just set (measured
      // with a source that sends slowly, kodi.log "in step with the clock"). What the decoder has
      // is taken once the clock runs. (Idea of CroqueMr's build, 38a3cfd0a3.)
      if (m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        continue;

      if (m_outputSate == OUTPUT_AGAIN &&
          m_picture.videoBuffer)
      {
        m_outputSate = OutputPicture(&m_picture);
        if (m_outputSate == OUTPUT_AGAIN)
        {
          onlyPrioMsgs = true;
          continue;
        }
        m_drainProgress.Moved(std::chrono::steady_clock::now()); // (Hades: DRAIN_PROGRESS)
      }
      // don't ask for a new frame if we can't deliver it to renderer
      else if ((m_speed != DVD_PLAYSPEED_PAUSE ||
                m_processInfo.IsFrameAdvance() ||
                m_syncState != IDVDStreamPlayer::SYNC_INSYNC) && !m_paused)
      {
        if (ProcessDecoderOutput(frametime, pts))
        {
          onlyPrioMsgs = true;
          continue;
        }
        // Hades: a drain that kept a picture for the renderer went on here: it is over once the
        // decoder has no picture left (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
        if (m_drainRunning)
          DrainOver();
      }

      // if we only wanted priority messages, this isn't a stall
      if (take.priority)
        continue;

      // Hades: a stream of stills (CDVDStreamInfo::hadesStills): its next picture is in the decoder or the
      // renderer, waiting for its time an hour away, or there is none until the end, which the player
      // handles. No picture is late and none is to be squeezed out or shown again at the stream's rate: the
      // stream is not stalled, and the player must not cache (with its clock stopped) for it.
      if (m_hints.hadesStills)
        continue;

      //Okey, start rendering at stream fps now instead, we are likely in a stillframe
      if (!m_stalled)
      {
        // squeeze pictures out (Hades: a picture that waits for the renderer is kept, and this
        // loop offers it again before it squeezes the rest: KODI::VIDEOPLAYER::DECODER_DRAIN)
        if (DrainDecoder(frametime, pts) == KODI::VIDEOPLAYER::DECODER_DRAIN::Result::WAITING)
        {
          onlyPrioMsgs = true;
          continue;
        }

        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - Stillframe detected, switching to forced {:f} fps",
                  m_fFrameRate);
        m_stalled = true;
        pts += frametime * 4;
      }

      // Waiting timed out, output last picture
      if (m_picture.videoBuffer)
      {
        m_picture.pts = pts;
        m_outputSate = OutputPicture(&m_picture);
        pts += frametime;
      }

      continue;
    }

    if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg)->Wait(100ms, SYNCSOURCE_VIDEO))
      {
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_SYNCHRONIZE");
      }
      else
        SendMessage(pMsg, 1); /* push back as prio message, to process other prio messages */
      m_droppingStats.Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESYNC))
    {
      pts = std::static_pointer_cast<CDVDMsgDouble>(pMsg)->m_value;

      // Hades: how long the video waited for the clock after its first picture (one line per
      // start and seek: a long wait is the player filling its buffers from a slow source)
      if (m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
        CLog::Log(LOGINFO,
                  "CVideoPlayerVideo - in step with the clock {} ms after its first picture was "
                  "ready (the decoder was left alone meanwhile)",
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - m_waitSyncSince)
                      .count());

      m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_droppingStats.Reset();
      m_rewindStalled = false;
      m_renderManager.ShowVideo(true);

      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_RESYNC({:f})", pts);
    }
    else if (pMsg->IsType(CDVDMsg::VIDEO_SET_ASPECT))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::VIDEO_SET_ASPECT");
      m_fForcedAspectRatio = static_cast<float>(*std::static_pointer_cast<CDVDMsgDouble>(pMsg));
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESET))
    {
      if(m_pVideoCodec)
        m_pVideoCodec->Reset();

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }
      m_packets.clear();
      DrainOver(); // (Hades: what the decoder held is let go)
      m_droppingStats.Reset();
      m_syncState = IDVDStreamPlayer::SYNC_STARTING;
      m_renderManager.ShowVideo(false);
      m_rewindStalled = false;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH)) // private message sent by (CVideoPlayerVideo::Flush())
    {
      bool sync = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      if(m_pVideoCodec)
        m_pVideoCodec->Reset();

      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }
      m_packets.clear();
      pts = 0;
      m_rewindStalled = false;
      ResetSeekDrop();
      m_pairPace.Flushed(SteadySeconds()); // (Hades)

      m_ptsTracker.Flush();
      m_filmTimer.Reset();
      //we need to recalculate the framerate
      //! @todo this needs to be set on a streamchange instead
      ResetFrameRateCalc();
      m_droppingStats.Reset();

      m_stalled = true;
      if (sync)
      {
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        m_renderManager.ShowVideo(false);
      }

      m_renderManager.DiscardBuffer();
      FlushMessages();
      DrainOver(); // (Hades: a drain asked for is let go with the messages)
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      m_speed = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;
      m_drainProgress.Moved(std::chrono::steady_clock::now()); // (Hades)
      if (m_pVideoCodec)
        m_pVideoCodec->SetSpeed(m_speed);

      m_droppingStats.Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_STREAMCHANGE))
    {
      auto msg = std::static_pointer_cast<CDVDMsgVideoCodecChange>(pMsg);

      // Hades: the decoder that is replaced is drained; a picture that still waits for the
      // renderer is let go with what the decoder still holds (KODI::VIDEOPLAYER::DECODER_DRAIN)
      if (DrainDecoder(frametime, pts) == KODI::VIDEOPLAYER::DECODER_DRAIN::Result::WAITING)
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - the stream changes while a picture waits for the "
                            "renderer: it and the pictures the decoder still holds are let go");

      DrainOver(); // (Hades)
      OpenStream(msg->m_hints, std::move(msg->m_codec));
      msg->m_codec = NULL;
      if (m_picture.videoBuffer)
      {
        m_picture.videoBuffer->Release();
        m_picture.videoBuffer = nullptr;
      }
    }
    else if (pMsg->IsType(CDVDMsg::VIDEO_DRAIN))
    {
      // Hades: a picture that waits for the renderer is kept: this loop offers it again, answering
      // messages meanwhile, and drains the rest after it, the decoder keeping its drain control
      // until the next packet (KODI::VIDEOPLAYER::DECODER_DRAIN). (Hades: and the drain is
      // outstanding until then, KODI::VIDEOPLAYER::DRAIN_PROGRESS)
      m_drainRunning = true;
      m_drainProgress.Moved(std::chrono::steady_clock::now());
      if (DrainDecoder(frametime, pts) == KODI::VIDEOPLAYER::DECODER_DRAIN::Result::WAITING)
        onlyPrioMsgs = true;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_PAUSE))
    {
      m_paused = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      m_drainProgress.Moved(std::chrono::steady_clock::now()); // (Hades)
      CLog::Log(LOGDEBUG, "CVideoPlayerVideo - CDVDMsg::GENERAL_PAUSE: {}", m_paused);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
    {
      SStateMsg msg;
      msg.player = VideoPlayer_VIDEO;
      msg.syncState = m_syncState;
      m_messageParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* pPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacket();
      bool bPacketDrop = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacketDrop();

      // Hades: the decoder takes packets again: a drain under way is over, its pictures come with
      // the next ones (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
      if (m_drainRunning)
        DrainOver();

      // After a flush, VideoPlayer drops the packets before the target of an accurate seek.
      // Decoders apply the drop flag to the pictures they output rather than to the packets
      // they were decoded from, so a decoder with latency still outputs some of them.
      if (m_awaitingFirstKeptPacket)
      {
        if (bPacketDrop)
        {
          m_seekDropping = true;
        }
        else
        {
          m_awaitingFirstKeptPacket = false;
          if (m_seekDropping)
          {
            m_seekDropping = false;
            m_seekDropBeforePts = pPacket->dts != DVD_NOPTS_VALUE ? pPacket->dts : pPacket->pts;
          }
        }
      }

      if (m_stalled)
      {
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - Stillframe left, switching to normal playback");
        m_stalled = false;
      }

      bRequestDrop = false;
      iDropDirective = CalcDropRequirement(pts);

      // Framerate calibration exists to avoid dropping frames during normal playback before we're
      // confident what the real framerate is. That doesn't apply during trick-play and
      // DROP_VERYlATE must not be silently disabled.
      if ((iDropDirective & DROP_VERYLATE) && (m_bAllowDrop || m_speed > DVD_PLAYSPEED_NORMAL) &&
          !bPacketDrop)
      {
        bRequestDrop = true;
      }
      if (iDropDirective & DROP_DROPPED)
      {
        m_iDroppedFrames++;
        m_ptsTracker.Flush();
      }
      if (m_messageQueue.GetDataSize() == 0 ||  m_speed < 0)
      {
        bRequestDrop = false;
        m_iDroppedRequest = 0;
        m_iLateFrames = 0;
      }

      int codecControl = 0;
      if (iDropDirective & DROP_BUFFER_LEVEL)
        codecControl |= DVD_CODEC_CTRL_HURRY;
      if (m_speed > DVD_PLAYSPEED_NORMAL)
        codecControl |= DVD_CODEC_CTRL_NO_POSTPROC;
      if (bPacketDrop)
        codecControl |= DVD_CODEC_CTRL_DROP;
      if (bRequestDrop)
        codecControl |= DVD_CODEC_CTRL_DROP_ANY;
      if (!m_renderManager.Supports(RENDERFEATURE_ROTATION))
        codecControl |= DVD_CODEC_CTRL_ROTATE;
      m_pVideoCodec->SetCodecControl(codecControl);

      if (m_pVideoCodec->AddData(*pPacket))
      {
        // buffer packets so we can recover should decoder flush for some reason
        if (m_pVideoCodec->GetConvergeCount() > 0)
        {
          m_packets.emplace_back(pMsg, 0);
          if (m_packets.size() > m_pVideoCodec->GetConvergeCount() ||
              m_packets.size() * frametime > DVD_SEC_TO_TIME(10))
            m_packets.pop_front();
        }
        // Hades: a decoder that has nothing kept for it any more (CDVDVideoCodecDRMPRIME, once it
        // has taken a picture format) leaves nothing to keep
        else if (!m_packets.empty())
          m_packets.clear();

        // Hades: after a pause, a seek or a wait for data, the bitrate "now" starts its window again
        // (LiveBitrateGap.h)
        if (m_liveBitrateGap.Restart(std::chrono::steady_clock::now(), frametime / DVD_TIME_BASE))
          m_videoStats.Start();
        m_videoStats.AddSampleBytes(pPacket->iSize);
        UpdatePlayerInfo();

        if (ProcessDecoderOutput(frametime, pts))
        {
          onlyPrioMsgs = true;
        }
      }
      else
      {
        SendMessageBack(pMsg);
        onlyPrioMsgs = true;

        // the timeout branch does not take decoder output while paused, without this the
        // packet would be retried every 1 ms
        if (m_speed == DVD_PLAYSPEED_PAUSE && !m_processInfo.IsFrameAdvance() &&
            m_syncState == IDVDStreamPlayer::SYNC_INSYNC &&
            !(m_outputSate == OUTPUT_AGAIN && m_picture.videoBuffer))
          ProcessDecoderOutput(frametime, pts);
      }
    }
  }
}

// Hades: the decoder cannot decode the stream (CDVDVideoCodecDRMPRIME, offered no picture format
// that it takes): the packets kept for it go again, ahead of the one it left (put back), to a
// decoder that is not one of the platform's. Once: only those hand a stream back.
void CVideoPlayerVideo::HandBack()
{
  CLog::Log(LOGINFO,
            "CVideoPlayerVideo - the video decoder {} cannot decode this stream: it goes, with "
            "the {} packet(s) kept for it, to a decoder that is not the platform's",
            m_pVideoCodec->GetName(), m_packets.size());
  while (!m_packets.empty())
  {
    auto msg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(m_packets.front().message);
    m_packets.pop_front();
    SendMessage(msg, 10);
  }

  CDVDStreamInfo hint(m_hints);
  hint.codecOptions |= CODEC_HANDED_BACK;
  m_pVideoCodec.reset();
  OpenStream(hint, nullptr);
  if (m_picture.videoBuffer)
  {
    m_picture.videoBuffer->Release();
    m_picture.videoBuffer = nullptr;
  }
}

void CVideoPlayerVideo::UpdatePlayerInfo()
{
  m_processInfo.SetVideoLiveBitRate(GetVideoBitrate());
  m_processInfo.SetVideoQueueLevel(std::min(99, m_messageQueue.GetLevel()));
  m_processInfo.SetVideoQueueDataLevel(std::min(99, m_messageQueue.GetLevel(true)));
  // (Hades: and the pictures dropped and skipped, for the player information)
  CServiceBroker::GetDataCacheCore().SetVideoDropSkip(m_iDroppedFrames,
                                                      m_renderManager.GetSkippedFrames());
}

// Hades: drains the decoder for its last pictures, keeping one that waits for the renderer
// (KODI::VIDEOPLAYER::DECODER_DRAIN)
KODI::VIDEOPLAYER::DECODER_DRAIN::Result CVideoPlayerVideo::DrainDecoder(double& frametime,
                                                                         double& pts)
{
  const auto takeNext = [&]
  {
    if (m_bStop || !m_pVideoCodec)
      return false;
    m_pVideoCodec->SetCodecControl(DVD_CODEC_CTRL_DRAIN);
    return ProcessDecoderOutput(frametime, pts);
  };
  const auto waiting = [this]
  { return m_outputSate == OUTPUT_AGAIN && m_picture.videoBuffer != nullptr; };
  const auto offerAgain = [this]
  {
    m_outputSate = OutputPicture(&m_picture);
    if (m_outputSate != OUTPUT_AGAIN)
      m_drainProgress.Moved(std::chrono::steady_clock::now());
  };
  const auto mayWait = [this]
  { return !m_bStop && !m_bAbortOutput && !m_paused && m_speed != DVD_PLAYSPEED_PAUSE; };
  const auto result =
      KODI::VIDEOPLAYER::DECODER_DRAIN::Drain(takeNext, waiting, offerAgain, mayWait);
  // (Hades: the decoder has no picture left and none is kept: a drain asked for is over,
  // KODI::VIDEOPLAYER::DRAIN_PROGRESS)
  if (result == KODI::VIDEOPLAYER::DECODER_DRAIN::Result::EMPTY && m_drainRunning)
    DrainOver();
  return result;
}

// Hades: a drain is over: the decoder has no picture left and none is kept, or they were let go
// (KODI::VIDEOPLAYER::DRAIN_PROGRESS)
void CVideoPlayerVideo::DrainOver()
{
  m_drainRunning = false;
  m_drainProgress.Over();
}

bool CVideoPlayerVideo::ProcessDecoderOutput(double &frametime, double &pts)
{
  CDVDVideoCodec::VCReturn decoderState = m_pVideoCodec->GetPicture(&m_picture);

  if (decoderState == CDVDVideoCodec::VC_BUFFER)
  {
    return false;
  }

  // if decoder was flushed, we need to seek back again to resume rendering
  if (decoderState == CDVDVideoCodec::VC_FLUSHED)
  {
    CLog::Log(LOGDEBUG, "CVideoPlayerVideo - video decoder was flushed");
    while (!m_packets.empty())
    {
      auto msg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(m_packets.front().message);
      m_packets.pop_front();

      SendMessage(msg, 10);
    }

    m_pVideoCodec->Reset();
    m_packets.clear();
    //picture.iFlags &= ~DVP_FLAG_ALLOCATED;
    m_renderManager.DiscardBuffer();
    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_REOPEN)
  {
    while (!m_packets.empty())
    {
      auto msg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(m_packets.front().message);
      m_packets.pop_front();
      SendMessage(msg, 10);
    }

    m_pVideoCodec->Reopen();
    m_packets.clear();
    m_renderManager.DiscardBuffer();
    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_HANDBACK)
  {
    HandBack();
    return false;
  }

  // if decoder had an error, tell it to reset to avoid more problems
  if (decoderState == CDVDVideoCodec::VC_ERROR)
  {
    CLog::Log(LOGDEBUG, "CVideoPlayerVideo - video decoder returned error");
    return false;
  }

  if (decoderState == CDVDVideoCodec::VC_EOF)
  {
    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING)
    {
      SStartMsg msg;
      msg.player = VideoPlayer_VIDEO;
      msg.cachetime = DVD_MSEC_TO_TIME(50);
      msg.cachetotal = DVD_MSEC_TO_TIME(100);
      msg.timestamp = DVD_NOPTS_VALUE;
      msg.timestampPending = true;
      m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
    }
    return false;
  }

  // check for a new picture
  if (decoderState == CDVDVideoCodec::VC_PICTURE)
  {
    bool hasTimestamp = true;
    m_decodePace.Picture(std::chrono::steady_clock::now()); // (Hades)

    // Hades: a stream whose demuxer gave no frame rate takes the one it declares as soon as the
    // timestamps of its pictures confirm it (each with its own timestamp, not one made up below)
    if (m_bFpsInvalid)
      TakeDeclaredFrameRate(m_picture.pts);

    m_picture.iDuration = frametime;

    // validate picture timing,
    // if both dts/pts invalid, use pts calculated from picture.iDuration
    // if pts invalid use dts, else use picture.pts as passed
    if (m_picture.dts == DVD_NOPTS_VALUE && m_picture.pts == DVD_NOPTS_VALUE)
    {
      m_picture.pts = pts;
      hasTimestamp = false;
    }
    else if (m_picture.pts == DVD_NOPTS_VALUE)
      m_picture.pts = m_picture.dts;

    // use forced aspect if any
    if (m_fForcedAspectRatio != 0.0f)
    {
      m_picture.iDisplayWidth = (int) (m_picture.iDisplayHeight * m_fForcedAspectRatio);
      if (m_picture.iDisplayWidth > m_picture.iWidth)
      {
        m_picture.iDisplayWidth =  m_picture.iWidth;
        m_picture.iDisplayHeight = (int) (m_picture.iDisplayWidth / m_fForcedAspectRatio);
      }
    }

    // set stereo mode if not set by decoder
    if (m_picture.stereoMode.empty())
    {
      std::string stereoMode;
      switch (static_cast<RenderStereoMode>(m_processInfo.GetVideoSettings().m_StereoMode))
      {
        case RenderStereoMode::SPLIT_VERTICAL:
          stereoMode = "left_right";
          break;
        case RenderStereoMode::SPLIT_HORIZONTAL:
          stereoMode = "top_bottom";
          break;
        default:
          stereoMode = m_hints.stereo_mode;
          break;
      }
      if (!stereoMode.empty() && stereoMode != "mono")
      {
        m_picture.stereoMode = stereoMode;
      }
    }

    // Hades: the eyes of the film the other way round, whoever gave its layout (STEREO_EYE::Inverted())
    if (m_processInfo.GetVideoSettings().m_StereoInvert &&
        !KODI::STEREO_EYE::EyeOfItsMetadata(
            m_hints.stereo_mode, m_picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION,
            CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode() ==
                RenderStereoMode::MONO))
      m_picture.stereoMode = KODI::STEREO_EYE::Inverted(m_picture.stereoMode);

    // Hades: one eye of a full frame of side by side or top and bottom given the size of the whole
    // frame (StereoEyeSize.h)
    if (KODI::STEREO_EYE::FullFrameEye(m_picture.stereoMode, m_picture.iDisplayWidth,
                                       m_picture.iDisplayHeight) &&
        !m_fullFrameEyeSaid)
    {
      m_fullFrameEyeSaid = true;
      CLog::Log(LOGINFO,
                "CVideoPlayerVideo: a full frame of {} given the size of the whole frame: each eye "
                "shown at {}x{}",
                m_picture.stereoMode, m_picture.iDisplayWidth, m_picture.iDisplayHeight);
    }

    // Hades: the part of the picture that the file says is shown (ContainerCrop.h), in 2D: the
    // display size is that of the part (at the forced aspect ratio, which the demuxer gave for
    // the part), and the renderer draws the part
    m_picture.crop = {};
    if (m_hints.crop.Any())
    {
      const int width{static_cast<int>(m_picture.iWidth)};
      const int height{static_cast<int>(m_picture.iHeight)};
      // (a picture of another size than the stream said: the crop is of the stream's pictures)
      const bool sameSize{width == m_hints.width && height == m_hints.height};
      const KODI::CONTAINER_CROP::Crop crop{
          sameSize ? KODI::CONTAINER_CROP::For(m_hints.crop, width, height)
                   : KODI::CONTAINER_CROP::Crop{}};
      const bool stereo{KODI::UTILS::STEREO3D::IsStereo(m_picture.stereoMode)};
      if (crop.Any() && !stereo)
      {
        const KODI::CONTAINER_CROP::Size size{
            m_fForcedAspectRatio != 0.0f
                ? KODI::CONTAINER_CROP::ShownSizeAt(crop, width, height, m_fForcedAspectRatio)
                : KODI::CONTAINER_CROP::ShownDisplaySize(
                      crop, width, height, static_cast<int>(m_picture.iDisplayWidth),
                      static_cast<int>(m_picture.iDisplayHeight))};
        m_picture.iDisplayWidth = static_cast<unsigned int>(size.width);
        m_picture.iDisplayHeight = static_cast<unsigned int>(size.height);
        m_picture.crop = crop;
      }
      if (!m_cropSaid)
      {
        m_cropSaid = true;
        if (m_picture.crop.Any())
          CLog::Log(LOGINFO,
                    "CVideoPlayerVideo: the part of the picture that the file says is shown: "
                    "{}x{} of {}x{}, displayed at {}x{}",
                    KODI::CONTAINER_CROP::ShownWidth(crop, width),
                    KODI::CONTAINER_CROP::ShownHeight(crop, height), width, height,
                    m_picture.iDisplayWidth, m_picture.iDisplayHeight);
        else
          CLog::Log(LOGINFO,
                    "CVideoPlayerVideo: the part of the picture that the file says is shown is "
                    "not taken, the picture is shown whole: {}",
                    stereo ? "the video is in 3D" : "the picture is not of the size of the stream");
      }
    }

    // The aspect ratio of the player's information (VideoPlayer.VideoAspect,
    // Player.Process(videodar)) is that of the part shown: the decoder gives it of the whole
    // picture, and again only when it changes. The size there stays the decoded picture's.
    if (m_picture.crop.Any() && m_picture.iDisplayHeight > 0)
    {
      const float aspect{static_cast<float>(m_picture.iDisplayWidth) /
                         static_cast<float>(m_picture.iDisplayHeight)};
      if (m_processInfo.GetVideoDAR() != aspect)
        m_processInfo.SetVideoDAR(aspect);
      m_cropAspectSet = true;
    }
    else if (m_cropAspectSet && m_picture.iDisplayHeight > 0)
    {
      // shown whole again: the aspect ratio of the whole picture
      m_cropAspectSet = false;
      m_processInfo.SetVideoDAR(static_cast<float>(m_picture.iDisplayWidth) /
                                static_cast<float>(m_picture.iDisplayHeight));
    }

    // if frame has a pts (usually originating from demux packet), use that
    if (m_picture.pts != DVD_NOPTS_VALUE)
    {
      pts = m_picture.pts;
    }

    // Drop the pictures before the first kept packet. Pictures output while packets are still
    // being dropped all stem from dropped packets. A picture without a timestamp must not end
    // this either, as it would report the stream as started without a start time.
    if (m_seekDropping || m_seekDropBeforePts != DVD_NOPTS_VALUE)
    {
      constexpr int MAX_SEEK_DROPPED_PICTURES = 250;
      const bool before = m_seekDropping || !hasTimestamp || m_picture.pts < m_seekDropBeforePts;
      if (before && ++m_seekDroppedPictures <= MAX_SEEK_DROPPED_PICTURES)
      {
        m_picture.iFlags |= DVP_FLAG_DROPPED;
      }
      else
      {
        CLog::Log(LOGDEBUG, "CVideoPlayerVideo - dropped {} pictures before the seek target {:f}",
                  std::min(m_seekDroppedPictures, MAX_SEEK_DROPPED_PICTURES), m_picture.pts);
        m_awaitingFirstKeptPacket = false;
        m_seekDropping = false;
        m_seekDropBeforePts = DVD_NOPTS_VALUE;
      }
    }

    // Hades: ... and those of two views that the graphics do not come to draw, one of every so many
    // at the same distance (KODI::MULTIVIEW::CPairPace)
    if (m_hints.multiview && !(m_picture.iFlags & DVP_FLAG_DROPPED) && !ShowPair())
      m_picture.iFlags |= DVP_FLAG_DROPPED;

    // Hades: the layer of a Dolby Vision profile 7 stream, for the details that are kept of it
    if (!m_picture.strDVELType.empty())
      m_processInfo.NoteVideoDVELType(m_picture.strDVELType);
    // ... and whether its pictures carry HDR10+, and the transfer function of the first one
    if (m_picture.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ||
        m_picture.hdrTypeAlt == StreamHdrType::HDR_TYPE_HDR10PLUS)
      m_processInfo.NoteVideoHdr10Plus();
    m_processInfo.NoteVideoTransfer(static_cast<int>(m_picture.color_transfer));

    // Hades: a picture of a film with soft telecine is shown once, at the pace of the film,
    // whatever its repeated field says (the stream is at 23.976 Hz, see CFilmTimer). A picture of
    // it that is interlaced (credits in video), or at another speed, goes as it was: a picture of
    // the stream as coded. In any stream, the repeated field of a picture lengthens it; it does
    // not move its start (FilmTimer.h, PictureTimeOf())
    // (Hades: in a film put back together from its fields, FieldCadence.h, the pictures that the
    // decoder put back together go at the pace of the film; any other, as coded)
    bool asFilm = false;
    const bool atFilmPace =
        m_speed == DVD_PLAYSPEED_NORMAL && (m_filmCadence ? (m_picture.iFlags & DVP_FLAG_FILM) != 0
                                                          : !(m_picture.iFlags & DVP_FLAG_INTERLACED));
    const auto timing = KODI::VIDEOPLAYER::PictureTimeOf(
        m_filmTimer, m_softTelecine || m_filmCadence, atFilmPace, pts, hasTimestamp,
        m_picture.iDuration, m_picture.iRepeatPicture, asFilm);
    m_picture.pts = timing.pts;
    m_picture.iDuration = timing.duration;
    if (asFilm)
      pts = m_picture.pts;
    // guess next frame pts. iDuration is always valid
    if (m_speed != 0)
      pts += m_picture.iDuration * m_speed / abs(m_speed);

    m_outputSate = OutputPicture(&m_picture);
    if (m_outputSate != OUTPUT_AGAIN)
      m_drainProgress.Moved(std::chrono::steady_clock::now()); // (Hades: DRAIN_PROGRESS)

    if (m_outputSate == OUTPUT_AGAIN)
    {
      return true;
    }
    else if (m_outputSate == OUTPUT_ABORT)
    {
      return false;
    }
    else if ((m_outputSate == OUTPUT_DROPPED) && !(m_picture.iFlags & DVP_FLAG_DROPPED))
    {
      m_iDroppedFrames++;
      m_ptsTracker.Flush();
    }

    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING &&
        m_outputSate != OUTPUT_DROPPED &&
        !(m_picture.iFlags & DVP_FLAG_DROPPED))
    {
      m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
      m_waitSyncSince = std::chrono::steady_clock::now(); // (Hades)
      SStartMsg msg;
      msg.player = VideoPlayer_VIDEO;
      msg.cachetime = DVD_MSEC_TO_TIME(50); //! @todo implement
      msg.cachetotal = DVD_MSEC_TO_TIME(100); //! @todo implement
      msg.timestamp = hasTimestamp ? (pts + m_renderManager.GetDelay() * 1000) : DVD_NOPTS_VALUE;
      m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
    }

    frametime = (double)DVD_TIME_BASE / m_fFrameRate;
  }

  return true;
}

bool CVideoPlayerVideo::ShowPair()
{
  if (m_speed != DVD_PLAYSPEED_NORMAL || m_syncState != IDVDStreamPlayer::SYNC_INSYNC ||
      m_picture.pts == DVD_NOPTS_VALUE ||
      m_picture.stereoMode == KODI::MULTIVIEW::BASE_ONLY_STEREO_MODE)
    return true;
  int late;
  int queued;
  int discard;
  double renderPts;
  m_renderManager.GetStats(late, renderPts, queued, discard);
  const int before = m_pairPace.Every();
  const bool show = m_pairPace.Show(SteadySeconds(), m_picture.pts / DVD_TIME_BASE, m_fFrameRate,
                                    m_renderManager.GetSkippedFrames(), queued);
  const int every = m_pairPace.Every();
  if (every != before)
    CServiceBroker::GetDataCacheCore().SetVideoViewsPace(every);
  if (every > before)
    CLog::Log(LOGWARNING,
              "CVideoPlayerVideo - 3D: {:.1f} of {:.1f} pictures of two views a second are drawn, "
              "and the others skipped: from now on one of every {} is shown, at even distances, and "
              "the others are let go, both views of them, before they are copied to the graphics card",
              m_pairPace.Drawn(), m_fFrameRate, every);
  else if (every < before)
    CLog::Log(LOGINFO, "CVideoPlayerVideo - 3D: all the pictures are shown again, to see whether "
                       "they are drawn in time now");
  return show;
}

void CVideoPlayerVideo::OnExit()
{
  CLog::Log(LOGINFO, "thread end: video_thread");
}

void CVideoPlayerVideo::SetSpeed(int speed)
{
  if(m_messageQueue.IsInited())
    SendMessage(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SETSPEED, speed), 1);
  else
    m_speed = speed;
}

void CVideoPlayerVideo::Flush(bool sync)
{
  /* flush using message as this gets called from VideoPlayer thread */
  /* and any demux packet that has been taken out of queue need to */
  /* be disposed of before we flush */
  SendMessage(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_FLUSH, sync), 1);
  m_bAbortOutput = true;
}

void CVideoPlayerVideo::ProcessOverlays(const VideoPicture* pSource, double pts)
{
  // Hades: whether subtitles are shown and their delay as the render manager has them, with which
  // it picks again for the pictures it holds while the clock stands (OverlaySelection.h)
  const KODI::VIDEOPLAYER::SubtitleChoice choice{m_renderManager.SubtitleChoiceNow()};

  // Hades: a frame takes the overlays whose start is nearer its time than the next frame's, not
  // only those that start at or before it (OverlayFrameMatch.h); the render manager still gets
  // the frame's own time
  const double matchPts{KODI::VIDEOPLAYER::OverlayMatchTime(pts, pSource->iDuration)};

  // remove any overlays that are out of time
  if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
  {
    m_pOverlayContainer->CleanUp(matchPts - choice.delay);
    m_pOverlayContainer->CleanUpPip(matchPts); // (Hades: CDiscPip)
  }

  // Hades: those on screen with the frame, forced or not (OnScreenWith(): a line of a subtitle
  // file at the frame's time on the title), kept with what they were picked with; the frame draws
  // the forced ones and the others where subtitles are shown, as before (Shown())
  std::vector<KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME::Placement> pgsPlacements;
  auto pick = KODI::VIDEOPLAYER::PickOverlays(
      *m_pOverlayContainer, pts, pSource->iDuration, choice,
      CServiceBroker::GetLogging().IsLogLevelLogged(LOGDEBUG) ? &pgsPlacements : nullptr);
  m_renderManager.AddOverlays(std::move(pick));

  for (const auto& p : pgsPlacements)
    CLog::Log(LOGDEBUG,
              "External PGS on Blu-ray: file cue {:.3f} s, previous placement {:.3f} s, "
              "title placement {:.3f} s, change {:+.3f} ms, picture {:.3f} s",
              p.cue / DVD_TIME_BASE, p.previous / DVD_TIME_BASE, p.title / DVD_TIME_BASE,
              (p.title - p.previous) / DVD_MSEC_TO_TIME(1), p.picture / DVD_TIME_BASE);
}

void CVideoPlayerVideo::EnableSubtitle(bool bEnable)
{
  m_bRenderSubs = bEnable;
  // Hades: ... and a picture held for the screen while the clock stands shows it
  // (OverlaySelection.h)
  m_renderManager.SetSubtitlesShown(bEnable);
}

void CVideoPlayerVideo::SetSubtitleDelay(double delay)
{
  m_iSubtitleDelay = delay;
  m_renderManager.SetSubtitleDelay(delay); // (Hades: OverlaySelection.h)
}

namespace
{
// Hades: what a video is, for the picture profiles (settings/HadesProfiles.h): its format, the peak of the
// display it was mastered on and the display it plays on, from its first picture
KODI::SETTINGS::PROFILES::Facts ProfileFactsOf(const VideoPicture& picture, const CDVDStreamInfo& hints)
{
  namespace P = KODI::SETTINGS::PROFILES;
  P::Facts f;
  switch (picture.hdrType)
  {
    case StreamHdrType::HDR_TYPE_DOLBYVISION:
      f.dvProfile = hints.dovi.dv_profile;
      f.kind = f.dvProfile == 5   ? P::Kind::DV5
               : f.dvProfile == 7 ? P::Kind::DV7
               : f.dvProfile == 8 ? P::Kind::DV8
                                  : P::Kind::DV_OTHER;
      break;
    case StreamHdrType::HDR_TYPE_HDR10:
      f.kind = P::Kind::HDR10;
      break;
    case StreamHdrType::HDR_TYPE_HDR10PLUS:
      f.kind = P::Kind::HDR10PLUS;
      break;
    case StreamHdrType::HDR_TYPE_HLG:
      f.kind = P::Kind::HLG;
      break;
    default:
      // (a stream that says none while its pictures are HDR: by their transfer, as the player
      // information names it, PLAYERINFO::SourceHdrType())
      if (picture.color_transfer == AVCOL_TRC_SMPTE2084)
        f.kind = P::Kind::HDR10;
      else if (picture.color_transfer == AVCOL_TRC_ARIB_STD_B67)
        f.kind = P::Kind::HLG;
      break;
  }
  // the peak: of Dolby Vision, the source display of its metadata (source_max_pq, which content mapping
  // v4.0 "Automatic" compares too, as the roundest luminance of its level: P::PeakOfPq()); otherwise, or
  // without them, the mastering display metadata
  if (f.kind == P::Kind::DV5 || f.kind == P::Kind::DV7 || f.kind == P::Kind::DV8 ||
      f.kind == P::Kind::DV_OTHER)
  {
    const size_t size = picture.doviMetadata.Size();
    if (size >= sizeof(AVDOVIMetadata))
    {
      const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(picture.doviMetadata.Data());
      if (size >= sizeof(AVDOVIColorMetadata) &&
          metadata->color_offset <= size - sizeof(AVDOVIColorMetadata))
      {
        const unsigned int pq = av_dovi_get_color(metadata)->source_max_pq;
        if (pq > 0)
        {
          f.peak = P::PeakOfPq(pq);
          f.peakFrom = "rpu";
        }
      }
    }
  }
  if (f.peak <= 0 && picture.hasDisplayMetadata && picture.displayMetadata.has_luminance &&
      picture.displayMetadata.max_luminance.num > 0 && picture.displayMetadata.max_luminance.den > 0)
  {
    f.peak = static_cast<int>(
        std::lround(std::min(av_q2d(picture.displayMetadata.max_luminance), 100000.0)));
    f.peakFrom = "mdcv";
  }
  const KODI::UTILS::DisplayIdentity display = KODI::UTILS::CDrivenDisplay::Get();
  if (display.Known())
    f.display = {false, display.maker, display.product, display.model.substr(0, P::MAX_NAME)};
  return f;
}
} // namespace

CVideoPlayerVideo::EOutputState CVideoPlayerVideo::OutputPicture(const VideoPicture* pPicture)
{
  m_bAbortOutput = false;

  const auto [decodedInterlaced, stereoChanged] = m_processInfo.GetPictureFlags(pPicture->stereoMode);
  double config_framerate = m_bFpsInvalid ? 0.0 : m_fFrameRate;
  // (Hades: not for a film put back together from its fields, FieldCadence.h: its mode was chosen
  // for the film, once for the whole stream, whatever a frame of it says)
  if (decodedInterlaced && !m_filmCadence)
  {
    if (MathUtils::FloatEquals(config_framerate, 25.0, 0.02))
      config_framerate = 50.0;
    else if (MathUtils::FloatEquals(config_framerate, 29.97, 0.02))
      config_framerate = 59.94;
  }

  // Hades: the picture profile of the video (settings/HadesProfilesKodi.h), decided once with its first
  // picture, before its renderer is set up: the window system reads it for every picture of the video
  {
    unsigned int video = 0;
#ifdef HAVE_DVBRIDGE
    video = pPicture->doviVideo ? pPicture->doviVideo : DVBRIDGE::VideoNumber();
#endif
    if (!m_profilesDecided || video != m_profilesVideo)
    {
      m_profilesDecided = true;
      m_profilesVideo = video;
      auto facts = ProfileFactsOf(*pPicture, m_hints);
      // Only the initial configuration is known before the renderer starts. Do not mistake
      // a still or a variable-rate stream for a fixed rate, or a display mode for the video.
      const float rate = m_profileRateFallback || m_hints.hadesStills || m_hints.vfr
                             ? 0.0f
                             : static_cast<float>(config_framerate);
      facts.video = KODI::SETTINGS::PROFILES::FirstPicture(
          pPicture->iWidth, pPicture->iHeight, rate, m_filmCadence,
          decodedInterlaced || m_hints.interlaced || (pPicture->iFlags & DVP_FLAG_INTERLACED),
          m_hints.progressive || m_hints.softTelecine);
      // (whether it is shown in 3D may only be settled later, and can change: CStereoscopicsManager::TellShownIn3D())
      facts.SetViews(KODI::UTILS::STEREO3D::IsStereo(pPicture->stereoMode),
                     CServiceBroker::GetGUI()->GetStereoscopicsManager().StartsIn3D());
      KODI::SETTINGS::PROFILES::DecideFor(video, facts);
    }
  }

  if (stereoChanged)
  {
    m_processInfo.SetVideoStereoMode(pPicture->stereoMode);
    // (Hades: before the GUI is told, which sets the mode of 3D for it)
    const bool twoViews = KODI::UTILS::STEREO3D::IsStereo(pPicture->stereoMode);
    KODI::SETTINGS::PROFILES::SetTwoViews(twoViews);
    // (... and the picture of one eye, of two views that Hades puts side by side too: the player information)
    const KODI::UTILS::STEREO3D::Size eye =
        twoViews ? KODI::UTILS::STEREO3D::ViewSize(
                       KODI::UTILS::STEREO3D::PackingOf(pPicture->stereoMode),
                       static_cast<int>(pPicture->iWidth), static_cast<int>(pPicture->iHeight))
                 : KODI::UTILS::STEREO3D::Size{};
    CServiceBroker::GetDataCacheCore().SetVideoEyeSize(eye.width, eye.height);
    // signal about changes in video parameters
    m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  }

  int sorient = m_processInfo.GetVideoSettings().m_Orientation;
  int orientation = sorient != 0 ? (sorient + m_hints.orientation) % 360
                                 : m_hints.orientation;

  // A picture marked as interlaced, by any decoder, makes the stream not progressive: the render
  // manager keeps that for the rest of the file (Hades: but for a film put back together from its
  // fields, which its stream says is progressive for the whole of it, FieldCadence.h). Hades: with
  // the pictures the decoder keeps for HDR10 measured further ahead (SceneAhead.h)
  if (!m_renderManager.Configure(*pPicture, static_cast<float>(config_framerate), orientation,
                                 m_pVideoCodec->GetAllowedReferences(),
                                 m_hints.progressive &&
                                     (m_filmCadence || (!decodedInterlaced &&
                                                        !(pPicture->iFlags & DVP_FLAG_INTERLACED))),
                                 m_pVideoCodec->GetLookAheadReferences()))
  {
    CLog::Log(LOGERROR, "{} - failed to configure renderer", __FUNCTION__);
    return OUTPUT_ABORT;
  }

  //try to calculate the framerate
  m_ptsTracker.Add(pPicture->pts);
  if (!m_stalled)
    CalcFrameRate();

  // signal to clock what our framerate is, it may want to adjust it's
  // speed to better match with our video renderer's output speed
  m_pClock->UpdateFramerate(m_fFrameRate);

  // calculate the time we need to delay this picture before displaying
  double iPlayingClock, iCurrentClock;

  iPlayingClock = m_pClock->GetClock(iCurrentClock, false); // snapshot current clock

  if (m_speed < 0)
  {
    double renderPts;
    int queued, discard;
    int lateframes;
    double inputPts = m_droppingStats.m_lastPts;
    m_renderManager.GetStats(lateframes, renderPts, queued, discard);
    if (pPicture->pts > renderPts || queued > 0)
    {
      if (inputPts >= renderPts)
      {
        m_rewindStalled = true;
        CThread::Sleep(50ms);
      }
      return OUTPUT_DROPPED;
    }
    else if (pPicture->pts < iPlayingClock)
    {
      return OUTPUT_DROPPED;
    }
  }

  if ((pPicture->iFlags & DVP_FLAG_DROPPED))
  {
    m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
    CLog::Log(LOGDEBUG, "{} - dropped in output", __FUNCTION__);
    return OUTPUT_DROPPED;
  }

  auto timeToDisplay = std::chrono::milliseconds(DVD_TIME_TO_MSEC(pPicture->pts - iPlayingClock));

  // make sure waiting time is not negative
  std::chrono::milliseconds maxWaitTime = std::min(std::max(timeToDisplay + 500ms, 50ms), 500ms);
  // don't wait when going ff
  if (m_speed > DVD_PLAYSPEED_NORMAL)
    maxWaitTime = std::max(timeToDisplay, 0ms);
  int buffer = m_renderManager.WaitForBuffer(m_bAbortOutput, maxWaitTime);
  if (buffer < 0)
  {
    // The render buffer pool can fill up in trick-play FF, with more new pictures decoded than
    // are taken out at the display rate.
    // Drop the picture to let the renderer naturally drain the pool and make room for next iteration.
    // It will receive the most current new picture instead of whatever was decoded first (likely stale)
    if (m_speed > DVD_PLAYSPEED_NORMAL)
    {
      m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
      return OUTPUT_DROPPED;
    }

    // Hades: a wait that was called off (a flush or the stream closing set m_bAbortOutput) is no
    // timeout: only a real one is a warning (idea of CroqueMr's build; seen after every stop in
    // the logs of 1.0 RC3 and 1.0 RC4). What follows is as before.
    // Hades: and the picture is kept and given again (OUTPUT_AGAIN): no picture is lost by the wait.
    // What held the renderer's buffers is said (BufferWait.h): a pause of the clock, a change of the
    // display's mode, a reset of the display, a long pass of the thread that presents; only a wait
    // that none of them explains is a warning (they were all warnings, also those that Hades makes
    // on purpose: 107 of 107 in the reports read)
    if (m_bAbortOutput)
      CLog::Log(LOGDEBUG, "{} - the wait for a buffer was called off", __FUNCTION__);
    else if (m_speed != DVD_PLAYSPEED_PAUSE)
    {
      KODI::VIDEOPLAYER::BufferWaitFacts facts;
      facts.waitedMs = maxWaitTime.count();
      facts.clockPaused = m_pClock->IsPaused();
      m_renderManager.PresenterFacts(facts);
      const auto cause = KODI::VIDEOPLAYER::WhyNoBuffer(facts);
      // (one that lasts is said once, and not twice a second for as long as it does)
      const bool again = cause == KODI::VIDEOPLAYER::BufferWaitCause::LONG_PICTURE &&
                         m_longPictureSaid == pPicture->pts;
      if (cause == KODI::VIDEOPLAYER::BufferWaitCause::LONG_PICTURE)
        m_longPictureSaid = pPicture->pts;
      if (!again)
        CLog::Log(cause == KODI::VIDEOPLAYER::BufferWaitCause::UNEXPLAINED ? LOGWARNING : LOGINFO,
                  "{} - {}", __FUNCTION__, KODI::VIDEOPLAYER::DescribeBufferWait(facts, cause));
    }

    return OUTPUT_AGAIN;
  }

  ProcessOverlays(pPicture, pPicture->pts);

  EINTERLACEMETHOD deintMethod = EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
  deintMethod = m_processInfo.GetVideoSettings().m_InterlaceMethod;
  if (!m_processInfo.Supports(deintMethod))
    deintMethod = m_processInfo.GetDeinterlacingMethodDefault();

  if (!m_renderManager.AddVideoPicture(*pPicture, m_bAbortOutput, deintMethod, (m_syncState == ESyncState::SYNC_STARTING)))
  {
    m_droppingStats.AddOutputDropGain(pPicture->pts, 1);
    return OUTPUT_DROPPED;
  }

  return OUTPUT_NORMAL;
}

std::string CVideoPlayerVideo::GetPlayerInfo()
{
  std::ostringstream s;
  s << "vq:" << std::setw(2) << std::min(99, m_processInfo.GetLevelVQ());
  s << "% " << std::fixed << std::setprecision(3) << m_messageQueue.GetTimeSize();
  s << "s, Mb/s:" << std::fixed << std::setprecision(2)
    << static_cast<double>(GetVideoBitrate()) / (1024.0 * 1024.0);
  s << ", fr:" << std::fixed << std::setprecision(3) << m_fFrameRate;
  s << ", drop:" << m_iDroppedFrames;
  s << ", skip:" << m_renderManager.GetSkippedFrames();

  int pc = m_ptsTracker.GetPatternLength();
  if (pc > 0)
    s << ", pc:" << pc;
  else
    s << ", pc:none";

  return s.str();
}

int CVideoPlayerVideo::GetVideoBitrate()
{
  return (int)m_videoStats.GetBitrate();
}

void CVideoPlayerVideo::TakeDeclaredFrameRate(double pts)
{
  // As CalcFrameRate(): videofpsdetect 0 asks for the rate of the container only. Without this,
  // the renderer is configured with no frame rate, and the rate measured from some 150 pictures
  // changes the refresh rate of the display a few seconds into the video.
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0)
    return;

  const double rate = m_declaredFrameRate.Add(pts, m_pVideoCodec->GetDeclaredFrameRate());
  if (rate == 0.0)
    return;

  m_fFrameRate = DVD_TIME_BASE / CDVDCodecUtils::NormalizeFrameduration(DVD_TIME_BASE / rate);
  m_bFpsInvalid = false;
  m_processInfo.SetVideoFps(static_cast<float>(m_fFrameRate));
  CLog::Log(LOGINFO,
            "CVideoPlayerVideo - no frame rate from the demuxer: {:.3f} fps, which the stream "
            "declares and the timestamps of {} pictures in a row confirm",
            m_fFrameRate, CDeclaredFrameRate::RUN + 1);
}

void CVideoPlayerVideo::ResetFrameRateCalc()
{
  m_declaredFrameRate.Reset();
  m_fStableFrameRate = 0.0;
  m_iFrameRateCount = 0;
  m_iFrameRateLength = 1;
  m_iFrameRateErr = 0;
  m_bAllowDrop = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0;
}

double CVideoPlayerVideo::GetCurrentPts()
{
  double renderPts;
  int sleepTime;
  int queued, discard;

  // get render stats
  m_renderManager.GetStats(sleepTime, renderPts, queued, discard);

  if (renderPts == DVD_NOPTS_VALUE)
    return DVD_NOPTS_VALUE;
  else if (m_stalled)
    return DVD_NOPTS_VALUE;
  else if (m_speed == DVD_PLAYSPEED_NORMAL)
  {
    if (renderPts < 0)
      renderPts = 0;
  }
  return renderPts;
}

#define MAXFRAMERATEDIFF   0.01
#define MAXFRAMESERR    1000

void CVideoPlayerVideo::CalcFrameRate()
{
  if (m_iFrameRateLength >= 128 || CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0)
    return; //don't calculate the fps

  if (!m_ptsTracker.HasFullBuffer())
    return; //we can only calculate the frameduration if m_pullupCorrection has a full buffer

  //see if m_pullupCorrection was able to detect a pattern in the timestamps
  //and is able to calculate the correct frame duration from it
  double frameduration = m_ptsTracker.GetFrameDuration();
  if (m_ptsTracker.VFRDetection())
    frameduration = m_ptsTracker.GetMinFrameDuration();

  if ((frameduration==DVD_NOPTS_VALUE) ||
      ((CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 1) && ((m_ptsTracker.GetPatternLength() > 1) && !m_ptsTracker.VFRDetection())))
  {
    //reset the stored framerates if no good framerate was detected
    m_fStableFrameRate = 0.0;
    m_iFrameRateCount = 0;
    m_iFrameRateErr++;

    if (m_iFrameRateErr == MAXFRAMESERR && m_iFrameRateLength == 1)
    {
      CLog::Log(LOGDEBUG,
                "{} counted {} frames without being able to calculate the framerate, giving up",
                __FUNCTION__, m_iFrameRateErr);
      m_bAllowDrop = true;
      m_iFrameRateLength = 128;
    }
    return;
  }

  double framerate = DVD_TIME_BASE / frameduration;

  //store the current calculated framerate if we don't have any yet
  if (m_iFrameRateCount == 0)
  {
    m_fStableFrameRate = framerate;
    m_iFrameRateCount++;
  }
  //check if the current detected framerate matches with the stored ones
  else if (fabs(m_fStableFrameRate / m_iFrameRateCount - framerate) <= MAXFRAMERATEDIFF)
  {
    m_fStableFrameRate += framerate; //store the calculated framerate
    m_iFrameRateCount++;

    //if we've measured m_iFrameRateLength seconds of framerates,
    if (m_iFrameRateCount >= MathUtils::round_int(framerate) * m_iFrameRateLength)
    {
      //store the calculated framerate if it differs too much from m_fFrameRate
      // (Hades: never in a film with soft telecine, whose rate is the film's for the whole stream:
      // FilmTimer.h, MeasuredRateReplaces())
      if (KODI::VIDEOPLAYER::MeasuredRateReplaces(m_softTelecine || m_filmCadence, m_fFrameRate,
                                                  m_fStableFrameRate / m_iFrameRateCount,
                                                  m_bFpsInvalid, MAXFRAMERATEDIFF))
      {
        CLog::Log(LOGDEBUG, "{} framerate was:{:f} calculated:{:f}", __FUNCTION__, m_fFrameRate,
                  m_fStableFrameRate / m_iFrameRateCount);
        m_fFrameRate = m_fStableFrameRate / m_iFrameRateCount;
        m_bFpsInvalid = false;
        m_processInfo.SetVideoFps(static_cast<float>(m_fFrameRate));
      }

      //reset the stored framerates
      m_fStableFrameRate = 0.0;
      m_iFrameRateCount = 0;
      m_iFrameRateLength *= 2; //double the length we should measure framerates

      //we're allowed to drop frames because we calculated a good framerate
      m_bAllowDrop = true;
    }
  }
  else //the calculated framerate didn't match, reset the stored ones
  {
    m_fStableFrameRate = 0.0;
    m_iFrameRateCount = 0;
  }
}

int CVideoPlayerVideo::CalcDropRequirement(double pts)
{
  int result = 0;
  int lateframes;
  double iDecoderPts, iRenderPts;
  int iSkippedPicture = -1;
  int iDroppedFrames = -1;
  int iBufferLevel;
  int queued, discard;

  m_droppingStats.m_lastPts = pts;

  // get decoder stats
  if (!m_pVideoCodec->GetCodecStats(iDecoderPts, iDroppedFrames, iSkippedPicture))
    iDecoderPts = pts;
  if (iDecoderPts == DVD_NOPTS_VALUE)
    iDecoderPts = pts;

  // get render stats
  m_renderManager.GetStats(lateframes, iRenderPts, queued, discard);
  iBufferLevel = queued + discard;

  if (iBufferLevel < 0)
    result |= DROP_BUFFER_LEVEL;
  else if (iBufferLevel < 2)
  {
    result |= DROP_BUFFER_LEVEL;
    CLog::Log(LOGDEBUG, LOGVIDEO, "CVideoPlayerVideo::CalcDropRequirement - hurry: {}",
              iBufferLevel);
  }

  if (m_bAllowDrop)
  {
    if (iSkippedPicture > 0)
    {
      CDroppingStats::CGain gain;
      gain.frames = iSkippedPicture;
      gain.pts = iDecoderPts;
      m_droppingStats.m_gain.push_back(gain);
      m_droppingStats.m_totalGain += gain.frames;
      result |= DROP_DROPPED;
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CVideoPlayerVideo::CalcDropRequirement - dropped pictures, lateframes: {}, "
                "Bufferlevel: {}, dropped: {}",
                lateframes, iBufferLevel, iSkippedPicture);
    }
    if (iDroppedFrames > 0)
    {
      CDroppingStats::CGain gain;
      gain.frames = iDroppedFrames;
      gain.pts = iDecoderPts;
      m_droppingStats.m_gain.push_back(gain);
      m_droppingStats.m_totalGain += iDroppedFrames;
      result |= DROP_DROPPED;
      CLog::Log(LOGDEBUG, LOGVIDEO,
                "CVideoPlayerVideo::CalcDropRequirement - dropped in decoder, lateframes: {}, "
                "Bufferlevel: {}, dropped: {}",
                lateframes, iBufferLevel, iDroppedFrames);
    }
  }

  // subtract gains
  while (!m_droppingStats.m_gain.empty() &&
         iRenderPts >= m_droppingStats.m_gain.front().pts)
  {
    m_droppingStats.m_totalGain -= m_droppingStats.m_gain.front().frames;
    m_droppingStats.m_gain.pop_front();
  }

  // calculate lateness
  int lateness = lateframes - m_droppingStats.m_totalGain;

  if (lateness > 0 && m_speed)
  {
    result |= DROP_VERYLATE;
  }
  return result;
}

void CDroppingStats::Reset()
{
  m_gain.clear();
  m_totalGain = 0;
}

void CDroppingStats::AddOutputDropGain(double pts, int frames)
{
  CDroppingStats::CGain gain;
  gain.frames = frames;
  gain.pts = pts;
  m_gain.push_back(gain);
  m_totalGain += frames;
}
