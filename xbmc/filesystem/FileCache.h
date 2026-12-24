/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "CacheStrategy.h"
#include "IFile.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>

class TestFileCache;

using namespace std::chrono_literals;

namespace XFILE
{
/*!
 * \brief Source interface used by CFileCache for backing file access.
 *
 * Allows CFileCache to operate on sources other than CFile while preserving
 * normal file semantics. The source is owned by CFileCache, opened before the
 * cache worker starts, and closed after it stops.
 *
 * Implementations must return the resulting absolute position from Seek(), or
 * -1 on failure, and expose an underlying IFile from GetImplementation() when
 * one exists.
 */
class IFileCacheSource
{
public:
  virtual ~IFileCacheSource() = default;

  virtual bool Open(const CURL& url, unsigned int flags) = 0;
  virtual void Close() = 0;
  virtual ssize_t Read(void* buffer, size_t size) = 0;
  virtual int64_t Seek(int64_t position, int whence) = 0;
  virtual int64_t GetLength() = 0;
  virtual int GetChunkSize() = 0;
  virtual int GetLongChunkSize() { return 0; } //!< (Hades: IFile::GetLongChunkSize())
  virtual int IoControl(IOControl request, void* param) = 0;
  virtual IFile* GetImplementation() = 0;
};

  class CFileCache : public IFile, public CThread
  {
  public:
    explicit CFileCache(const unsigned int flags);
    ~CFileCache() override;

    // CThread methods
    void Process() override;
    void OnExit() override;
    void StopThread(bool bWait = true) override;

    /*!
     * \brief Hades: close the file, unless the cache thread is held in a call to its source (a
     *        server that stopped answering) for longer than a moment
     * \return true when the file is closed; false when the thread was told to stop but is still
     *         held: then whoever closes does not wait for the network, and gives the cache to
     *         CloseInBackground()
     */
    bool CloseUnlessHeld();

    /*!
     * \brief Hades: close and free, on a thread of its own, a cache that CloseUnlessHeld() could not
     *        close, once its source answers or the client of the source gives up. Once Kodi is
     *        closing (FinishClosing()), the cache is closed at once, on the caller's thread.
     */
    static void CloseInBackground(std::unique_ptr<CFileCache> cache);

    /*!
     * \brief Hades: Kodi is closing: wait for the caches that CloseInBackground() is closing, before
     *        the SMB and NFS clients go away (at most the longer of their timeouts, and 2 s)
     */
    static void FinishClosing();

    // IFIle methods
    bool Open(const CURL& url) override;
    void Close() override;
    bool Exists(const CURL& url) override;
    int Stat(const CURL& url, struct __stat64* buffer) override;

    ssize_t Read(void* lpBuf, size_t uiBufSize) override;

    int64_t Seek(int64_t iFilePosition, int iWhence) override;
    int64_t GetPosition() override;
    int64_t GetLength() override;

    int IoControl(IOControl request, void* param) override;

    IFile *GetFileImp();

    const std::string GetProperty(XFILE::FileProperty type, const std::string &name = "") const override;

    const std::vector<std::string> GetPropertyValues(XFILE::FileProperty type, const std::string& name = "") const override
    {
      return std::vector<std::string>();
    }

  protected:
    /*!
    * \brief Construct a file cache with a custom backing source.
    *
    * Intended for specialized CFileCache implementations and tests.
    */
    CFileCache(unsigned int flags, std::unique_ptr<IFileCacheSource> source);

  private:
    // Allow the EOF regression test to observe seek waiters without exposing
    // the events
    friend class ::TestFileCache;

