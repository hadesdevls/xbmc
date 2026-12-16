/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/SystemClock.h"
#include "CacheStrategy.h"
#include "IFile.h"
#ifdef TARGET_POSIX
#include "PlatformDefs.h"
#include "platform/posix/ConvUtils.h"
#endif
#include "Util.h"
#include "utils/log.h"
#include "SpecialProtocol.h"
#include "URL.h"
#if defined(TARGET_POSIX)
#include "platform/posix/filesystem/PosixFile.h"
#define CacheLocalFile CPosixFile
#elif defined(TARGET_WINDOWS)
#include "platform/win32/filesystem/Win32File.h"
#define CacheLocalFile CWin32File
#endif // TARGET_WINDOWS

#include <cassert>
#include <algorithm>

using namespace XFILE;

using namespace std::chrono_literals;

CCacheStrategy::~CCacheStrategy() = default;

void CCacheStrategy::EndOfInput() {
  m_bEndOfInput = true;
}

bool CCacheStrategy::IsEndOfInput()
{
  return m_bEndOfInput;
}

void CCacheStrategy::ClearEndOfInput()
{
  m_bEndOfInput = false;
}

CSimpleFileCache::CSimpleFileCache()
  : m_cacheFileRead(new CacheLocalFile())
  , m_cacheFileWrite(new CacheLocalFile())
  , m_hDataAvailEvent(NULL)
{
}

CSimpleFileCache::~CSimpleFileCache()
{
  Close();
  delete m_cacheFileRead;
  delete m_cacheFileWrite;
}

int CSimpleFileCache::Open()
{
  Close();

  m_hDataAvailEvent = new CEvent;

  m_filename = CSpecialProtocol::TranslatePath(
      CUtil::GetNextFilename("special://temp/filecache{:03}.cache", 999));
  if (m_filename.empty())
  {
    CLog::Log(LOGERROR, "CSimpleFileCache::{} - Unable to generate a new filename", __FUNCTION__);
    Close();
    return CACHE_RC_ERROR;
  }

  CURL fileURL(m_filename);

  if (!m_cacheFileWrite->OpenForWrite(fileURL, false))
  {
    CLog::Log(LOGERROR, "CSimpleFileCache::{} - Failed to create file \"{}\" for writing",
              __FUNCTION__, m_filename);
    Close();
    return CACHE_RC_ERROR;
  }

  if (!m_cacheFileRead->Open(fileURL))
  {
    CLog::Log(LOGERROR, "CSimpleFileCache::{} - Failed to open file \"{}\" for reading",
              __FUNCTION__, m_filename);
    Close();
    return CACHE_RC_ERROR;
  }

  return CACHE_RC_OK;
}

void CSimpleFileCache::Close()
{
  if (m_hDataAvailEvent)
    delete m_hDataAvailEvent;

  m_hDataAvailEvent = NULL;

  m_cacheFileWrite->Close();
  m_cacheFileRead->Close();

  if (!m_filename.empty() && !m_cacheFileRead->Delete(CURL(m_filename)))
    CLog::Log(LOGWARNING, "SimpleFileCache::{} - Failed to delete cache file \"{}\"", __FUNCTION__,
              m_filename);

  m_filename.clear();
}

size_t CSimpleFileCache::GetMaxWriteSize(const size_t& iRequestSize)
{
  return iRequestSize; // Can always write since it's on disk
}

int CSimpleFileCache::WriteToCache(const char *pBuffer, size_t iSize)
{
  size_t written = 0;
  while (iSize > 0)
  {
    const ssize_t lastWritten =
        m_cacheFileWrite->Write(pBuffer, std::min(iSize, static_cast<size_t>(SSIZE_MAX)));
    if (lastWritten <= 0)
    {
      CLog::Log(LOGERROR, "SimpleFileCache::{} - <{}> Failed to write to cache", __FUNCTION__,
                m_filename);
      return CACHE_RC_ERROR;
    }
    m_nWritePosition += lastWritten;
    iSize -= lastWritten;
    written += lastWritten;
  }

  // when reader waits for data it will wait on the event.
  m_hDataAvailEvent->Set();

  return written;
}

int64_t CSimpleFileCache::GetAvailableRead()
{
  return m_nWritePosition - m_nReadPosition;
}

