/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFlushRequest.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AELimiter.h"
#include "cores/AudioEngine/Utils/PassthroughPause.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

namespace ActiveAE
{
class CActiveAE;

class CSyncError
{
public:
  CSyncError()
  {
    Flush();
  }
  void Add(double error)
  {
    m_buffer += error;
    m_count++;
  }

  void Flush(std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    m_buffer = 0.0;
    m_lastError = 0.0;
    m_count  = 0;
    m_timer.Set(interval);
    ForgetStopped();
  }

  void SetErrorInterval(std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    m_buffer = 0.0;
    m_count = 0;
    m_timer.Set(interval);
    ForgetStopped();
  }

  //! Hades: a reading taken while the output is stopped (CEngineStats::SinkRunning()), at that
  //! time. It is taken as if the output started then; it starts when the sink writes, later by as
  //! long as the sink takes to open the device and to write (the period of silence that it puts
  //! first is in the delay already). Settle() moves it by that time once the output has started;
  //! until then the average is not taken (Get()).
  void AddStopped(double error, std::chrono::steady_clock::time_point at)
  {
    Add(error);
    m_stoppedCount++;
    m_stoppedErrors += error;
    m_stoppedAtSum += std::chrono::duration<double, std::milli>(at.time_since_epoch()).count();
    if (m_stoppedCount == 1)
      m_stoppedSince = at;
  }
  //! Hades: the output started at that time: the readings taken before (AddStopped()) are moved
  //! by the time from each to it (later: the sound behind by that much more)
  void Settle(std::chrono::steady_clock::time_point startedAt)
  {
    if (!m_stoppedCount)
      return;
    const double start{
        std::chrono::duration<double, std::milli>(startedAt.time_since_epoch()).count()};
    m_buffer -= m_stoppedCount * start - m_stoppedAtSum;
    ForgetStopped();
  }

  bool Get(double& error, std::chrono::milliseconds interval = std::chrono::milliseconds(100))
  {
    // Hades: not with readings that wait for the output to start (AddStopped()), unless it has
    // not started in a second: they are then left out (it could not be opened)
    if (m_stoppedCount && m_timer.IsTimePast())
    {
      if (std::chrono::steady_clock::now() - m_stoppedSince < std::chrono::seconds(1))
      {
        error = m_lastError;
        return false;
      }
      m_buffer -= m_stoppedErrors;
      m_count -= m_stoppedCount;
      ForgetStopped();
    }
    if(m_timer.IsTimePast())
    {
      error = Get();
      Flush(interval);
      m_lastError = error;
      return true;
    }
    else
    {
      error = m_lastError;
      return false;
    }
  }

  // The error averaged so far, before the interval of Get() is over.
  bool GetSoFar(double& error) const
  {
    if (!m_count)
      return false;

    error = Get();
    return true;
  }

  double GetLastError(unsigned int &time)
  {
    time = m_timer.GetStartTime().time_since_epoch().count();
    return m_lastError;
  }

  void Correction(double correction)
  {
    m_lastError += correction;
  }

  //! Hades: a packet or frames left out for the sync, or silence put before them, move the error by
  //! exactly their length: the readings summed so far for the next average, each taken before it,
  //! are moved as much (CActiveAE::SyncStream())
  void MoveReadings(double correction)
  {
    m_buffer += correction * m_count;
    m_stoppedErrors += correction * m_stoppedCount;
  }

  //! Hades: the time that the average under way still has (a pause of passthrough keeps it)
  std::chrono::milliseconds GetTimeLeft() const { return m_timer.GetTimeLeft(); }

protected:
  double Get() const
  {
    if(m_count)
      return m_buffer / m_count;
    else
      return 0.0;
  }
  double m_buffer;
  double m_lastError;
  int m_count;
  XbmcThreads::EndTime<> m_timer;
  //! Hades: the readings that wait for the output to start (AddStopped()): how many, their sum,
  //! the sum of their times (ms of steady_clock) and the time of the first
  void ForgetStopped()
  {
    m_stoppedCount = 0;
    m_stoppedErrors = 0.0;
    m_stoppedAtSum = 0.0;
  }
  int m_stoppedCount{0};
  double m_stoppedErrors{0.0};
  double m_stoppedAtSum{0.0};
  std::chrono::steady_clock::time_point m_stoppedSince{};
};

class CActiveAEStreamBuffers
{
public:
  CActiveAEStreamBuffers(const AEAudioFormat& inputFormat, const AEAudioFormat& outputFormat, AEQuality quality);
  virtual ~CActiveAEStreamBuffers();
  bool Create(
      unsigned int totaltime, bool remap, bool upmix, bool normalize = true, float sublevel = 0.0f);
  void SetExtraData(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type);
  bool ProcessBuffers();
  void ConfigureResampler(bool normalizelevels,
                          bool stereoupmix,
                          AEQuality quality,
                          float sublevel);
  bool HasInputLevel(int level);
  float GetDelay();
  void Flush();
  void SetDrain(bool drain);
  bool IsDrained();
  void SetRR(double rr, double atempoThreshold, bool keepTempo = false);
  double GetRR();
  void FillBuffer();
  bool DoesNormalize();
  void ForceResampler(bool force);
  bool HasWork();
  std::unique_ptr<CActiveAEBufferPool> GetResampleBuffers();
  std::unique_ptr<CActiveAEBufferPool> GetAtempoBuffers();

