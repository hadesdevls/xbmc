/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PAPlayer.h"

#include "FileItem.h"
#include "ICodec.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SystemClock.h"
#include "utils/AudioPlaybackTime.h"
#include "utils/log.h"
#include "video/Bookmark.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>

using namespace KODI;
using namespace std::chrono_literals;

#define TIME_TO_CACHE_NEXT_FILE 5000 /* 5 seconds before end of song, start caching the next song */
#define FAST_XFADE_TIME           80 /* 80 milliseconds */
#define MAX_SKIP_XFADE_TIME     2000 /* max 2 seconds crossfade on track skip */

namespace AudioTime = KODI::UTILS::AUDIO_TIME;

// PAP: Psycho-acoustic Audio Player
// Supporting all open  audio codec standards.
// First one being nullsoft's nsv audio decoder format

PAPlayer::PAPlayer(IPlayerCallback& callback)
  : IPlayer(callback), CThread("PAPlayer"), m_playbackSpeed(1), m_audioCallback(NULL)
{
  m_processInfo.reset(CProcessInfo::CreateInstance());
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
}

PAPlayer::~PAPlayer()
{
  CloseFile();
}

void PAPlayer::SoftStart(bool wait/* = false */)
{
  std::unique_lock lock(m_streamsLock);
  for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
  {
    StreamInfo* si = *itt;
    // The next song is already buffered but still belongs to the
    // gapless handoff or the scheduled crossfade.
    if (!si->m_started || si->m_fadeOutTriggered)
      continue;
    // The engine resumes it when the song before it has drained. Resumed here,
    // it would be heard over what is left of that one.
    if (si->m_isSlaved && !si->m_slavedTo->m_stream->IsDrained())
      continue;
    if (si->m_pausedSeek >= 0)
    {
      if (si->m_seekFrame >= 0 && !si->m_decoderLost)
        continue;
      // Without a decoder nothing can seek, and a paused stream never drains.
      if (si->m_decoderLost)
        si->m_stream->Flush();
      // An audio stream change has already primed the new stream here.
      si->m_pausedSeek = -1;
    }

    // Queue the ramp first. The mixer can run as soon as it sees Resume.
    si->m_stream->FadeVolume(0.0f, 1.0f, FAST_XFADE_TIME);
    si->m_stream->Resume();
  }

  if (wait)
  {
    /* wait for them to fade in */
    lock.unlock();
    CThread::Sleep(std::chrono::milliseconds(FAST_XFADE_TIME));
    lock.lock();

    /* be sure they have faded in */
    while(wait)
    {
      wait = false;
      for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
      {
        StreamInfo* si = *itt;
        if (si->m_stream->IsFading())
        {
          lock.unlock();
          wait = true;
          CThread::Sleep(1ms);
          lock.lock();
          break;
        }
      }
    }
  }
}

// The engine resumes a slaved stream when the one before it has drained,
// whether or not playback was paused meanwhile.
bool PAPlayer::StartsAfterDrain(const StreamInfo* si) const
{
  return si->m_isSlaved && std::ranges::find(m_finishing, si->m_slavedTo) != m_finishing.end();
}

void PAPlayer::SoftStop(bool wait/* = false */, bool close/* = true */)
{
  /* fade all the streams out fast for a nice soft stop */
  std::unique_lock lock(m_streamsLock);
  for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
  {
    StreamInfo* si = *itt;
    // An unstarted stream is paused. Its fade could never finish. Nor could that of a song
    // whose predecessor is still in the list, and stays there until the pause ends.
    if (si->m_started && si->m_stream && (close || !si->m_isSlaved || StartsAfterDrain(si)))
    {
      if (close || si->m_fadeOutTriggered)
        si->m_stream->FadeVolume(1.0f, 0.0f, FAST_XFADE_TIME);
      else
        si->m_stream->FadeOutForPause(FAST_XFADE_TIME);
    }

    if (close)
    {
      si->m_prepareTriggered  = true;
      si->m_playNextTriggered = true;
      si->m_fadeOutTriggered  = true;
    }
  }

  /* if we are going to wait for them to finish fading */
  if(wait)
  {
    // fail safe timer, do not wait longer than 1000ms
    XbmcThreads::EndTime<> timer(1000ms);

    /* wait for them to fade out */
    lock.unlock();
    CThread::Sleep(std::chrono::milliseconds(FAST_XFADE_TIME));
    lock.lock();

    /* be sure they have faded out */
    while(wait && !CServiceBroker::GetActiveAE()->IsSuspended() && !timer.IsTimePast())
    {
      wait = false;
      for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
      {
        StreamInfo* si = *itt;
        // The player thread is about to start this song, and fades it out (ProcessStream()).
        const bool starting =
            !close && si == m_currentStream && !si->m_started && StartsAfterDrain(si);
        if (starting || (si->m_started && si->m_stream && si->m_stream->IsFading()))
        {
          lock.unlock();
          wait = true;
          CThread::Sleep(1ms);
          lock.lock();
          break;
        }
      }
    }

    /* if we are not closing the streams, pause them */
    if (!close)
    {
      for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
      {
        StreamInfo* si = *itt;
        // A song that has faded out into the next one is silent now and drains. Paused, it would
        // never do so: the player waits for it to end, and the engine for it to go.
        if (si->m_stream && !si->m_fadeOutTriggered)
          si->m_stream->Pause();
      }
    }
  }
}

void PAPlayer::ReleaseCurrentStream()
{
  // A read can start before the handoff, with no successor ready to take the
  // ticket. A fading stream may still receive data but no longer owns playback.
  if (m_currentStream && m_currentStream->m_outputTicket)
  {
    CServiceBroker::GetDataCacheCore().SetPlayerAudioStarted(m_currentStream->m_outputTicket, false);
    m_currentStream->m_outputTicket = 0;
  }
  m_currentStream = nullptr;
}

void PAPlayer::CloseAllStreams(bool fade/* = true */)
{
  if (!fade)
  {
    std::unique_lock lock(m_streamsLock);
    ReleaseCurrentStream();
    while (!m_streams.empty())
    {
      StreamInfo* si = m_streams.front();
      m_streams.pop_front();

      if (si->m_stream)
      {
        CloseFileCB(*si);
        si->m_stream.reset();
      }

      si->m_decoder.Destroy();
      delete si;
    }

    while (!m_finishing.empty())
    {
      StreamInfo* si = m_finishing.front();
      m_finishing.pop_front();

      if (si->m_stream)
      {
        CloseFileCB(*si);
        si->m_stream.reset();
      }

      si->m_decoder.Destroy();
      delete si;
    }
  }
  else
  {
    SoftStop(false, true);
    std::unique_lock lock(m_streamsLock);
    ReleaseCurrentStream();
  }
}

bool PAPlayer::OpenFile(const CFileItem& file, const CPlayerOptions &options)
{
  m_defaultCrossfadeMS = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_MUSICPLAYER_CROSSFADE) * 1000;
  m_fullScreen = options.fullscreen;

  m_requestedAudioStream = -1;

  if (m_streams.size() > 1 || !m_defaultCrossfadeMS || m_isPaused)
  {
    CloseAllStreams(!m_isPaused);
    StopThread();
    if (m_isPaused)
    {
      // The old player thread has stopped. A fresh stream starts at
      // normal speed even when the caller reuses a paused player.
      m_isPaused = false;
      m_signalSpeedChange.store(false, std::memory_order_relaxed);
      m_playbackSpeed = 1;
      CDataCacheCore::GetInstance().SetSpeed(1.0, 1.0);
    }
  }

  {
    std::unique_lock lock(m_streamsLock);
    // A new playback request; the queue is no longer exhausted. Nothing else clears this, so
    // a reused player would otherwise carry it into the next song.
    m_isFinished = false;
  }
  // Hades: pending while the job exists (CPendingJobs, as QueueNextFile())
  CServiceBroker::GetJobManager()->Submit([=, this, pending = m_jobs.Begin()]()
                                          { QueueNextFileEx(file, false); }, CJob::PRIORITY_NORMAL);

  std::unique_lock lock(m_streamsLock);
  if (m_streams.size() == 2)
  {
    //do a short crossfade on trackskip, set to max 2 seconds for these prev/next transitions
    m_upcomingCrossfadeMS = std::min(m_defaultCrossfadeMS, (unsigned int)MAX_SKIP_XFADE_TIME);

    //start transition to next track
    StreamInfo* si = m_streams.front();
    si->m_playNextAtFrame  = si->m_framesSent; //start next track at current frame
    si->m_prepareTriggered = true; //next track is ready to go
  }
  lock.unlock();

  {
    // Hades: whether the thread plays this file, decided in one step with its own decision to end
    // (TakeOpensNoMore()). One that ends is waited for, and another one plays the file: the file
    // was lost before when the thread was ending as it was asked for (with crossfading on).
    std::unique_lock openLock(m_openSection);
    if (IsRunning() && !m_takingOpens)
    {
      openLock.unlock();
      StopThread();
      openLock.lock();
    }
    // (after the thread before it ended: its notifications are of the open before)
    m_openId = options.openId;
    if (!IsRunning())
    {
      m_takingOpens = true;
      Create();
    }

    /* trigger playback start */
    m_isPlaying = true;
    m_startEvent.Set();
  }

  // OnPlayBackStarted to be made only once. Callback processing may be slower than player process
  // so clear signal flag first otherwise async stream processing could also make callback
  m_signalStarted = false;
  m_callback.OnPlayBackStartedOf(options.openId, file);

  return true;
}

