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
#include <limits>
#include <mutex>

using namespace XFILE;

using namespace std::chrono_literals;

namespace
{
// Hades: the turns of CDoubleCache. A return of the reader to another zone, where it left it, after
// reading less than QuickRead() in the one before (4 MiB, or 2 s of the stream where it is more) is
// quick; six in a row begin the turns. A reader of several places comes back to each where it left
// it: up to RETURN_BEHIND before (the next sample of its track began in the last block it read) or
// SKIP_GONE_THROUGH after (the samples of other tracks in between). The seek of a user, and the probes
// of a demuxer looking for a time (a binary search of a TS) or for the elements at the end of a
// Matroska, land anywhere in a zone: a return elsewhere ends the count. A zone the reader left 4
// QuickRead() ago is out of the turns.
// A reader that asks for more than RETURN_BEHIND at once (Lead()) may hold data it took and did not
// use: the demuxer of an MP4 or a MOV read over a network protocol, whose buffer FFmpeg makes twice
// the largest gap between its tracks, up to 16 MiB (ff_configure_buffers_for_index()), takes all
// that its zone holds ahead, up to that, uses a little of it and leaves; it comes back anywhere past
// where it last went to in the zone, up to where its reads stopped, and takes it again. Such a
// reader is where it last went to, no further than Lead() behind where its reads stopped (Where()):
// what it read is how far that went on, in a visit and from one visit to the next.
constexpr uint64_t QUICK_READ = 4 << 20;
constexpr uint64_t QUICK_SECONDS = 2;
constexpr int QUICK_RETURNS = 6;
constexpr int64_t RETURN_BEHIND = 1 << 20;
constexpr uint64_t QUICK_READS_IN_TURN = 4;
// by turns, how long (in seconds of the stream) a miss in what a zone held counts towards a third
// place (Reset()): the subtitles of an MP4 are read every few seconds, each time where no zone was
constexpr uint64_t DROPPED_SECONDS = 60;
// how fast the reader of a zone goes through it: what it reads there and its skips forward of up to
// SKIP_GONE_THROUGH (the samples of other tracks between those of its own), a second, averaged over
// RATE_SECONDS, measured at most every RATE_STEP seconds, RATE_FLOOR at least. Until measured, the
// rate of the stream shared out among the zones, a stream of a rate not known as one of 1 MiB/s.
constexpr int64_t SKIP_GONE_THROUGH = 2 << 20;
constexpr double RATE_SECONDS = 4.0;
constexpr double RATE_STEP = 0.25;
constexpr double RATE_FLOOR = 64 << 10;
constexpr double UNKNOWN_RATE = 1 << 20;
// seconds of the stream ahead of the reader of a zone: short (another zone may take the source), safe
// (the zone filled can leave it to a short one) and full (what a zone is filled to)
constexpr double TURN_SHORT = 3.0;
constexpr double TURN_SAFE = 6.0;
constexpr double TURN_FULL = 30.0;
// where a move of the source is free (FreeMoves()), what a zone gets at least before the source goes
// to the one the reader waits in: a server with a hard disk moves its heads at each, some 15 ms, in
// which a fast network sends less than that. On a slower one that much takes far longer than the heads,
// and it is taken from the zone where the reader waits: of a video whose tracks lie apart, the sound and
// the subtitles each got 2 MiB of the file for a sample of a few KB, and after a jump the video ran dry
// again and again on a source three times as fast as the file (#51). There a zone gets what the source
// sends in MOVE_SECONDS.
constexpr int64_t TURN_WORTH = 2 << 20;
constexpr double MOVE_SECONDS = 0.025;
// how far past the end of its data a CCircularCache waits for the data at a seek (Seek())
constexpr int64_t NEAR_END = 100000;
// when the reader left a zone: never, for a zone that holds no place of the file it read
constexpr uint64_t NEVER = std::numeric_limits<uint64_t>::max();
} // namespace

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
  : m_pCache(impl), m_minForward(minForward), m_read(impl)
{
  assert(NULL != impl);
  m_zones[0] = impl;
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    m_order[i] = i;
    m_slotLeft[i] = NEVER; // (Hades)
  }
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
  m_droppedAt = 0;
  // (Hades: and no turns)
  m_turns = false;
  cache->SetHold(-1);
  m_read = cache;
  m_readSlot = 0;
  m_writeSlot = 0;
  m_backSlot = MAX_ZONES;
  m_readerWaits = false;
  m_readTotal = 0;
  m_mostAsked = 0;
  m_readerPos = 0;
  m_entry = 0;
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    m_slotLeft[i] = NEVER;
    m_slotEntry[i] = 0;
  }
  m_places.fill(SPlace{});
  m_place = 0;
  m_visits = 0;
  m_readAtChange = 0;
  m_quickReturns = 0;
  m_turnForward = 0;
  m_turnMaxForward = 0;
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
  // (Hades: the zone the reader reads, and what it read there, for the turns; by turns, at the end of
  // the data of its zone it goes on in the zone that holds what follows. The most it asks for at
  // once is what it may hold that it did not use (Lead()): for such a reader, what it read is how far
  // it went on (Where()))
  if (iMaxSize > m_mostAsked)
    m_mostAsked = iMaxSize;
  int read = Reading()->ReadFromCache(pBuffer, iMaxSize);
  if (read == CACHE_RC_WOULD_BLOCK && m_turns && GoOn())
    read = Reading()->ReadFromCache(pBuffer, iMaxSize);
  if (read > 0)
  {
    const int64_t from = m_readerPos;
    m_readerPos = from + read;
    uint64_t went = static_cast<uint64_t>(read);
    if (Lead() > 0)
    {
      const int64_t before = Where(from, m_entry);
      const int64_t after = Where(from + read, m_entry);
      went = after > before ? static_cast<uint64_t>(after - before) : 0;
    }
    m_readTotal += went;
    m_placeAdvance[m_place] += went;
  }
  return read;
}

