/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <array>
#include <atomic>
#include <chrono>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>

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
  virtual bool IsReadPositionValid() { return true; }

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
  bool IsReadPositionValid() override;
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

  /*!
   * Hades: the zones filled by turns. A file read in several places by turns (the demuxer of an MP4
   * whose tracks lie apart, the views of a 3D film) has a zone for each place; with one zone that
   * both the reader and the writes use, every jump of the reader to another zone moves the source
   * there, several times a second (#51). By turns, the reader goes from place to place by itself
   * (Seek()), and the cache thread fills one zone at a time, in long runs, the one with the least
   * time ahead of its reader (PlanTurn()). Where the places follow one another through the same data
   * (tracks that lie a few seconds apart), a zone that runs into the data of the next one stops
   * there where the next one can keep that data for its readers, and they go on into it (GoOn()):
   * the source sends it once. The cache turns to it once the reader came back six times in a row to
   * another zone, where it left it, after reading little in the one before (Reset()); it turns back
   * to one zone for the reader and the writes once the reader stays in one place (PlanTurn()) or
   * the source fails (LeaveTurns()). Until then, and in a cache whose zones are not in memory, the
   * zone that is read is the one that is written, as without turns. A reader that takes more than
   * it uses (the demuxer of an MP4 read over the network) is followed where it goes, not where its
   * reads stop (Lead()).
   */
  //! the cache thread of CFileCache knows the turns (PlanTurn()): without it the cache keeps one zone
  void AllowTurns() { m_turnsAllowed = true; }
  /*!
   * Hades: a move of the source costs no request (a read of SMB or NFS says where it reads). Then a
   * reader that waits has its zone filled at once, instead of after the one that is filled has some
   * seconds ahead: after a jump of the user, every place starts empty and the reader waits in each,
   * and those seconds, once for each place, were most of the wait (#51).
   */
  void FreeMoves(bool free) { m_freeMoves = free; }
  //! the bytes per second at which the stream is read (CFileCache's m_writeRate; 0: not known)
  void SetStreamRate(uint32_t rate) { m_streamRate = rate; }
  /*!
   * Hades: the bytes per second that the source sends while it is read (0: not known). Where a move is
   * free, it says how much a zone gets before the source goes where the reader waits: what comes in
   * MOVE_SECONDS, at most TURN_WORTH.
   */
  void SetSourceRate(double rate) { m_sourceRate = rate; }
  bool InTurns() const { return m_turns; }
  //! by turns, what the zones hold for the reader (STurnPlan); false without the turns
  bool TurnForward(int64_t& forward, int64_t& maxForward) const
  {
    maxForward = m_turnMaxForward;
    forward = m_turnForward;
    return m_turns && maxForward > 0;
  }

  //! a zone, for PlanTurns() (by turns, the last zone of a run: the zones whose data goes on one
  //! into the other, read through by their places, ahead of the last one of them)
  struct STurnZone
  {
    int64_t ahead = 0; // bytes held ahead of the zone's reader
    int64_t capacity = 0; // the most it may hold ahead of its reader (ahead and room to fill)
    double rate = 0; // bytes a second that its reader goes through (> 0)
    bool complete = false; // it holds the file up to its end
    bool writing = false; // the zone the cache thread fills
    bool reading = false; // the zone the reader reads
    bool waiting = false; // the reader waits for data in it
    bool back = false; // the zone written before the one written now: the source goes back to it
                       // without a new request (CCurlFile keeps the connection it left, where the
                       // host allows two)
    bool worth = false; // where a move of the source is free (FreeMoves()): the zone written got
                        // enough in this turn for the source to go to the one the reader waits in
  };
  struct STurnPlan
  {
    int fill = -1; // the zone to fill, -1: none for now
    double seconds = 0; // seconds of the stream that the zones hold for the reader (the shortest one)
    double fullSeconds = 0; // and once every zone is full
    double need = 0; // bytes a second that the readers of the zones go through together
  };
  //! which zone to fill, in chunks of chunk bytes
  static STurnPlan PlanTurns(const std::vector<STurnZone>& zones, int64_t chunk);

  struct STurn
  {
    enum class Action
    {
      WRITE, // fill the zone that is written
      MOVE, // the zone written changed: the source goes to position, its end, first
      WAIT, // every zone holds enough
    };
    Action action = Action::WRITE;
    int64_t position = 0;
    // bytes of the stream that the zones hold for the reader (STurnPlan::seconds at the rate of the
    // stream), and once full; bytes a second that the readers of the zones go through (STurnPlan)
    int64_t forward = 0;
    int64_t maxForward = 0;
    double need = 0;
    int64_t room = 0; // the most to write now in the zone that is written
  };
  //! the cache thread, by turns: the zone it fills next (it becomes the zone written: CachedDataEndPos(),
  //! GetMaxWriteSize(), WriteToCache()); once the reader stays in one place, the turns end
  STurn PlanTurn(size_t chunk, int64_t fileSize);
  //! the cache thread: the source failed while it filled the zones by turns. The zone written is the
  //! reader's again and the turns end; returns the end of that zone, where the source must go.
  int64_t LeaveTurns();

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
  // latest first; and how many misses in a row were in one of them (by turns, how many lately, and
  // what the reader had read in all at the last)
  std::array<std::pair<int64_t, int64_t>, 3> m_dropped{
      {{-1, -1}, {-1, -1}, {-1, -1}}};
  int m_missesInDropped = 0;
  uint64_t m_droppedAt = 0;

  // Hades: the turns. The zone the reader reads (m_pCache is the one written: the same one until the
  // turns begin, and again once they end) and its slot; with the turns, the reader changes it
  // (Seek()) and the cache thread the zone written (PlanTurn()), each under m_turnsLock.
  CCacheStrategy* Reading() const { return m_read.load(); }
  void ReadIn(size_t slot);
  void WriteIn(size_t slot);
  uint64_t QuickRead() const;
  bool CountReturn(uint64_t readBefore, bool toItsPlace);
  void BeginTurns();
  void EndTurns(const char* why);
  static int64_t Cursor(CCacheStrategy* zone); // where the zone's reader is
  int64_t Lead() const; // what the reader may hold that it took and did not use
  int64_t Where(int64_t cursor, int64_t entry) const; // where the reader of a place is
  int64_t BackTo(int64_t cursor, int64_t entry) const; // the lowest position of a return to it
  bool ToItsPlace(int64_t position, int64_t cursor, int64_t entry) const;
  void Went(size_t place, int64_t n);
  // the places of the reader by turns (under m_turnsLock)
  size_t PlaceAt(int64_t position) const;
  size_t NewPlace(int64_t position);
  void LeavePlace();
  void ReaderAt(int64_t position);
  bool GoOn();
  //! a zone by turns (PlanTurn(), Reset())
  struct SZoneTurn
  {
    bool turns = false; // it holds a place the reader reads, or data that one of them reads next
    int64_t beg = 0; // the data it holds
    int64_t end = 0;
    int64_t first = -1; // the lowest cursor of its places (-1: none)
    int64_t back = -1; // the lowest position their readers come back to (BackTo())
    int64_t last = -1; // where the last of its readers is (Where())
    size_t leader = 0; // the place at last
    size_t next = MAX_ZONES; // the zone that holds its end with data after it (MAX_ZONES: none)
    size_t run = MAX_ZONES; // the last zone of its run: the zones that go on one into the other
    uint64_t used = 0; // the reader's last visit to the places that read it (SPlace::visit; 0: none)
  };
  void TurnZones(std::array<SZoneTurn, MAX_ZONES>& zones, size_t& places) const;
  static int64_t Behind(const SZoneTurn& zone);
  //! the clock of the rates of the readers of the zones (a test has its own)
  virtual std::chrono::steady_clock::time_point Now() const
  {
    return std::chrono::steady_clock::now();
  }
  std::atomic<CCacheStrategy*> m_read;
  std::atomic<size_t> m_readSlot{0};
  size_t m_writeSlot = 0; // (the cache thread)
  size_t m_backSlot = MAX_ZONES; // (the cache thread) the zone written before it
  bool m_freeMoves = false; // (FreeMoves())
  double m_sourceRate = 0; // (the cache thread; SetSourceRate())
  // (the cache thread) the zone it filled at the last PlanTurn(), and where that turn began in it
  size_t m_turnSlot = MAX_ZONES;
  int64_t m_turnFrom = 0;
  CCriticalSection m_turnsLock;
  std::atomic<bool> m_turns{false};
  bool m_turnsAllowed = false;
  std::atomic<uint32_t> m_streamRate{0};
  std::atomic<bool> m_readerWaits{false}; // the reader waits for data in its zone
  // (the reader counts) what it read in all; what it had read in all when it last left each slot
  std::atomic<uint64_t> m_readTotal{0};
  std::array<std::atomic<uint64_t>, MAX_ZONES> m_slotLeft{};
  // (the reader) the most it asked for at once (Lead()); where it is (where its reads stopped) and
  // where it last went to; where it last went to in each slot
  std::atomic<uint64_t> m_mostAsked{0};
  std::atomic<int64_t> m_readerPos{0};
  std::atomic<int64_t> m_entry{0};
  std::array<std::atomic<int64_t>, MAX_ZONES> m_slotEntry{};
  // (the cache thread) what the reader had read when the zone it reads last changed, and the returns
  // in a row after reading little
  uint64_t m_readAtChange = 0;
  int m_quickReturns = 0;
  // by turns, the places of the file that the reader reads (m_place its own): the zone that holds
  // each, where the reader left it and what it had read in all then; how far it went there (what it
  // read and its short skips forward: the samples of other tracks between those of its own), counted
  // by the reader, and how fast, its advance a second averaged over a few seconds (the advance
  // measured and when)
  static constexpr size_t MAX_PLACES = 2 * MAX_ZONES;
  struct SPlace
  {
    size_t slot = MAX_ZONES; // MAX_ZONES: no place
    int64_t cursor = 0;
    int64_t entry = 0; // where the reader last went to in it
    uint64_t left = 0;
    uint64_t visit = 0; // which of the reader's visits was its last there, of all of them
    uint64_t base = 0;
    double rate = 0;
  };
  std::array<SPlace, MAX_PLACES> m_places{};
  std::array<std::atomic<uint64_t>, MAX_PLACES> m_placeAdvance{};
  std::atomic<size_t> m_place{0};
  uint64_t m_visits = 0; // (under m_turnsLock) the visits of the reader to its places, counted
  std::chrono::steady_clock::time_point m_rateStamp;
  // what the zones held for the reader at the last PlanTurn() (STurnPlan), for the player
  std::atomic<int64_t> m_turnForward{0};
  std::atomic<int64_t> m_turnMaxForward{0};
};

}

