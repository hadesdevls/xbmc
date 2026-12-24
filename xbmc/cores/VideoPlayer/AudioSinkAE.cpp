/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AudioSinkAE.h"

#include "DVDClock.h"
#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <mutex>

extern "C"
{
#include <libavcodec/defs.h>
}

using namespace std::chrono_literals;

CAudioSinkAE::CAudioSinkAE(CDVDClock *clock) : m_pClock(clock)
{
  m_bPassthrough = false;
  m_iBitsPerSample = 0;
  m_sampleRate = 0;
  m_bPaused = true;
  m_playingPts = DVD_NOPTS_VALUE; //silence coverity uninitialized warning, is set elsewhere
  m_timeOfPts = 0.0; //silence coverity uninitialized warning, is set elsewhere
  m_syncError = 0.0;
  m_syncErrorTime = 0;
}

CAudioSinkAE::~CAudioSinkAE()
{
  std::unique_lock lock(m_critSection);
}

bool CAudioSinkAE::Create(const DVDAudioFrame &audioframe, AVCodecID codec, bool needresampler)
{
  CLog::Log(LOGINFO, "Creating audio stream (codec: {}, channels: {}, sample rate: {}, {})",
            avcodec_get_name(codec), audioframe.format.m_channelLayout.Count(),
            audioframe.format.m_sampleRate,
            audioframe.passthrough ? "pass-through" : "no pass-through");

  // if passthrough isset do something else
  std::unique_lock lock(m_critSection);
  m_bClosing = false; // (Hades)
  m_cachedToStart.reset(); // (Hades)
  unsigned int options = needresampler && !audioframe.passthrough ? AESTREAM_FORCE_RESAMPLE : 0;
  options |= AESTREAM_PAUSED;

  AEAudioFormat format = audioframe.format;
  m_pAudioStream = CServiceBroker::GetActiveAE()->MakeStream(
    format,
    options,
    this
  );
  if (!m_pAudioStream)
    return false;
  m_bPaused = true; // (Hades: made paused, AESTREAM_PAUSED)

  m_dataFormat = audioframe.format.m_dataFormat;
  m_sampleRate = audioframe.format.m_sampleRate;
  m_pcmSource = audioframe.format.m_streamInfo.m_pcmSource;
  m_iBitsPerSample = audioframe.bits_per_sample;
  m_bPassthrough = audioframe.passthrough;
  m_channelLayout = audioframe.format.m_channelLayout;
  m_dataType = audioframe.format.m_streamInfo.m_type;
  m_dtsPeriod = audioframe.format.m_streamInfo.m_dtsPeriod; // (Hades)

  return true;
}

void CAudioSinkAE::Destroy(bool finish)
{
  std::unique_lock lock(m_critSection);

  if (m_pAudioStream)
  {
    m_pAudioStream.get_deleter().setFinish(finish);
    m_pAudioStream.reset();
  }

  m_pAudioStream = NULL;
  m_cachedToStart.reset(); // (Hades)
  m_sampleRate = 0;
  m_iBitsPerSample = 0;
  m_bPassthrough = false;
  m_bPaused = true;
  m_playingPts = DVD_NOPTS_VALUE;
  TellSyncError(false); // (Hades)
}