void PAPlayer::UpdateCrossfadeTime(const CFileItem& file)
{
  // we explicitly disable crossfading for audio cds
  if (MUSIC::IsCDDA(file))
    m_upcomingCrossfadeMS = 0;
  else
    m_upcomingCrossfadeMS = m_defaultCrossfadeMS = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_MUSICPLAYER_CROSSFADE) * 1000;

  if (m_upcomingCrossfadeMS)
  {
    if (!m_currentStream ||
        (file.HasMusicInfoTag() &&
         !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
             CSettings::SETTING_MUSICPLAYER_CROSSFADEALBUMTRACKS) &&
         m_currentStream->m_fileItem->HasMusicInfoTag() &&
         (!m_currentStream->m_fileItem->GetMusicInfoTag()->GetAlbum().empty()) &&
         (m_currentStream->m_fileItem->GetMusicInfoTag()->GetAlbum() ==
          file.GetMusicInfoTag()->GetAlbum()) &&
         (m_currentStream->m_fileItem->GetMusicInfoTag()->GetDiscNumber() ==
          file.GetMusicInfoTag()->GetDiscNumber()) &&
         (m_currentStream->m_fileItem->GetMusicInfoTag()->GetTrackNumber() ==
          file.GetMusicInfoTag()->GetTrackNumber() - 1)))
    {
      //do not crossfade when playing consecutive albumtracks
      m_upcomingCrossfadeMS = 0;
    }
  }
}

bool PAPlayer::QueueNextFile(const CFileItem &file)
{
  // Hades: pending while the job exists, also when the job manager refuses or cancels it
  // (CPendingJobs)
  CServiceBroker::GetJobManager()->Submit([this, file, pending = m_jobs.Begin()]()
                                          { QueueNextFileEx(file, true); }, CJob::PRIORITY_NORMAL);

  return true;
}

bool PAPlayer::QueueNextFileEx(const CFileItem& file, bool fadeIn, bool reopenCue)
{
  // ApplicationPlay clears the start offset when it gets StartPercent.
  // The library still identifies the song within the file by item_start.
  const double percent =
      file.HasProperty("StartPercent") ? file.GetProperty("StartPercent").asDouble() : -1.0;
  const int64_t cueStart =
      file.HasProperty("item_start") ? file.GetProperty("item_start").asInteger() : -1;
  const bool cuePercent = percent >= 0 && percent <= 100 && cueStart >= 0 &&
                          (!file.GetStartOffset() || file.GetStartOffset() == cueStart) &&
                          (file.GetEndOffset() > cueStart || (!file.GetEndOffset() && cueStart > 0));

  // The player can hand off or retire this decoder while a playlist job
  // runs. Decide whether to share it under the same lock as ProcessStreams.
  bool follows = false; // it goes on in the same file, without a fade
  {
    std::unique_lock lock(m_streamsLock);
    if (reopenCue && (m_abortReads || m_bStop || !m_streams.empty()))
      return false;
    if (m_currentStream)
    {
      // Consecutive songs can share a decoder only for the same source. The file name
      // alone omits the server, while a library path can differ for songs in one file.
      const auto& nextPath = file.GetDynPath();
      follows = !(cuePercent && percent > 0) && m_currentStream->m_prepareTriggered &&
                !m_currentStream->m_playNextTriggered && file.GetStartOffset() &&
                file.GetStartOffset() == m_currentStream->m_fileItem->GetEndOffset() &&
                !nextPath.empty() && nextPath == m_currentStream->m_fileItem->GetDynPath();
      // A stream has one ReplayGain. A song with another one needs a stream of its own.
      if (follows && (m_currentStream->m_audioFormat.m_dataFormat == AE_FMT_RAW ||
                      m_currentStream->m_decoder.HasSameReplayGain(file)))
      {
        m_currentStream->m_nextFileItem = std::make_unique<CFileItem>(file);
        m_upcomingCrossfadeMS = 0;
        return true;
      }
      m_currentStream->m_nextFileItem.reset();
    }
  }

  const auto openingFailed = [this, reopenCue](CFileItem& item)
  {
    if (m_abortReads)
      CLog::Log(LOGINFO, "PAPlayer::QueueNextFileEx - Opening given up: the player closes");
    else if (!reopenCue)
    {
      AdvancePlaylistOnError(item);
      m_callback.OnQueueNextItem();
    }
  };

  StreamInfo *si = new StreamInfo();
  si->m_fileItem = std::make_unique<CFileItem>(file);

  if (cuePercent)
    si->m_fileItem->SetStartOffset(cueStart);

  // Start stream at zero offset
  si->m_startOffset = 0;
  //File item start offset defines where in song to resume
  int64_t resumeMs = si->m_fileItem->GetStartOffset();

  // Music from cuesheet => "item_start" and offset match
  // Start offset defines where this song starts in file of multiple songs
  if (cueStart >= 0 && cueStart == si->m_fileItem->GetStartOffset())
  {
    // Start stream at offset from cuesheet
    si->m_startOffset = si->m_fileItem->GetStartOffset();
    resumeMs = 0; // No resume point
  }

  // Start decoding at the requested point before priming the output.
  int64_t initialTime = cuePercent ? AudioTime::CuePosition(cueStart, file.GetEndOffset(), percent)
                                   : si->m_startOffset;
  if (!si->m_decoder.Create(file, initialTime, m_preferredAudioStream, &m_abortReads))
  {
    CLog::Log(LOGWARNING, "PAPlayer::QueueNextFileEx - Failed to create the decoder");

    openingFailed(*si->m_fileItem);
    delete si;
    return false;
  }

  if (cuePercent && percent > 0)
  {
    if (!si->m_decoder.CanSeek())
      initialTime = cueStart;
    else if (!file.GetEndOffset())
    {
      // The last track may have no end until the decoder knows the file length.
      const int64_t target = AudioTime::CuePosition(cueStart, si->m_decoder.TotalTime(), percent);
      if (target > cueStart && si->m_decoder.Seek(target))
        initialTime = target;
    }
  }

  si->m_decoder.PrepareCue(*si->m_fileItem, initialTime);

  /* decode until there is data-available */
  si->m_decoder.Start();
  while (si->m_decoder.GetDataSize() == 0)
  {
    int status = si->m_decoder.GetStatus();
    if (status == STATUS_ENDED || status == STATUS_NO_FILE ||
        (reopenCue && (m_abortReads || m_bStop)) ||
        si->m_decoder.ReadSamples(PACKET_SIZE) == RET_ERROR)
    {
      CLog::Log(LOGINFO, "PAPlayer::QueueNextFileEx - Error reading samples");

      si->m_decoder.Destroy();
      openingFailed(*si->m_fileItem);
      delete si;
      return false;
    }

    /* yield our time so that the main PAP thread doesn't stall */
    CThread::Sleep(1ms);
  }

  // set m_upcomingCrossfadeMS depending on type of file and user settings
  UpdateCrossfadeTime(*si->m_fileItem);
  if (follows)
    m_upcomingCrossfadeMS = 0;

  /* init the streaminfo struct */
  si->m_audioStream = si->m_decoder.GetStreamIndex();
  si->m_audioFormat = si->m_decoder.GetFormat();
  // si->m_startOffset already initialized
  si->m_endOffset = file.GetEndOffset();
  si->m_bytesPerSample = CAEUtil::DataFormatToBits(si->m_audioFormat.m_dataFormat) >> 3;
  si->m_bytesPerFrame = si->m_bytesPerSample * si->m_audioFormat.m_channelLayout.Count();
  si->m_started = false;
  si->m_finishing = false;
  si->m_framesSent = initialTime > si->m_startOffset
                         ? AudioTime::FrameForPosition(initialTime - si->m_startOffset,
                                                       si->m_audioFormat.m_sampleRate)
                         : 0;
  si->SetPcmInterval(initialTime);
  si->m_seekNextAtFrame = 0;
  si->m_seekFrame = -1;
  si->m_stream = NULL;
  si->m_volume = (fadeIn && m_upcomingCrossfadeMS) ? 0.0f : 1.0f;
  si->m_fadeOutTriggered = false;
  si->m_isSlaved = false;
  si->m_slavedTo = nullptr;

  si->m_decoderTotal = si->m_decoder.TotalTime();
  const int64_t streamTotalTime = AudioTime::TrackDuration(
      si->m_startOffset, si->m_endOffset ? si->m_endOffset : si->m_decoderTotal);

  // Seek to a resume point
  if (percent > 0 && percent <= 100)
  {
    if (!cuePercent)
    {
      const double target = std::trunc(streamTotalTime * (percent / 100.0));
      si->m_seekFrame = AudioTime::FrameForPosition(target, si->m_audioFormat.m_sampleRate);
    }
  }
  else if (resumeMs > 0)
    si->m_seekFrame = AudioTime::FrameForPosition(resumeMs, si->m_audioFormat.m_sampleRate);
  else if (si->m_fileItem->HasProperty("audiobook_bookmark"))
    si->m_seekFrame = AudioTime::FrameForPosition(
        si->m_fileItem->GetProperty("audiobook_bookmark").asInteger(), si->m_audioFormat.m_sampleRate);

  si->m_prepareNextAtFrame = 0;
  // cd drives don't really like it to be crossfaded or prepared
  if (!MUSIC::IsCDDA(file))
  {
    if (streamTotalTime >= TIME_TO_CACHE_NEXT_FILE + m_defaultCrossfadeMS)
      si->m_prepareNextAtFrame = AudioTime::WholeFrames(
          streamTotalTime - TIME_TO_CACHE_NEXT_FILE - m_defaultCrossfadeMS,
          si->m_audioFormat.m_sampleRate);
  }

  if (m_currentStream && ((m_currentStream->m_audioFormat.m_dataFormat == AE_FMT_RAW) || (si->m_audioFormat.m_dataFormat == AE_FMT_RAW)))
  {
    CLog::Log(LOGDEBUG,
              "PAPlayer::QueueNextFileEx - Waiting for the {} raw stream to drain before the next "
              "track starts",
              m_currentStream->m_audioFormat.m_dataFormat == AE_FMT_RAW ? "current" : "next");
    m_currentStream->m_prepareTriggered = false;
    m_currentStream->m_waitOnDrain = true;
    m_currentStream->m_prepareNextAtFrame = 0;
    si->m_decoder.Destroy();
    delete si;
    return false;
  }

  si->m_prepareTriggered = false;
  si->m_playNextAtFrame = 0;
  si->m_playNextTriggered = false;
  si->m_waitOnDrain = false;

  if (!PrepareStream(si) || (reopenCue && !si->m_outputAccepted))
  {
    CLog::Log(LOGINFO, "PAPlayer::QueueNextFileEx - Error preparing stream");

    si->m_decoder.Destroy();
    openingFailed(*si->m_fileItem);
    delete si;
    return false;
  }

  /* add the stream to the list */
  std::unique_lock lock(m_streamsLock);
  if (reopenCue && (m_abortReads || m_bStop || !m_streams.empty()))
  {
    delete si;
    return false;
  }
  // Gapless, unless they crossfade: the engine resumes this stream when the one before it has
  // drained. Only now, because that one can end while this one is still read, and a stream that
  // already plays never fills its buffer. A song that the listener opens (no fadeIn) does not wait
  // for the end of the last one.
  StreamInfo* before = m_currentStream;
  if (!before && fadeIn && !m_finishing.empty())
    before = m_finishing.back();
  if (before && !m_upcomingCrossfadeMS)
  {
    before->m_stream->RegisterSlave(si->m_stream.get());
    if (before->m_stream->IsDrained())
    {
      // Too late: ProcessStream() starts it
      before->m_stream->RegisterSlave(nullptr);
      si->m_stream->Pause();
    }
    else
    {
      CLog::Log(LOGDEBUG,
                "PAPlayer::QueueNextFileEx - Slaved to the stream before it, for a gapless start");
      si->m_isSlaved = true;
      si->m_slavedTo = before;
    }
  }
  m_streams.push_back(si);
  //update the current stream to start playing the next track at the correct frame.
  UpdateStreamInfoPlayNextAtFrame(m_currentStream, m_upcomingCrossfadeMS);

  return true;
}

