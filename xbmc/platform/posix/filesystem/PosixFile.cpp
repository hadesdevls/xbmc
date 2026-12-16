/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PosixFile.h"

#include "URL.h"
#include "filesystem/File.h"
#include "utils/AliasShortcutUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <assert.h>
#include <chrono>
#include <cstring>
#include <errno.h>
#include <iterator>
#include <limits.h>
#include <string>
#include <thread>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#if defined(TARGET_LINUX)
#include <sys/sysmacros.h>
#endif

#if defined(HAVE_STATX) // use statx if available to get file birth date
#include <sys/sysmacros.h>
#endif
#include <unistd.h>

using namespace XFILE;

CPosixFile::~CPosixFile()
{
  if (m_fd >= 0)
    close(m_fd);
}

// local helper
static std::string getFilename(const CURL& url)
{
  std::string filename(url.GetFileName());
  if (IsAliasShortcut(filename, false))
    TranslateAliasShortcut(filename);

  return filename;
}


bool CPosixFile::Open(const CURL& url)
{
  if (m_fd >= 0)
    return false;

  const std::string filename(getFilename(url));
  if (filename.empty())
    return false;

  m_fd = open(filename.c_str(), O_RDONLY, S_IRUSR | S_IRGRP | S_IROTH);
  m_filePos = 0;

  return m_fd != -1;
}

bool CPosixFile::OpenForWrite(const CURL& url, bool bOverWrite /* = false*/ )
{
  if (m_fd >= 0)
    return false;

  const std::string filename(getFilename(url));
  if (filename.empty())
    return false;

  m_fd = open(filename.c_str(), O_RDWR | O_CREAT | (bOverWrite ? O_TRUNC : 0), S_IWUSR | S_IRUSR | S_IRGRP | S_IWGRP | S_IROTH);
  if (m_fd < 0)
    return false;

  m_filePos = 0;
  m_allowWrite = true;

  return true;
}

void CPosixFile::Close()
{
  if (m_fd >= 0)
  {
    close(m_fd);
    m_fd = -1;
    m_filePos = -1;
    m_lastDropPos = -1;
    m_allowWrite = false;
    m_retryReads = false;
    m_retryGaveUp = false;
    m_retryToldOther = false;
  }
}


ssize_t CPosixFile::Read(void* lpBuf, size_t uiBufSize)
{
  if (m_fd < 0)
    return -1;

  assert(lpBuf != NULL || uiBufSize == 0);
  if (lpBuf == NULL && uiBufSize != 0)
    return -1;

  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

  // Hades: where the read starts, for a read that is tried again (SetReadRetry())
  int64_t retryPos = -1;
  if (m_retryReads)
    retryPos = (m_filePos >= 0) ? m_filePos : static_cast<int64_t>(lseek(m_fd, 0, SEEK_CUR));

  ssize_t res = read(m_fd, lpBuf, uiBufSize);
  if (res < 0 && m_retryReads)
  {
    const int err = errno;
    res = ReadFailed(lpBuf, uiBufSize, retryPos, err);
  }
  if (res < 0)
  {
    Seek(0, SEEK_CUR); // force update file position
    return -1;
  }

  if (m_filePos >= 0)
  {
    m_filePos += res; // if m_filePos was known - update it
#if defined(HAVE_POSIX_FADVISE)
    // Drop the cache between then last drop and 16 MB behind where we
    // are now, to make sure the file doesn't displace everything else.
    // However, never throw out the first 16 MB of the file, as it might
    // be the header etc., and never ask the OS to drop in chunks of
    // less than 1 MB.
    const int64_t end_drop = m_filePos - 16 * 1024 * 1024;
    if (end_drop >= 17 * 1024 * 1024)
    {
      const int64_t start_drop = std::max<int64_t>(m_lastDropPos, 16 * 1024 * 1024);
      if (end_drop - start_drop >= 1 * 1024 * 1024 &&
          posix_fadvise(m_fd, start_drop, end_drop - start_drop, POSIX_FADV_DONTNEED) == 0)
        m_lastDropPos = end_drop;
    }
#endif
  }

  return res;
}

