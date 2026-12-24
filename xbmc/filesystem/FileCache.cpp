/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileCache.h"

#include "CircularCache.h"
#include "File.h"
#include "ReadSize.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/log.h"

#include <mutex>

#if !defined(TARGET_WINDOWS)
#include "platform/posix/ConvUtils.h"
#endif

#include <algorithm>
#include <cassert>
#include <condition_variable>
#include <cstdlib>
#include <inttypes.h>
#include <limits>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>

#ifdef TARGET_POSIX
#include "platform/posix/ConvUtils.h"
#endif

using namespace XFILE;

namespace
{
// A source that stops before the end of the file is reopened this many times, after pauses of
// 0.5, 1, 2 and 4 s: 7.5 s in all, within the 10 s that Read() waits for data.
constexpr int MAX_SOURCE_REOPENS = 4;
constexpr std::chrono::milliseconds FIRST_REOPEN_PAUSE{500};

// For a reader that waits out a stall (IOControl::READ_WAIT: a player, which buffers meanwhile and
// can stop at once), the source is reopened for as long as it stays silent, every 4 s after the
// first pauses, and given up on after m_sourceSilenceLimit (FileCache.h)
constexpr std::chrono::milliseconds MAX_REOPEN_PAUSE{4000};
constexpr std::chrono::seconds STALL_LOG_INTERVAL{30};

// What the latest answer of an HTTP source says of reopening it: nothing (no answer, or one that
// may change: 408, 425, 429, 5xx), that the server refuses the file (any other 4xx: an expired or
// removed link, no access), or that the file is shorter than its announced length (416: the range
// starts after its end)
enum class SourceAnswer
{
  NONE,
  REFUSED,
  SHORTER,
};

SourceAnswer ClassifyAnswer(const std::string& protoLine, int& code)
{
  code = 0;
  // "HTTP/1.1 404 Not Found", "HTTP/2 404"
  const size_t sp = protoLine.find(' ');
  if (protoLine.compare(0, 5, "HTTP/") != 0 || sp == std::string::npos)
    return SourceAnswer::NONE;
  code = std::atoi(protoLine.c_str() + sp + 1);
  if (code == 416)
    return SourceAnswer::SHORTER;
  if (code >= 400 && code < 500 && code != 408 && code != 425 && code != 429)
    return SourceAnswer::REFUSED;
  return SourceAnswer::NONE;
}

class CFileCacheSource final : public IFileCacheSource
{
public:
  bool Open(const CURL& url, unsigned int flags) override { return m_file.Open(url.Get(), flags); }
  void Close() override { m_file.Close(); }
  ssize_t Read(void* buffer, size_t size) override { return m_file.Read(buffer, size); }
  int64_t Seek(int64_t position, int whence) override { return m_file.Seek(position, whence); }
  int64_t GetLength() override { return m_file.GetLength(); }
  int GetChunkSize() override { return m_file.GetChunkSize(); }
  int GetLongChunkSize() override
  {
    IFile* file = m_file.GetImplementation();
    return file ? file->GetLongChunkSize() : 0;
  }
  int IoControl(IOControl request, void* param) override
  {
    return m_file.IoControl(request, param);
  }
  IFile* GetImplementation() override { return m_file.GetImplementation(); }

private:
  CFile m_file;
};
} // namespace

class CWriteRate
{
public:
  CWriteRate() : m_stamp(std::chrono::steady_clock::now()), m_time(std::chrono::milliseconds(0))
  {
    m_pos   = 0;
    m_size = 0;
  }

  void Reset(int64_t pos, bool bResetAll = true)
  {
    m_stamp = std::chrono::steady_clock::now();
    m_pos   = pos;

    if (bResetAll)
    {
      m_size  = 0;
      m_time = std::chrono::milliseconds(0);
    }
  }

  uint32_t Rate(int64_t pos, uint32_t time_bias = 0)
  {
    auto ts = std::chrono::steady_clock::now();

    m_size += (pos - m_pos);
    m_time += std::chrono::duration_cast<std::chrono::milliseconds>(ts - m_stamp);
    m_pos = pos;
    m_stamp = ts;

    if (m_time == std::chrono::milliseconds(0))
      return 0;

    return static_cast<uint32_t>(1000 * (m_size / (m_time.count() + time_bias)));
  }

  // Hades: what was written up to from counts, and the writes go on at to (the source moved to fill
  // another zone): the time goes on, the move included
  void Move(int64_t from, int64_t to)
  {
    Rate(from);
    m_pos = to;
  }

private:
  std::chrono::time_point<std::chrono::steady_clock> m_stamp;
  int64_t  m_pos;
  std::chrono::milliseconds m_time;
  int64_t  m_size;
};

CFileCache::CFileCache(const unsigned int flags)
  : CFileCache(flags, std::make_unique<CFileCacheSource>())
{
}

CFileCache::CFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source)
  : CThread("FileCache"),
    m_source(std::move(source)),
    m_fileSize(0),
    m_flags(flags)
{
  if (!m_source)
    throw std::invalid_argument("FileCache source must not be null");
}

CFileCache::~CFileCache()
{
  Close();
}

IFile *CFileCache::GetFileImp()
{
  return m_source->GetImplementation();
}