// The playback clock rounds up to display the requested millisecond.
// Count whole samples between file positions separately. Adjacent songs
// then meet at the same sample, even after a seek at 44.1 kHz.
void PAPlayer::StreamInfo::SetPcmInterval(int64_t position)
{
  m_pcmFramesLeft = -1;
  if (m_endOffset > 0 && m_audioFormat.m_dataFormat != AE_FMT_RAW)
  {
    const unsigned int rate = m_audioFormat.m_sampleRate;
    m_pcmFramesLeft = std::max<int64_t>(
        0, AudioTime::WholeFrames(m_endOffset, rate) - AudioTime::WholeFrames(position, rate));
  }
}

void PAPlayer::UpdateStreamInfoPlayNextAtFrame(StreamInfo *si, unsigned int crossFadingTime)
{
  // if no crossfading or cue sheet, wait for eof
  if (si && (crossFadingTime || si->m_endOffset))
  {
    const int64_t streamTotalTime = AudioTime::TrackDuration(
        si->m_startOffset, si->m_endOffset ? si->m_endOffset : si->m_decoder.TotalTime());
    const int64_t start = streamTotalTime < crossFadingTime ? streamTotalTime / 2
                                                            : streamTotalTime - crossFadingTime;
    si->m_playNextAtFrame = AudioTime::WholeFrames(start, si->m_audioFormat.m_sampleRate);
  }
}

inline bool PAPlayer::PrepareStream(StreamInfo *si)
{
  /* if we have a stream we are already prepared */
  if (si->m_stream)
    return true;

  /* get a paused stream */
  AEAudioFormat format = si->m_audioFormat;
  si->m_stream = CServiceBroker::GetActiveAE()->MakeStream(
    format,
    AESTREAM_PAUSED
  );

  if (!si->m_stream)
  {
    CLog::Log(LOGDEBUG, "PAPlayer::PrepareStream - Failed to get IAEStream");
    return false;
  }

  si->m_stream->SetVolume(si->m_volume);
  float peak = 1.0;
  float gain = si->m_decoder.GetReplayGain(peak);
  if (peak * gain <= 1.0f)
    // No clipping protection needed
    si->m_stream->SetReplayGain(gain);
  else if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_MUSICPLAYER_REPLAYGAINAVOIDCLIPPING))
    // Normalise volume reducing replaygain to avoid needing clipping protection, plays file at lower level
    si->m_stream->SetReplayGain(1.0f / fabs(peak));
  else
    // Clipping protection (when enabled in AE) by audio limiting, applied just where needed
    si->m_stream->SetAmplification(gain);

  /* fill the stream's buffer */
  while (si->m_pcmFramesLeft != 0 && si->m_stream->IsBuffering())
  {
    int status = si->m_decoder.GetStatus();
    if (status == STATUS_ENDED   ||
        status == STATUS_NO_FILE ||
        si->m_decoder.ReadSamples(PACKET_SIZE) == RET_ERROR)
    {
      CLog::Log(LOGINFO, "PAPlayer::PrepareStream - Stream Finished");
      break;
    }

    if (!QueueData(si))
      break;

    /* yield our time so that the main PAP thread doesn't stall */
    CThread::Sleep(1ms);
  }

  CLog::Log(LOGINFO, "PAPlayer::PrepareStream - Ready");

  return true;
}

bool PAPlayer::CloseFile(bool reopen)
{
  // Hades: first end the reads that wait for their source: the player's thread reads under
  // m_streamsLock (ProcessStreams()), which SoftStop() and CloseAllStreams() take, and an open
  // still under way (QueueNextFileEx()) is waited for below. A source that sends nothing (an
  // AirTunes session without audio yet) would hold the application thread here for minutes.
  m_abortReads = true;

  if (reopen)
    CServiceBroker::GetActiveAE()->KeepConfiguration(3000);

  if (!m_isPaused)
    SoftStop(true, true);
  CloseAllStreams(false);

  /* wait for the thread to terminate */
  StopThread(true);//true - wait for end of thread

  // wait for any pending jobs to complete (Hades: or to be let go, CPendingJobs)
  m_jobs.WaitForNone();
  // no decoder reads now: the next file of this player reads as usual
  m_abortReads = false;
  CServiceBroker::GetDataCacheCore().ResetForPlayer(this);
  return true;
}

void PAPlayer::Process()
{
  if (!m_startEvent.Wait(100ms))
  {
    CLog::Log(LOGDEBUG, "PAPlayer::Process - Failed to receive start event");
    // (Hades: unless a file was asked for meanwhile)
    if (TakeOpensNoMore())
      return;
  }

  CLog::Log(LOGDEBUG, "PAPlayer::Process - Playback started");
  // Hades: the loop plays until nothing more is to be played; a file asked for as it ends is
  // played too (TakeOpensNoMore())
  do
    PlayLoop();
  while (!TakeOpensNoMore());
}

bool PAPlayer::TakeOpensNoMore()
{
  // Hades: decided in one step with OpenFile(): a file that it gave to this thread meanwhile is
  // played (the loop again); one asked for after waits for this thread to end
  std::unique_lock lock(m_openSection);
  if (m_isPlaying && !m_bStop)
    return false;
  m_takingOpens = false;
  m_isPlaying = false;
  return true;
}

void PAPlayer::PlayLoop()
{
  while(m_isPlaying && !m_bStop)
  {
    /* this needs to happen outside of any locks to prevent deadlocks */
    // Take the notification before calling out. A speed change during
    // the callback belongs to the next pass. Only write on a change.
    if (m_signalSpeedChange.load(std::memory_order_relaxed) &&
        m_signalSpeedChange.exchange(false, std::memory_order_acquire))
      m_callback.OnPlayBackSpeedChanged(m_playbackSpeed);

    double freeBufferTime = 0.0;
    ProcessStreams(freeBufferTime);

    // if none of our streams wants at least 10ms of data, we sleep
    if (freeBufferTime < 0.01)
    {
      CThread::Sleep(10ms);
    }

    if (m_newForcedPlayerTime.load(std::memory_order_relaxed) != -1)
      ApplyPendingTime();
    if (m_newForcedTotalTime.load(std::memory_order_relaxed) != -1)
      ApplyPendingDuration();

    GetTimeInternal(); //update for GUI
  }
  // (Hades: m_isPlaying is cleared by TakeOpensNoMore())
}