  bool IsAtempoActive() const;
  bool ResamplerFailed() const; //!< Hades: CActiveAEBufferPoolResample::ResamplerFailed()

  AEAudioFormat m_inputFormat;
  std::deque<CSampleBuffer*> m_outputSamples;
  std::deque<CSampleBuffer*> m_inputSamples;

protected:
  std::unique_ptr<CActiveAEBufferPoolResample> m_resampleBuffers;
  std::unique_ptr<CActiveAEBufferPoolAtempo> m_atempoBuffers;

private:
  CActiveAEStreamBuffers(const CActiveAEStreamBuffers&) = delete;
  CActiveAEStreamBuffers& operator=(const CActiveAEStreamBuffers&) = delete;
};

/*!
 * \brief Hades: the clock that a player gave for its stream, as the engine reads it
 *
 * The clock is the player's (CAudioSinkAE over its CDVDClock), and it is the player's to keep only
 * until it frees the stream. The engine deletes a stream when it reads the free (FREESTREAM), which
 * can be after CActiveAE::FreeStream() has returned (it waits a second for the answer). So
 * FreeStream() lets go of the player's clock first, under the lock that each read takes; from then
 * on the engine reads the last time that it read, as of a clock that stopped.
 */
class CActiveAEStreamClock : public IAEClockCallback
{
public:
  explicit CActiveAEStreamClock(IAEClockCallback* clock) : m_clock(clock) {}
  double GetClock() override;
  double GetClockSpeed() override;
  //! no read reaches the player's clock once this has returned
  void Release();

private:
  CCriticalSection m_lock;
  IAEClockCallback* m_clock;
  double m_lastClock{0.0};
  double m_lastSpeed{1.0};
};

class CActiveAEStream : public IAEStream
{
protected:
  friend class CActiveAE;
  friend class CEngineStats;
  CActiveAEStream(AEAudioFormat *format, unsigned int streamid, CActiveAE *ae);
  ~CActiveAEStream() override = default;
  void FadingFinished();
  void IncFreeBuffers();
  void DecFreeBuffers();
  void ResetFreeBuffers();
  void InitRemapper();
  void RemapBuffer();
  bool FlushNow();
  double CalcResampleRatio(double error);
  std::chrono::milliseconds GetErrorInterval();
  /*!
   * \brief The speed of the clock while it runs forward, 1.0 otherwise.
   *
   * Converts between output time and media time. Audio is paused while the clock doesn't run
   * forward.
   */
  double GetForwardClockSpeed() const;
  //! Hades: how long the video clock has stood still at now, when it read clockMs
  //! (PassthroughPause.h, FrozenFor()), for a pause that keeps its sound
  std::optional<double> ClockFrozenFor(std::chrono::steady_clock::time_point now,
                                       double clockMs) const;
  //! Hades: at a pause that comes before any of the sound kept at the last one was written, how far
  //! ahead of the picture that sound still is, ms: what the picture has left to m_resumePlaceMs
  double StillAheadMs(double clockMs) const
  {
    return (m_resumePlaceMs - clockMs) / GetForwardClockSpeed();
  }
  //! Hades: how fast the clock is taken to run while the output of the stream plays: at its own
  //! speed for a stream that is resampled to it. The rest play as they are, passthrough and PCM that
  //! the player's clock follows, and are measured as they always were.
  double GetSyncSpeed() const { return m_resampleMode ? GetForwardClockSpeed() : 1.0; }
  /*!
   * \brief A clock speed if the clock runs forward, 1.0 otherwise.
   *
   * \param clockSpeed the speed of the clock, negative while rewinding
   * \return the speed to convert between output time and media time at
   */
  static double ForwardSpeed(double clockSpeed);
  /*!
   * \brief Resample ratio for audio to follow the clock.
   *
   * \param clockSpeed the speed of the clock, running forward
   * \param correction how much slower than the clock audio has to play, negative to play faster
   * \return the resample ratio, the inverse of the speed audio plays at
   */
  static double RatioForSpeed(double clockSpeed, double correction);

public:
  unsigned int GetSpace() override;
  unsigned int AddData(const uint8_t* const *data, unsigned int offset, unsigned int frames, ExtData *extData) override;
  double GetDelay() override;
  double GetStartDelay() override; // (Hades)
  CAESyncInfo GetSyncInfo() override;
  bool IsBuffering() override;
  double GetCacheTime() override;
  double GetCacheTotal() override;
  double GetMaxDelay() override;