int64_t CDoubleCache::WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout)
{
  CCacheStrategy* cache = Reading();
  // Hades: by turns, the reader that waits at the end of the data of its zone goes on in the zone that
  // holds what follows, where there is one (GoOn())
  if (m_turns && timeout > 0ms && cache->WaitForData(0, 0ms) <= 0 && GoOn())
    cache = Reading();
  if (!m_turns || timeout == 0ms || cache->WaitForData(0, 0ms) >= iMinAvail)
    return cache->WaitForData(iMinAvail, timeout);

  // Hades: by turns, the zone the reader waits in comes first for the cache thread (PlanTurn())
  m_readerWaits = true;
  const int64_t avail = cache->WaitForData(iMinAvail, timeout);
  m_readerWaits = false;
  return avail;
}

bool CDoubleCache::IsReadPositionValid()
{
  return Reading()->IsReadPositionValid(); // (Hades: the zone the reader reads)
}

int64_t CDoubleCache::Seek(int64_t iFilePosition)
{
  // Hades: by turns, the reader goes by itself to the zone that holds the position: the cache thread
  // is not stopped and the source is not moved. A place the reader comes back to where it left it (up
  // to RETURN_BEHIND before or SKIP_GONE_THROUGH after) is read in its own zone where that holds the
  // position; else, as anywhere else (a new place), in the zone that holds it with the most data
  // after it. A place that goes on past the data of its own zone, by up to SKIP_GONE_THROUGH, waits
  // for it there: CACHE_RC_WOULD_BLOCK, the reader is at the end of that data (CFileCache waits and
  // seeks again); else a zone whose data ends just before the position waits for it. A position no
  // zone holds is asked of the cache thread, as without turns.
  if (m_turns)
  {
    bool turns = false;
    CCacheStrategy* zone = nullptr;
    size_t place = 0;
    int64_t from = -1;
    bool wait = false;
    {
      std::unique_lock lock(m_turnsLock);
      turns = m_turns;
      if (turns)
      {
        LeavePlace();
        const size_t back = PlaceAt(iFilePosition);
        const size_t own = back < MAX_PLACES ? m_places[back].slot : MAX_ZONES;
        size_t best = MAX_ZONES;
        if (own < MAX_ZONES && Zone(own)->IsCachedPosition(iFilePosition))
          best = own;
        const bool atOwn = best < MAX_ZONES;
        for (size_t i = 0; i < MAX_ZONES && !atOwn; ++i)
        {
          CCacheStrategy* other = Zone(i);
          if (other && other->IsCachedPosition(iFilePosition) &&
              (best == MAX_ZONES || other->CachedDataEndPos() > Zone(best)->CachedDataEndPos()))
            best = i;
        }
        const auto nearEnd = [iFilePosition](CCacheStrategy* other)
        {
          return other && iFilePosition > other->CachedDataEndPos() &&
                 iFilePosition < other->CachedDataEndPos() + NEAR_END;
        };
        if (best == MAX_ZONES && own < MAX_ZONES &&
            iFilePosition > Zone(own)->CachedDataEndPos() &&
            iFilePosition - Zone(own)->CachedDataEndPos() <= SKIP_GONE_THROUGH)
        {
          best = own;
          wait = true;
        }
        for (size_t i = 0; i < MAX_ZONES && best == MAX_ZONES; ++i)
        {
          if (nearEnd(Zone(i)))
            best = i;
        }
        if (best < MAX_ZONES)
        {
          place = back < MAX_PLACES ? back : NewPlace(iFilePosition);
          // (where its reader was when it left it: for a reader that holds what it did not use, where it
          // last went to there, Where())
          if (back < MAX_PLACES)
            from = Lead() > 0 ? Where(m_places[place].cursor, m_places[place].entry)
                              : m_places[place].cursor;
          m_places[place].slot = best;
          m_places[place].cursor = iFilePosition;
          m_places[place].entry = iFilePosition;
          m_slotEntry[best] = iFilePosition;
          m_readerPos = iFilePosition;
          m_entry = iFilePosition;
          m_place = place;
          ReadIn(best);
          zone = Reading();
        }
      }
    }
    if (turns)
    {
      if (!zone)
        return CACHE_RC_ERROR;
      if (wait)
      {
        // (its reader waits at the end of its data, which it went through)
        const int64_t end = zone->CachedDataEndPos();
        if (zone->Seek(end) == end && from >= 0 && end > from)
          Went(place, end - from);
        return CACHE_RC_WOULD_BLOCK;
      }
      m_readerWaits = iFilePosition > zone->CachedDataEndPos();
      const int64_t position = zone->Seek(iFilePosition);
      m_readerWaits = false;
      if (position == iFilePosition && from >= 0 && iFilePosition > from &&
          (Lead() > 0 || iFilePosition - from <= SKIP_GONE_THROUGH))
        Went(place, iFilePosition - from);
      return position;
    }
  }

  /* Check whether position is NOT in our current cache but IS in another zone.
   * This is faster/more efficient than having to possibly wait for data in the
   * Seek() call below
   */
  CCacheStrategy* cache = Reading(); // (Hades: the zone in use, without turns)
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

  const int64_t position = cache->Seek(iFilePosition); // Normal seek
  if (position == iFilePosition)
  {
    // (Hades: where the reader went to in the zone)
    m_slotEntry[m_readSlot] = iFilePosition;
    m_readerPos = iFilePosition;
    m_entry = iFilePosition;
  }
  return position;
}