inline void PAPlayer::ProcessStreams(double &freeBufferTime)
{
  std::unique_lock sharedLock(m_streamsLock);
  if (m_isFinished && m_streams.empty() && m_finishing.empty())
  {
    m_isPlaying = false;
    freeBufferTime = 1.0;
    return;
  }

  /* destroy any drained streams */
  for (auto itt = m_finishing.begin(); itt != m_finishing.end();)
  {
    StreamInfo* si = *itt;
    if (si->m_stream->IsDrained())
    {
      itt = m_finishing.erase(itt);
      CloseFileCB(*si);

      for (StreamInfo* remaining : m_streams)
      {
        if (remaining->m_slavedTo == si)
        {
          remaining->m_isSlaved = false;
          remaining->m_slavedTo = nullptr;
          // The engine has resumed it. SoftStop() still has to wait for its fade before that.
          if (m_playbackSpeed == 0 && !m_fadingToPause)
            remaining->m_stream->Pause();
        }
      }

      auto next = si->m_decoderLost ? std::move(si->m_nextFileItem) : nullptr;
      delete si;

      CLog::Log(LOGDEBUG, "PAPlayer::ProcessStreams - Stream Freed");

      // The playlist already supplied this cut. Reopen it once, after the
      // old output has drained and without holding the lock during reads.
      if (next && m_streams.empty() && !m_abortReads && !m_bStop)
      {
        sharedLock.unlock();
        if (!QueueNextFileEx(*next, false, true))
        {
          sharedLock.lock();
          // A normal end would ask the application to play this cut again.
          if (m_streams.empty() && !m_abortReads)
            m_isPlaying = false;
        }
        return;
      }
    }
    else
      ++itt;
  }

  sharedLock.unlock();
  std::unique_lock lock(m_streamsLock);

  /* apply any pending audio stream change before we touch the streams again */
  ProcessAudioStreamChange(lock);

  for(StreamList::iterator itt = m_streams.begin(); itt != m_streams.end(); ++itt)
  {
    StreamInfo* si = *itt;
    if (!m_currentStream && !si->m_started)
    {
      m_currentStream = si;
      UpdateGUIData(si); //update for GUI

      // The track was queued before the listener's choice was made, so ask for it now
      if (si->m_audioStream != m_preferredAudioStream)
        QueueAudioStreamRequest(m_preferredAudioStream);
    }
    // A pause keeps the song that it finds playing, also one that has just given way to the next.
    // Only one that has faded out into the next leaves during it.
    const bool finished = si->m_playNextTriggered && si->m_stream && !si->m_stream->IsFading() &&
                          (m_playbackSpeed != 0 || si->m_fadeOutTriggered);
    /* if the stream is finishing */
    if (finished || !ProcessStream(si, freeBufferTime))
    {
      if (!si->m_prepareTriggered)
      {
        if (si->m_waitOnDrain)
        {
          si->m_stream->Drain(true);
          si->m_waitOnDrain = false;
        }
        si->m_prepareTriggered = true;
        // Hades: a stream that ends because the player closes (CloseFile() ended its reads)
        // queues nothing
        if (!m_abortReads)
          m_callback.OnQueueNextItem();
      }

      /* remove the stream */
      itt = m_streams.erase(itt);
      /* if its the current stream */
      if (si == m_currentStream)
      {
        /* if it was the last stream */
        if (itt == m_streams.end())
        {
          /* if it didn't trigger the next queue item */
          if (!si->m_prepareTriggered)
          {
            if (si->m_waitOnDrain)
            {
              si->m_stream->Drain(true);
              si->m_waitOnDrain = false;
            }
            m_callback.OnQueueNextItem();
            si->m_prepareTriggered = true;
          }
          ReleaseCurrentStream();
        }
        else
        {
          m_currentStream = *itt;
          UpdateGUIData(*itt); //update for GUI

          if ((*itt)->m_audioStream != m_preferredAudioStream)
            QueueAudioStreamRequest(m_preferredAudioStream);
        }
      }

      /* unregister the audio callback */
      si->m_stream->UnRegisterAudioCallback();
      si->m_decoder.Destroy();
      si->m_stream->Drain(false);
      m_finishing.push_back(si);
      return;
    }

    if (!si->m_started)
      continue;

    // is it time to prepare the next stream?
    if (si->m_prepareNextAtFrame > 0 && !si->m_prepareTriggered && si->m_framesSent >= si->m_prepareNextAtFrame)
    {
      si->m_prepareTriggered = true;
      m_callback.OnQueueNextItem();
    }

    // it is time to start playing the next stream? (not while a pause fades this one out)
    if (m_playbackSpeed != 0 && si->m_playNextAtFrame > 0 && !si->m_playNextTriggered &&
        !si->m_nextFileItem && si->m_framesSent >= si->m_playNextAtFrame &&
        (m_upcomingCrossfadeMS || si->m_pcmFramesLeft <= 0))
    {
      if (!si->m_prepareTriggered)
      {
        si->m_prepareTriggered = true;
        m_callback.OnQueueNextItem();
      }

      if (!m_isFinished)
      {
        if (m_upcomingCrossfadeMS)
        {
          si->m_stream->FadeVolume(1.0f, 0.0f, m_upcomingCrossfadeMS);
          si->m_fadeOutTriggered = true;
        }
        ReleaseCurrentStream();

        /* unregister the audio callback */
        si->m_stream->UnRegisterAudioCallback();
      }

      si->m_playNextTriggered = true;
    }
  }
}