bool CFileCache::Open(const CURL& url)
{
  Close();

  std::unique_lock lock(m_sync);

  m_sourcePath = url.GetRedacted();

  CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> opening", __FUNCTION__, m_sourcePath);

  // Opening the source file.
  // The READ_NO_CACHE and READ_NO_BUFFER flags are required to avoid create other instances of
  // FileCache or StreamBuffer since CFile::Open is called again in loop
  if (!m_source->Open(url, READ_NO_CACHE | READ_TRUNCATED | READ_NO_BUFFER))
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return false;

  // In size_t: 2048 MB, one of the setting's choices, does not fit in an int. A value outside the
  // choices, possible only in a hand-edited guisettings.xml, is bounded: a negative one counts as 0
  // (the cache on disk), one above the largest choice as 2048 MB (it could not be allocated).
  const size_t cacheMemSize =
      static_cast<size_t>(
          std::clamp(settings->GetInt(CSettings::SETTING_FILECACHE_MEMORYSIZE), 0, 2048)) *
      1024 * 1024;

  m_source->IoControl(IOControl::SET_CACHE, this);

  bool retry = false;
  m_source->IoControl(IOControl::SET_RETRY, &retry); // We already handle retrying ourselves

  // A source read that waits for the network ends when the cache thread is told to stop: whoever
  // closes the file (on Stop, the thread of the interface) does not wait for the network timeout of
  // a source that sends nothing. m_bStop is false again once the thread is created.
  m_source->IoControl(IOControl::READ_ABORT, &m_bStop);

  // check if source can seek
  m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);

  // Determine the best chunk size we can use
  m_chunkSize = CFile::DetermineChunkSize(m_source->GetChunkSize(),
                                          settings->GetInt(CSettings::SETTING_FILECACHE_CHUNKSIZE));
  CLog::Log(LOGDEBUG,
            "CFileCache::{} - <{}> source chunk size is {}, setting cache chunk size to {}",
            __FUNCTION__, m_sourcePath, m_source->GetChunkSize(), m_chunkSize);

  m_fileSize = m_source->GetLength();

  if (!m_pCache)
  {
    if (cacheMemSize == 0)
    {
      // Use cache on disk
      m_pCache = std::make_unique<CSimpleFileCache>();
      m_forwardCacheSize = 0;
      m_maxForward = m_fileSize.load(); // (Hades: both are atomics)
    }
    else
    {
      size_t cacheSize;
      if (m_fileSize > 0 && static_cast<uint64_t>(m_fileSize) < cacheMemSize &&
          !(m_flags & READ_AUDIO_VIDEO))
      {
        // Cap cache size by filesize, but not for audio/video files as those may grow.
        // We don't need to take into account READ_MULTI_STREAM here as that's only used for audio/video
        cacheSize = m_fileSize;

        // Cap chunk size by cache size
        if (m_chunkSize > cacheSize)
          m_chunkSize = cacheSize;
      }
      else
      {
        cacheSize = cacheMemSize;

        // NOTE: READ_MULTI_STREAM is only used with READ_AUDIO_VIDEO
        if (m_flags & READ_MULTI_STREAM)
        {
          // READ_MULTI_STREAM requires double buffering, so use half the amount of memory for each buffer
          cacheSize /= 2;
        }

        // Make sure cache can at least hold 2 chunks
        if (cacheSize < m_chunkSize * 2)
          cacheSize = m_chunkSize * 2;
      }

      if (m_flags & READ_MULTI_STREAM)
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using double memory cache each sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);
      else
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> using single memory cache sized {} bytes",
                  __FUNCTION__, m_sourcePath, cacheSize);

      const size_t back = cacheSize / 4;
      const size_t front = cacheSize - back;

      m_pCache = std::make_unique<CCircularCache>(front, back);
      m_forwardCacheSize = front;
      m_maxForward = m_forwardCacheSize;
    }

    if (m_flags & READ_MULTI_STREAM)
    {
      // If READ_MULTI_STREAM flag is set: Double buffering is required
      // (Hades: and more zones in the same memory where the file asks for it, each holding at least
      // two chunks ahead)
      m_pCache = std::make_unique<CDoubleCache>(m_pCache.release(),
                                                static_cast<int64_t>(m_chunkSize) * 2);
    }
  }

  // open cache strategy
  if (!m_pCache || m_pCache->Open() != CACHE_RC_OK)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open cache", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  // Hades: the zones of a video read in several places by turns are filled by turns (Process())
  m_zones = dynamic_cast<CDoubleCache*>(m_pCache.get());
  if (m_zones)
  {
    m_zones->AllowTurns();
    // a read of SMB or NFS says where it reads: the source moves without a request
    m_zones->FreeMoves(url.IsProtocol("smb") || url.IsProtocol("nfs"));
  }

  // Hades: long reads, with room for several of them in each zone
  m_longChunkSize = std::max(m_chunkSize, static_cast<unsigned>(std::max(m_source->GetLongChunkSize(), 0)));
  if (m_forwardCacheSize > 0)
    m_longChunkSize = static_cast<unsigned>(std::max<int64_t>(
        m_chunkSize, std::min<int64_t>(m_longChunkSize, m_forwardCacheSize / 16)));

  m_readPos = 0;
  m_writePos = 0;
  m_writeRate = 1024 * 1024;
  m_writeRateActual = 0;
  m_writeRateLowSpeed = 0;
  m_bFilling = true;
  m_sourcePositionValid = true;
  m_seekEvent.Reset();
  m_seekEnded.Reset();
  m_readerWaits = false;
  m_sourceFailed = false;
  m_lastSourceData = std::chrono::steady_clock::now();

  CThread::Create(false);

  return true;
}