int CSimpleFileCache::ReadFromCache(char *pBuffer, size_t iMaxSize)
{
  int64_t iAvailable = GetAvailableRead();
  if ( iAvailable <= 0 )
    return m_bEndOfInput ? 0 : CACHE_RC_WOULD_BLOCK;

  size_t toRead = std::min(iMaxSize, static_cast<size_t>(iAvailable));

  size_t readBytes = 0;
  while (toRead > 0)
  {
    const ssize_t lastRead =
      m_cacheFileRead->Read(pBuffer, std::min(toRead, static_cast<size_t>(SSIZE_MAX)));

    if (lastRead == 0)
      break;
    if (lastRead < 0)
    {
      CLog::Log(LOGERROR, "CSimpleFileCache::{} - <{}> Failed to read from cache", __FUNCTION__,
                m_filename);
      return CACHE_RC_ERROR;
    }
    m_nReadPosition += lastRead;
    toRead -= lastRead;
    readBytes += lastRead;
  }

  if (readBytes > 0)
    m_space.Set();

  return readBytes;
}

int64_t CSimpleFileCache::WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout)
{
  if (timeout == 0ms || IsEndOfInput())
    return GetAvailableRead();

  XbmcThreads::EndTime<> endTime{timeout};
  while (!IsEndOfInput())
  {
    int64_t iAvail = GetAvailableRead();
    if (iAvail >= iMinAvail)
      return iAvail;

    if (!m_hDataAvailEvent->Wait(endTime.GetTimeLeft()))
      return CACHE_RC_TIMEOUT;
  }
  return GetAvailableRead();
}

int64_t CSimpleFileCache::Seek(int64_t iFilePosition)
{
  int64_t iTarget = iFilePosition - m_nStartPosition;

  if (iTarget < 0)
  {
    CLog::Log(LOGDEBUG, "CSimpleFileCache::{} - <{}> Request seek to {} before start of cache",
              __FUNCTION__, iFilePosition, m_filename);
    return CACHE_RC_ERROR;
  }

  int64_t nDiff = iTarget - m_nWritePosition;
  if (nDiff > 500000)
  {
    CLog::Log(LOGDEBUG,
              "CSimpleFileCache::{} - <{}> Requested position {} is beyond cached data ({})",
              __FUNCTION__, m_filename, iFilePosition, m_nWritePosition);
    return CACHE_RC_ERROR;
  }

  if (nDiff > 0 &&
      WaitForData(static_cast<uint32_t>(iTarget - m_nReadPosition), 5s) == CACHE_RC_TIMEOUT)
  {
    CLog::Log(LOGDEBUG, "CSimpleFileCache::{} - <{}> Wait for position {} failed. Ended up at {}",
              __FUNCTION__, m_filename, iFilePosition, m_nWritePosition);
    return CACHE_RC_ERROR;
  }

  m_nReadPosition = m_cacheFileRead->Seek(iTarget, SEEK_SET);
  if (m_nReadPosition != iTarget)
  {
    CLog::Log(LOGERROR, "CSimpleFileCache::{} - <{}> Can't seek cache file for position {}",
              __FUNCTION__, iFilePosition, m_filename);
    return CACHE_RC_ERROR;
  }

  m_space.Set();

  return iFilePosition;
}

bool CSimpleFileCache::Reset(int64_t iSourcePosition)
{
  if (IsCachedPosition(iSourcePosition))
  {
    m_nReadPosition = m_cacheFileRead->Seek(iSourcePosition - m_nStartPosition, SEEK_SET);
    return false;
  }

  m_nStartPosition = iSourcePosition;
  m_nWritePosition = m_cacheFileWrite->Seek(0, SEEK_SET);
  m_nReadPosition = m_cacheFileRead->Seek(0, SEEK_SET);
  return true;
}

void CSimpleFileCache::EndOfInput()
{
  CCacheStrategy::EndOfInput();
  m_hDataAvailEvent->Set();
}

int64_t CSimpleFileCache::CachedDataEndPosIfSeekTo(int64_t iFilePosition)
{
  if (iFilePosition >= m_nStartPosition && iFilePosition <= m_nStartPosition + m_nWritePosition)
    return m_nStartPosition + m_nWritePosition;
  return iFilePosition;
}

int64_t CSimpleFileCache::CachedDataStartPos()
{
  return m_nStartPosition;
}

int64_t CSimpleFileCache::CachedDataEndPos()
{
  return m_nStartPosition + m_nWritePosition;
}

bool CSimpleFileCache::IsCachedPosition(int64_t iFilePosition)
{
  return iFilePosition >= m_nStartPosition && iFilePosition <= m_nStartPosition + m_nWritePosition;
}

CCacheStrategy *CSimpleFileCache::CreateNew()
{
  return new CSimpleFileCache();
}


