/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStream.h"

#include <atomic>

class CDVDInputStreamFile : public CDVDInputStream
{
public:
  explicit CDVDInputStreamFile(const CFileItem& fileitem, unsigned int flags);
  ~CDVDInputStreamFile() override;
  bool Open() override;
  void Close() override;
  int Read(uint8_t* buf, int buf_size) override;
  int64_t Seek(int64_t offset, int whence) override;
  bool IsEOF() override;
  int64_t GetLength() override;
  BitstreamStats GetBitstreamStats() const override ;
  int GetBlockSize() override;
  void SetReadRate(uint32_t rate) override;
  bool GetCacheStatus(XFILE::SCacheStatus *status) override;
  KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::Cached InCache(int64_t position) override;
  //! Hades: ends the wait of a read that is tried again (CPosixFile::SetReadRetry())
  void Abort() override;
  //! Hades: a player's reads wait for a source that stalls (IOControl::READ_WAIT)
  void SetReadWait(const std::function<void(std::chrono::milliseconds)>* wait) override;
  //! Hades: IOControl::SOURCE_FAILED of the file
  bool SourceFailed() const override;

  /*!
   * \brief Hades: called before Open() by a player: a read of a file on a drive of this machine
   *        that fails with EIO is tried again (CPosixFile::SetReadRetry()). The tries stop when
   *        abort is set, or this stream's Abort() when it is null: a stream inside another one
   *        (the image of a Blu-ray or a DVD) is given the flag of the outer stream, whose Abort()
   *        the player calls. Readers that are not a player (thumbnails, stream details) do not
   *        ask: nothing would stop their tries.
   */
  void RetryFailedReads(const std::atomic<bool>* abort = nullptr)
  {
    m_retryReads = true;
    m_retryAbort = abort;
  }

  /*!
   * \brief Hades: called before Open() by a player that is not given RetryFailedReads() (PAPlayer,
   *        through its codec): a read that waits for its source (a cache, a pipe) ends when abort
   *        is true (IOControl::READ_ABORT), so that the player can close at once.
   */
  void SetReadAbort(const std::atomic<bool>* abort) { m_readAbort = abort; }

protected:
  XFILE::CFile* m_pFile = nullptr;
  bool m_eof = false;
  unsigned int m_flags = 0;
  //! Hades: RetryFailedReads()
  bool m_retryReads = false;
  const std::atomic<bool>* m_retryAbort = nullptr;
  //! Hades: SetReadAbort()
  const std::atomic<bool>* m_readAbort = nullptr;
};