void CFileCache::Process()
{
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy", __FUNCTION__,
              m_sourcePath);
    return;
  }

  // create our read buffer
  std::unique_ptr<char[]> buffer(new char[m_longChunkSize]);
  if (buffer == nullptr)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to allocate read buffer", __FUNCTION__,
              m_sourcePath);
    return;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;

  float readFactor = settings->GetInt(CSettings::SETTING_FILECACHE_READFACTOR) / 100.0f;

  const bool useAdaptativeReadFactor = (readFactor < 1.0f);

  CWriteRate limiter;
  CWriteRate average;

  // Hades: how much each read asks for
  CReadSize readSize;
  readSize.Set(m_chunkSize, m_longChunkSize);
  // Hades: how fast the source sends while it is read, over its last reads (SetSourceRate())
  double sentBytes = 0;
  double sentSeconds = 0;

  // Hades: by turns, the source goes to the end of the zone filled next (#51). false where it stops or
  // fails: then the turns end and, as after a seek that failed, the reader reads what is left where it
  // reads and is given the error.
  const auto moveSource = [&](int64_t position)
  {
    const auto seekStart = std::chrono::steady_clock::now();
    const int64_t result = m_source->Seek(position, SEEK_SET);
    m_fillSeeks.fetch_add(1);
    m_sourceWaitUs.fetch_add(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - seekStart)
            .count()));
    const DWORD error = GetLastError();
    if (m_bStop)
      return false;
    if (result != position)
    {
      CLog::Log(LOGERROR, "CFileCache::{} - <{}> error {} seeking to fill a zone. Seek returned {}",
                __FUNCTION__, m_sourcePath, error != 0 ? error : static_cast<DWORD>(EIO), result);
      m_seekError = error != 0 ? error : EIO;
      m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);
      m_zones->LeaveTurns();
      m_pCache->EndOfInput();
      m_sourcePositionValid = false;
      return false;
    }
    readSize.Moved();
    limiter.Move(m_writePos, position);
    average.Move(m_writePos, position);
    m_writePos = position;
    m_sourceReopens = 0;
    m_lastSourceData = std::chrono::steady_clock::now();
    return true;
  };

  while (!m_bStop)
  {
    bool seekRequested = false;
    if (m_sourcePositionValid)
    {
      m_fileSize = m_source->GetLength();
      seekRequested = m_seekEvent.Wait(0ms);
      // Hades: StopThread() sets the seek event too, and it may come after the check of m_bStop
      // above: a cache that is being stopped does not seek its source (over HTTP, a new request
      // to where the reader last sought, on every close that falls there)
      if (seekRequested && m_bStop)
        break; // while (!m_bStop)
    }
    else
    {
      if (!m_seekEvent.Wait() || m_bStop)
        break;
      seekRequested = true;
    }

    // check for seek events
    if (seekRequested)
    {
      const int64_t cacheMaxPos = m_pCache->CachedDataEndPosIfSeekTo(m_seekPos);
      const bool cacheReachEOF = m_fileSize > 0 && cacheMaxPos == m_fileSize;

      bool sourceSeekFailed = false;
      if (!cacheReachEOF || !m_sourcePositionValid)
      {
        // Hades: a seek of the source, and how long the cache waited for it (SCacheStatus)
        const auto seekStart = std::chrono::steady_clock::now();
        const int64_t sourceSeekResult = m_source->Seek(cacheMaxPos, SEEK_SET);
        m_sourceSeeks.fetch_add(1);
        m_sourceWaitUs.fetch_add(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - seekStart)
                .count()));
        const DWORD sourceSeekError = GetLastError();
        // a seek that StopThread() ended is no error (OnExit() releases whoever waits for it)
        if (m_bStop)
          break; // while (!m_bStop)
        if (sourceSeekResult != cacheMaxPos)
        {
          CLog::Log(LOGERROR, "CFileCache::{} - <{}> error {} seeking. Seek returned {}",
                    __FUNCTION__, m_sourcePath,
                    sourceSeekError != 0 ? sourceSeekError : static_cast<DWORD>(EIO),
                    sourceSeekResult);
          m_nSeekResult = -1;
          m_seekError = sourceSeekError != 0 ? sourceSeekError : EIO;
          m_seekPossible = m_source->IoControl(IOControl::SEEK_POSSIBLE, NULL);
          sourceSeekFailed = true;
          m_sourcePositionValid = false;

          if (m_pCache->Seek(m_readPos) != m_readPos)
          {
            const bool completeReset = m_pCache->Reset(m_readPos);
            FollowForwardSize(); // (Hades)
            m_writePos = m_pCache->CachedDataEndPos();
            average.Reset(m_writePos, completeReset);
            limiter.Reset(m_writePos);
            if (completeReset)
            {
              m_bFilling = true;
              m_writeRateLowSpeed = 0;
            }
          }
          m_pCache->EndOfInput();
        }
      }

      if (!sourceSeekFailed)
      {
        m_pCache->ClearEndOfInput();
        const bool bCompleteReset = m_pCache->Reset(m_seekPos);
        FollowForwardSize(); // (Hades)
        m_readPos = m_seekPos;
        m_writePos = m_pCache->CachedDataEndPos();
        assert(m_writePos == cacheMaxPos);
        average.Reset(m_writePos, bCompleteReset); // Can only recalculate new average from scratch after a full reset (empty cache)
        limiter.Reset(m_writePos);
        m_nSeekResult = m_seekPos;
        m_seekError = 0;
        m_sourcePositionValid = true;
        m_sourceReopens = 0;
        readSize.Sought(); // (Hades)
        // a new transfer: a stall before the seek, or a source given up on, is not this one's
        m_lastSourceData = std::chrono::steady_clock::now();
        m_sourceFailed = false;
        if (bCompleteReset)
        {
          CLog::Log(LOGDEBUG,
                    "CFileCache::{} - <{}> cache completely reset for seek to position {}",
                    __FUNCTION__, m_sourcePath, m_seekPos);
          m_bFilling = true;
          m_writeRateLowSpeed = 0;
        }
      }

      m_seekEnded.Set();
      if (sourceSeekFailed)
        continue;
    }

    // Hades: a video read in several places by turns has its zones filled by turns, one at a time,
    // each in a long run (CDoubleCache::PlanTurn()), and the reads of the source follow the rate of the
    // stream by what the zones hold for the reader, not by the distance between two places (#51)
    bool byTurns = false;
    int64_t room = std::numeric_limits<int64_t>::max(); // what the zone has, by turns
    if (m_zones)
    {
      m_zones->SetStreamRate(m_writeRate);
      byTurns = m_zones->InTurns();
    }
    if (byTurns)
    {
      const CDoubleCache::STurn turn = m_zones->PlanTurn(m_chunkSize, m_fileSize);
      if (turn.action == CDoubleCache::STurn::Action::MOVE)
      {
        if (!moveSource(turn.position) && m_bStop)
          break; // while (!m_bStop)
        continue;
      }
      if (turn.action == CDoubleCache::STurn::Action::WAIT)
      {
        if (m_seekEvent.Wait(m_processWait) && !m_bStop)
          m_seekEvent.Set();
        continue;
      }
      if (!m_zones->InTurns())
        continue;
      room = turn.room;
      if (useAdaptativeReadFactor && turn.maxForward > 0)
      {
        const double level = static_cast<double>(turn.forward) / turn.maxForward;
        readFactor = static_cast<float>(level * -2.5 + 4.0);
      }
      // (the zones read together need turn.need bytes a second: more than the stream's own rate
      // where each place holds all of its tracks)
      if (m_writeRate && turn.forward >= m_writeRate * readFactor)
      {
        if (limiter.Rate(m_writePos) >= turn.need * static_cast<double>(readFactor))
        {
          if (m_seekEvent.Wait(m_processWait) && !m_bStop)
            m_seekEvent.Set();
          continue;
        }
      }
      else
        limiter.Reset(m_writePos);
    }

    // variable read factor based on cache level
    if (useAdaptativeReadFactor && !byTurns)
    {
      // cache level [0.0 - 1.0]; unknown forward capacity reads as an empty cache
      const double level =
          m_maxForward > 0 ? static_cast<double>(m_writePos - m_readPos) / m_maxForward : 0.0;
      readFactor = static_cast<float>(level * -2.5 + 4.0); // read factor [4.0x - 1.5x]
    }

    while (m_writeRate && !byTurns)
    {
      if (m_writePos - m_readPos < m_writeRate * readFactor)
      {
        limiter.Reset(m_writePos);
        break;
      }

      if (limiter.Rate(m_writePos) < m_writeRate * readFactor)
        break;

      if (m_seekEvent.Wait(m_processWait))
      {
        if (!m_bStop)
          m_seekEvent.Set();
        break;
      }
    }

    // (Hades: a long read only where there is room for it)
    const auto roomFor = static_cast<size_t>(readSize.Size());
    const int64_t reads =
        readSize.Next(std::min<int64_t>(room, m_pCache->GetMaxWriteSize(roomFor)));
    const int64_t maxWrite = m_pCache->GetMaxWriteSize(static_cast<size_t>(reads));
    int64_t maxSourceRead = reads;
    // Cap source read size by space available between current write position and EOF
    if (m_fileSize != 0)
      maxSourceRead = std::min(maxSourceRead, m_fileSize - m_writePos);

    /* Only read from source if there's enough write space in the cache
     * else we may keep disposing data and seeking back on (slow) source
     */
    if (maxWrite < maxSourceRead)
    {
      // Wait until sufficient cache write space is available
      m_pCache->m_space.Wait(5ms);
      continue;
    }

    ssize_t iRead = 0;
    if (maxSourceRead > 0)
    {
      // Hades: what the source sends, and how long the cache waits for it (SCacheStatus)
      const auto readStart = std::chrono::steady_clock::now();
      iRead = m_source->Read(buffer.get(), maxSourceRead);
      m_sourceWaitUs.fetch_add(static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - readStart)
              .count()));
      if (iRead > 0)
        m_sourceBytes.fetch_add(static_cast<uint64_t>(iRead));
      const auto readTime = std::chrono::steady_clock::now() - readStart;
      readSize.Took(iRead, readTime);
      if (m_zones && iRead > 0)
      {
        // (each read counts for less as more follow: half after some eleven)
        sentBytes = sentBytes * 0.94 + static_cast<double>(iRead);
        sentSeconds = sentSeconds * 0.94 + std::chrono::duration<double>(readTime).count();
        if (sentSeconds > 0)
          m_zones->SetSourceRate(sentBytes / sentSeconds);
      }
    }
    if (iRead <= 0)
    {
      // A read that StopThread() ended is no end of the file and no error of the source
      if (m_bStop)
        break; // while (!m_bStop)

      // Hades: by turns, the zone filled holds the file to its end (PlanTurn() marks it, the others go
      // on); a source that fails ends the turns, and it is read again where the reader reads, as with
      // one zone (its stalls, reopenings and errors are handled below)
      if (byTurns && m_zones->InTurns())
      {
        if (m_fileSize <= 0 || m_writePos < m_fileSize)
        {
          const int64_t end = m_zones->LeaveTurns();
          if (end != m_writePos && !moveSource(end) && m_bStop)
            break; // while (!m_bStop)
        }
        continue; // while (!m_bStop)
      }

      // Check for actual EOF and retry as long as we still have data in our cache
      if (m_writePos < m_fileSize && m_pCache->WaitForData(0, 0ms) > 0)
      {
        CLog::Log(LOGWARNING, "CFileCache::{} - <{}> source read returned {}! Will retry",
                  __FUNCTION__, m_sourcePath, iRead);

        // Wait a bit:
        if (m_seekEvent.Wait(2000ms))
        {
          if (!m_bStop)
            m_seekEvent.Set(); // hack so that later we realize seek is needed
        }

        // and retry:
        continue; // while (!m_bStop)
      }
      else if (m_fileSize != 0 && m_writePos < m_fileSize &&
               (m_sourceReopens < MAX_SOURCE_REOPENS || m_readerWaits) &&
               ReopenStalledSource(iRead))
      {
        // The source stopped before the end of the file and nothing is left in the cache. An HTTP
        // server may answer the range request of a seek with 429 (too many requests) or 503;
        // CCurlFile then reports a successful seek followed by no data, and reporting EOF here
        // would end playback. The source is reopened at the write position after a short pause
        // that grows with each attempt (ReopenStalledSource()); a seek request or StopThread()
        // interrupts the pause. (StopThread() sets the seek event, and the wait for a seek at the
        // top of this loop can take it: a cache that is being stopped neither pauses nor
        // reopens.)
        if (m_bStop)
          break; // while (!m_bStop)
        continue; // while (!m_bStop)
      }
      else
      {
        if (m_bStop)
          break; // while (!m_bStop)
        if (iRead < 0)
          CLog::Log(LOGERROR,
                    "{} - <{}> source read failed with {}!", __FUNCTION__, m_sourcePath, iRead);
        else if (m_fileSize == 0)
          CLog::Log(LOGDEBUG,
                    "CFileCache::{} - <{}> source read didn't return any data! Hit eof(?)",
                    __FUNCTION__, m_sourcePath);
        else if (m_writePos < m_fileSize)
          CLog::Log(LOGERROR,
                    "CFileCache::{} - <{}> source read didn't return any data before eof!",
                    __FUNCTION__, m_sourcePath);
        else
          CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> source read hit eof", __FUNCTION__,
                    m_sourcePath);

        m_pCache->EndOfInput();

        if (!m_bStop && m_seekEvent.Wait() && !m_bStop)
        {
          m_pCache->ClearEndOfInput();
          m_seekEvent.Set(); // hack so that later we realize seek is needed
        }
        else
          break; // while (!m_bStop)
      }
    }

    if (iRead > 0)
    {
      const auto now = std::chrono::steady_clock::now();
      if (m_sourceReopens > 0)
        CLog::Log(LOGINFO,
                  "CFileCache::{} - <{}> the source sends again from byte {}, after {} ms without "
                  "data and {} reopening(s)",
                  __FUNCTION__, m_sourcePath, m_writePos,
                  std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastSourceData)
                      .count(),
                  m_sourceReopens);
      m_sourceReopens = 0;
      m_lastSourceData = now;
    }

    int iTotalWrite = 0;
    while (!m_bStop && (iTotalWrite < iRead))
    {
      int iWrite = 0;
      iWrite = m_pCache->WriteToCache(buffer.get() + iTotalWrite, iRead - iTotalWrite);

      // write should always work. all handling of buffering and errors should be
      // done inside the cache strategy. only if unrecoverable error happened, WriteToCache would return error and we break.
      if (iWrite < 0)
      {
        CLog::Log(LOGERROR, "CFileCache::{} - <{}> error writing to cache", __FUNCTION__,
                  m_sourcePath);
        m_bStop = true;
        break;
      }
      else if (iWrite == 0)
      {
        m_pCache->m_space.Wait(5ms);
      }

      iTotalWrite += iWrite;

      // check if seek was asked. otherwise if cache is full we'll freeze.
      if (m_seekEvent.Wait(0ms))
      {
        if (!m_bStop)
          m_seekEvent.Set(); // make sure we get the seek event later.
        break;
      }
    }

    m_writePos += iTotalWrite;

    // under estimate write rate by a second, to
    // avoid uncertainty at start of caching
    m_writeRateActual = average.Rate(m_writePos, 1000);

   /* NOTE: We can only reliably test for low speed condition, when the cache is *really*
    * filling. This is because as soon as it's full the average-
    * rate will become approximately the current-rate which can flag false
    * low read-rate conditions.
    */
    int64_t turnForward = 0;
    int64_t turnMaxForward = 0;
    if (m_bFilling && byTurns && m_zones->TurnForward(turnForward, turnMaxForward))
    {
      // Hades: by turns, what the zones hold for the reader, against what they can hold
      if (turnForward + m_chunkSize >= turnMaxForward)
      {
        if (m_writeRateActual < m_writeRate)
          m_writeRateLowSpeed = m_writeRateActual;

        m_bFilling = false;
      }
    }
    else if (m_bFilling && m_forwardCacheSize != 0)
    {
      const int64_t forward = m_pCache->WaitForData(0, 0ms);
      if (forward + m_chunkSize >= m_forwardCacheSize)
      {
        if (m_writeRateActual < m_writeRate)
          m_writeRateLowSpeed = m_writeRateActual;

        m_bFilling = false;
      }
    }
  }
}

