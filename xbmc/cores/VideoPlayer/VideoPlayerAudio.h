/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioSinkAE.h"
#include "DVDClock.h"
#include "DVDMessageQueue.h"
#include "DVDStreamInfo.h"
#include "DiscPipFilm.h"
#include "IVideoPlayer.h"
#include "LiveBitrateGap.h"
#include "cores/AudioEngine/Utils/AudioPresentation.h"
#include "cores/AudioEngine/Utils/AudioSettingsLive.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/BitstreamStats.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::AE
{
class CDTSFirstFrame;
}

class CVideoPlayer;
class CDVDAudioCodec;
class CDVDAudioCodec;

class CVideoPlayerAudio : public CThread, public IDVDStreamPlayerAudio
{
public:
  CVideoPlayerAudio(CDVDClock* pClock,
                    CDVDMessageQueue& parent,
                    CProcessInfo& processInfo,
                    double messageQueueTimeSize);
  ~CVideoPlayerAudio() override;

  bool OpenStream(CDVDStreamInfo hints) override;
  void CloseStream(bool bWaitForBuffers) override;
  void CloseStreamForNext(bool bWaitForBuffers) override; // (Hades)

  void SetSpeed(int speed) override;
  void Flush(bool sync) override;

  // waits until all available data has been rendered
  bool AcceptsData() const override;
  bool HasData() const override { return m_messageQueue.GetDataSize() > 0; }
  int  GetLevel() const override { return m_messageQueue.GetLevel(); }
  bool IsInited() const override { return m_messageQueue.IsInited(); }
  void SendMessage(std::shared_ptr<CDVDMsg> pMsg, int priority = 0) override
  {
    m_messageQueue.Put(pMsg, priority);
  }
  void FlushMessages() override { m_messageQueue.Flush(); }
  void SetDiscPip(const std::shared_ptr<CDiscPipSound>& sound) override;

  void SetDynamicRangeCompression(long drc) override { m_audioSink.SetDynamicRangeCompression(drc); }
  float GetDynamicRangeAmplification() const override { return 0.0f; }

  std::string GetPlayerInfo() override;
  int GetAudioChannels() override;

  std::optional<double> GetStartDelay() override { return m_audioSink.GetStartDelay(); } // (Hades)
  double GetCurrentPts() override
  {
    std::unique_lock lock(m_info_section);
    return m_info.pts;
  }

  bool IsStalled() const override { return m_stalled.load(std::memory_order_relaxed); }
  bool IsPassthrough() const override;

protected:
  // Hades: CloseStream() (end) and CloseStreamForNext()
  void Close(bool bWaitForBuffers, bool end);

  void OnStartup() override;
  void OnExit() override;
  void Process() override;

  bool ProcessDecoderOutput(DVDAudioFrame &audioframe);
  void UpdatePlayerInfo();
  void OpenStream(CDVDStreamInfo& hints,
                  std::unique_ptr<CDVDAudioCodec> codec,
                  bool livePassthrough,
                  const LIVEAUDIO::SETTINGS::SGenerations& settings,
                  bool decodeForDiscPip);
  //! Switch codec if needed. Called when the sample rate gotten from the
  //! codec changes, in which case we may want to switch passthrough on/off.
  //! (Hades: and when a setting changes during playback: AudioSettingsLive.h)
  bool SwitchCodecIfNeeded(
      LIVEAUDIO::SETTINGS::CodecCheck check = LIVEAUDIO::SETTINGS::CodecCheck::PROPERTIES);
  void SetSyncType(bool passthrough);
  //! \brief Creates the output for the frame, in place of the one there is.
  void SetupOutput(const DVDAudioFrame& audioframe);
  //! \brief Whether the output may be created now (see m_outputWorks).
  bool OutputRetryDue() const;
  //! \brief The output could not be created, or the engine has no sink for it.
  void OutputNotWorking();
  void ReportOutput(bool started);
  //! Hades: tells the player information what the stream is (its layout, rate, bits, decoder)
  void PublishStreamInfo(const DVDAudioFrame& audioframe);
  //! Hades: tells it again where the audio engine cleared it (see m_streamInfoSaid)
  void KeepStreamInfo();
  //! Hades: takes a packet of a DTS stream whose profile is not known (see m_dtsFirstFrame)
  void HoldForDtsProfile(const std::shared_ptr<CDVDMsg>& msg);

  CDVDMessageQueue m_messageQueue;
  CDVDMessageQueue& m_messageParent;

  // holds stream information for current playing stream
  CDVDStreamInfo m_streaminfo;
  //! Hades: the channels of the stream as its demuxer gave them (m_streaminfo.channels is what
  //! the codec gave out, SwitchCodecIfNeeded())
  int m_hintChannels{0};
  //! Hades: a DTS stream whose demuxer did not find its profile (DTSFirstFrame.h). Its packets
  //! wait here, read and not given to the codec, until its first whole frame says the profile;
  //! the codec that the profile asks for is then made, and the packets go back to the queue, in
  //! their order, for it. Read and written on the thread of this player (and in CloseStream(),
  //! once it has ended).
  std::unique_ptr<KODI::AE::CDTSFirstFrame> m_dtsFirstFrame;
  std::vector<std::shared_ptr<CDVDMsg>> m_dtsHeld;