CDoubleCache::CDoubleCache(CCacheStrategy* impl, int64_t minForward)
  : m_pCache(impl), m_minForward(minForward)
{
  assert(NULL != impl);
  m_zones[0] = impl;
  for (size_t i = 0; i < MAX_ZONES; ++i)
    m_order[i] = i;
}

CDoubleCache::~CDoubleCache()
{
  for (auto& zone : m_zones)
    delete zone.exchange(nullptr);
}

int CDoubleCache::Open()
{
  return m_pCache.load()->Open();
}

void CDoubleCache::Close()
{
  CCacheStrategy* cache = m_pCache;
  cache->Close();
  // (Hades: the zones but the one in use go, and it gets back the memory it was made with)
  for (auto& zone : m_zones)
  {
    if (zone.load() != cache)
      delete zone.exchange(nullptr);
    else
      zone = nullptr;
  }
  m_zones[0] = cache;
  for (size_t i = 0; i < MAX_ZONES; ++i)
    m_order[i] = i;
  m_count = 1;
  if (m_shared)
    cache->ShareMemory(1);
  m_shared = false;
  m_maxZones = 2;
  m_dropped.fill({-1, -1});
  m_missesInDropped = 0;
}

size_t CDoubleCache::GetMaxWriteSize(const size_t& iRequestSize)
{
  return m_pCache.load()->GetMaxWriteSize(iRequestSize); // NOTE: Check the active cache only
}

int CDoubleCache::WriteToCache(const char *pBuffer, size_t iSize)
{
  return m_pCache.load()->WriteToCache(pBuffer, iSize);
}

int CDoubleCache::ReadFromCache(char *pBuffer, size_t iMaxSize)
{
  return m_pCache.load()->ReadFromCache(pBuffer, iMaxSize);
}

int64_t CDoubleCache::WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout)
{
  return m_pCache.load()->WaitForData(iMinAvail, timeout);
}

int64_t CDoubleCache::Seek(int64_t iFilePosition)
{
  /* Check whether position is NOT in our current cache but IS in another zone.
   * This is faster/more efficient than having to possibly wait for data in the
   * Seek() call below
   */
  CCacheStrategy* cache = m_pCache;
  if (!cache->IsCachedPosition(iFilePosition))
  {
    for (const auto& slot : m_zones)
    {
      CCacheStrategy* zone = slot.load();
      if (zone && zone != cache && zone->IsCachedPosition(iFilePosition))
      {
        // Return error to trigger a seek event which will swap the caches:
        return CACHE_RC_ERROR;
      }
    }
  }

  return cache->Seek(iFilePosition); // Normal seek
}

// Hades: the zone at m_order[index] becomes the one in use
void CDoubleCache::Use(size_t index)
{
  const size_t slot = m_order[index];
  for (size_t i = index; i > 0; --i)
    m_order[i] = m_order[i - 1];
  m_order[0] = slot;
  m_pCache = Zone(slot);
}

// Hades: the memory goes from two zones to four, each zone with half of what it had (what they held
// is dropped: the zone in use is moving to another place, and the other is to be dropped at the next
// jump). Not where the zones are not in memory, nor where a quarter would be less than the room
// ahead that a zone keeps.
bool CDoubleCache::ShareAmongMoreZones()
{
  if (m_pCache.load()->GetForwardSize() / 2 < std::max<int64_t>(m_minForward, 1))
    return false;
  for (size_t i = 0; i < m_count; ++i)
  {
    if (!Zone(m_order[i])->ShareMemory(2))
      return false;
  }
  m_shared = true;
  m_maxZones = MAX_ZONES;
  CLog::Log(LOGINFO,
            "CDoubleCache::{} - ({}) the file is read in three places or more by turns: its memory "
            "goes to {} zones, {} bytes ahead of the reader in each",
            __FUNCTION__, fmt::ptr(this), MAX_ZONES, m_pCache.load()->GetForwardSize());
  return true;
}