// Hades: the room ahead of the reader of the cache in use, which a CDoubleCache halves once it shares
// its memory among more zones: the level of the cache that the player is told (maxforward) and the
// measure of a slow source follow it. Unchanged for a cache on disk (no bound) and for one or two zones.
void CFileCache::FollowForwardSize()
{
  const int64_t forward = m_pCache->GetForwardSize();
  if (forward > 0 && m_forwardCacheSize != 0 && forward != m_forwardCacheSize)
  {
    m_forwardCacheSize = forward;
    m_maxForward = forward;
  }
}

void CFileCache::OnExit()
{
  m_bStop = true;

  // make sure cache is set to mark end of file (read may be waiting).
  if (m_pCache)
    m_pCache->EndOfInput();

  // just in case someone's waiting...
  m_seekEnded.Set();
}

bool CFileCache::Exists(const CURL& url)
{
  return CFile::Exists(url.Get());
}

int CFileCache::Stat(const CURL& url, struct __stat64* buffer)
{
  return CFile::Stat(url.Get(), buffer);
}

ssize_t CFileCache::Read(void* lpBuf, size_t uiBufSize)
{
  std::unique_lock lock(m_sync);
  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }
  int64_t iRc;

  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

retry:
  // attempt to read
  iRc = m_pCache->ReadFromCache((char *)lpBuf, uiBufSize);
  if (iRc > 0)
  {
    m_readPos += iRc;
    return (int)iRc;
  }

  if (iRc == CACHE_RC_WOULD_BLOCK)
  {
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }

    // just wait for some data to show up (a player waits out a source that stalls: Hades)
    bool aborted = false;
    iRc = ReaderWaitsOutStalls() ? WaitOutStall(aborted) : WaitForCacheData(1, 10s, aborted);
    if (aborted)
    {
      CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> read aborted by the reader", __FUNCTION__,
                m_sourcePath);
      return -1;
    }
    if (iRc > 0)
      goto retry;
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }
  }

  if (iRc == CACHE_RC_TIMEOUT)
  {
    CLog::Log(LOGWARNING, "CFileCache::{} - <{}> timeout waiting for data", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  if (iRc == 0)
  {
    if (!m_sourcePositionValid)
    {
      SetLastError(m_seekError != 0 ? m_seekError : EIO);
      return -1;
    }
    // Hades: the cache thread gave up on a source that stopped before the end of the file: an
    // error, not the end of the file (a player ends with an error, not as if it had played it all)
    if (m_sourceFailed)
    {
      CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> no data at {}: the source was given up on",
                __FUNCTION__, m_sourcePath, m_readPos.load());
      SetLastError(EIO);
      return -1;
    }
    return 0;
  }

  if (iRc == CACHE_RC_ERROR)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> cache strategy returned error", __FUNCTION__,
              m_sourcePath);
    SetLastError(EIO);
    return -1;
  }

  // unknown error code
  CLog::Log(LOGERROR, "CFileCache::{} - <{}> cache strategy returned unknown error code {}",
            __FUNCTION__, m_sourcePath, (int)iRc);
  return -1;
}