bool CPosixFile::SetReadRetry(ReadRetry retry)
{
  m_retryReads = false;
#if defined(TARGET_LINUX)
  struct stat st;
  if (m_fd < 0 || fstat(m_fd, &st) != 0)
    return false;

  const std::string device =
      std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev));
  m_retryDevice = "/sys/dev/block/" + device;
  if (major(st.st_dev) == 0 || access(m_retryDevice.c_str(), F_OK) != 0)
  {
    CLog::Log(LOGINFO,
              "File: {} is not on a drive of this machine (its file system is on device {}): a "
              "read of it that fails is not tried again",
              retry.name, device);
    return false;
  }

  m_retry = std::move(retry);
  m_retryReads = true;
  m_retryGaveUp = false;
  m_retryToldOther = false;
  return true;
#else
  return false;
#endif
}

ssize_t CPosixFile::ReadFailed(void* lpBuf, size_t uiBufSize, int64_t pos, int err)
{
  using namespace std::chrono;
  using namespace std::chrono_literals;

  // a read was given up: the next ones fail at once, as they did before
  if (m_retryGaveUp)
    return -1;

  if (err != EIO || pos < 0)
  {
    if (!m_retryToldOther)
    {
      m_retryToldOther = true;
      CLog::Log(LOGINFO,
                "File: reading {} failed at byte {} ({}, errno {}): not the error of a drive that "
                "the kernel resets, so the read is not tried again",
                m_retry.name, pos, std::strerror(err), err);
    }
    return -1;
  }

  std::string gone;
  if (DriveGone(gone))
  {
    m_retryGaveUp = true;
    CLog::Log(LOGINFO,
              "File: reading {} failed at byte {} ({}), and {}: the read is not tried again",
              m_retry.name, pos, std::strerror(err), gone);
    return -1;
  }

  CLog::Log(LOGINFO,
            "File: reading {} failed at byte {} ({}): the read is tried again at the same byte for "
            "up to {} s, as a drive that the kernel has reset answers again",
            m_retry.name, pos, std::strerror(err), duration_cast<seconds>(m_retry.window).count());

  // 0.1 s, 0.25 s, 0.5 s, 1 s, and then every 2 s
  static constexpr milliseconds WAITS[] = {100ms, 250ms, 500ms, 1000ms, 2000ms};
  const auto first = steady_clock::now();
  unsigned int tries = 0;
  while (true)
  {
    const milliseconds wait = WAITS[std::min<size_t>(tries, std::size(WAITS) - 1)];
    const auto since = duration_cast<milliseconds>(steady_clock::now() - first);
    if (since + wait > m_retry.window)
    {
      m_retryGaveUp = true;
      CLog::Log(LOGINFO,
                "File: reading {} at byte {} still fails after {} ms and {} tries ({}): the read "
                "is given up and fails, as it did before",
                m_retry.name, pos, since.count(), tries, std::strerror(err));
      return -1;
    }
    if (!WaitToRetry(wait))
    {
      CLog::Log(LOGINFO,
                "File: reading {} at byte {} is not tried again: its reads are stopped (playback "
                "stops), {} ms and {} tries after the first error",
                m_retry.name, pos, duration_cast<milliseconds>(steady_clock::now() - first).count(),
                tries);
      return -1;
    }

    // the same byte: a read that fails does not move the offset of the file, and this makes sure
    if (lseek(m_fd, static_cast<off_t>(pos), SEEK_SET) != static_cast<off_t>(pos))
    {
      err = errno;
      m_retryGaveUp = true;
      CLog::Log(LOGINFO, "File: {} cannot be read again at byte {} ({}): the read is given up",
                m_retry.name, pos, std::strerror(err));
      return -1;
    }

    ++tries;
    const ssize_t res = read(m_fd, lpBuf, uiBufSize);
    if (res >= 0)
    {
      m_filePos = pos;
      CLog::Log(LOGINFO, "File: {} reads again at byte {}, {} ms after the first error, at try {}",
                m_retry.name, pos, duration_cast<milliseconds>(steady_clock::now() - first).count(),
                tries);
      return res;
    }

    err = errno;
    if (err != EIO || DriveGone(gone))
    {
      m_retryGaveUp = true;
      CLog::Log(LOGINFO,
                "File: reading {} at byte {} now fails with {}{}{}: the read is given up after {} "
                "tries",
                m_retry.name, pos, std::strerror(err), gone.empty() ? "" : ", and ", gone, tries);
      return -1;
    }
  }
}

bool CPosixFile::WaitToRetry(std::chrono::milliseconds wait) const
{
  using namespace std::chrono;
  using namespace std::chrono_literals;

  const auto until = steady_clock::now() + wait;
  while (true)
  {
    if (m_retry.abort && m_retry.abort->load())
      return false;
    const auto now = steady_clock::now();
    if (now >= until)
      return true;
    std::this_thread::sleep_for(std::min<steady_clock::duration>(until - now, 20ms));
  }
}

