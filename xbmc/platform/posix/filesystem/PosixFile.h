/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "filesystem/IFile.h"

#include <atomic>
#include <chrono>
#include <string>

namespace XFILE
{

  class CPosixFile : public IFile
  {
  public:
    ~CPosixFile() override;

    bool Open(const CURL& url) override;
    bool OpenForWrite(const CURL& url, bool bOverWrite = false) override;
    void Close() override;

    ssize_t Read(void* lpBuf, size_t uiBufSize) override;
    ssize_t Write(const void* lpBuf, size_t uiBufSize) override;
    int64_t Seek(int64_t iFilePosition, int iWhence = SEEK_SET) override;
    int Truncate(int64_t size) override;
    int64_t GetPosition() override;
    int64_t GetLength() override;
    void Flush() override;
    int IoControl(IOControl request, void* param) override;

    bool Delete(const CURL& url) override;
    bool Rename(const CURL& url, const CURL& urlnew) override;
    bool Exists(const CURL& url) override;
    int Stat(const CURL& url, struct __stat64* buffer) override;
    int Stat(struct __stat64* buffer) override;

    /*!
     * \brief Hades: how long after its first error a read of a played file is tried again, at
     *        most (SetReadRetry()). A read that its drive does not answer waits for the kernel's
     *        command timeout (30 s for a SCSI disk, which a USB drive is) before the kernel resets
     *        the drive and fails the reads that it had in flight. The reset itself takes a fraction
     *        of a second (0.2 s for a USB SSD of issue #16), a hard disk that spins up again some
     *        seconds. Half the command timeout covers both, and keeps what Kodi adds for a drive
     *        that does not come back well short of what the kernel waited before.
     */
    static constexpr std::chrono::milliseconds READ_RETRY_WINDOW{15000};

    /*!
     * \brief Hades: what a player asks of the reads of a file that it plays (SetReadRetry()).
     */
    struct ReadRetry
    {
      //! true once the reads are to stop: the player closes the file. Another thread sets it.
      const std::atomic<bool>* abort{nullptr};
      //! the file, as the log names it
      std::string name;
      //! how long after the first error a read is tried again, at most
      std::chrono::milliseconds window{READ_RETRY_WINDOW};
    };

    /*!
     * \brief Hades: a read of this file that fails with EIO, which a drive that the kernel reset
     *        gives for the reads that it had in flight, is tried again at the same byte for at most
     *        retry.window, with short waits that retry.abort ends at once. Not when the drive of
     *        the file is gone (its block device left /sys, or its SCSI device is offline), and not
     *        for another error, which fails as before. Only for a file on a block device of this
     *        machine: returns false otherwise, and the log says so. Called after Open(), by the
     *        thread that reads the file; Close() ends it.
     */
    bool SetReadRetry(ReadRetry retry);

  protected:
    ssize_t ReadFailed(void* lpBuf, size_t uiBufSize, int64_t pos, int err);
    bool DriveGone(std::string& why) const;
    bool WaitToRetry(std::chrono::milliseconds wait) const;

    int     m_fd = -1;
    int64_t m_filePos = -1;
    int64_t m_lastDropPos = -1;
    bool    m_allowWrite = false;

    // Hades: SetReadRetry()
    bool m_retryReads = false;
    ReadRetry m_retry;
    std::string m_retryDevice; //!< /sys/dev/block/<major>:<minor> of the file system of the file
    bool m_retryGaveUp = false; //!< a read was given up: the next ones fail at once, as before
    bool m_retryToldOther = false; //!< the log said once that another error is not tried again
  };

}