int64_t CFileCache::Seek(int64_t iFilePosition, int iWhence)
{
  std::unique_lock lock(m_sync);

  if (!m_pCache)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> sanity failed. no cache strategy!", __FUNCTION__,
              m_sourcePath);
    return -1;
  }

  int64_t iCurPos = m_readPos;
  int64_t iTarget = iFilePosition;
  if (iWhence == SEEK_END)
    iTarget = m_fileSize + iTarget;
  else if (iWhence == SEEK_CUR)
    iTarget = iCurPos + iTarget;
  else if (iWhence != SEEK_SET)
    return -1;

  if (iTarget == m_readPos && m_sourcePositionValid && m_pCache->IsReadPositionValid())
    return m_readPos;

  const bool sourcePositionInvalid = !m_sourcePositionValid;
  m_nSeekResult = m_pCache->Seek(iTarget);
  // Hades: by turns (CDoubleCache::Seek()), a place of the file read by turns goes on a little past the
  // data of its zone, which is on its way: the reader waits for it as at a read, for up to 5 s (as
  // CCircularCache does just past its end), then asks the cache thread
  if (m_nSeekResult == CACHE_RC_WOULD_BLOCK && !sourcePositionInvalid)
  {
    XbmcThreads::EndTime<> deadline{5s};
    while (m_nSeekResult == CACHE_RC_WOULD_BLOCK && !deadline.IsTimePast())
    {
      bool aborted = false;
      WaitForCacheData(1, 100ms, aborted);
      if (aborted)
      {
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> seek aborted by the reader", __FUNCTION__,
                  m_sourcePath);
        return -1;
      }
      m_nSeekResult = m_pCache->Seek(iTarget);
    }
  }
  if (m_nSeekResult != iTarget || sourcePositionInvalid)
  {
    if (m_seekPossible == 0)
    {
      if (sourcePositionInvalid && m_nSeekResult == iTarget)
        m_pCache->Seek(m_readPos);
      if (sourcePositionInvalid)
      {
        SetLastError(m_seekError != 0 ? m_seekError : EIO);
        return -1;
      }
      return m_nSeekResult;
    }

    // Never request closer to end than one chunk. Speeds up tag reading
    m_seekPos = m_fileSize > 0 ? std::min(iTarget, std::max((int64_t)0, m_fileSize - m_chunkSize))
                               : iTarget;

    m_nSeekResult = -1;
    m_seekError = 0;
    m_seekEnded.Reset();
    m_seekEvent.Set();
    while (!m_seekEnded.Wait(100ms))
    {
      // SeekEnded will never be set if FileCache thread is not running
      if (!CThread::IsRunning())
        return -1;
      // the reader closes: it does not wait for a source seek that the network holds up
      if (ReadAborted())
      {
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> seek aborted by the reader", __FUNCTION__,
                  m_sourcePath);
        return -1;
      }
    }

    if (m_nSeekResult != m_seekPos)
    {
      SetLastError(m_seekError);
      return -1;
    }

    /* wait for any remaining data */
    if(m_seekPos < iTarget)
    {
      CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> waiting for position {}", __FUNCTION__,
                m_sourcePath, iTarget);
      bool aborted = false;
      if (WaitForCacheData(static_cast<uint32_t>(iTarget - m_seekPos), 10s, aborted) <
          iTarget - m_seekPos)
      {
        if (aborted)
          CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> seek aborted by the reader", __FUNCTION__,
                    m_sourcePath);
        else
          CLog::Log(LOGWARNING, "CFileCache::{} - <{}> failed to get remaining data", __FUNCTION__,
                    m_sourcePath);
        return -1;
      }
      m_pCache->Seek(iTarget);
    }
    m_readPos = iTarget;
  }
  else
    m_readPos = iTarget;

  return iTarget;
}