// Hades: the zone at m_order[index] becomes the one in use
void CDoubleCache::Use(size_t index)
{
  const size_t slot = m_order[index];
  for (size_t i = index; i > 0; --i)
    m_order[i] = m_order[i - 1];
  m_order[0] = slot;
  // (Hades: for the reader and the writes; the reader waits for the cache thread meanwhile)
  std::unique_lock lock(m_turnsLock);
  WriteIn(slot);
  ReadIn(slot);
}

// Hades: the reader reads the zone in the slot (the cache thread, or the reader by turns, under
// m_turnsLock); the zone it leaves keeps when it was left
void CDoubleCache::ReadIn(size_t slot)
{
  const size_t left = m_readSlot;
  if (left != slot)
    m_slotLeft[left] = m_readTotal.load();
  m_readSlot = slot;
  m_read = Zone(slot);
}

// Hades: the cache thread writes the zone in the slot (under m_turnsLock); the zone it leaves is the
// one written before
void CDoubleCache::WriteIn(size_t slot)
{
  if (slot != m_writeSlot)
    m_backSlot = m_writeSlot;
  m_writeSlot = slot;
  m_pCache = Zone(slot);
}

uint64_t CDoubleCache::QuickRead() const
{
  return std::max<uint64_t>(QUICK_READ, QUICK_SECONDS * m_streamRate);
}

// Hades: (the cache thread, Reset()) the reader comes back to another zone, where it left it or not
// (toItsPlace), after reading readBefore bytes in the one before: true at the sixth quick one in a row
// (the turns begin)
bool CDoubleCache::CountReturn(uint64_t readBefore, bool toItsPlace)
{
  m_quickReturns = readBefore < QuickRead() && toItsPlace ? m_quickReturns + 1 : 0;
  return !m_turns && m_turnsAllowed && m_quickReturns >= QUICK_RETURNS &&
         m_pCache.load()->GetForwardSize() > 0;
}

// Hades: (the cache thread, under m_turnsLock) the turns begin: a place in each zone the reader read,
// where it left it (its own in the zone it reads), each with the rate of the stream shared out
void CDoubleCache::BeginTurns()
{
  const uint64_t read = m_readTotal;
  m_places.fill(SPlace{});
  size_t count = 0;
  for (size_t i = 0; i < m_count; ++i)
  {
    // (a zone that holds nothing holds no place: one emptied when the memory was shared out)
    const size_t slot = m_order[i];
    CCacheStrategy* zone = Zone(slot);
    if (slot != m_readSlot &&
        (m_slotLeft[slot] == NEVER || zone->CachedDataEndPos() <= zone->CachedDataStartPos()))
      continue;
    SPlace& place = m_places[count];
    place.slot = slot;
    place.cursor = Cursor(zone);
    place.entry = m_slotEntry[slot];
    place.left = slot == m_readSlot ? read : m_slotLeft[slot].load();
    place.visit = m_visits + m_count - i; // (m_order: the latest first)
    place.base = m_placeAdvance[count];
    if (slot == m_readSlot)
      m_place = count;
    ++count;
  }
  m_visits += m_count;
  const uint32_t rate = m_streamRate;
  for (size_t i = 0; i < count; ++i)
    m_places[i].rate = (rate > 0 ? rate : UNKNOWN_RATE) / static_cast<double>(count);
  m_rateStamp = Now();
  m_turnForward = 0;
  m_turnMaxForward = 0;
  m_turns = true;
  CLog::Log(LOGINFO,
            "CDoubleCache::{} - ({}) the reader comes back by turns to {} places of the file: they "
            "are filled by turns",
            __FUNCTION__, fmt::ptr(this), count);
}

// Hades: where the reader of the zone is (where its reads stopped)
int64_t CDoubleCache::Cursor(CCacheStrategy* zone)
{
  return zone->CachedDataEndPos() - zone->WaitForData(0, 0ms);
}

// Hades: what the reader may hold that it took and did not use: the most it asked for at once, where
// that is more than RETURN_BEHIND (0: it comes back within RETURN_BEHIND of where its reads stopped)
int64_t CDoubleCache::Lead() const
{
  const uint64_t most = m_mostAsked;
  return most > static_cast<uint64_t>(RETURN_BEHIND) ? static_cast<int64_t>(most) : 0;
}

// Hades: where the reader of a place is: where it last went to there (entry), no further than Lead()
// before where its reads stopped (cursor); the cursor, for a reader that holds nothing it did not use
int64_t CDoubleCache::Where(int64_t cursor, int64_t entry) const
{
  return std::clamp(entry, cursor - Lead(), cursor);
}