inline bool PAPlayer::ProcessStream(StreamInfo *si, double &freeBufferTime)
{
  const bool fadingToPause = m_fadingToPause;

  /* if playback needs to start on this stream, do it */
  // During a pause it waits for the resume. The engine starts a slaved one regardless, once the
  // song before it has drained: that one is faded out as the others.
  if (si == m_currentStream && !si->m_started &&
      (m_playbackSpeed != 0 || (fadingToPause && StartsAfterDrain(si))))
  {
    si->m_started = true;
    si->m_stream->RegisterAudioCallback(m_audioCallback);
    if (!si->m_isSlaved)
      si->m_stream->Resume();
    if (si->m_outputAccepted)
      CServiceBroker::GetDataCacheCore().SetPlayerAudioStarted(si->m_outputTicket, true);
    if (m_playbackSpeed == 0)
      si->m_stream->FadeOutForPause(FAST_XFADE_TIME);
    else
      si->m_stream->FadeVolume(0.0f, 1.0f, m_upcomingCrossfadeMS);
    if (m_signalStarted)
      m_callback.OnPlayBackStartedOf(m_openId, *si->m_fileItem);
    m_signalStarted = true;
    if (m_fullScreen)
    {
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
      m_fullScreen = false;
    }
    m_callback.OnAVStartedOf(m_openId, *si->m_fileItem);
  }

  /* if we have not started yet and the stream has been primed */
  unsigned int space = si->m_stream->GetSpace();
  if (!si->m_started && (!space || si->m_pcmFramesLeft == 0))
    return true;

  // Hades: nothing is fed at speed 0, but while a pause fades the streams out: then they are fed
  // as at normal speed, without the moves of fast forward and rewind (at speed 0 they would go back
  // a second every half second, and resume playback at the start of the track); a seek asked for
  // meanwhile waits until the pause is done
  if (!m_playbackSpeed && !fadingToPause)
    return true;

  if (si->m_decoderLost)
    return false;

  /* see if it is time yet to FF/RW or a direct seek */
  if (!fadingToPause && !si->m_playNextTriggered && ((m_playbackSpeed != 1 && si->m_framesSent >= si->m_seekNextAtFrame) || si->m_seekFrame > -1))
  {
    int64_t time = (int64_t)0;
    /* if its a direct seek */
    if (si->m_seekFrame > -1)
    {
      const unsigned int rate = si->m_audioFormat.m_sampleRate;
      time = static_cast<int64_t>(AudioTime::Milliseconds(si->m_seekFrame, rate));
      const int64_t end = si->m_endOffset ? si->m_endOffset : si->m_decoder.TotalTime();
      const int64_t position =
          AudioTime::TrackPosition(time - si->m_startOffset,
                                   AudioTime::TrackDuration(si->m_startOffset, end));
      time = si->m_startOffset + position;
      si->m_framesSent = AudioTime::FrameForPosition(time - si->m_startOffset, rate);
      si->m_seekFrame = -1;
      si->m_seekNextAtFrame = 0;
      // Another seek can arrive before the next clock update. Neither it nor
      // the application should see a file offset or a prepared track's time.
      if (si == m_currentStream)
      {
        m_playerGUIData.m_time = position;
        CDataCacheCore::GetInstance().SetPlayTimes(0, position, 0, m_playerGUIData.m_totalTime);
      }
    }
    /* if its FF/RW */
    else
    {
      // Use a signed product for rewind, even though the sample rate is unsigned.
      const unsigned int rate = si->m_audioFormat.m_sampleRate;
      si->m_framesSent += static_cast<int64_t>(rate) * (m_playbackSpeed - 1);
      si->m_seekNextAtFrame = si->m_framesSent + rate / 2;
      time = static_cast<int64_t>(AudioTime::Milliseconds(si->m_framesSent, rate)) +
             si->m_startOffset;
    }

    /* if we are seeking back before the start of the track start normal playback */
    if (time < si->m_startOffset || si->m_framesSent < 0)
    {
      time = si->m_startOffset;
      si->m_framesSent      = 0;
      si->m_seekNextAtFrame = 0;
      SetSpeed(1);
    }

    if (si->m_decoder.Seek(time))
      si->m_decoder.PrepareCue(*si->m_fileItem, time);
    si->SetPcmInterval(time);
    if (si->m_pausedSeek >= 0)
    {
      si->m_pausedSeek = -1;
      si->m_stream->Flush();
      si->m_stream->FadeVolume(0.0f, 1.0f, FAST_XFADE_TIME);
      si->m_stream->Resume();
    }
  }

  // A short song may be entirely in the priming buffer, or have no
  // prefetch point. Ask while this stream can still take the next song.
  if (si == m_currentStream && !si->m_prepareTriggered && !si->m_waitOnDrain &&
      si->m_pcmFramesLeft >= 0 &&
      (!si->m_prepareNextAtFrame || si->m_pcmFramesLeft == 0) && !m_abortReads &&
      !MUSIC::IsCDDA(*si->m_fileItem))
  {
    si->m_prepareTriggered = true;
    m_callback.OnQueueNextItem();
    if (si->m_pcmFramesLeft == 0 && !si->m_nextFileItem && !m_isFinished)
      return true;
  }

  int status = si->m_decoder.GetStatus();
  if (si->m_pcmFramesLeft == 0 || status == STATUS_ENDED || status == STATUS_NO_FILE ||
      si->m_decoder.ReadSamples(PACKET_SIZE) == RET_ERROR ||
      (si->m_endOffset && si->m_audioFormat.m_dataFormat == AE_FMT_RAW &&
       si->m_framesSent >= AudioTime::WholeFrames(si->m_endOffset - si->m_startOffset,
                                                  si->m_audioFormat.m_sampleRate)))
  {
    if (si == m_currentStream && si->m_nextFileItem)
    {
      CloseFileCB(*si);

      // update current stream with info of next track
      si->m_startOffset = si->m_nextFileItem->GetStartOffset();
      if (si->m_nextFileItem->GetEndOffset())
        si->m_endOffset = si->m_nextFileItem->GetEndOffset();
      else
        si->m_endOffset = 0;
      si->m_framesSent = 0;
      si->SetPcmInterval(si->m_startOffset);
      si->m_decoder.ContinueCue(*si->m_nextFileItem, si->m_pcmFramesLeft);

      *si->m_fileItem = *si->m_nextFileItem;
      si->m_nextFileItem.reset();

      const int64_t streamTotalTime = AudioTime::TrackDuration(
          si->m_startOffset, si->m_endOffset ? si->m_endOffset : si->m_decoder.TotalTime());

      // calculate time when to prepare next stream
      si->m_prepareNextAtFrame = 0;
      if (streamTotalTime >= TIME_TO_CACHE_NEXT_FILE + m_defaultCrossfadeMS)
        si->m_prepareNextAtFrame = AudioTime::WholeFrames(
            streamTotalTime - TIME_TO_CACHE_NEXT_FILE - m_defaultCrossfadeMS,
            si->m_audioFormat.m_sampleRate);

      si->m_prepareTriggered = false;
      si->m_playNextAtFrame = 0;
      si->m_playNextTriggered = false;
      si->m_seekNextAtFrame = 0;

      // Adjacent PCM tracks keep this stream. Arm a handoff only when
      // QueueNextFileEx actually adds another stream.
      if (si->m_audioFormat.m_dataFormat == AE_FMT_RAW)
        UpdateStreamInfoPlayNextAtFrame(m_currentStream, m_upcomingCrossfadeMS);

      UpdateGUIData(si);
      if (m_signalStarted)
        m_callback.OnPlayBackStartedOf(m_openId, *si->m_fileItem);
      m_signalStarted = true;
      m_callback.OnAVStartedOf(m_openId, *si->m_fileItem);
    }
    else
    {
      // Its end belongs to playback after the pause, and starts the next song.
      if (m_playbackSpeed == 0)
        return true;
      CLog::Log(LOGINFO, "PAPlayer::ProcessStream - Stream Finished");
      return false;
    }
  }

  if (!QueueData(si))
    return false;

  /* update free buffer time if we are running */
  if (si->m_started)
  {
    if (si->m_stream->IsBuffering())
      freeBufferTime = 1.0;
    else
    {
      double free_space;
      if (si->m_audioFormat.m_dataFormat != AE_FMT_RAW)
        free_space = (double)(si->m_stream->GetSpace() / si->m_bytesPerSample) / si->m_audioFormat.m_sampleRate;
      else
      {
        free_space = static_cast<double>(si->m_stream->GetSpace()) *
                     si->m_audioFormat.m_streamInfo.GetDuration() / 1000;
      }

      freeBufferTime = std::max(freeBufferTime , free_space);
    }
  }

  return true;
}

bool PAPlayer::QueueData(StreamInfo *si)
{
  unsigned int space = si->m_stream->GetSpace();
  bool accepted = false;

  if (si->m_audioFormat.m_dataFormat != AE_FMT_RAW)
  {
    const unsigned int channels = si->m_audioFormat.m_channelLayout.Count();
    if (!channels || !si->m_bytesPerSample)
      return false;

    if (!si->m_decoder.ApplyCue(si->m_pcmFramesLeft))
      return true;

    const unsigned int samples =
        std::min(si->m_decoder.GetDataSize(), space / si->m_bytesPerSample);
    unsigned int frames = samples / channels;
    // Leave the rest of the packet in the decoder for the next song.
    if (si->m_pcmFramesLeft >= 0 && si->m_pcmFramesLeft < frames)
      frames = static_cast<unsigned int>(si->m_pcmFramesLeft);
    if (!frames)
      return true;

    const uint8_t* data = si->m_decoder.PeekData(frames * channels);
    if (!data)
    {
      CLog::Log(LOGERROR, "PAPlayer::QueueData - Failed to get data from the decoder");
      return false;
    }

    // Hades: the levels of a downmix of the track (ICodec::GetDownmixLevels()); none: the engine's own
    IAEStream::ExtData ext;
    const ICodec* codec = si->m_decoder.GetCodec();
    ext.hasDownmix = codec && codec->GetDownmixLevels(ext.centerMixLevel, ext.surroundMixLevel);
    unsigned int added = si->m_stream->AddData(&data, 0, frames, ext.hasDownmix ? &ext : nullptr);
    if (added > frames || (added && !si->m_decoder.ConsumeData(added * channels)))
      return false;
    accepted = added > 0;
    si->m_framesSent += added;
    if (si->m_pcmFramesLeft >= 0)
      si->m_pcmFramesLeft -= added;
  }
  else
  {
    if (!space)
      return true;

    int size;
    uint8_t *data = si->m_decoder.GetRawData(size);
    if (data && size)
    {
      int added = si->m_stream->AddData(&data, 0, size, nullptr);
      if (added != size)
      {
        CLog::Log(LOGERROR, "PAPlayer::QueueData - unknown error");
        return false;
      }

      accepted = added > 0;
      const auto& info = si->m_audioFormat.m_streamInfo;
      si->m_framesSent += AudioTime::PacketFrames(info.GetDuration(), info.m_sampleRate);
    }
  }

  // A seek also changes m_framesSent. Only AddData can establish that the stream
  // has taken audio. A queued song waits until it becomes the one playing.
  if (accepted && !si->m_outputAccepted)
  {
    si->m_outputAccepted = true;
    if (si->m_started && si->m_outputTicket)
      CServiceBroker::GetDataCacheCore().SetPlayerAudioStarted(si->m_outputTicket, true);
  }

  const ICodec* codec = si->m_decoder.GetCodec();
  m_playerGUIData.m_cacheLevel.store(codec ? codec->GetCacheLevel() : 0, std::memory_order_relaxed);

  return true;
}

void PAPlayer::OnExit()
{
  //@todo signal OnPlayBackError if there was an error on last stream
  // (Hades: of the open this thread played: OpenFile() names the next one after it ended)
  if (m_isFinished && !m_bStop)
    m_callback.OnPlayBackEndedOf(m_openId);
  else
    m_callback.OnPlayBackStoppedOf(m_openId);
}

void PAPlayer::OnNothingToQueueNotify()
{
  m_isFinished = true;
}

bool PAPlayer::IsPlaying() const
{
  return m_isPlaying;
}

void PAPlayer::Pause()
{
  if (m_isPaused)
  {
    SetSpeed(1);
  }
  else
  {
    SetSpeed(0);
  }
}

void PAPlayer::SetVolume(float volume)
{

}

void PAPlayer::SetDynamicRangeCompression(long drc)
{

}