    //! true once the reader has aborted its reads (IOControl::READ_ABORT)
    bool ReadAborted() const { return m_readAbort && *m_readAbort; }
    //! m_pCache->WaitForData(), ended early (aborted = true) when the reader aborts its reads
    int64_t WaitForCacheData(uint32_t minimum, std::chrono::milliseconds timeout, bool& aborted);
    //! the reader waits out a source that stops sending before the end (IOControl::READ_WAIT)
    bool ReaderWaitsOutStalls() const;
    //! the wait of such a reader: until there is data, the input ends, or the reader aborts
    int64_t WaitOutStall(bool& aborted);
    //! the cache thread, when the source failed with nothing left in the cache: true when it is
    //! reopened (after a pause), false when the cache gives up on it (m_sourceFailed, or its end)
    bool ReopenStalledSource(ssize_t iRead);
    //! Hades: the room ahead of the reader of the cache in use, after a Reset() of it
    void FollowForwardSize();

    std::unique_ptr<CCacheStrategy> m_pCache;
    //! Hades: m_pCache where it is a CDoubleCache (a video): the cache thread fills its zones by
    //! turns once the file is read in several places by turns (Process())
    CDoubleCache* m_zones = nullptr;
    int m_seekPossible = 0;
    std::unique_ptr<IFileCacheSource> m_source;
    std::string m_sourcePath;
    CEvent m_seekEvent;
    CEvent m_seekEnded;
    int64_t m_nSeekResult = 0;
    DWORD m_seekError = 0;
    std::atomic<bool> m_sourcePositionValid{true};
    int64_t m_seekPos = 0;
    std::atomic<int64_t> m_readPos{0}; // the reader's; the cache thread reads and sets it too
    int64_t m_writePos = 0;
    unsigned m_chunkSize = 0;
    //! Hades: what the reads of the source grow to while they go on and on (IFile::GetLongChunkSize())
    unsigned m_longChunkSize = 0;
    uint32_t m_writeRate = 0;
    uint32_t m_writeRateActual = 0;
    uint32_t m_writeRateLowSpeed = 0;
    int64_t m_forwardCacheSize = 0;
    //! (Hades: atomic: the cache thread follows the room ahead of the zones, IoControl() reads it)
    std::atomic<int64_t> m_maxForward{0};
    bool m_bFilling = false;
    int m_sourceReopens = 0; // consecutive reopens of a source that stopped before the end
    std::atomic<int64_t> m_fileSize;
    unsigned int m_flags;
    CCriticalSection m_sync;
    std::chrono::milliseconds m_processWait{100ms};
    //! IOControl::READ_ABORT of the reader (a player sets it when it closes)
    const std::atomic<bool>* m_readAbort = nullptr;
    //! IOControl::READ_WAIT of the reader, while it reads (the reader's thread only)
    const std::function<void(std::chrono::milliseconds)>* m_readWait = nullptr;
    //! a reader gave READ_WAIT: the cache thread does not give up on a source that stalls before
    //! the end of the file after a few reopenings, only after SOURCE_SILENCE_LIMIT
    std::atomic<bool> m_readerWaits{false};
    //! the cache thread gave up on the source before the end of the file: a read that finds
    //! nothing more fails (an error), it is not the end of the file
    std::atomic<bool> m_sourceFailed{false};
    //! Hades: what the cache thread took from the source, the microseconds that its reads and seeks
    //! of it took, and its seeks of it, since the cache was opened (SCacheStatus::sourceBytes)
    std::atomic<uint64_t> m_sourceBytes{0};
    std::atomic<uint64_t> m_sourceWaitUs{0};
    std::atomic<uint32_t> m_sourceSeeks{0}; // source seeks requested by the reader
    std::atomic<uint32_t> m_fillSeeks{0}; // repositioning the source for the cache's own turns
    //! the cache thread's: when the source last gave data, and the lines of a stall
    std::chrono::steady_clock::time_point m_lastSourceData;
    std::chrono::steady_clock::time_point m_lastStallLog;
    //! A source that has sent nothing for this long is given up on, also when a reader waits: a
    //! network that does not come back within that (a router that restarts, a Wi-Fi that connects
    //! again, a service that stalls take seconds to a couple of minutes), or a link that has
    //! expired, would otherwise keep a screen that waits, with no one watching, for ever.
    std::chrono::milliseconds m_sourceSilenceLimit{std::chrono::minutes(5)};
  };

}