// Hades: the lowest position at which the reader comes back to a place: RETURN_BEHIND before where its
// reads stopped; for a reader that holds what it did not use, anywhere past where it last went to
// there, no further than Lead() before where its reads stopped
int64_t CDoubleCache::BackTo(int64_t cursor, int64_t entry) const
{
  return std::min(cursor - RETURN_BEHIND, std::max(entry + 1, cursor - Lead()));
}

// Hades: the reader comes back to a place where it left it: from BackTo() up to SKIP_GONE_THROUGH
// past where its reads stopped
bool CDoubleCache::ToItsPlace(int64_t position, int64_t cursor, int64_t entry) const
{
  return position >= BackTo(cursor, entry) && position <= cursor + SKIP_GONE_THROUGH;
}

// Hades: (by turns) the reader went through n bytes of a place between two of its reads: its skips
// forward; for a reader that holds what it did not use, what it used there (its reads did not count
// it), which is also what it read in all
void CDoubleCache::Went(size_t place, int64_t n)
{
  if (n <= 0)
    return;
  if (Lead() > 0)
    m_readTotal += static_cast<uint64_t>(n);
  m_placeAdvance[place] += static_cast<uint64_t>(n);
}

// Hades: (under m_turnsLock) the place the reader comes back to at the position, where it left one
// (ToItsPlace()): its own first, else the nearest to where its reader is and where its reads stopped
// (MAX_PLACES: none)
size_t CDoubleCache::PlaceAt(int64_t position) const
{
  size_t found = MAX_PLACES;
  int64_t nearest = 0;
  for (size_t i = 0; i < MAX_PLACES; ++i)
  {
    const SPlace& place = m_places[i];
    if (place.slot >= MAX_ZONES || !ToItsPlace(position, place.cursor, place.entry))
      continue;
    const int64_t at = Where(place.cursor, place.entry);
    const int64_t distance = i == m_place      ? -1
                             : position < at   ? at - position
                                               : std::max<int64_t>(position - place.cursor, 0);
    if (found == MAX_PLACES || distance < nearest)
    {
      found = i;
      nearest = distance;
    }
  }
  return found;
}

// Hades: (under m_turnsLock) a new place of the reader at the position, instead of one that holds none
// or else of the one it left longest ago (not its own); its rate is not known: as the others'
size_t CDoubleCache::NewPlace(int64_t position)
{
  size_t chosen = MAX_PLACES;
  double rates = 0;
  size_t count = 0;
  for (size_t i = 0; i < MAX_PLACES; ++i)
  {
    const SPlace& place = m_places[i];
    if (place.slot < MAX_ZONES)
    {
      rates += place.rate;
      ++count;
    }
    if (i == m_place && place.slot < MAX_ZONES)
      continue;
    if (chosen == MAX_PLACES || (m_places[chosen].slot < MAX_ZONES &&
                                 (place.slot >= MAX_ZONES || place.visit < m_places[chosen].visit)))
      chosen = i;
  }
  const uint32_t stream = m_streamRate;
  SPlace& place = m_places[chosen];
  place = SPlace{};
  place.cursor = position;
  place.entry = position;
  place.left = m_readTotal;
  place.visit = ++m_visits;
  place.base = m_placeAdvance[chosen];
  place.rate = count > 0 ? rates / static_cast<double>(count)
                         : (stream > 0 ? stream : UNKNOWN_RATE) / static_cast<double>(m_count);
  return chosen;
}

// Hades: (under m_turnsLock) the reader leaves its place: where, and when
void CDoubleCache::LeavePlace()
{
  SPlace& place = m_places[m_place];
  if (place.slot != m_readSlot)
    return;
  place.cursor = Cursor(Reading());
  place.left = m_readTotal;
  place.visit = ++m_visits;
}

// Hades: (the cache thread, under m_turnsLock) by turns, the reader is at the position in the zone it
// reads (Reset()): at the place it comes back to there, or at a new one
void CDoubleCache::ReaderAt(int64_t position)
{
  size_t place = PlaceAt(position);
  if (place == MAX_PLACES)
    place = NewPlace(position);
  else if (Lead() > 0)
    Went(place, position - Where(m_places[place].cursor, m_places[place].entry));
  m_places[place].slot = m_readSlot;
  m_places[place].cursor = position;
  m_places[place].entry = position;
  m_place = place;
}

// Hades: (the reader, by turns) at the end of the data of its zone, the reader goes on in the zone that
// holds what follows: its zone ran into the data of that one, which keeps it for it (PlanTurn())
bool CDoubleCache::GoOn()
{
  std::unique_lock lock(m_turnsLock);
  if (!m_turns)
    return false;
  CCacheStrategy* reading = Reading();
  const int64_t cursor = Cursor(reading);
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    CCacheStrategy* zone = Zone(i);
    if (zone && zone != reading && zone->IsCachedPosition(cursor) &&
        zone->CachedDataEndPos() > cursor && zone->Seek(cursor) == cursor)
    {
      m_places[m_place].slot = i;
      ReadIn(i);
      return true;
    }
  }
  return false;
}

