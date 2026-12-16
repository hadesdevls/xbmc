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
#include "ServiceBroker.h"
#include "URL.h"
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
#include <inttypes.h>
#include <memory>
#include <stdexcept>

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

class CFileCacheSource final : public IFileCacheSource
{
public:
  bool Open(const CURL& url, unsigned int flags) override { return m_file.Open(url.Get(), flags); }
  void Close() override { m_file.Close(); }
  ssize_t Read(void* buffer, size_t size) override { return m_file.Read(buffer, size); }
  int64_t Seek(int64_t position, int whence) override { return m_file.Seek(position, whence); }
  int64_t GetLength() override { return m_file.GetLength(); }
  int GetChunkSize() override { return m_file.GetChunkSize(); }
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
      m_maxForward = m_fileSize;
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
      m_pCache = std::make_unique<CDoubleCache>(m_pCache.release());
    }
  }

  // open cache strategy
  if (!m_pCache || m_pCache->Open() != CACHE_RC_OK)
  {
    CLog::Log(LOGERROR, "CFileCache::{} - <{}> failed to open cache", __FUNCTION__, m_sourcePath);
    Close();
    return false;
  }

  m_readPos = 0;
  m_writePos = 0;
  m_writeRate = 1024 * 1024;
  m_writeRateActual = 0;
  m_writeRateLowSpeed = 0;
  m_bFilling = true;
  m_sourcePositionValid = true;
  m_seekEvent.Reset();
  m_seekEnded.Reset();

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
  std::unique_ptr<char[]> buffer(new char[m_chunkSize]);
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

  while (!m_bStop)
  {
    bool seekRequested = false;
    if (m_sourcePositionValid)
    {
      m_fileSize = m_source->GetLength();
      seekRequested = m_seekEvent.Wait(0ms);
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
      const bool cacheReachEOF = (cacheMaxPos == m_fileSize);

      bool sourceSeekFailed = false;
      if (!cacheReachEOF || !m_sourcePositionValid)
      {
        const int64_t sourceSeekResult = m_source->Seek(cacheMaxPos, SEEK_SET);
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
        m_readPos = m_seekPos;
        m_writePos = m_pCache->CachedDataEndPos();
        assert(m_writePos == cacheMaxPos);
        average.Reset(m_writePos, bCompleteReset); // Can only recalculate new average from scratch after a full reset (empty cache)
        limiter.Reset(m_writePos);
        m_nSeekResult = m_seekPos;
        m_seekError = 0;
        m_sourcePositionValid = true;
        m_sourceReopens = 0;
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

    // variable read factor based on cache level
    if (useAdaptativeReadFactor)
    {
      // cache level [0.0 - 1.0]
      const double level = static_cast<double>(m_writePos - m_readPos) / m_maxForward;
      readFactor = static_cast<float>(level * -2.5 + 4.0); // read factor [4.0x - 1.5x]
    }

    while (m_writeRate)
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

    const int64_t maxWrite = m_pCache->GetMaxWriteSize(m_chunkSize);
    int64_t maxSourceRead = m_chunkSize;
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
      iRead = m_source->Read(buffer.get(), maxSourceRead);
    if (iRead <= 0)
    {
      // A read that StopThread() ended is no end of the file and no error of the source
      if (m_bStop)
        break; // while (!m_bStop)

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
               m_sourceReopens < MAX_SOURCE_REOPENS)
      {
        // The source stopped before the end of the file and nothing is left in the cache. An HTTP
        // server may answer the range request of a seek with 429 (too many requests) or 503;
        // CCurlFile then reports a successful seek followed by no data, and reporting EOF here
        // would end playback. Reopen the source at the write position after a short pause that
        // grows with each attempt; a seek request or StopThread() interrupts the pause.
        // (StopThread() sets the seek event, and the wait for a seek at the top of this loop can
        // take it: a cache that is being stopped neither pauses nor reopens.)
        if (m_bStop)
          break; // while (!m_bStop)
        const auto pause = FIRST_REOPEN_PAUSE * (1 << m_sourceReopens);
        m_sourceReopens++;
        CLog::Log(LOGWARNING,
                  "CFileCache::{} - <{}> source read returned {} at {} of {} bytes, reopening it in "
                  "{} ms (attempt {} of {})",
                  __FUNCTION__, m_sourcePath, iRead, m_writePos, m_fileSize.load(),
                  pause.count(), m_sourceReopens, MAX_SOURCE_REOPENS);
        if (m_seekEvent.Wait(pause))
        {
          if (!m_bStop)
            m_seekEvent.Set(); // hack so that later we realize seek is needed
          continue; // while (!m_bStop)
        }
        if (m_bStop)
          break; // while (!m_bStop)
        const int64_t reopened = m_source->Seek(m_writePos, SEEK_SET);
        if (reopened != m_writePos && !m_bStop)
          CLog::Log(LOGWARNING, "CFileCache::{} - <{}> reopening at {} returned {}", __FUNCTION__,
                    m_sourcePath, m_writePos, reopened);
        continue; // while (!m_bStop)
      }
      else
      {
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
      m_sourceReopens = 0;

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
    if (m_bFilling && m_forwardCacheSize != 0)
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

    // just wait for some data to show up
    bool aborted = false;
    iRc = WaitForCacheData(1, 10s, aborted);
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
    return 0;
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

  if (iTarget == m_readPos && m_sourcePositionValid)
    return m_readPos;

  const bool sourcePositionInvalid = !m_sourcePositionValid;
  if ((m_nSeekResult = m_pCache->Seek(iTarget)) != iTarget || sourcePositionInvalid)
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
    m_seekPos = std::min(iTarget, std::max((int64_t)0, m_fileSize - m_chunkSize));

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
    status->maxrate = m_writeRate;
    status->currate = m_writeRateActual;
    status->lowrate = m_writeRateLowSpeed;
    m_writeRateLowSpeed = 0; // Reset low speed condition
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

  return -1;
}