unsigned int CAudioSinkAE::AddPackets(const DVDAudioFrame &audioframe)
{
  // (Hades: a stream being closed takes nothing more, AbortForClose())
  if (m_bClosing)
    return 0;
  m_bAbort = false;

  std::unique_lock lock(m_critSection);

  if (!m_pAudioStream)
    return 0;

  CAESyncInfo info = m_pAudioStream->GetSyncInfo();
  if (info.state == CAESyncInfo::SYNC_INSYNC)
  {
    unsigned int newTime = info.errortime;
    if (newTime != m_syncErrorTime)
    {
      m_syncErrorTime = info.errortime;
      m_syncError = info.error / 1000 * DVD_TIME_BASE;
      m_resampleRatio = info.rr;
      // Hades: where the sound is against the clock, for the A/V line
      m_heardError = m_syncError;
      TellSyncError(true);
    }
  }
  else
  {
    m_syncErrorTime = 0;
    m_syncError = 0.0;
    TellSyncError(false); // (Hades)
  }

  // Use wall-clock deadline independent of playback speed (fixes dimensional error
  // where multiplying an absolute timestamp by ClockSpeed caused immediate false
  // timeouts when speed dropped below 1.0 during sync adjustments or buffering).
  // Safety margin accounts for I/O latency and audio engine processing on slow hardware.
  constexpr double SAFETY_MARGIN_SECS = 2.0;
  auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::duration<double>(
          m_pAudioStream->GetDelay() + audioframe.duration / DVD_TIME_BASE + SAFETY_MARGIN_SECS));

  // The first TrueHD frame after a seek can precede the first timed unit.
  // The player's counter then starts at zero, even hours into a film.
  const bool timed = audioframe.hasTimestamp || !m_bPassthrough ||
                     m_dataType != CAEStreamInfo::STREAM_TYPE_TRUEHD;
  unsigned int total = audioframe.nb_frames - audioframe.framesOut;
  unsigned int frames = total;
  unsigned int offset = audioframe.framesOut;
  do
  {
    IAEStream::ExtData ext;
    if (offset == 0 && timed)
    {
      ext.pts = audioframe.pts / DVD_TIME_BASE * 1000;
    }
    if (audioframe.hasDownmix)
    {
      ext.hasDownmix = true;
      ext.centerMixLevel = audioframe.centerMixLevel;
      ext.surroundMixLevel = audioframe.surroundMixLevel;
    }
    unsigned int copied = m_pAudioStream->AddData(audioframe.data, offset, frames, &ext);
    offset += copied;
    frames -= copied;
    if (frames <= 0)
      break;

    if (copied == 0 && std::chrono::steady_clock::now() >= deadline)
    {
      // Hades: the engine took no more of this packet for that long. While the stream is paused
      // (the playback waiting to start, or paused) nothing is played: that the engine takes
      // nothing then is no fault, and the wait ends here so that this thread hears of the start
      // (an engine busy for long, listing its outputs again after the display was reset, takes
      // that long). While the stream plays it is an error, as before. Either way the frames left
      // are not added, and the log says how many.
      CLog::Log(m_bPaused ? LOGINFO : LOGERROR,
                "CDVDAudio::AddPacketsRenderer - timeout adding data to renderer: the audio engine "
                "took {} of the {} frames of this packet, while its stream {}; the rest is left "
                "out",
                total - frames, total, m_bPaused ? "was paused (the playback waiting to start, or paused)" : "played");
      break;
    }

    lock.unlock();
    KODI::TIME::Sleep(1ms);
    lock.lock();
  } while (!m_bAbort && !m_bClosing);

  m_playingPts = timed ? audioframe.pts + audioframe.duration - GetDelay() : DVD_NOPTS_VALUE;
  m_timeOfPts = m_pClock->GetAbsoluteClock();

  return total - frames;
}

void CAudioSinkAE::Drain()
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->Drain(true);
}

void CAudioSinkAE::SetVolume(float volume)
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->SetVolume(volume);
}

void CAudioSinkAE::SetDynamicRangeCompression(long drc)
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->SetAmplification(powf(10.0f, (float)drc / 2000.0f));
}

void CAudioSinkAE::Pause()
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_pAudioStream->Pause();
  m_bPaused = true; // (Hades)
  TellSyncError(false); // (Hades)
  CLog::Log(LOGDEBUG,"CDVDAudio::Pause - pausing audio stream");
  m_playingPts = DVD_NOPTS_VALUE;
}

void CAudioSinkAE::Resume()
{
  std::unique_lock lock(m_critSection);
  m_cachedToStart.reset(); // (Hades)
  if (m_pAudioStream)
    m_pAudioStream->Resume();
  if (m_bPaused && m_playingPts != DVD_NOPTS_VALUE && m_pClock)
    m_timeOfPts = m_pClock->GetAbsoluteClock();
  m_bPaused = false; // (Hades)
  CLog::Log(LOGDEBUG,"CDVDAudio::Resume - resume audio stream");
}

double CAudioSinkAE::GetDelay()
{
  std::unique_lock lock(m_critSection);

  double delay = 0.3;
  if(m_pAudioStream)
    delay = m_pAudioStream->GetDelay();

  return delay * DVD_TIME_BASE;
}

double CAudioSinkAE::GetDelayToStart()
{
  std::unique_lock lock(m_critSection);
  if (m_pAudioStream)
    m_cachedToStart = m_pAudioStream->GetCacheTime();
  return GetDelay();
}

// Hades: the stream waits, for as long as the video takes to be ready, and the output meanwhile takes
// silence, a period after another where it is kept alive: what it has before the sound changes all
// the time, by up to a period (50 ms). The delay of the start message was the one of another moment,
// and the sound started anywhere within a period of the picture, ahead or late.
std::optional<double> CAudioSinkAE::GetStartDelay()
{
  std::unique_lock lock(m_critSection, std::try_to_lock);
  if (!lock || !m_pAudioStream || !m_bPaused || !m_cachedToStart)
    return std::nullopt;
  // (what was added to the stream after that message goes after the sound whose time it gave)
  const double added = m_pAudioStream->GetCacheTime() - *m_cachedToStart;
  return (m_pAudioStream->GetStartDelay() - added) * DVD_TIME_BASE;
}

void CAudioSinkAE::Flush()
{
  m_bAbort = true;

  std::unique_lock lock(m_critSection);
  m_cachedToStart.reset(); // (Hades)
  if (m_pAudioStream)
  {
    m_pAudioStream->Flush();
    CLog::Log(LOGDEBUG,"CDVDAudio::Flush - flush audio stream");
  }
  m_playingPts = DVD_NOPTS_VALUE;
  m_syncError = 0.0;
  m_syncErrorTime = 0;
  TellSyncError(false); // (Hades)
}

