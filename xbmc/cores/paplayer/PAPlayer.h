/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AudioDecoder.h"
#include "PendingJobs.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/IPlayer.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <atomic>
#include <list>
#include <mutex>
#include <vector>

class IAEStream;
class CFileItem;
class CProcessInfo;

class PAPlayer : public IPlayer, public CThread
{
friend class CQueueNextFileJob;
public:
  explicit PAPlayer(IPlayerCallback& callback);
  ~PAPlayer() override;

  bool OpenFile(const CFileItem& file, const CPlayerOptions &options) override;
  bool QueueNextFile(const CFileItem &file) override;
  void OnNothingToQueueNotify() override;
  bool CloseFile(bool reopen = false) override;
  bool IsPlaying() const override;
  void Pause() override;
  bool HasVideo() const override { return false; }
  bool HasAudio() const override { return true; }
  bool CanSeek() const override;
  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false) override;
  void SeekPercentage(float fPercent = 0.0f) override;
  void SetVolume(float volume) override;
  void SetDynamicRangeCompression(long drc) override;
  void SetSpeed(float speed = 0) override;
  int GetCacheLevel() const override;
  void SetTotalTime(int64_t time) override;
  void SetTime(int64_t time) override;
  void SeekTime(int64_t iTime = 0) override;
  void GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const override;

  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const override;
  int GetAudioStreamCount() const override;
  int GetAudioStream() override;
  void SetAudioStream(int iStream) override;

  struct
  {
    char         m_codec[21];
    int64_t      m_time;
    int64_t      m_totalTime;
    int          m_channelCount;
    int          m_bitsPerSample;
    int          m_sampleRate;
    int          m_audioBitrate;
    // Each value may be read independently without waiting for the decoder.
    std::atomic<int> m_cacheLevel{0};
    std::atomic<bool> m_canSeek{false};
  } m_playerGUIData{};

protected:
  // implementation of CThread
  void OnStartup() override {}
  void Process() override;
  void OnExit() override;