// Hades: (the cache thread, under m_turnsLock) the turns end
void CDoubleCache::EndTurns(const char* why)
{
  if (!m_turns)
    return;
  m_turns = false;
  m_quickReturns = 0;
  m_turnForward = 0;
  m_turnMaxForward = 0;
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    if (CCacheStrategy* zone = Zone(i))
      zone->SetHold(-1);
  }
  CLog::Log(LOGINFO, "CDoubleCache::{} - ({}) the turns end: {}", __FUNCTION__, fmt::ptr(this),
            why);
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
  {
    // (Hades: the zones were emptied: they hold no place, and the reader shows the turns again)
    std::unique_lock lock(m_turnsLock);
    EndTurns("the memory is shared out again");
    for (size_t i = 0; i < MAX_ZONES; ++i)
      m_slotLeft[i] = NEVER;
  }
  CLog::Log(LOGINFO,
            "CDoubleCache::{} - ({}) the file is read in three places or more by turns: its memory "
            "goes to {} zones, {} bytes ahead of the reader in each",
            __FUNCTION__, fmt::ptr(this), MAX_ZONES, m_pCache.load()->GetForwardSize());
  return true;
}

bool CDoubleCache::Reset(int64_t iSourcePosition)
{
  // Hades: what the reader read since the zone it reads last changed (the turns)
  const uint64_t read = m_readTotal;
  const uint64_t readBefore = read - m_readAtChange;
  m_readAtChange = read;
  m_readerPos = iSourcePosition;
  m_entry = iSourcePosition;
  if (m_turns)
  {
    std::unique_lock lock(m_turnsLock);
    LeavePlace();
  }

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
    if (!m_turns)
      m_missesInDropped = 0; // (Hades: a zone had it)
    CCacheStrategy* back = Zone(m_order[found]);
    bool begin = false;
    if (back != Reading())
    {
      // (Hades: the reader comes back to another zone; where it left it, or elsewhere)
      const int64_t cursor = Cursor(back);
      begin = CountReturn(readBefore,
                          ToItsPlace(iSourcePosition, cursor, m_slotEntry[m_order[found]]));
    }
    // No swap (found == 0): Just use current cache
    Use(found);
    m_slotEntry[m_readSlot] = iSourcePosition; // (Hades: where the reader went to in the zone)
    const bool completeReset = m_pCache.load()->Reset(iSourcePosition);
    if (begin || m_turns)
    {
      // (Hades: the turns begin; or by turns, the reader is at its place)
      std::unique_lock lock(m_turnsLock);
      if (begin)
        BeginTurns();
      else
        ReaderAt(iSourcePosition);
    }
    return completeReset;
  }
  if (readBefore >= QuickRead())
    m_quickReturns = 0; // (Hades: a place no zone had, after reading much)

  // Hades: no zone has it. Where the file comes back for what a zone held when it was given to
  // another place, three misses in a row with no zone having the place in between, it is read in
  // three places or more by turns: with two zones each jump drops what is asked next (#51), so the
  // same memory goes to four. A file read in one or two places misses ahead of what its zones hold,
  // never in what they dropped; a seek of the user may, once for each place, and the next jump
  // finds its place in a zone.
  bool inDropped = false;
  for (const auto& [start, end] : m_dropped)
    inDropped = inDropped || (start >= 0 && iSourcePosition >= start && iSourcePosition <= end);
  // By turns, the reader finds what the zones hold without coming here, and the third place may be one
  // read now and then that goes on far from where it was: the subtitles of an MP4, a sample every few
  // seconds. Each of its reads misses, in no zone that was dropped, and takes the zone of the video or
  // of the sound, which misses next: the misses in what was dropped are counted over DROPPED_SECONDS of
  // the stream, whatever comes in between (#51).
  if (m_turns)
  {
    uint64_t stream = m_streamRate;
    if (stream == 0)
      stream = static_cast<uint64_t>(UNKNOWN_RATE);
    if (read - m_droppedAt > DROPPED_SECONDS * stream)
      m_missesInDropped = 0;
    if (inDropped)
    {
      ++m_missesInDropped;
      m_droppedAt = read;
    }
  }
  else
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
      {
        m_slotEntry[m_readSlot] = iSourcePosition; // (Hades)
        return previous->Reset(iSourcePosition);
      }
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
    if (m_turns)
    {
      // (Hades: by turns, one that holds neither a place the reader reads nor what one of them reads
      // next; else the one whose places the reader left longest ago; never the one it reads. Its
      // places go with what it held. Longest ago by the visits of the reader, not by what it read: a
      // reader that takes ahead counts as gone on nowhere at first (Where()), and all the places it
      // went to meanwhile tie. Of the zones with no place, the one used longest ago, the last in
      // m_order)
      std::unique_lock lock(m_turnsLock);
      std::array<SZoneTurn, MAX_ZONES> zones;
      size_t places = 0;
      TurnZones(zones, places);
      size_t oldest = m_count;
      for (size_t i = 0; i < m_count; ++i)
      {
        const size_t slot = m_order[i];
        if (slot != m_readSlot &&
            (oldest == m_count || zones[slot].used <= zones[m_order[oldest]].used))
          oldest = i;
      }
      if (oldest < m_count)
        index = oldest;
      for (auto& place : m_places)
      {
        if (place.slot == m_order[index])
          place.slot = MAX_ZONES;
      }
    }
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
  m_slotEntry[m_readSlot] = iSourcePosition; // (Hades)
  CCacheStrategy* cache = m_pCache;

  // If new active cache still doesn't have this position, log it
  if (!cache->IsCachedPosition(iSourcePosition))
  {
    CLog::Log(LOGDEBUG, "CDoubleCache::{} - ({}) Cache miss for {} with new={}-{} and old={}-{}",
              __FUNCTION__, fmt::ptr(this), iSourcePosition, cache->CachedDataStartPos(),
              cache->CachedDataEndPos(), previous->CachedDataStartPos(),
              previous->CachedDataEndPos());
  }

  const bool completeReset = cache->Reset(iSourcePosition);
  if (completeReset)
    cache->ClearEndOfInput();
  if (m_turns)
  {
    // (Hades: by turns, the reader is at its place in the zone, a new one or one whose data was
    // dropped)
    std::unique_lock lock(m_turnsLock);
    ReaderAt(iSourcePosition);
  }
  return completeReset;
}