void PAPlayer::SetSpeed(float speed)
{
  // Hades: a pause fades the streams out with what the thread feeds them meanwhile, until they are
  // paused (m_fadingToPause, ProcessStream()). At speed 0 the thread fed them nothing, and a stream
  // holds at most two periods of the output that the engine has not mixed: one, less than the fade,
  // from the time the engine takes a period until the thread has caught up. A pause there faded out
  // only as far as the sound went: the fade was cut short, it never ended, so this waited for
  // SoftStop()'s fail-safe of a second, and the engine flushed the stream, as it does with one
  // still fading. (Set before the speed: the thread never sees a pause without it.)
  if (static_cast<int>(speed) == 0 && !m_isPaused)
    m_fadingToPause = true;
  // Publish the new speed and choose which streams to restart together.
  // Otherwise the player thread can finish a seek before SoftStart sees it.
  std::unique_lock resumeLock(m_streamsLock, std::defer_lock);
  if (static_cast<int>(speed) != 0 && m_isPaused)
    resumeLock.lock();
  m_playbackSpeed = static_cast<int>(speed);
  CDataCacheCore::GetInstance().SetSpeed(1.0, speed);
  if (resumeLock.owns_lock())
  {
    m_isPaused = false;
    SoftStart();
    resumeLock.unlock();
    m_callback.OnPlayBackResumed();
  }
  else if (m_playbackSpeed == 0 && !m_isPaused)
  {
    m_isPaused = true;
    SoftStop(true, false);
    m_fadingToPause = false;
    m_callback.OnPlayBackPaused();
  }
  m_signalSpeedChange.store(true, std::memory_order_release);
}

int64_t PAPlayer::GetTimeInternal()
{
  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream || !m_currentStream->m_audioFormat.m_sampleRate)
    return 0;

  if (m_currentStream->m_pausedSeek >= 0)
    return m_currentStream->m_pausedSeek;

  const double delay = m_currentStream->m_stream ? m_currentStream->m_stream->GetDelay() : 0.0;
  const double time = AudioTime::Milliseconds(m_currentStream->m_framesSent,
                                               m_currentStream->m_audioFormat.m_sampleRate, delay);

  m_playerGUIData.m_time = (int64_t)time; //update for GUI
  CDataCacheCore::GetInstance().SetPlayTimes(0, time, 0, m_playerGUIData.m_totalTime);

  return (int64_t)time;
}

void PAPlayer::ApplyPendingDuration()
{
  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream)
    return;

  const int64_t time = m_newForcedTotalTime.exchange(-1, std::memory_order_relaxed);
  if (time == -1)
    return;

  m_currentStream->m_decoder.SetTotalTime(time);
  UpdateGUIData(m_currentStream, true);
}

void PAPlayer::ApplyPendingTime()
{
  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream)
    return;

  const unsigned int rate = m_currentStream->m_audioFormat.m_sampleRate;
  if (!rate)
    return;

  const int64_t time = m_newForcedPlayerTime.exchange(-1, std::memory_order_relaxed);
  if (time == -1)
    return;

  const double delay = m_currentStream->m_stream ? m_currentStream->m_stream->GetDelay() : 0.0;
  const int64_t frames = AudioTime::FrameForPosition(time, rate, delay);
  if (frames >= 0)
    m_currentStream->m_framesSent = frames;
}

void PAPlayer::SetTime(int64_t time)
{
  m_newForcedPlayerTime.store(time, std::memory_order_relaxed);
}

int64_t PAPlayer::GetTotalTime64()
{
  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream)
    return 0;

  int64_t total = m_currentStream->m_decoder.TotalTime();
  if (m_currentStream->m_endOffset)
    total = m_currentStream->m_endOffset;
  return AudioTime::TrackDuration(m_currentStream->m_startOffset, total);
}

void PAPlayer::SetTotalTime(int64_t time)
{
  m_newForcedTotalTime.store(time, std::memory_order_relaxed);
}

int PAPlayer::GetCacheLevel() const
{
  return m_playerGUIData.m_cacheLevel.load(std::memory_order_relaxed);
}

void PAPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  std::unique_lock lock(m_streamsLock);

  // A prepared track is available to the stream list, but its decoder is not playing yet.
  const StreamInfo* si = index == CURRENT_STREAM ? m_currentStream : PlayingStream();
  if (!si)
  {
    info = {};
    return;
  }

  if (index == CURRENT_STREAM)
    index = si->m_audioStream;

  // Language, name and codec description are only known to the demuxer, so get from decoder
  si->m_decoder.GetStreamInfo(index, info);

  if (index != si->m_audioStream)
    return;

  // A numbered query can also name a prepared track, including a file whose
  // decoder supplies no stream list. Its format is not in the GUI cache yet.
  if (si != m_currentStream || !si->m_outputTicket)
  {
    if (const ICodec* codec = si->m_decoder.GetCodec())
    {
      info.valid = true;
      info.bitrate = codec->m_bitRate;
      info.channels = si->m_audioFormat.m_channelLayout.Count();
      info.codecName = codec->m_CodecName;
      info.samplerate = si->m_audioFormat.m_sampleRate;
      info.bitspersample = codec->m_bitsPerCodedSample ? codec->m_bitsPerCodedSample
                                                     : si->m_bytesPerSample << 3;
    }
    return;
  }

  // For the stream being decoded prefer the values the codec reports
  info.valid = true;
  info.bitrate = m_playerGUIData.m_audioBitrate;
  info.channels = m_playerGUIData.m_channelCount;
  info.codecName = m_playerGUIData.m_codec;
  info.samplerate = m_playerGUIData.m_sampleRate;
  info.bitspersample = m_playerGUIData.m_bitsPerSample;
}

bool PAPlayer::CanSeek() const
{
  return m_playerGUIData.m_canSeek.load(std::memory_order_relaxed);
}

// A second request can arrive before the player thread acts on the
// first. The requested frame belongs to the file, while seek commands
// and notifications use the clock of the current track.
int64_t PAPlayer::StreamInfo::PendingSeek() const
{
  if (m_pausedSeek >= 0)
    return m_pausedSeek;
  if (m_seekFrame < 0 || !m_audioFormat.m_sampleRate)
    return -1;

  const int64_t time =
      static_cast<int64_t>(AudioTime::Milliseconds(m_seekFrame, m_audioFormat.m_sampleRate));
  const auto end = m_endOffset ? m_endOffset : m_decoderTotal;
  return AudioTime::TrackPosition(time - m_startOffset, AudioTime::TrackDuration(m_startOffset, end));
}

void PAPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  if (!CanSeek())
    return;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  int seconds;
  int percent;
  if (bLargeStep)
  {
    seconds = bPlus ? settings->m_musicTimeSeekForwardBig : settings->m_musicTimeSeekBackwardBig;
    percent = bPlus ? settings->m_musicPercentSeekForwardBig : settings->m_musicPercentSeekBackwardBig;
  }
  else
  {
    seconds = bPlus ? settings->m_musicTimeSeekForward : settings->m_musicTimeSeekBackward;
    percent = bPlus ? settings->m_musicPercentSeekForward : settings->m_musicPercentSeekBackward;
  }

  // Read one track's position and duration and apply the seek to that track.
  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream)
    return;
  const int64_t pending = m_currentStream->PendingSeek();
  const int64_t from = pending >= 0 ? pending : m_playerGUIData.m_time;
  SeekTime(AudioTime::RelativeSeek(from, m_playerGUIData.m_totalTime,
                                   settings->m_musicUseTimeSeeking,
                                   settings->m_musicTimeSeekForwardBig, seconds, percent));
}

void PAPlayer::SeekTime(int64_t iTime /*=0*/)
{
  if (!CanSeek()) return;

  std::unique_lock lock(m_streamsLock);
  if (!m_currentStream)
    return;

  iTime = AudioTime::TrackPosition(iTime, m_playerGUIData.m_totalTime);
  const int64_t frame = AudioTime::FrameForPosition(
      static_cast<double>(iTime) + m_currentStream->m_startOffset,
      m_currentStream->m_audioFormat.m_sampleRate);
  if (frame < 0)
    return;

  const int64_t pending = m_currentStream->PendingSeek();
  const int64_t seekOffset = iTime - (pending >= 0 ? pending : GetTimeInternal());

  if (m_playbackSpeed != 0 && m_playbackSpeed != 1)
    SetSpeed(1);
  if (m_playbackSpeed == 0 || m_currentStream->m_pausedSeek >= 0)
  {
    // Show the new track position now. Keep the last request until
    // playback resumes or a replacement stream needs to be primed.
    m_currentStream->m_pausedSeek = iTime;
    m_playerGUIData.m_time = iTime;
    CDataCacheCore::GetInstance().SetPlayTimes(0, iTime, 0, m_playerGUIData.m_totalTime);
  }

  m_currentStream->m_seekFrame = frame;
  m_callback.OnPlayBackSeek(iTime, seekOffset);
}

void PAPlayer::SeekPercentage(float fPercent /*=0*/)
{
  if (std::isnan(fPercent))
    return;

  // Keep the same track through the jump. Scale before dividing, as on open.
  std::unique_lock lock(m_streamsLock);
  SeekTime(AudioTime::CuePosition(0, GetTotalTime64(), std::clamp(fPercent, 0.0f, 100.0f)));
}