private:
  struct StreamInfo
  {
    void SetPcmInterval(int64_t position);
    int64_t PendingSeek() const;
    int64_t m_pcmFramesLeft{-1}; // -1 for an unbounded stream or passthrough

    std::unique_ptr<CFileItem> m_fileItem;
    std::unique_ptr<CFileItem> m_nextFileItem;
    bool m_decoderLost{false};
    CAudioDecoder m_decoder;             /* the stream decoder */
    int64_t m_startOffset;               /* the stream start offset */
    int64_t m_endOffset;                 /* the stream end offset */
    int64_t m_decoderTotal = 0;
    uint64_t m_outputTicket{0};
    bool m_outputAccepted{false};
    int m_audioStream = 0; /* the audio stream being decoded */
    AEAudioFormat m_audioFormat;
    unsigned int m_bytesPerSample;       /* number of bytes per audio sample */
    unsigned int m_bytesPerFrame;        /* number of bytes per audio frame */

    bool m_started;                      /* if playback of this stream has been started */
    bool m_finishing;                    /* if this stream is finishing */
    int64_t m_framesSent;                /* number of frames sent to the stream */
    int64_t m_prepareNextAtFrame;        /* when to prepare the next stream */
    bool m_prepareTriggered;             /* if the next stream has been prepared */
    int64_t m_playNextAtFrame;           /* when to start playing the next stream */
    bool m_playNextTriggered;            /* if this stream has started the next one */
    bool m_fadeOutTriggered;             /* if the stream has been told to fade out */
    int64_t m_seekNextAtFrame;           /* the FF/RR sample to seek at */
    int64_t m_pausedSeek{-1}; // Track time in ms until playback resumes.
    int64_t m_seekFrame;                 /* the exact position to seek too, -1 for none */

    IAE::StreamPtr m_stream; /* the playback stream */
    float m_volume;                      /* the initial volume level to set the stream to on creation */

    bool m_isSlaved;                     /* true if the stream has been slaved to another */
    StreamInfo* m_slavedTo = nullptr; /* the stream that owns it while slaved, and resumes it */
    bool m_waitOnDrain;                  /* wait for stream being drained in AE */
  };

  typedef std::list<StreamInfo*> StreamList;

  //! Hades: the loop of Process()
  void PlayLoop();
  //! Hades: as the loop ends: false where OpenFile() gave this thread a file meanwhile (the loop
  //! runs again); otherwise it takes no more, and OpenFile() waits for it to end (m_openSection)
  bool TakeOpensNoMore();
  CCriticalSection m_openSection; /* Hades: m_takingOpens, and m_isPlaying as the thread ends */
  bool m_takingOpens = false; /* Hades: the thread plays a file that OpenFile() gives it */
  std::atomic<unsigned int> m_openId{0}; /* Hades: the open played (CPlayerOptions::openId) */

  std::atomic_bool m_signalSpeedChange{false};
  bool m_signalStarted = true;
  std::atomic_int m_playbackSpeed;           /* the playback speed (1 = normal) */
  /* Hades: a pause fades the streams out (SetSpeed(), SoftStop()): until they are paused, the
     thread feeds them as at normal speed, so that the fade has the sound that it fades */
  std::atomic<bool> m_fadingToPause{false};
  bool m_isPlaying = false;
  bool m_isPaused = false;
  std::atomic<bool> m_isFinished{false}; /* if there are no more songs in the queue */
  bool m_fullScreen;
  unsigned int m_defaultCrossfadeMS = 0; /* how long the default crossfade is in ms */
  unsigned int m_upcomingCrossfadeMS = 0; /* how long the upcoming crossfade is in ms */
  CEvent              m_startEvent;          /* event for playback start */
  StreamInfo* m_currentStream = nullptr;
  IAudioCallback*     m_audioCallback;       /* the viz audio callback */

  std::atomic_int m_requestedAudioStream{-1}; /* audio stream to switch to, -1 for none */
  std::atomic_int m_preferredAudioStream{0}; /* audio stream to open the next track on */
  bool m_audioStreamDeferred = false; /* if a pending request has been reported as deferred */

  mutable CCriticalSection m_streamsLock; /* lock for the stream list */
  StreamList          m_streams;             /* playing streams */
  StreamList          m_finishing;           /* finishing streams */
  PAPLAYER::CPendingJobs m_jobs; /* (Hades) the jobs given to the job manager */
  /* Hades: true while CloseFile() runs: a read of a decoder that waits for its source (a pipe of
     AirTunes, a network cache) ends, and an open or a stream that fails because of it does not
     advance the playlist */
  std::atomic<bool> m_abortReads{false};
  // AirTunes may send times while the player applies the previous ones. Consume
  // a value only with a current stream and leave the next one for the next pass.
  std::atomic<int64_t> m_newForcedPlayerTime{-1};
  std::atomic<int64_t> m_newForcedTotalTime{-1};
  std::unique_ptr<CProcessInfo> m_processInfo;

  bool QueueNextFileEx(const CFileItem& file, bool fadeIn, bool reopenCue = false);
  void SoftStart(bool wait = false);
  void SoftStop(bool wait = false, bool close = true);
  bool StartsAfterDrain(const StreamInfo* si) const;
  void CloseAllStreams(bool fade = true);
  void ProcessStreams(double &freeBufferTime);
  bool PrepareStream(StreamInfo *si);
  bool ProcessStream(StreamInfo *si, double &freeBufferTime);
  bool QueueData(StreamInfo *si);
  int64_t GetTotalTime64();
  void UpdateCrossfadeTime(const CFileItem& file);
  void UpdateStreamInfoPlayNextAtFrame(StreamInfo *si, unsigned int crossFadingTime);
  void UpdateGUIData(StreamInfo* si, bool sameStream = false);
  //! Call under m_streamsLock, before the current stream is deleted.
  void ReleaseCurrentStream();
  int64_t GetTimeInternal();
  void ApplyPendingTime();
  void ApplyPendingDuration();
  void CloseFileCB(StreamInfo &si);
  void AdvancePlaylistOnError(CFileItem &fileItem);

  /*!
   * \brief Replace a StreamInfo's IAEStream with one matching its current audio format.
   *
   * Must be called on the player thread with m_streamsLock held. The lock is released while the
   * replacement is filled, so si may be gone by the time this returns.
   */
  enum class RecreateResult
  {
    OK,
    FAILED,
    ABANDONED, /* the stream was closed while the lock was released */
  };

  RecreateResult RecreateStream(StreamInfo* si, std::unique_lock<CCriticalSection>& lock);

  /*!
   * \brief The stream being played, or the one about to take over mid handover.
   *
   * Must be called with m_streamsLock held.
   */
  StreamInfo* PlayingStream() const;

  /*!
   * \brief Discard a StreamInfo that has been left without an IAEStream.
   *
   * Must be called on the player thread with m_streamsLock held, and not while walking m_streams.
   */
  void DropStream(StreamInfo* si);

  /*!
   * rief Discard the tracks queued behind si, leaving it to ask for them again.
   *
   * Must be called on the player thread with m_streamsLock held, and not while walking m_streams.
   */
  void DiscardQueuedStreams(StreamInfo* si);

  /*!
   * \brief Carry out a pending SetAudioStream() request, if any.
   *
   * Must be called on the player thread with m_streamsLock held.
   */
  void ProcessAudioStreamChange(std::unique_lock<CCriticalSection>& lock);

  /*!
   * \brief Ask for a stream, unless something has already been asked for.
   */
  void QueueAudioStreamRequest(int iStream);
};

