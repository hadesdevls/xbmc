/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Event.h"

#include <array>
#include <atomic>
#include <stdint.h>
#include <string>
#include <utility>

namespace XFILE {

#define CACHE_RC_OK  0
#define CACHE_RC_ERROR -1
#define CACHE_RC_WOULD_BLOCK -2
#define CACHE_RC_TIMEOUT -3

class IFile; // forward declaration

class CCacheStrategy{
public:
  virtual ~CCacheStrategy();

  virtual int Open() = 0;
  virtual void Close() = 0;

  virtual size_t GetMaxWriteSize(const size_t& iRequestSize) = 0;
  virtual int WriteToCache(const char *pBuffer, size_t iSize) = 0;
  virtual int ReadFromCache(char *pBuffer, size_t iMaxSize) = 0;
  virtual int64_t WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout) = 0;

  virtual int64_t Seek(int64_t iFilePosition) = 0;

  /*!
   \brief Reset cache position
   \param iSourcePosition position to reset to
   \return Whether a full reset was performed, or not (e.g. only cache swap)
   \sa CCacheStrategy
   */
  virtual bool Reset(int64_t iSourcePosition) = 0;

  virtual void EndOfInput(); // mark the end of the input stream so that Read will know when to return EOF
  virtual bool IsEndOfInput();
  virtual void ClearEndOfInput();

  virtual int64_t CachedDataEndPosIfSeekTo(int64_t iFilePosition) = 0;
  virtual int64_t CachedDataStartPos() = 0;
  virtual int64_t CachedDataEndPos() = 0;
  virtual bool IsCachedPosition(int64_t iFilePosition) = 0;

  virtual CCacheStrategy *CreateNew() = 0;

  /*!
   \brief Hades: hold 1/parts of the memory the cache was made with, dropping what it holds. An open
          cache takes its new memory at once, freeing the old one first. CDoubleCache shares its
          memory among more zones with it.
   \return false where the cache is not in memory (it is left as it is)
   */
  virtual bool ShareMemory(unsigned int /* parts */) { return false; }

  //! Hades: the room for data ahead of the reader, in bytes; 0 where it has no bound (on disk)
  virtual int64_t GetForwardSize() { return 0; }
  //! Hades: what the cache keeps behind the reader at least, in bytes; 0 where it has no bound
  virtual int64_t GetBackSize() { return 0; }
  /*!
   \brief Hades: keep the data from position on where it is behind the reader, beyond what the cache
          keeps behind it: another reader of the same data, further back, reads it later (CDoubleCache
          by turns). -1: none, as the cache was made; a reset that drops what it holds drops it too.
   */
  virtual void SetHold(int64_t /* position */) {}

  CEvent m_space;
protected:
  std::atomic<bool> m_bEndOfInput{false}; // set by the cache thread, read by the reader
};

/**
*/
class CSimpleFileCache : public CCacheStrategy {
public:
  CSimpleFileCache();
  ~CSimpleFileCache() override;

  int Open() override;
  void Close() override;

  size_t GetMaxWriteSize(const size_t& iRequestSize) override;
  int WriteToCache(const char *pBuffer, size_t iSize) override;
  int ReadFromCache(char *pBuffer, size_t iMaxSize) override;
  int64_t WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout) override;

  int64_t Seek(int64_t iFilePosition) override;
  bool Reset(int64_t iSourcePosition) override;
  void EndOfInput() override;

  int64_t CachedDataEndPosIfSeekTo(int64_t iFilePosition) override;
  int64_t CachedDataStartPos() override;
  int64_t CachedDataEndPos() override;
  bool IsCachedPosition(int64_t iFilePosition) override;

  CCacheStrategy *CreateNew() override;

  int64_t  GetAvailableRead();

protected:
  std::string m_filename;
  IFile*   m_cacheFileRead;
  IFile*   m_cacheFileWrite;
  CEvent*  m_hDataAvailEvent;
  int64_t m_nStartPosition = 0;
  int64_t m_nWritePosition = 0;
  int64_t m_nReadPosition = 0;
};

class CDoubleCache : public CCacheStrategy{
public:
  //! (Hades: minForward, the least room ahead of the reader that a zone keeps when the memory is
  //! shared among more zones, Reset())
  explicit CDoubleCache(CCacheStrategy* impl, int64_t minForward = 0);
  ~CDoubleCache() override;

  int Open() override;
  void Close() override;

  size_t GetMaxWriteSize(const size_t& iRequestSize) override;
  int WriteToCache(const char *pBuffer, size_t iSize) override;
  int ReadFromCache(char *pBuffer, size_t iMaxSize) override;
  int64_t WaitForData(uint32_t iMinAvail, std::chrono::milliseconds timeout) override;

  int64_t Seek(int64_t iFilePosition) override;
  bool Reset(int64_t iSourcePosition) override;
  void EndOfInput() override;
  bool IsEndOfInput() override;
  void ClearEndOfInput() override;

  int64_t CachedDataEndPosIfSeekTo(int64_t iFilePosition) override;
  int64_t CachedDataStartPos() override;
  int64_t CachedDataEndPos() override;
  bool IsCachedPosition(int64_t iFilePosition) override;

  CCacheStrategy *CreateNew() override;
  int64_t GetForwardSize() override; // (Hades: of the zone in use)

protected:
  // Hades: the zones of the cache, each a part of the file that the demuxer reads, in a cache of its
  // own. Two at most, each with half of the memory, as Kodi had it; once the file is read in three
  // places or more by turns, where two zones drop at each jump what is asked next, four, each with a
  // quarter of the same memory (Reset()). A zone keeps its slot until Close(): the reader asks the
  // zones while the cache thread changes the one in use (Seek(), IsCachedPosition()).
  static constexpr size_t MAX_ZONES = 4;
  CCacheStrategy* Zone(size_t slot) const { return m_zones[slot].load(); }
  void Use(size_t index);
  bool ShareAmongMoreZones();

  std::array<std::atomic<CCacheStrategy*>, MAX_ZONES> m_zones{};
  std::atomic<CCacheStrategy*> m_pCache; // the zone in use
  // (the cache thread from here on) the slots by their last use, the zone in use first
  std::array<size_t, MAX_ZONES> m_order{};
  size_t m_count = 1;
  size_t m_maxZones = 2;
  bool m_shared = false; // the memory is shared among four zones
  bool m_shareRefused = false; // the zones cannot share it (a cache on disk)
  int64_t m_minForward = 0;
  // the part of the file that each of the last zones given to another place held (start, end), the
  // latest first; and how many misses in a row were in one of them
  std::array<std::pair<int64_t, int64_t>, 3> m_dropped{
      {{-1, -1}, {-1, -1}, {-1, -1}}};
  int m_missesInDropped = 0;
};

}