void PAPlayer::UpdateGUIData(StreamInfo* si, bool sameStream)
{
  /* Store data need by external threads in member
   * structure to prevent locking conflicts when
   * data required by GUI and main application
   */
  std::unique_lock lock(m_streamsLock);

  m_playerGUIData.m_sampleRate    = si->m_audioFormat.m_sampleRate;
  m_playerGUIData.m_channelCount  = si->m_audioFormat.m_channelLayout.Count();
  m_playerGUIData.m_canSeek.store(si->m_decoder.CanSeek(), std::memory_order_relaxed);

  const ICodec* codec = si->m_decoder.GetCodec();

  m_playerGUIData.m_audioBitrate = codec ? codec->m_bitRate : 0;
  strncpy(m_playerGUIData.m_codec,codec ? codec->m_CodecName.c_str() : "",20);
  m_playerGUIData.m_cacheLevel.store(codec ? codec->GetCacheLevel() : 0, std::memory_order_relaxed);
  m_playerGUIData.m_bitsPerSample = (codec && codec->m_bitsPerCodedSample) ? codec->m_bitsPerCodedSample : si->m_bytesPerSample << 3;

  int64_t total = si->m_decoder.TotalTime();
  if (si->m_endOffset)
    total = si->m_endOffset;
  m_playerGUIData.m_totalTime = AudioTime::TrackDuration(si->m_startOffset, total);

  // Hades: the player information of the audio (Player.Process) is of what this player plays. It
  // set none of it, and nothing but a new format of the audio output clears it, so with music it
  // showed the video played before: its decoder, layout, sample format, bit rate and Dolby
  // objects. Of the bit rate, this player knows the file's average (MusicPlayer.BitRate); it has
  // no queue of packets to fill.
  CDataCacheCore& dataCache = CServiceBroker::GetDataCacheCore();
  // Updating a duration does not replace the track. A reader of the same audio
  // throughout that update can keep its complete set of details.
  if (!sameStream)
    si->m_outputTicket = dataCache.BeginPlayerAudio();
  dataCache.SetAudioDecoderName(codec ? codec->m_CodecName : std::string());
  dataCache.SetAudioChannels(si->m_audioFormat.m_channelLayout);
  dataCache.SetAudioSampleRate(si->m_audioFormat.m_sampleRate);
  dataCache.SetAudioBitsPerSample(m_playerGUIData.m_bitsPerSample);
  dataCache.SetAudioLiveBitRate(codec ? codec->m_bitRate : 0);
  dataCache.SetAudioQueueLevel(0);
  dataCache.SetAudioQueueDataLevel(0);
  dataCache.SetAudioPresentation({});
  dataCache.SetAudioDialnormSent(std::nullopt);
  if (!sameStream && si->m_started && si->m_outputAccepted)
    dataCache.SetPlayerAudioStarted(si->m_outputTicket, true);

  CServiceBroker::GetDataCacheCore().SignalAudioInfoChange();
}

void PAPlayer::CloseFileCB(StreamInfo &si)
{
  IPlayerCallback *cb = &m_callback;
  CFileItem fileItem(*si.m_fileItem);
  CBookmark bookmark;
  const int64_t total = AudioTime::TrackDuration(
      si.m_startOffset, si.m_endOffset ? si.m_endOffset : si.m_decoderTotal);
  bookmark.totalTimeInSeconds = total / 1000.0;
  if (si.m_pausedSeek >= 0)
    bookmark.timeInSeconds = si.m_pausedSeek / 1000.0;
  else
  {
    bookmark.timeInSeconds = static_cast<double>(si.m_framesSent) / si.m_audioFormat.m_sampleRate;
    if (si.m_stream)
      bookmark.timeInSeconds -= si.m_stream->GetDelay();
  }
  bookmark.player = m_name;
  bookmark.playerState = GetPlayerState();
  CServiceBroker::GetJobManager()->Submit([=]() { cb->OnPlayerCloseFile(fileItem, bookmark); },
                                          CJob::PRIORITY_NORMAL);
}

void PAPlayer::AdvancePlaylistOnError(CFileItem &fileItem)
{
  if (m_signalStarted)
    m_callback.OnPlayBackStartedOf(m_openId, fileItem);
  m_signalStarted = true;
  m_callback.OnAVStartedOf(m_openId, fileItem);
}

PAPlayer::StreamInfo* PAPlayer::PlayingStream() const
{
  if (m_currentStream)
    return m_currentStream;

  return m_streams.empty() ? nullptr : m_streams.front();
}

void PAPlayer::GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const
{
  if (GetAudioStreamCount() > 1)
    caps.emplace_back(IPlayerAudioCaps::SELECT_STREAM);
}

int PAPlayer::GetAudioStreamCount() const
{
  std::unique_lock lock(m_streamsLock);
  const StreamInfo* si = PlayingStream();
  return si ? si->m_decoder.GetStreamCount() : 0;
}

int PAPlayer::GetAudioStream()
{
  std::unique_lock lock(m_streamsLock);
  const StreamInfo* si = PlayingStream();
  return si ? si->m_audioStream : -1;
}

inline PAPlayer::RecreateResult PAPlayer::RecreateStream(StreamInfo* si,
                                                         std::unique_lock<CCriticalSection>& lock)
{
  if (!si)
    return RecreateResult::FAILED;

  const bool wasStarted = si->m_started;

  StreamInfo* slave = nullptr;
  for (auto itt = m_streams.begin(); itt != m_streams.end(); ++itt)
  {
    if (*itt == si)
    {
      if (++itt != m_streams.end() && (*itt)->m_isSlaved && (*itt)->m_stream)
        slave = *itt;
      break;
    }
  }

  // The old stream has to be gone before the replacement is made
  if (si->m_stream)
  {
    si->m_stream->UnRegisterAudioCallback();
    si->m_stream.reset();
  }

  AEAudioFormat format = si->m_audioFormat;
  si->m_stream = CServiceBroker::GetActiveAE()->MakeStream(format, AESTREAM_PAUSED);
  if (!si->m_stream)
  {
    CLog::Log(LOGDEBUG, "PAPlayer::RecreateStream - Failed to get IAEStream");
    return RecreateResult::FAILED;
  }

  // A stream that is already playing has finished fading in
  si->m_stream->SetVolume(wasStarted ? 1.0f : si->m_volume);

  float peak = 1.0f;
  float gain = si->m_decoder.GetReplayGain(peak);
  if (peak * gain <= 1.0f)
    si->m_stream->SetReplayGain(gain);
  else if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
               CSettings::SETTING_MUSICPLAYER_REPLAYGAINAVOIDCLIPPING))
    si->m_stream->SetReplayGain(1.0f / fabs(peak));
  else
    si->m_stream->SetAmplification(gain);

  if (slave)
    si->m_stream->RegisterSlave(slave->m_stream.get());

  // Unlike PrepareStream() this runs on the player thread, so it must not outlive a stop
  while (!m_bStop && si->m_pcmFramesLeft != 0 && si->m_stream->IsBuffering())
  {
    int status = si->m_decoder.GetStatus();
    if (status == STATUS_ENDED || status == STATUS_NO_FILE ||
        si->m_decoder.ReadSamples(PACKET_SIZE) == RET_ERROR)
    {
      CLog::Log(LOGINFO, "PAPlayer::RecreateStream - Stream Finished");
      break;
    }

    if (!QueueData(si))
    {
      // The replacement is in place but was never started, so hand it back to ProcessStream()
      // to take from the top rather than leaving it paused and unregistered.
      si->m_started = false;
      return RecreateResult::FAILED;
    }

    lock.unlock();
    CThread::Sleep(1ms);
    lock.lock();

    // CloseFile() empties the stream list from another thread before stopping this one, so si is
    // only ours while the lock is held.
    if (std::ranges::find(m_streams, si) == m_streams.end())
      return RecreateResult::ABANDONED;
  }

  if (wasStarted)
  {
    si->m_stream->RegisterAudioCallback(m_audioCallback);

    // The master that would have resumed si is gone along with the old IAEStream, so si now
    // has to drive itself.
    si->m_isSlaved = false;
    si->m_slavedTo = nullptr;

    // Paused playback stays paused
    if (m_playbackSpeed != 0 && !m_fadingToPause && si->m_pausedSeek < 0)
      si->m_stream->Resume();
  }

  CLog::Log(LOGINFO, "PAPlayer::RecreateStream - Ready");
  return RecreateResult::OK;
}

void PAPlayer::SetAudioStream(int iStream)
{
  {
    std::unique_lock lock(m_streamsLock);
    const StreamInfo* si = PlayingStream();
    if (!si || iStream < 0 || iStream >= si->m_decoder.GetStreamCount())
    {
      CLog::Log(LOGERROR, "PAPlayer::SetAudioStream - Invalid audio stream {}", iStream);
      return;
    }

    if (iStream == si->m_audioStream)
      return;
  }

  // The switch tears down and rebuilds the StreamInfo's decoder and IAEStream in ProcessStreams()
  m_requestedAudioStream = iStream;
}

void PAPlayer::DropStream(StreamInfo* si)
{
  // Nothing can be done with a StreamInfo that has no IAEStream
  m_streams.remove(si);
  if (m_currentStream == si)
    ReleaseCurrentStream();

  if (!si->m_prepareTriggered)
  {
    si->m_prepareTriggered = true;
    m_callback.OnQueueNextItem();
  }

  // Record where it had reached
  CloseFileCB(*si);

  // Nothing can wait on a stream that is dropped
  for (StreamInfo* remaining : m_streams)
  {
    if (remaining->m_slavedTo == si)
    {
      remaining->m_isSlaved = false;
      remaining->m_slavedTo = nullptr;
    }
  }

  si->m_decoder.Destroy();
  delete si;
}