void CDoubleCache::EndOfInput()
{
  // (Hades: also the zone the reader reads, by turns another one: it may wait for data there)
  m_pCache.load()->EndOfInput();
  Reading()->EndOfInput();
}

bool CDoubleCache::IsEndOfInput()
{
  return Reading()->IsEndOfInput(); // (Hades: the zone the reader reads)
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

// Hades: which zone the cache thread fills, by turns. Each zone has its reader's time ahead: what it
// holds ahead of its reader, at the rate its reader goes through it. The zone that is filled keeps the
// source until it holds TURN_FULL seconds (or as much as its memory holds), unless another runs short
// (TURN_SHORT) once the zone filled is safe (TURN_SAFE): the source moves seldom, and a zone the
// reader is about to need is not left short; but where the reader waits in the zone written before,
// the source goes back to it at once, as without turns (CCurlFile still has the connection it left
// there, where the host allows two: no new request); and where a move is no request at all
// (FreeMoves()), it goes to any zone the reader waits in, once the one filled got enough for a move
// (TURN_WORTH). Then the shortest one of those under half of their time (or short), or none until one
// is.
CDoubleCache::STurnPlan CDoubleCache::PlanTurns(const std::vector<STurnZone>& zones, int64_t chunk)
{
  STurnPlan plan;
  const size_t count = zones.size();
  std::vector<double> time(count);
  std::vector<double> target(count);
  std::vector<bool> fillable(count);
  int writing = -1;
  bool first = true;
  for (size_t i = 0; i < count; ++i)
  {
    const STurnZone& zone = zones[i];
    const double rate = std::max(zone.rate, 1.0);
    const double ahead = zone.waiting ? 0.0 : static_cast<double>(zone.ahead);
    time[i] = ahead / rate;
    target[i] = std::min(static_cast<double>(zone.capacity - chunk), TURN_FULL * rate);
    fillable[i] = !zone.complete && zone.capacity - zone.ahead >= chunk;
    if (zone.writing)
      writing = static_cast<int>(i);
    plan.need += rate;
    // what the zones hold for the reader: as long as the shortest one lets it read (a zone that holds
    // the file to its end does not run short)
    if (!zone.complete)
    {
      const double full = static_cast<double>(zone.capacity) / rate;
      plan.seconds = first ? time[i] : std::min(plan.seconds, time[i]);
      plan.fullSeconds = first ? full : std::min(plan.fullSeconds, full);
      first = false;
    }
  }
  if (first)
    plan.seconds = plan.fullSeconds = TURN_FULL;

  // the zone with the least time ahead that is accepted, the reader's on a tie, then the first
  const auto shortest = [&](auto accept)
  {
    int best = -1;
    for (size_t i = 0; i < count; ++i)
    {
      if (!fillable[i] || !accept(i))
        continue;
      if (best < 0 || time[i] < time[best] ||
          (time[i] == time[best] && zones[i].reading && !zones[best].reading))
        best = static_cast<int>(i);
    }
    return best;
  };

  if (writing >= 0 && fillable[writing] && zones[writing].ahead < target[writing])
  {
    const int other = shortest([&](size_t i) { return static_cast<int>(i) != writing; });
    if (other >= 0 && zones[other].waiting && (zones[other].back || zones[writing].worth))
      plan.fill = other;
    else
      plan.fill = other >= 0 && time[other] < TURN_SHORT && time[writing] >= TURN_SAFE ? other : writing;
  }
  else
    plan.fill = shortest([&](size_t i)
                         { return zones[i].ahead < target[i] / 2 || time[i] < TURN_SHORT; });
  return plan;
}

// Hades: (under m_turnsLock) the zones by turns: those that hold a place the reader read lately (its
// own, and those it left less than QUICK_READS_IN_TURN quick reads ago; places counts them), where
// their places are, and the zones their data goes on in, which their places read next (the zone that
// holds the end of another with data after it: their runs)
void CDoubleCache::TurnZones(std::array<SZoneTurn, MAX_ZONES>& zones, size_t& places) const
{
  const uint64_t read = m_readTotal;
  const uint64_t inTurn = QUICK_READS_IN_TURN * QuickRead();
  zones.fill(SZoneTurn{});
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    if (CCacheStrategy* zone = Zone(i))
    {
      zones[i].beg = zone->CachedDataStartPos();
      zones[i].end = zone->CachedDataEndPos();
    }
  }
  places = 0;
  for (size_t p = 0; p < MAX_PLACES; ++p)
  {
    const SPlace& place = m_places[p];
    const bool own = p == m_place;
    if (place.slot >= MAX_ZONES || !Zone(place.slot) || (!own && read - place.left > inTurn))
      continue;
    ++places;
    SZoneTurn& zone = zones[place.slot];
    const int64_t cursor = own ? Cursor(Zone(place.slot)) : place.cursor;
    const int64_t back = std::max<int64_t>(BackTo(cursor, place.entry), 0);
    const int64_t at = Where(cursor, place.entry);
    zone.turns = true;
    if (zone.first < 0 || cursor < zone.first)
      zone.first = cursor;
    if (zone.back < 0 || back < zone.back)
      zone.back = back;
    if (zone.last < 0 || at > zone.last)
    {
      zone.last = at;
      zone.leader = p;
    }
    zone.used = std::max(zone.used, own ? std::numeric_limits<uint64_t>::max() : place.visit);
  }
  for (size_t pass = 0; pass < MAX_ZONES; ++pass)
  {
    for (size_t i = 0; i < MAX_ZONES; ++i)
    {
      SZoneTurn& zone = zones[i];
      if (!zone.turns || zone.next < MAX_ZONES)
        continue;
      for (size_t j = 0; j < MAX_ZONES; ++j)
      {
        if (j != i && Zone(j) && zones[j].beg <= zone.end && zones[j].end > zone.end &&
            (zone.next == MAX_ZONES || zones[j].end > zones[zone.next].end))
          zone.next = j;
      }
      if (zone.next < MAX_ZONES)
        zones[zone.next].turns = true;
    }
  }
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    if (!zones[i].turns)
      continue;
    size_t last = i;
    while (zones[last].next < MAX_ZONES)
    {
      last = zones[last].next;
      zones[last].used = std::max(zones[last].used, zones[i].used);
    }
    zones[i].run = last;
  }
}