int64_t CFileCache::WaitForCacheData(uint32_t minimum,
                                     std::chrono::milliseconds timeout,
                                     bool& aborted)
{
  aborted = false;
  if (!m_readAbort)
    return m_pCache->WaitForData(minimum, timeout);

  // The same wait, in slices of at most 100 ms between which the abort flag of the reader is
  // looked at. Between the slices nothing is lost: the data stays in the cache. A slice that ends
  // before its time ended the wait itself (the data is there, or the end of the input), whatever
  // minimum the cache strategy settled for; one that runs out only goes on to the next.
  XbmcThreads::EndTime<> deadline{timeout};
  for (;;)
  {
    if (*m_readAbort)
    {
      aborted = true;
      return 0;
    }
    const auto left = deadline.GetTimeLeft();
    const auto slice = std::min(left, 100ms);
    const auto start = std::chrono::steady_clock::now();
    const int64_t avail = m_pCache->WaitForData(minimum, slice);
    if (avail >= minimum || left <= 100ms || std::chrono::steady_clock::now() - start < slice)
      return avail;
  }
}

bool CFileCache::ReaderWaitsOutStalls() const
{
  // a reader that can stop at once (READ_ABORT) and waits (READ_WAIT), a file whose length is
  // known and not yet read to its end: the silence of its source is not its end. A source of
  // unknown length (a live stream) keeps the 10 s after which no data is the end, as before.
  return m_readWait && m_readAbort && m_fileSize > 0 && m_readPos < m_fileSize;
}

int64_t CFileCache::WaitOutStall(bool& aborted)
{
  // The cache thread reopens the source at the byte it stopped at for as long as it stays silent,
  // and ends the input when it gives up on it (ReopenStalledSource()); data, the end of the input,
  // a failed seek or the reader's abort end this wait. Between slices of 100 ms the reader is told
  // how long it has waited.
  const auto start = std::chrono::steady_clock::now();
  bool told = false;
  for (;;)
  {
    const int64_t avail = WaitForCacheData(1, 100ms, aborted);
    if (aborted || avail > 0 || m_pCache->IsEndOfInput() || !m_sourcePositionValid ||
        !CThread::IsRunning())
    {
      if (told)
        CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> the wait at {} ends after {} ms", __FUNCTION__,
                  m_sourcePath, m_readPos.load(),
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count());
      return avail;
    }
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    if (!told && waited >= 1s)
    {
      told = true;
      CLog::Log(LOGDEBUG, "CFileCache::{} - <{}> the reader waits for the source at {} of {}",
                __FUNCTION__, m_sourcePath, m_readPos.load(), m_fileSize.load());
    }
    (*m_readWait)(waited);
  }
}