  void Pause() override;
  void Resume() override;
  void Drain(bool wait) override;
  bool IsDraining() override;
  bool IsDrained() override;
  void Flush() override;

  float GetVolume() override;
  float GetReplayGain() override;
  float GetAmplification() override;
  void SetVolume(float volume) override;
  void SetReplayGain(float factor) override;
  void SetAmplification(float amplify) override;
  void SetFFmpegInfo(int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type) override;

  unsigned int GetFrameSize() const override;
  unsigned int GetChannelCount() const override;

  unsigned int GetSampleRate() const override ;
  enum AEDataFormat GetDataFormat() const override;

  double GetResampleRatio() override;
  void SetResampleRatio(double ratio) override;
  void SetResampleMode(int mode) override;
  void RegisterAudioCallback(IAudioCallback* pCallback) override;
  void UnRegisterAudioCallback() override;
  void FadeVolume(float from, float to, unsigned int time) override;
  void FadeOutForPause(unsigned int time) override;
  bool IsFading() override;
  void RegisterSlave(IAEStream *stream) override;

protected:

  void StartFade(float from, float target, unsigned int time, bool pause);

  CActiveAE *m_activeAE;
  unsigned int m_id;
  AEAudioFormat m_format;
  float m_streamVolume;
  float m_streamRgain;
  float m_streamAmplify;
  double m_streamResampleRatio;
  int m_streamResampleMode;
  unsigned int m_streamSpace;
  bool m_streamDraining;
  bool m_streamDrained;
  bool m_streamFading;
  int m_streamFreeBuffers;
  bool m_streamIsBuffering;
  bool m_streamIsFlushed;
  bool m_flushPending{false}; //!< Hades: a flush that the engine did not get to (FlushNow())
  CFlushRequest m_flushRequest; //!< Hades: the flush asked of the engine
  IAEStream *m_streamSlave;
  CCriticalSection m_streamLock;
  CCriticalSection m_statsLock;
  int m_leftoverBytes;
  CSampleBuffer *m_currentBuffer;
  std::unique_ptr<CSoundPacket> m_remapBuffer;
  std::unique_ptr<IAEResample> m_remapper;
  double m_lastPts;
  double m_lastPtsJump;
  std::chrono::milliseconds m_errorInterval{1000};