  double m_audioClock;
  bool m_hasAudioTimestamp{false};

  CAudioSinkAE m_audioSink; // audio output device
  CDVDClock* m_pClock; // dvd master clock
  std::unique_ptr<CDVDAudioCodec> m_pAudioCodec; // audio codec
  BitstreamStats m_audioStats;
  //! Hades: when the window of the bitrate "now" starts again (LiveBitrateGap.h)
  KODI::VIDEOPLAYER::CLiveBitrateGap m_liveBitrateGap;
  //! Hades: what the stream says of its presentation (the objects of Dolby Atmos, its dialogue
  //! level), read from its packets whether it passes through or is decoded
  KODI::AE::PRESENTATION::CReader m_presentation;

  //! Close reads the speed while the audio thread handles speed changes.
  std::atomic<int> m_speed;
  //! The player checks for a stall while this thread drains its queue.
  std::atomic_bool m_stalled;
  bool m_paused;
  IDVDStreamPlayer::ESyncState m_syncState;
  XbmcThreads::EndTime<> m_syncTimer;

  int m_synctype;
  int m_prevsynctype;
  //! Hades: the setting audiooutput.hadeslivepassthrough, as it was when the stream opened
  bool m_livePassthrough{true};

  bool   m_prevskipped;
  double m_maxspeedadjust;

  struct SInfo
  {
    std::string      info;
    double           pts = DVD_NOPTS_VALUE;
    bool             passthrough = false;
  };

  mutable CCriticalSection m_info_section;
  SInfo            m_info;

  bool m_displayReset = false;
  //! Hades: the counts of the audio settings that the stream follows, as the codec in use was
  //! made with them (AudioSettingsWatch.h); read and written on the thread of this player
  LIVEAUDIO::SETTINGS::SGenerations m_settingsSeen;
  //! Hades: the centre level of a downmix that kodi.log said last for this stream (DownmixLevels.h)
  double m_centreLevelSaid = -1.0;
  double m_surroundLevelSaid = -1.0; //!< Hades: the surround level last said in kodi.log
  //! Hades: what the stream is was told to the player information (PublishStreamInfo()). The
  //! audio engine clears it whenever its own format changes (ActiveAE::Configure(),
  //! CDataCacheCore::ResetAudioCache()): as it opens its sink again for a stream that it could not
  //! open at once, which is what a change of the display's mode for a video does. It is then told
  //! again (KeepStreamInfo()), and kodi.log says so once for the stream (m_streamInfoSaidAgain).
  bool m_streamInfoSaid = false;
  bool m_streamInfoSaidAgain = false;

  // Without an output the frame in hand could never go: it was offered again and again, the queue
  // of this player filled up, the demuxer stopped reading (it does while a queue is full) and
  // the video starved with the clock running: a black picture under a time bar that moves.
  // Until an output has taken data of the stream:
  // - the output is tried again twice a second;
  // - once the engine has said for a moment that it has no sink (IAE::HasNoSink()), the frames
  //   are dropped as their time comes, so that the video plays; if that lasts, the player is
  //   told (PLAYER_AUDIO_OUTPUT_FAILED), and it closes the stream;
  // - otherwise (an engine that is suspended while the display changes its mode, or busy
  //   opening its sink, or without it for an instant) the frame waits, as before.
  // An output that has worked is left to the engine, as before.
  // Reporting is per stream even when playback reuses a working output.
  uint64_t m_outputTicket{0};
  bool m_outputReported{false};
  bool m_outputWorks = false; //!< the output has taken data of this stream
  bool m_outputFailed = false; //!< the player was told
  //! the engine accepted the stream and then had no sink for it: it is the stream (its device,
  //! its format) that it cannot play
  bool m_outputAccepted = false;
  std::optional<std::chrono::steady_clock::time_point> m_outputFailingSince; //!< no output since
  //! Hades: the output failed because the audio engine was suspended, setting its outputs up again:
  //! it is tried again sooner (OUTPUT_RETRY_SUSPENDED), and its failure was no error
  bool m_outputSuspendedWait = false;
  //! the engine says without interruption that it has no sink since
  std::optional<std::chrono::steady_clock::time_point> m_noSinkSeen;
  //! the output fails for want of a sink since (an engine that has a sink only until it gets
  //! the stream does not interrupt it)
  std::optional<std::chrono::steady_clock::time_point> m_noSinkSince;
  std::chrono::steady_clock::time_point m_outputRetry;
  //! Another stream is on its way from the player (the thread stays): what is found about the
  //! output from now on is about the stream that it replaces, and is not reported. Set, and
  //! checked together with the report, under the lock.
  std::atomic<bool> m_streamChange{false};

  CDiscPipFilm<CDiscPipSound> m_discPip; //!< Hades: SetDiscPip()
  //! \return true: the decoder of the film's sound is another one now
  bool MixDiscPip(DVDAudioFrame& audioframe);
  CCriticalSection m_reportLock;
  unsigned int m_disconAdjustTimeMs = 50; // maximum sync-off before adjusting
  int m_disconAdjustCounter = 0;
};