void PAPlayer::QueueAudioStreamRequest(int iStream)
{
  // Not if a newer request has been made since this one was taken
  int expected = -1;
  m_requestedAudioStream.compare_exchange_strong(expected, iStream);
}

void PAPlayer::DiscardQueuedStreams(StreamInfo* si)
{
  bool discarded = false;
  for (auto itt = m_streams.begin(); itt != m_streams.end();)
  {
    StreamInfo* queued = *itt;
    if (queued == si || queued == m_currentStream || queued->m_started)
    {
      ++itt;
      continue;
    }

    if (si->m_stream && queued->m_slavedTo == si)
      si->m_stream->RegisterSlave(nullptr);

    itt = m_streams.erase(itt);
    queued->m_decoder.Destroy();
    delete queued;
    discarded = true;
  }

  if (!discarded)
    return;

  // Leave si as QueueNextFileEx() leaves a track it has refused a gapless start to, so that what
  // was discarded here is asked for again once si has drained
  si->m_prepareTriggered = false;
  si->m_waitOnDrain = true;
  si->m_prepareNextAtFrame = 0;
}

void PAPlayer::ProcessAudioStreamChange(std::unique_lock<CCriticalSection>& lock)
{
  const int iStream = m_requestedAudioStream.exchange(-1);
  if (iStream < 0)
  {
    m_audioStreamDeferred = false;
    return;
  }

  // Leave the request pending rather than dropping it if there is nothing to apply it to yet
  StreamInfo* si = m_currentStream;
  if (!si)
  {
    QueueAudioStreamRequest(iStream);
    return;
  }

  if (iStream == si->m_audioStream)
  {
    m_audioStreamDeferred = false;
    return;
  }

  if (iStream >= si->m_decoder.GetStreamCount())
  {
    // A request carried over from a track with more streams than this one has
    CLog::Log(LOGDEBUG,
              "PAPlayer::ProcessAudioStreamChange - Dropping request for audio stream "
              "{}, this track has {}",
              iStream, si->m_decoder.GetStreamCount());
    m_audioStreamDeferred = false;
    return;
  }

  // The end of the track is in the same situation
  const int status = si->m_decoder.GetStatus();
  if (status == STATUS_ENDING || status == STATUS_ENDED || status == STATUS_NO_FILE)
  {
    if (!m_audioStreamDeferred)
    {
      CLog::Log(LOGINFO,
                "PAPlayer::ProcessAudioStreamChange - Deferring switch to audio stream {}, track "
                "has run out",
                iStream);
      m_audioStreamDeferred = true;
    }
    QueueAudioStreamRequest(iStream);
    return;
  }

  // Don't swap during fade
  if (si->m_playNextTriggered || si->m_fadeOutTriggered || si->m_isSlaved ||
      (si->m_stream && si->m_stream->IsFading()))
  {
    // Leave the request pending instead - for the new track
    if (!m_audioStreamDeferred)
    {
      CLog::Log(LOGINFO,
                "PAPlayer::ProcessAudioStreamChange - Deferring switch to audio stream {}, waiting "
                "for the handover to finish",
                iStream);
      m_audioStreamDeferred = true;
    }
    QueueAudioStreamRequest(iStream);
    return;
  }

  m_audioStreamDeferred = false;

  // Capture what the listener is currently hearing, before changing stream format/state, and
  // where the decoder had reached, which is ahead of it by whatever the sink still holds
  int64_t currentTime = si->m_startOffset;
  int64_t decodedTime = si->m_startOffset;
  if (si->m_audioFormat.m_sampleRate > 0)
  {
    const double sent =
        static_cast<double>(si->m_framesSent) / static_cast<double>(si->m_audioFormat.m_sampleRate);
    decodedTime += static_cast<int64_t>(sent * 1000.0);

    double time = sent;
    if (si->m_stream)
      time -= si->m_stream->GetDelay();

    currentTime += static_cast<int64_t>(time * 1000.0);
    currentTime = std::max(currentTime, si->m_startOffset);
  }

  // A successful switch primes a new decoder and clears the queued
  // seek. Apply that request before rebasing to the new sample rate.
  if (const int64_t pending = si->PendingSeek(); pending >= 0)
    currentTime = si->m_startOffset + pending;

  if (!si->m_decoder.SetStream(iStream))
  {
    // A failed switch either left the stream that was playing restored, in which case the track
    // carries on as it was, or left the codec with nothing it can decode
    if (si->m_decoder.IsUsable())
    {
      // Probing moves position so seek back. The IAEStream and the audio queued in it are
      // still there, so resume where the decoder had reached rather than where the listener
      // is, which would queue that audio a second time.
      si->m_decoder.Seek(decodedTime);

      CLog::Log(LOGWARNING,
                "PAPlayer::ProcessAudioStreamChange - Failed to switch to stream {}, carrying on "
                "with stream {}",
                iStream, si->m_audioStream);
      return;
    }

    CLog::Log(LOGERROR,
              "PAPlayer::ProcessAudioStreamChange - Failed to switch to stream {}, ending the "
              "track as its decoder can no longer be used",
              iStream);
    si->m_decoder.Destroy();
    // The playlist can still reply while playback is paused.
    si->m_decoderLost = true;
    return;
  }

  // RecreateStream drops the lock while filling the replacement.
  CServiceBroker::GetDataCacheCore().SetPlayerAudioStarted(si->m_outputTicket, false);
  si->m_outputTicket = 0;
  si->m_outputAccepted = false;
  si->m_audioStream = iStream;
  m_preferredAudioStream = iStream;

  AEAudioFormat newFormat = si->m_decoder.GetFormat();
  CLog::Log(LOGDEBUG,
            "PAPlayer::ProcessAudioStreamChange - Stream {} is {} Hz, {} channels, {}, with {} "
            "stream(s) queued",
            iStream, newFormat.m_sampleRate, newFormat.m_channelLayout.Count(),
            newFormat.m_dataFormat == AE_FMT_RAW
                ? CAEUtil::StreamTypeToStr(newFormat.m_streamInfo.m_type)
                : CAEUtil::DataFormatToStr(newFormat.m_dataFormat),
            m_streams.size());
  si->m_audioFormat = newFormat;
  si->m_bytesPerSample = CAEUtil::DataFormatToBits(newFormat.m_dataFormat) >> 3;
  si->m_bytesPerFrame = si->m_bytesPerSample * newFormat.m_channelLayout.Count();

  // Seek using the captured pre-switch playback time.
  if (si->m_decoder.Seek(currentTime))
    si->m_decoder.PrepareCue(*si->m_fileItem, currentTime);

  // Rebase the frame counter onto the new sample rate before priming the new sink. It counts
  // from the start of the track, not the start of the file.
  si->m_framesSent =
      AudioTime::FrameForPosition(currentTime - si->m_startOffset, si->m_audioFormat.m_sampleRate);
  si->m_seekFrame = -1;
  si->m_seekNextAtFrame = 0;
  if (m_playbackSpeed != 0)
    si->m_pausedSeek = -1;
  si->SetPcmInterval(currentTime);

  // Recalculate trigger points for the new sample rate.
  si->m_decoderTotal = si->m_decoder.TotalTime();
  const int64_t streamTotalTime = AudioTime::TrackDuration(
      si->m_startOffset, si->m_endOffset ? si->m_endOffset : si->m_decoderTotal);

  si->m_prepareNextAtFrame = 0;
  // QueueNextFileEx() parks a track that it has refused a gapless start to until this one drains.
  // Re-arming here would ask for that track again on every switch, only to have it refused again.
  const bool waitingToDrain = si->m_waitOnDrain && si->m_audioFormat.m_dataFormat == AE_FMT_RAW;
  if (!waitingToDrain && streamTotalTime >= TIME_TO_CACHE_NEXT_FILE + m_defaultCrossfadeMS)
  {
    si->m_prepareNextAtFrame = AudioTime::WholeFrames(
        streamTotalTime - TIME_TO_CACHE_NEXT_FILE - m_defaultCrossfadeMS,
        si->m_audioFormat.m_sampleRate);
  }

  UpdateStreamInfoPlayNextAtFrame(si, m_upcomingCrossfadeMS);

  // AE holds a raw stream on its own or not at all, so a track queued behind this one has to go
  // back to being queued rather than block the switch
  if (newFormat.m_dataFormat == AE_FMT_RAW ||
      std::ranges::any_of(m_streams,
                          [si](const StreamInfo* other) {
                            return other != si && other->m_audioFormat.m_dataFormat == AE_FMT_RAW;
                          }))
  {
    DiscardQueuedStreams(si);
  }

  const RecreateResult recreated = RecreateStream(si, lock);
  if (recreated == RecreateResult::ABANDONED)
    return;

  if (recreated == RecreateResult::FAILED || !si->m_stream)
  {
    CLog::Log(LOGERROR, "PAPlayer::ProcessAudioStreamChange - Failed to recreate IAEStream");
    if (!si->m_stream)
      DropStream(si);
    else
      UpdateGUIData(si); // ProcessStream starts this replacement on its next pass.
    return;
  }

  UpdateGUIData(si);
  CLog::Log(LOGINFO, "PAPlayer::ProcessAudioStreamChange - Switched to audio stream {}", iStream);
}