bool CPosixFile::DriveGone(std::string& why) const
{
  why.clear();
  if (access(m_retryDevice.c_str(), F_OK) != 0)
  {
    why = "its drive is gone (" + m_retryDevice + " is no longer there)";
    return true;
  }

  // the state of the SCSI device (a USB or SATA drive) or of the NVMe controller of the disk: of
  // the block device itself, or of the disk of a partition
  for (const char* state : {"/device/state", "/../device/state"})
  {
    const std::string path = m_retryDevice + state;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
      continue;
    char text[64];
    const ssize_t n = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (n <= 0)
      return false;
    std::string value(text, static_cast<size_t>(n));
    while (!value.empty() && (value.back() == '\n' || value.back() == ' '))
      value.pop_back();
    if (value == "offline" || value == "transport-offline" || value == "cancel" ||
        value == "deleted" || value == "dead" || value.rfind("deleting", 0) == 0)
    {
      why = "its drive is " + value + " (" + path + ")";
      return true;
    }
    return false;
  }
  return false;
}

ssize_t CPosixFile::Write(const void* lpBuf, size_t uiBufSize)
{
  if (m_fd < 0)
    return -1;

  assert(lpBuf != NULL || uiBufSize == 0);
  if ((lpBuf == NULL && uiBufSize != 0) || !m_allowWrite)
    return -1;

  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

  const ssize_t res = write(m_fd, lpBuf, uiBufSize);
  if (res < 0)
  {
    Seek(0, SEEK_CUR); // force update file position
    return -1;
  }

  if (m_filePos >= 0)
    m_filePos += res; // if m_filePos was known - update it

  return res;
}

int64_t CPosixFile::Seek(int64_t iFilePosition, int iWhence /* = SEEK_SET*/)
{
  if (m_fd < 0)
    return -1;

#ifdef TARGET_ANDROID
  //! @todo properly support with detection in configure
  //! Android special case: Android doesn't substitute off64_t for off_t and similar functions
  m_filePos = lseek64(m_fd, (off64_t)iFilePosition, iWhence);
#else  // !TARGET_ANDROID
  const off_t filePosOffT = (off_t) iFilePosition;
  // check for parameter overflow
  if (sizeof(int64_t) != sizeof(off_t) && iFilePosition != filePosOffT)
    return -1;

  m_filePos = lseek(m_fd, filePosOffT, iWhence);
#endif // !TARGET_ANDROID

  return m_filePos;
}

int CPosixFile::Truncate(int64_t size)
{
  if (m_fd < 0)
    return -1;

  const off_t sizeOffT = (off_t) size;
  // check for parameter overflow
  if (sizeof(int64_t) != sizeof(off_t) && size != sizeOffT)
    return -1;

  return ftruncate(m_fd, sizeOffT);
}

int64_t CPosixFile::GetPosition()
{
  if (m_fd < 0)
    return -1;

  if (m_filePos < 0)
    m_filePos = lseek(m_fd, 0, SEEK_CUR);

  return m_filePos;
}

int64_t CPosixFile::GetLength()
{
  if (m_fd < 0)
    return -1;

  struct stat64 st;
  if (fstat64(m_fd, &st) != 0)
    return -1;

  return st.st_size;
}

void CPosixFile::Flush()
{
  if (m_fd >= 0)
    fsync(m_fd);
}

int CPosixFile::IoControl(IOControl request, void* param)
{
  if (m_fd < 0)
    return -1;

  if (request == IOControl::NATIVE)
  {
    if(!param)
      return -1;
    return ioctl(m_fd, ((SNativeIoControl*)param)->request, ((SNativeIoControl*)param)->param);
  }
  else if (request == IOControl::SEEK_POSSIBLE)
  {
    if (GetPosition() < 0)
      return -1; // current position is unknown, can't test seeking
    else if (m_filePos > 0)
    {
      const int64_t orgPos = m_filePos;
      // try to seek one byte back
      const bool seekPossible = (Seek(orgPos - 1, SEEK_SET) == (orgPos - 1));
      // restore file position
      if (Seek(orgPos, SEEK_SET) != orgPos)
        return 0; // seeking is not possible

      return seekPossible ? 1 : 0;
    }
    else
    { // m_filePos == 0
      // try to seek one byte forward
      const bool seekPossible = (Seek(1, SEEK_SET) == 1);
      // restore file position
      if (Seek(0, SEEK_SET) != 0)
        return 0; // seeking is not possible

      if (seekPossible)
        return 1;

      if (GetLength() <= 0)
        return -1; // size of file is zero or can be zero, can't test seeking
      else
        return 0; // size of file is 1 byte or more and seeking not possible
    }
  }

  return -1;
}