// Hades: where a zone keeps its places from: where their readers come back to (BackTo()), or the start
// of the zone where that is less (a cursor the zone no longer holds stays as it is: SetHold() lets it
// go)
int64_t CDoubleCache::Behind(const SZoneTurn& zone)
{
  return zone.first >= zone.beg ? std::max(zone.back, zone.beg) : zone.first;
}

// Hades: (the cache thread) by turns, the zone to fill next. The places are those the reader read
// lately; once it reads one only, the turns end and the zone written is the one it reads.
// Each run of zones is filled at its last zone, for the last of its places (PlanTurns()); a zone keeps
// the data that the places of its run read next, from the end of the zone before it or from its first
// place, and a run keeps the data of its first zone for a run behind it that runs into it: that one
// stops there and its places go on into it (GoOn()). A run stops so only where that zone can keep
// it with TURN_SAFE seconds of room for the last of its places, and a zone keeps what it holds for
// its places while that leaves TURN_SHORT seconds; else the zones fill as they would.
CDoubleCache::STurn CDoubleCache::PlanTurn(size_t chunk, int64_t fileSize)
{
  STurn turn;
  std::unique_lock lock(m_turnsLock);
  if (!m_turns)
    return turn;

  std::array<SZoneTurn, MAX_ZONES> zones;
  size_t places = 0;
  TurnZones(zones, places);
  if (places < 2)
  {
    EndTurns("the reader reads one place");
    if (m_writeSlot != m_readSlot)
    {
      WriteIn(m_readSlot);
      turn.action = STurn::Action::MOVE;
      turn.position = m_pCache.load()->CachedDataEndPos();
    }
    return turn;
  }

  // the rate of the reader of each place: its advance a second, averaged
  const auto now = Now();
  const double step = std::chrono::duration<double>(now - m_rateStamp).count();
  if (step >= RATE_STEP)
  {
    for (size_t p = 0; p < MAX_PLACES; ++p)
    {
      SPlace& place = m_places[p];
      const uint64_t advance = m_placeAdvance[p];
      const double measured = static_cast<double>(advance - place.base) / step;
      place.rate += (measured - place.rate) * step / (step + RATE_SECONDS);
      place.base = advance;
    }
    m_rateStamp = now;
  }
  const auto rateOf = [this](size_t place) { return std::max(m_places[place].rate, RATE_FLOOR); };

  // each run: its last place (the leader) and its first; the data its last zone keeps for its places
  // (from the end of each zone before it, from the cursors of its own), and the run that runs into it.
  // A place is kept from where its reader comes back to it (BackTo(), Seek())
  std::array<size_t, MAX_ZONES> leader;
  std::array<int64_t, MAX_ZONES> last;
  std::array<int64_t, MAX_ZONES> first;
  std::array<int64_t, MAX_ZONES> keep;
  last.fill(-1);
  first.fill(-1);
  keep.fill(-1);
  leader.fill(0);
  const auto lower = [](int64_t& at, int64_t position)
  { at = at < 0 || position < at ? position : at; };
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    const SZoneTurn& zone = zones[i];
    if (!zone.turns)
      continue;
    const size_t w = zone.run;
    if (zone.last >= 0 && zone.last > last[w])
    {
      last[w] = zone.last;
      leader[w] = zone.leader;
    }
    if (zone.first >= 0)
      lower(first[w], zone.back);
    if (i == w && zone.first >= 0)
      lower(keep[w], Behind(zone));
    if (zone.next == w)
      lower(keep[w], zone.end);
  }
  // a run fits where its last zone can keep from its first place up to its leader, with seconds of
  // room ahead of it
  const auto fits = [&](size_t w, int64_t from, double seconds)
  {
    CCacheStrategy* zone = Zone(w);
    const double size = static_cast<double>(zone->GetForwardSize() + zone->GetBackSize());
    return last[w] >= 0 && static_cast<double>(last[w] - from) <= size - seconds * rateOf(leader[w]);
  };
  // the run behind another that runs into its first zone (the zone with the lowest start after its
  // end): it stops there where the other keeps that zone for it
  std::array<int64_t, MAX_ZONES> stop;
  stop.fill(-1);
  for (size_t a = 0; a < MAX_ZONES; ++a)
  {
    if (!zones[a].turns || zones[a].run != a || first[a] < 0)
      continue;
    size_t y = MAX_ZONES;
    for (size_t j = 0; j < MAX_ZONES; ++j)
    {
      if (zones[j].turns && zones[j].run != a && zones[j].beg > zones[a].end &&
          (y == MAX_ZONES || zones[j].beg < zones[y].beg))
        y = j;
    }
    if (y == MAX_ZONES)
      continue;
    const size_t w = zones[y].run;
    if (!fits(w, first[a], TURN_SAFE))
      continue;
    stop[a] = zones[y].beg;
    if (y == w)
      lower(keep[w], zones[w].beg);
    lower(first[w], first[a]);
  }
  for (size_t i = 0; i < MAX_ZONES; ++i)
  {
    CCacheStrategy* zone = Zone(i);
    if (!zone)
      continue;
    // what a run cannot keep for all its places is kept for its own places only where it can, or let
    // go: the places get it again from the source. What a zone keeps is let go only once its leader
    // would run short (TURN_SHORT), not where it is merely less safe than a run is joined with: its
    // places read that data next, and letting it go costs them a request each for data the zone had
    int64_t hold = -1;
    if (zones[i].turns && zones[i].run == i)
    {
      if (keep[i] >= 0 && fits(i, first[i], TURN_SHORT))
        hold = keep[i];
      else if (zones[i].first >= 0 && fits(i, zones[i].back, TURN_SHORT))
        hold = Behind(zones[i]);
    }
    zone->SetHold(hold);
  }

  // where this turn began in the zone that is written (or where a seek of the reader left it)
  if (m_turnSlot != m_writeSlot || zones[m_writeSlot].end < m_turnFrom)
  {
    m_turnSlot = m_writeSlot;
    m_turnFrom = zones[m_writeSlot].end;
  }

  const int64_t worth =
      m_sourceRate > 0 ? std::min(static_cast<int64_t>(m_sourceRate * MOVE_SECONDS), TURN_WORTH)
                       : TURN_WORTH;
  std::vector<STurnZone> runs;
  std::vector<size_t> slots;
  const size_t reading = m_places[m_place].slot < MAX_ZONES ? zones[m_places[m_place].slot].run
                                                             : MAX_ZONES;
  for (size_t w = 0; w < MAX_ZONES; ++w)
  {
    if (!zones[w].turns || zones[w].run != w || last[w] < 0)
      continue;
    CCacheStrategy* zone = Zone(w);
    const size_t any = std::numeric_limits<size_t>::max();
    STurnZone z;
    z.ahead = zones[w].end - last[w];
    int64_t room = static_cast<int64_t>(zone->GetMaxWriteSize(any));
    if (stop[w] >= 0)
      room = std::min(room, stop[w] - zones[w].end + static_cast<int64_t>(chunk)); // (its last chunk)
    z.capacity = z.ahead + room;
    z.rate = rateOf(leader[w]);
    z.complete = fileSize > 0 && zones[w].end >= fileSize;
    if (z.complete && !zone->IsEndOfInput())
      zone->EndOfInput(); // its reader gets the end of the file there
    z.writing = w == m_writeSlot;
    z.reading = w == reading;
    z.waiting = z.reading && m_readerWaits;
    // (where a move is free, going back is one like any other: each has to be worth it)
    z.back = !m_freeMoves && w == m_backSlot;
    z.worth = m_freeMoves && z.writing && zones[w].end - m_turnFrom >= worth;
    runs.push_back(z);
    slots.push_back(w);
  }

  const STurnPlan plan = PlanTurns(runs, static_cast<int64_t>(chunk));
  const uint32_t rate = m_streamRate;
  const double stream = rate > 0 ? rate : plan.need;
  turn.forward = static_cast<int64_t>(plan.seconds * stream);
  turn.maxForward = static_cast<int64_t>(plan.fullSeconds * stream);
  turn.need = plan.need;
  m_turnForward = turn.forward;
  m_turnMaxForward = turn.maxForward;
  if (plan.fill >= 0)
    turn.room = runs[plan.fill].capacity - runs[plan.fill].ahead;
  if (plan.fill < 0)
    turn.action = STurn::Action::WAIT;
  else if (slots[plan.fill] != m_writeSlot)
  {
    WriteIn(slots[plan.fill]);
    turn.action = STurn::Action::MOVE;
    turn.position = m_pCache.load()->CachedDataEndPos();
    CLog::Log(LOGDEBUG, "CDoubleCache::{} - ({}) fills the zone that ends at {}: {:.1f} s ahead of its reader",
              __FUNCTION__, fmt::ptr(this), turn.position,
              static_cast<double>(runs[plan.fill].ahead) / runs[plan.fill].rate);
  }
  return turn;
}

// Hades: (the cache thread) the source failed by turns: one zone again, the reader's
int64_t CDoubleCache::LeaveTurns()
{
  std::unique_lock lock(m_turnsLock);
  EndTurns("the source failed");
  WriteIn(m_readSlot);
  return m_pCache.load()->CachedDataEndPos();
}