  // only accessed by engine
  std::unique_ptr<CActiveAEBufferPool> m_inputBuffers;
  std::unique_ptr<CActiveAEStreamBuffers> m_processingBuffers;
  std::deque<CSampleBuffer*> m_processingSamples;
  std::unique_ptr<CActiveAEDataProtocol> m_streamPort;
  CEvent m_inMsgEvent;
  bool m_drain;
  bool m_paused;
  //! Hades: the last pause (true) or resume asked while the engine drained to reconfigure
  std::optional<bool> m_pauseKept;
  bool m_started;
  CAELimiter m_limiter;
  float m_volume;
  float m_rgain;
  float m_amplify;
  float m_bufferedTime;
  int m_fadingSamples;
  bool m_fadeToPause{false};
  //! Hades: a fade of what comes out of the chain instead of what goes in (CActiveAE::StartChainFade())
  struct ChainFade
  {
    bool on{false};
    bool pause{false};
    float volume{1.0f};
    float base{1.0f};
    float target{1.0f};
    int length{0};
    int left{0};
    bool Paused() const { return on && pause && left == 0; }
  } m_chainFade;
  bool m_unheard{false}; //!< Hades: since its sync started, nothing of it has gone out to be heard
  //! Hades: its sound goes on as it comes: not while a start or a resume is being placed, nor after
  //! the end of a fade to a pause
  bool GoesOn() const
  {
    return !m_rawSilenceWait && !m_placingPcm && !m_chainFade.Paused() &&
           !(m_fadeToPause && m_fadingSamples == 0);
  }
  float m_fadingBase;
  float m_fadingTarget;
  int m_fadingTime;
  int m_profile;
  int m_resampleMode;
  double m_resampleIntegral;
  double m_clockSpeed;
  enum AVMatrixEncoding m_matrixEncoding;
  enum AVAudioServiceType m_audioServiceType;
  bool m_forceResampler;
  //! the player's clock (none for a stream without one), see CActiveAEStreamClock
  std::unique_ptr<CActiveAEStreamClock> m_pClock;
  CSyncError m_syncError;
  double m_lastSyncError;
  CAESyncInfo::AESyncState m_syncState;
  // Whether the start error was left to the player's clock and no error was averaged since
  bool m_startHandedOver{false};
  //! Hades: a PCM stream is being placed at its start (CActiveAE::PlacePcmStart(); its pauses and
  //! the frames that it leaves out are counted in m_rawPauseMs and m_rawDropped), and whether it
  //! has started the output, which was stopped
  bool m_placingPcm{false};
  bool m_placingStartedOutput{false};
  //! Hades: the stream resumed from a pause that came once it had run dry (RawHold::ranDry): its next
  //! sound is placed as it goes out, PCM too, whatever the setting says (CActiveAE::PlacesStart())
  bool m_placeResume{false};
  //! Hades: a correction of the sync of a passthrough stream that is under way: since when, the
  //! pauses it put in and the packets it left out (CActiveAE::SyncStream(); each a cut in the sound)
  bool m_rawAdjusting{false};
  std::chrono::steady_clock::time_point m_rawAdjustSince{};
  double m_rawPauseMs{0};
  unsigned int m_rawDropped{0};
  //! Hades: in such a correction, every pause of the silence pool was in the sink: the stream waits
  //! for one to come back, and CActiveAE::RunStages() does not put its packet out; since when it
  //! waits, how many times it waited in the correction, and whether it stopped waiting
  bool m_rawSilenceWait{false};
  std::optional<std::chrono::steady_clock::time_point> m_rawSilenceWaitSince;
  unsigned int m_rawSilenceWaits{0};
  bool m_rawSilenceGaveUp{false};
  //! Hades: the packets of a passthrough stream turned into pauses while its sync was measured
  //! (CActiveAE::SyncStream(), SYNC_MUTE), said when the measure ends
  unsigned int m_rawMuted{0};
  //! Hades: a passthrough stream paused with the sound that the output had not played kept for its
  //! resume (CActiveAE::HoldRawStream(), PassthroughPause.h)
  struct RawHold
  {
    //! copies of the packets and of the pauses that the sink had not written, in the order it would
    //! have played them (in a pool of m_rawCopyPools)
    std::deque<CSampleBuffer*> packets;
    double clockMs{0}; //!< the video clock when they were kept, ms (it stood still)
    //! what the device played after the picture stopped, ms: before the engine heard of the pause,
    //! and all that it held then
    double heardMs{0};
    CAESyncInfo::AESyncState syncState{CAESyncInfo::AESyncState::SYNC_OFF};
    //! the time that the average under way still had (a stream that measured its error)
    std::chrono::milliseconds averageLeft{0};
    //! the average so far of a stream that measured its error (SYNC_MUTE), if it had any reading
    std::optional<double> averageSoFar;
    std::chrono::steady_clock::time_point at; //!< when they were kept
    //! Hades: of a PCM stream (CActiveAE::HoldPcmStream(), PcmPause.h): the copies are in the
    //! format of the sink (format), what the device gave back and what was not written, and go to
    //! the sink as they are
    bool pcm{false};
    AEAudioFormat format;
    //! of a PCM stream: the output gave back all but a few ms, and gives its silence back as well
    bool givesBack{false};
    //! the player had run out of data: nothing was kept, and where the next sound goes is measured
    //! as it comes (SinkHeldRaw::ranDry)
    bool ranDry{false};
  };
  std::optional<RawHold> m_rawHold;
  //! Hades: where the picture was to be, ms, when the first of the sound kept at the last pause
  //! plays (it resumed): what a pause that comes before any of it was written goes by
  double m_resumePlaceMs{0};
  //! Hades: the pools of the copies that pauses kept, while any of them is in the engine or the
  //! sink: a copy is a packet of the stream (a second pause keeps it again)
  std::vector<std::unique_ptr<CActiveAEBufferPool>> m_rawCopyPools;
  //! Hades: where the video clock last ran (PassthroughPause.h, NoteClock())
  std::optional<AE::PTPAUSE::ClockRead> m_rawClockRead;
  //! Hades: resumed in sync from a pause: the first average is held to the band of a correction
  //! (CActiveAE::SyncStream())
  bool m_rawResumeCheck{false};
  //! Hades: a correction of a passthrough stream landed where its reckoning says (ms, unscaled;
  //! positive: ahead): the first average after it is said against that (CActiveAE::SyncStream())
  std::optional<double> m_rawLandedAt;
};
}