bool CFileCache::ReopenStalledSource(ssize_t iRead)
{
  // a cache that is being stopped neither pauses, nor reopens, nor logs (the caller leaves)
  if (m_bStop)
    return true;
  const auto now = std::chrono::steady_clock::now();
  const auto silent =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastSourceData);
  const bool waits = m_readerWaits;
  if (waits)
  {
    // what the latest answer of the source says (an HTTP source; others answer nothing)
    int code = 0;
    IFile* imp = m_source->GetImplementation();
    const SourceAnswer answer =
        imp ? ClassifyAnswer(imp->GetProperty(FileProperty::RESPONSE_PROTOCOL), code)
            : SourceAnswer::NONE;
    if (answer == SourceAnswer::SHORTER)
    {
      CLog::Log(LOGWARNING,
                "CFileCache::{} - <{}> the source has nothing from byte {} of the {} it announced "
                "(HTTP {}): taken as the end of the file",
                __FUNCTION__, m_sourcePath, m_writePos, m_fileSize.load(), code);
      return false;
    }
    if (answer == SourceAnswer::REFUSED)
    {
      CLog::Log(LOGERROR,
                "CFileCache::{} - <{}> the source refuses the file at byte {} of {} (HTTP {}): "
                "given up on, the read fails",
                __FUNCTION__, m_sourcePath, m_writePos, m_fileSize.load(), code);
      m_sourceFailed = true;
      return false;
    }
    if (m_seekPossible == 0)
    {
      // it cannot be reopened at the byte it stopped at (a server without ranges): the end of
      // what it sent, as before
      CLog::Log(LOGWARNING,
                "CFileCache::{} - <{}> the source stopped at byte {} of {} and cannot be reopened "
                "there (it cannot seek): taken as the end of the file",
                __FUNCTION__, m_sourcePath, m_writePos, m_fileSize.load());
      return false;
    }
    if (silent >= m_sourceSilenceLimit)
    {
      CLog::Log(LOGERROR,
                "CFileCache::{} - <{}> the source has sent nothing for {} s, at byte {} of {}: "
                "given up on after {} reopening(s), the read fails",
                __FUNCTION__, m_sourcePath, silent.count() / 1000, m_writePos, m_fileSize.load(),
                m_sourceReopens);
      m_sourceFailed = true;
      return false;
    }
  }

  const auto pause =
      std::min<std::chrono::milliseconds>(FIRST_REOPEN_PAUSE * (1 << std::min(m_sourceReopens, 4)),
                                          MAX_REOPEN_PAUSE);
  m_sourceReopens++;
  // every attempt of the first ones; then, for a source that stays silent, a line every 30 s
  const bool log = m_sourceReopens <= MAX_SOURCE_REOPENS || now - m_lastStallLog >= STALL_LOG_INTERVAL;
  if (log)
  {
    m_lastStallLog = now;
    if (!waits)
      CLog::Log(LOGWARNING,
                "CFileCache::{} - <{}> source read returned {} at {} of {} bytes, reopening it in "
                "{} ms (attempt {} of {})",
                __FUNCTION__, m_sourcePath, iRead, m_writePos, m_fileSize.load(), pause.count(),
                m_sourceReopens, MAX_SOURCE_REOPENS);
    else
      CLog::Log(LOGWARNING,
                "CFileCache::{} - <{}> source read returned {} at {} of {} bytes, {} ms without "
                "data: reopening it in {} ms (attempt {}; the reader waits, given up on after {} "
                "s without data)",
                __FUNCTION__, m_sourcePath, iRead, m_writePos, m_fileSize.load(), silent.count(),
                pause.count(), m_sourceReopens,
                std::chrono::duration_cast<std::chrono::seconds>(m_sourceSilenceLimit).count());
  }
  if (m_seekEvent.Wait(pause))
  {
    if (!m_bStop)
      m_seekEvent.Set(); // hack so that later we realize seek is needed
    return true;
  }
  if (m_bStop)
    return true;
  const int64_t reopened = m_source->Seek(m_writePos, SEEK_SET);
  if (reopened != m_writePos && !m_bStop && log)
    CLog::Log(LOGWARNING, "CFileCache::{} - <{}> reopening at {} returned {}", __FUNCTION__,
              m_sourcePath, m_writePos, reopened);
  return true;
}

void CFileCache::Close()
{
  StopThread();

  std::unique_lock lock(m_sync);
  if (m_pCache)
    m_pCache->Close();

  m_source->Close();
}

int64_t CFileCache::GetPosition()
{
  return m_readPos;
}

int64_t CFileCache::GetLength()
{
  return m_fileSize;
}

void CFileCache::StopThread(bool bWait /*= true*/)
{
  m_bStop = true;
  //Process could be waiting for seekEvent
  m_seekEvent.Set();
  CThread::StopThread(bWait);
}

const std::string CFileCache::GetProperty(XFILE::FileProperty type, const std::string &name) const
{
  if (!m_source->GetImplementation())
    return IFile::GetProperty(type, name);

  return m_source->GetImplementation()->GetProperty(type, name);
}