bool CPosixFile::Delete(const CURL& url)
{
  const std::string filename(getFilename(url));
  if (filename.empty())
    return false;

  if (unlink(filename.c_str()) == 0)
    return true;

  if (errno == EACCES || errno == EPERM)
    CLog::LogF(LOGWARNING, "Can't access file \"{}\"", filename);

  return false;
}

bool CPosixFile::Rename(const CURL& url, const CURL& urlnew)
{
  const std::string name(getFilename(url)), newName(getFilename(urlnew));
  if (name.empty() || newName.empty())
    return false;

  if (name == newName)
    return true;

  if (rename(name.c_str(), newName.c_str()) == 0)
    return true;

  if (errno == EACCES || errno == EPERM)
    CLog::LogF(LOGWARNING, "Can't access file \"{}\" for rename to \"{}\"", name, newName);

  // rename across mount points - need to copy/delete
  if (errno == EXDEV)
  {
    CLog::LogF(LOGDEBUG,
               "Source file \"{}\" and target file \"{}\" are located on different filesystems, "
               "copy&delete will be used instead of rename",
               name, newName);
    if (XFILE::CFile::Copy(name, newName))
    {
      if (XFILE::CFile::Delete(name))
        return true;
      else
        XFILE::CFile::Delete(newName);
    }
  }

  return false;
}

bool CPosixFile::Exists(const CURL& url)
{
  const std::string filename(getFilename(url));
  if (filename.empty())
    return false;

  struct stat64 st;
  return stat64(filename.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
}

int CPosixFile::Stat(const CURL& url, struct __stat64* buffer)
{
  assert(buffer != NULL);
  const std::string filename(getFilename(url));
  if (filename.empty() || !buffer)
    return -1;

// Use statx to get file creation date (btime) which isn't available with just stat. This fills the
// buffer with the same data as the Windows implementation. Useful for the music library so that
// tags can be updated without changing the date they were added to the library (as m/ctime does)

#if defined(HAVE_STATX)
  int dirfd = AT_FDCWD;
  int flags = AT_STATX_SYNC_AS_STAT;
  unsigned int mask = STATX_BASIC_STATS | STATX_BTIME;
  struct statx stxbuf = {};
  long ret = 0;
  ret = statx(dirfd, filename.c_str(), flags, mask, &stxbuf);
  if (ret == 0)
  {
    *buffer = {};
    buffer->st_mtime = stxbuf.stx_mtime.tv_sec; // modification time
    if (stxbuf.stx_btime.tv_sec != 0)
      buffer->st_ctime = stxbuf.stx_btime.tv_sec; // birth (creation) time
    else
      buffer->st_ctime = stxbuf.stx_ctime.tv_sec; // change time (of metadata or file)
    // fill everything else we might need (statx buffer is slightly different to stat buffer so
    // can't just return the statx buffer) Note we might not need all this but lets fill it for
    // completeness
    buffer->st_atime = stxbuf.stx_atime.tv_sec;
    buffer->st_size = stxbuf.stx_size;
    buffer->st_blksize = stxbuf.stx_blksize;
    buffer->st_blocks = stxbuf.stx_blocks;
    buffer->st_ino = stxbuf.stx_ino;
    buffer->st_nlink = stxbuf.stx_nlink;
    buffer->st_uid = stxbuf.stx_uid;
    buffer->st_gid = stxbuf.stx_gid;
    buffer->st_mode = stxbuf.stx_mode;
    buffer->st_rdev = makedev(stxbuf.stx_rdev_major, stxbuf.stx_rdev_minor);
    buffer->st_dev = makedev(stxbuf.stx_dev_major, stxbuf.stx_dev_minor);
  }
  return ret;
#else
  return stat64(filename.c_str(), buffer);
#endif
}

int CPosixFile::Stat(struct __stat64* buffer)
{
  assert(buffer != NULL);
  if (m_fd < 0 || !buffer)
    return -1;

  return fstat64(m_fd, buffer);
}