void CAudioSinkAE::AbortAddPackets()
{
  m_bAbort = true;
}

void CAudioSinkAE::AbortForClose()
{
  m_bClosing = true;
  m_bAbort = true;
}

bool CAudioSinkAE::IsValidFormat(const DVDAudioFrame &audioframe)
{
  if (!m_pAudioStream)
    return false;

  if (audioframe.passthrough != m_bPassthrough)
    return false;

  if (m_dataFormat != audioframe.format.m_dataFormat ||
      m_sampleRate != audioframe.format.m_sampleRate ||
      m_pcmSource != audioframe.format.m_streamInfo.m_pcmSource ||
      m_iBitsPerSample != audioframe.bits_per_sample ||
      m_channelLayout != audioframe.format.m_channelLayout)
    return false;

  if (m_bPassthrough &&
      m_dataType != audioframe.format.m_streamInfo.m_type)
    return false;

  // Hades: nor its DTS repetition period. A DTS core that changes its number of samples keeps the
  // type of the stream, and the sink packs every burst with the period it was opened with.
  if (m_bPassthrough && m_dtsPeriod != audioframe.format.m_streamInfo.m_dtsPeriod)
    return false;

  return true;
}

double CAudioSinkAE::GetCacheTime()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;

  return m_pAudioStream->GetCacheTime();
}

double CAudioSinkAE::GetCacheTotal()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;
  return m_pAudioStream->GetCacheTotal();
}

double CAudioSinkAE::GetMaxDelay()
{
  std::unique_lock lock(m_critSection);
  if (!m_pAudioStream)
    return 0.0;
  return m_pAudioStream->GetMaxDelay();
}

double CAudioSinkAE::GetPlayingPts()
{
  std::unique_lock lock(m_critSection);
  if (m_playingPts == DVD_NOPTS_VALUE || m_bPaused || !m_pAudioStream || !m_pClock)
    return DVD_NOPTS_VALUE;

  const double now = m_pClock->GetAbsoluteClock();
  const double elapsed = now - m_timeOfPts;
  if (elapsed > 0.0)
  {
    // The player clock is in DVD time units. The stream reports seconds.
    const double cached = DVD_SEC_TO_TIME(m_pAudioStream->GetCacheTime());
    if (cached > 0.0)
      m_playingPts += std::min(elapsed, cached);
    m_timeOfPts = now;
  }
  return m_playingPts;
}

double CAudioSinkAE::GetSyncError()
{
  return m_syncError;
}

void CAudioSinkAE::SetSyncErrorCorrection(double correction)
{
  m_syncError += correction;
  // Hades: the clock moved by that much (CDVDClock::ErrorAdjust()), in the unit of the sound
  m_heardError += correction;
  if (m_syncErrorTime)
    TellSyncError(true);
}

void CAudioSinkAE::TellSyncError(bool known)
{
  if (m_pClock)
    m_pClock->SetAudioSyncError(known ? m_heardError : 0.0, known);
}

double CAudioSinkAE::GetResampleRatio()
{
  return m_resampleRatio;
}

void CAudioSinkAE::SetResampleMode(int mode)
{
  std::unique_lock lock(m_critSection);
  if(m_pAudioStream)
  {
    m_pAudioStream->SetResampleMode(mode);
  }
}

double CAudioSinkAE::GetClock()
{
  if (m_pClock)
    return (m_pClock->GetClock() + m_pClock->GetVsyncAdjust()) / DVD_TIME_BASE * 1000;
  else
    return 0.0;
}

double CAudioSinkAE::GetClockSpeed()
{
  if (m_pClock)
    return m_pClock->GetClockSpeed();
  else
    return 1.0;
}

CAEStreamInfo::DataType CAudioSinkAE::GetPassthroughStreamType(AVCodecID codecId,
                                                               int samplerate,
                                                               int profile)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_sampleRate = samplerate;
  format.m_streamInfo.m_type = CAEStreamInfo::DataType::STREAM_TYPE_NULL;
  switch (codecId)
  {
    case AV_CODEC_ID_AC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_EAC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_DTS:
      if (profile == AV_PROFILE_DTS_HD_HRA)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
      else if (profile == AV_PROFILE_DTS_HD_MA || profile == AV_PROFILE_DTS_HD_MA_X ||
               profile == AV_PROFILE_DTS_HD_MA_X_IMAX)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
      else
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_TRUEHD:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    default:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_NULL;
  }

  bool supports = CServiceBroker::GetActiveAE()->SupportsRaw(format);

  if (!supports && codecId == AV_CODEC_ID_DTS &&
      format.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_DTSHD_CORE &&
      CServiceBroker::GetActiveAE()->UsesDtsCoreFallback())
  {
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
    supports = CServiceBroker::GetActiveAE()->SupportsRaw(format);
  }

  if (supports)
    return format.m_streamInfo.m_type;
  else
    return CAEStreamInfo::DataType::STREAM_TYPE_NULL;
}