int CFileCache::IoControl(IOControl request, void* param)
{
  if (request == IOControl::CACHE_STATUS)
  {
    SCacheStatus* status = (SCacheStatus*)param;
    status->maxforward = m_maxForward;
    status->forward = m_pCache->WaitForData(0, 0ms);
    // Hades: by turns, the bytes of the stream that the zones hold for the reader (the zone it reads
    // now is one of several), and that they hold once full
    int64_t forward = 0;
    int64_t maxForward = 0;
    if (m_zones && m_zones->TurnForward(forward, maxForward))
    {
      status->maxforward = maxForward;
      status->forward = forward;
    }
    status->maxrate = m_writeRate;
    status->currate = m_writeRateActual;
    status->lowrate = m_writeRateLowSpeed;
    m_writeRateLowSpeed = 0; // Reset low speed condition
    status->sourceBytes = m_sourceBytes.load();
    status->sourceWaitMs = m_sourceWaitUs.load() / 1000;
    status->sourceFillSeeks = m_fillSeeks.load();
    status->sourceSeeks = m_sourceSeeks.load() + status->sourceFillSeeks;
    status->sourceCounted = true;
    return 0;
  }

  if (request == IOControl::CACHE_SETRATE)
  {
    m_writeRate = *static_cast<uint32_t*>(param);

    const double mBits = m_writeRate / 1024.0 / 1024.0 * 8.0; // Mbit/s

    // calculates wait time inversely proportional to the bitrate
    // and limited between 30 - 100 ms
    const int wait = std::clamp(static_cast<int>(110.0 - mBits), 30, 100);

    m_processWait = std::chrono::milliseconds(wait);

    CLog::Log(LOGDEBUG,
              "CFileCache::IoControl - setting maxRate to {:.2f} Mbit/s with processWait of {} ms",
              mBits, wait);
    return 0;
  }

  if (request == IOControl::SEEK_POSSIBLE)
    return m_seekPossible;

  if (request == IOControl::READ_ABORT)
  {
    // the reader's flag (set before its reads): its waits for data end when it is true. The
    // source is not given it: the source stops with the cache thread (StopThread()).
    m_readAbort = static_cast<const std::atomic<bool>*>(param);
    return 0;
  }

  if (request == IOControl::READ_WAIT)
  {
    // the reader's function, set and cleared on its own thread around its reads; once given, the
    // cache thread keeps reopening a source that stalls (ReopenStalledSource())
    m_readWait = static_cast<const std::function<void(std::chrono::milliseconds)>*>(param);
    if (m_readWait)
      m_readerWaits = true;
    return 0;
  }

  if (request == IOControl::SOURCE_FAILED)
    return m_sourceFailed ? 1 : 0;

  if (request == IOControl::CACHED_POSITION)
    return m_pCache && m_pCache->IsCachedPosition(*static_cast<const int64_t*>(param)) ? 1 : 0;

  return -1;
}

namespace
{
//! Hades: how long whoever closes a cached file waits for the cache thread to stop. The thread stops
//! at its next look at m_bStop, within a few ms; only a call to its source that does not return (a
//! server that stopped answering: SMB, NFS) holds it longer, until the source answers or its client
//! gives up (CFileCache::CloseUnlessHeld()).
constexpr auto CLOSE_WAIT = std::chrono::milliseconds(250);

//! Hades: the caches being closed on threads of their own (CFileCache::CloseInBackground()). Never
//! freed, so that a close that outlives CFileCache::FinishClosing() does not touch a freed object.
struct BackgroundCloses
{
  std::mutex lock;
  std::condition_variable ended;
  int count = 0;
  bool finishing = false; //!< Kodi is closing: no close goes to the background any more
};

BackgroundCloses& Closes()
{
  static BackgroundCloses* closes = new BackgroundCloses;
  return *closes;
}
} // namespace

bool CFileCache::CloseUnlessHeld()
{
  // told to stop, without waiting, and then waited for a moment
  StopThread(false);
  if (IsRunning() && !Join(CLOSE_WAIT))
  {
    // the reader goes away with its file: what it gave for its reads is not kept (only its reads,
    // on its own thread, use it)
    m_readAbort = nullptr;
    m_readWait = nullptr;
    return false;
  }
  Close();
  return true;
}

void CFileCache::CloseInBackground(std::unique_ptr<CFileCache> cache)
{
  if (!cache)
    return;

  BackgroundCloses& closes = Closes();
  {
    std::unique_lock lock(closes.lock);
    if (closes.finishing)
    {
      lock.unlock();
      CLog::Log(LOGINFO, "CFileCache::{} - <{}> Kodi is closing: the file is closed now",
                __FUNCTION__, cache->m_sourcePath);
      cache->Close();
      return;
    }
    ++closes.count;
  }

  const std::string path = cache->m_sourcePath;
  CLog::Log(LOGINFO,
            "CFileCache::{} - <{}> the cache did not stop within {} ms, held in a call to its "
            "source: the file is closed in the background, once the source answers or its client "
            "gives up",
            __FUNCTION__, path, CLOSE_WAIT.count());
  try
  {
    std::thread(
        [cache = std::move(cache), path]() mutable
        {
          const auto start = std::chrono::steady_clock::now();
          try
          {
            cache->Close();
            cache.reset();
          }
          catch (...)
          {
            CLog::Log(LOGERROR, "CFileCache::CloseInBackground - <{}> unhandled exception", path);
          }
          CLog::Log(LOGINFO, "CFileCache::CloseInBackground - <{}> closed, {} ms later", path,
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count());
          BackgroundCloses& closes = Closes();
          {
            std::unique_lock lock(closes.lock);
            --closes.count;
          }
          closes.ended.notify_all();
        })
        .detach();
  }
  catch (const std::system_error& e)
  {
    // no thread: the cache went with the function that was to close it, which closed it here
    CLog::Log(LOGERROR,
              "CFileCache::{} - <{}> no thread to close the file ({}): it was closed here",
              __FUNCTION__, path, e.what());
    {
      std::unique_lock lock(closes.lock);
      --closes.count;
    }
    closes.ended.notify_all();
  }
}

void CFileCache::FinishClosing()
{
  BackgroundCloses& closes = Closes();
  std::unique_lock lock(closes.lock);
  closes.finishing = true;
  if (closes.count == 0)
    return;

  // a call to a server that does not answer returns at the timeout of its client (SMB, NFS)
  int64_t timeout = 30;
  if (const auto component = CServiceBroker::GetSettingsComponent(); component)
  {
    const auto advanced = component->GetAdvancedSettings();
    if (advanced)
      timeout = std::max<int64_t>(advanced->m_sambaclienttimeout,
                                  static_cast<int64_t>(advanced->m_nfsTimeout));
  }
  const std::chrono::seconds limit(timeout + 2);
  CLog::Log(LOGINFO,
            "CFileCache::{} - {} file(s) closing in the background: waited for (at most {} s)",
            __FUNCTION__, closes.count, limit.count());
  const auto start = std::chrono::steady_clock::now();
  if (closes.ended.wait_for(lock, limit, [&closes] { return closes.count == 0; }))
    CLog::Log(LOGINFO, "CFileCache::{} - closed in {} ms", __FUNCTION__,
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start)
                  .count());
  else
    CLog::Log(LOGWARNING, "CFileCache::{} - {} file(s) did not close within {} s: left",
              __FUNCTION__, closes.count, limit.count());
}