bool CDoubleCache::Reset(int64_t iSourcePosition)
{
  /* Check if we should (not) swap the caches. Note that when more zones have the
   * requested position, we prefer the one that has the most forward data, the
   * zone in use on a tie
   */
  size_t found = m_count;
  for (size_t i = 0; i < m_count; ++i)
  {
    CCacheStrategy* zone = Zone(m_order[i]);
    if (zone->IsCachedPosition(iSourcePosition) &&
        (found == m_count || zone->CachedDataEndPos() > Zone(m_order[found])->CachedDataEndPos()))
      found = i;
  }
  if (found < m_count)
  {
    m_missesInDropped = 0; // (Hades: a zone had it)
    // No swap (found == 0): Just use current cache
    Use(found);
    return m_pCache.load()->Reset(iSourcePosition);
  }

  // Hades: no zone has it. Where the file comes back for what a zone held when it was given to
  // another place, three misses in a row with no zone having the place in between, it is read in
  // three places or more by turns: with two zones each jump drops what is asked next (#51), so the
  // same memory goes to four. A file read in one or two places misses ahead of what its zones hold,
  // never in what they dropped; a seek of the user may, once for each place, and the next jump
  // finds its place in a zone.
  bool inDropped = false;
  for (const auto& [start, end] : m_dropped)
    inDropped = inDropped || (start >= 0 && iSourcePosition >= start && iSourcePosition <= end);
  m_missesInDropped = inDropped ? m_missesInDropped + 1 : 0;
  if (!m_shared && !m_shareRefused && m_missesInDropped >= 3)
    m_shareRefused = !ShareAmongMoreZones();

  CCacheStrategy* previous = m_pCache;
  size_t index = m_count;
  if (m_count < m_maxZones)
  {
    // Need to swap caches
    CCacheStrategy* pCacheTmp = previous->CreateNew();
    if (m_shared)
      pCacheTmp->ShareMemory(2);
    if (pCacheTmp->Open() != CACHE_RC_OK)
    {
      delete pCacheTmp;
      if (m_count == 1)
        return previous->Reset(iSourcePosition);
    }
    else
    {
      size_t slot = 0;
      while (Zone(slot))
        ++slot;
      m_zones[slot] = pCacheTmp;
      m_order[m_count] = slot;
      index = m_count++;
    }
  }
  if (index == m_count)
  {
    // the zone used longest ago
    index = m_count - 1;
    CCacheStrategy* zone = Zone(m_order[index]);
    if (zone->CachedDataEndPos() > zone->CachedDataStartPos())
    {
      for (size_t i = m_dropped.size() - 1; i > 0; --i)
        m_dropped[i] = m_dropped[i - 1];
      m_dropped[0] = {zone->CachedDataStartPos(), zone->CachedDataEndPos()};
    }
  }

  // Perform actual swap:
  Use(index);
  CCacheStrategy* cache = m_pCache;

  // If new active cache still doesn't have this position, log it
  if (!cache->IsCachedPosition(iSourcePosition))
  {
    CLog::Log(LOGDEBUG, "CDoubleCache::{} - ({}) Cache miss for {} with new={}-{} and old={}-{}",
              __FUNCTION__, fmt::ptr(this), iSourcePosition, cache->CachedDataStartPos(),
              cache->CachedDataEndPos(), previous->CachedDataStartPos(),
              previous->CachedDataEndPos());
  }

  return cache->Reset(iSourcePosition);
}

void CDoubleCache::EndOfInput()
{
  m_pCache.load()->EndOfInput();
}

bool CDoubleCache::IsEndOfInput()
{
  return m_pCache.load()->IsEndOfInput();
}

void CDoubleCache::ClearEndOfInput()
{
  m_pCache.load()->ClearEndOfInput();
}

int64_t CDoubleCache::CachedDataStartPos()
{
  return m_pCache.load()->CachedDataStartPos();
}

int64_t CDoubleCache::CachedDataEndPos()
{
  return m_pCache.load()->CachedDataEndPos();
}

int64_t CDoubleCache::CachedDataEndPosIfSeekTo(int64_t iFilePosition)
{
  /* Return the position on source we would end up after a cache-seek(/reset)
   * Note that we select the cache that has the most forward data already cached
   * for this position
   */
  int64_t ret = m_pCache.load()->CachedDataEndPosIfSeekTo(iFilePosition);
  for (const auto& slot : m_zones)
  {
    if (CCacheStrategy* zone = slot.load())
      ret = std::max(ret, zone->CachedDataEndPosIfSeekTo(iFilePosition));
  }
  return ret;
}

bool CDoubleCache::IsCachedPosition(int64_t iFilePosition)
{
  for (const auto& slot : m_zones)
  {
    CCacheStrategy* zone = slot.load();
    if (zone && zone->IsCachedPosition(iFilePosition))
      return true;
  }
  return false;
}

CCacheStrategy *CDoubleCache::CreateNew()
{
  return new CDoubleCache(m_pCache.load()->CreateNew(), m_minForward);
}

int64_t CDoubleCache::GetForwardSize()
{
  return m_pCache.load()->GetForwardSize();
}
