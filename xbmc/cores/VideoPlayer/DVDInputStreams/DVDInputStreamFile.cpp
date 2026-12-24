/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDInputStreamFile.h"

#include "URL.h"
#include "filesystem/File.h"
#include "filesystem/IFile.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"

#if defined(TARGET_POSIX)
#include "platform/posix/filesystem/PosixFile.h"
#endif

using namespace KODI;
using namespace XFILE;

CDVDInputStreamFile::CDVDInputStreamFile(const CFileItem& fileitem, unsigned int flags)
  : CDVDInputStream(DVDSTREAM_TYPE_FILE, fileitem), m_flags(flags)
{
  m_pFile = NULL;
  m_eof = true;
}

CDVDInputStreamFile::~CDVDInputStreamFile()
{
  Close();
}

bool CDVDInputStreamFile::IsEOF()
{
  return !m_pFile || m_eof;
}

bool CDVDInputStreamFile::Open()
{
  if (!CDVDInputStream::Open())
    return false;

  m_pFile = new CFile();
  if (!m_pFile)
    return false;

  unsigned int flags = m_flags;

  // If this file is audio and/or video (= not a subtitle) flag to caller
  if (!VIDEO::IsSubtitle(m_item))
    flags |= READ_AUDIO_VIDEO;
  else
    flags |= READ_NO_BUFFER; // disable CFileStreamBuffer for subtitles

  std::string content = m_item.GetMimeType();

  if (content == "video/mp4" ||
      content == "video/x-msvideo" ||
      content == "video/avi" ||
      content == "video/x-matroska" ||
      content == "video/x-matroska-3d")
    flags |= READ_MULTI_STREAM;

  // open file in binary mode
  if (!m_pFile->Open(m_item.GetDynPath(), flags))
  {
    delete m_pFile;
    m_pFile = NULL;
    return false;
  }

#if defined(TARGET_POSIX)
  // Hades: for a player (RetryFailedReads()), a read of a file on a drive of this machine that
  // fails with an I/O error is tried again for a bounded time, as a drive that the kernel has
  // reset answers again (issue #16); CFileStreamBuffer would take the error for the end of the file
  auto* posix = m_retryReads ? dynamic_cast<CPosixFile*>(m_pFile->GetImplementation()) : nullptr;
  if (posix)
  {
    CPosixFile::ReadRetry retry;
    retry.abort = m_retryAbort ? m_retryAbort : &m_aborted;
    retry.name = CURL::GetRedacted(m_item.GetDynPath());
    posix->SetReadRetry(std::move(retry));
  }
#endif

  // Hades: for a player, a read or a seek that waits for data of the cache (a network source that
  // sends nothing) ends when the player closes (Abort()), instead of after up to 10 s, or for as
  // long as the source takes to seek. A file without a cache, or a cache-less source, ignores it.
  // A player that does not retry its reads (PAPlayer) gives its own flag (SetReadAbort()).
  if (m_retryReads)
    m_pFile->IoControl(IOControl::READ_ABORT,
                       const_cast<std::atomic<bool>*>(m_retryAbort ? m_retryAbort : &m_aborted));
  else if (m_readAbort)
    m_pFile->IoControl(IOControl::READ_ABORT, const_cast<std::atomic<bool>*>(m_readAbort));

  if (m_pFile->GetImplementation() && (content.empty() || content == "application/octet-stream"))
    m_content = m_pFile->GetImplementation()->GetProperty(XFILE::FileProperty::CONTENT_TYPE);

  m_eof = false;
  return true;
}

// close file and reset everything
void CDVDInputStreamFile::Close()
{
  if (m_pFile)
  {
    m_pFile->Close();
    delete m_pFile;
  }

  CDVDInputStream::Close();
  m_pFile = NULL;
  m_eof = true;
}

void CDVDInputStreamFile::Abort()
{
  // another thread: only the flag, which the reads of m_pFile look at while they wait (the read
  // retries of a local drive, and the waits of a cache: IOControl::READ_ABORT)
  m_aborted = true;
}

void CDVDInputStreamFile::SetReadWait(const std::function<void(std::chrono::milliseconds)>* wait)
{
  // only for the file a player reads itself (RetryFailedReads() without the flag of an outer
  // stream), which can stop its reads at once (IOControl::READ_ABORT, set in Open()): the file of a
  // Blu-ray or DVD image is read as before
  if (m_pFile && m_retryReads && !m_retryAbort)
    m_pFile->IoControl(IOControl::READ_WAIT,
                       const_cast<std::function<void(std::chrono::milliseconds)>*>(wait));
}

bool CDVDInputStreamFile::SourceFailed() const
{
  return m_pFile && m_pFile->IoControl(IOControl::SOURCE_FAILED, nullptr) == 1;
}

int CDVDInputStreamFile::Read(uint8_t* buf, int buf_size)
{
  if(!m_pFile) return -1;

  ssize_t ret = m_pFile->Read(buf, buf_size);

  if (ret < 0)
    return -1; // player will retry read in case of error until playback is stopped

  /* we currently don't support non completing reads */
  if (ret == 0)
    m_eof = true;

  return (int)ret;
}

int64_t CDVDInputStreamFile::Seek(int64_t offset, int whence)
{
  if(!m_pFile) return -1;

  if (whence == DVDSTREAM_SEEK_POSSIBLE)
    return m_pFile->IoControl(IOControl::SEEK_POSSIBLE, nullptr);

  int64_t ret = m_pFile->Seek(offset, whence);

  /* if we succeed, we are not eof anymore */
  if( ret >= 0 ) m_eof = false;

  return ret;
}

int64_t CDVDInputStreamFile::GetLength()
{
  if (m_pFile)
    return m_pFile->GetLength();
  return 0;
}

bool CDVDInputStreamFile::GetCacheStatus(XFILE::SCacheStatus *status)
{
  if (m_pFile && m_pFile->IoControl(IOControl::CACHE_STATUS, status) >= 0)
    return true;
  else
    return false;
}

KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::Cached CDVDInputStreamFile::InCache(int64_t position)
{
  using enum KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::Cached;
  if (!m_pFile)
    return UNKNOWN;
  const int cached = m_pFile->IoControl(IOControl::CACHED_POSITION, &position);
  if (cached >= 0)
    return cached ? YES : NO;
  // no cache: a file of a disk of this machine, or a source that is read as it is asked for
  return URIUtils::IsHD(m_item.GetDynPath()) ? YES : UNKNOWN;
}

BitstreamStats CDVDInputStreamFile::GetBitstreamStats() const
{
  if (!m_pFile)
    return m_stats; // dummy return. defined in CDVDInputStream

  if(m_pFile->GetBitstreamStats())
    return *m_pFile->GetBitstreamStats();
  else
    return m_stats;
}

// Use value returned by filesystem if is > 1
// otherwise defaults to 64K
int CDVDInputStreamFile::GetBlockSize()
{
  int chunk = 0;
  if (m_pFile)
    chunk = m_pFile->GetChunkSize();

  return ((chunk > 1) ? chunk : 64 * 1024);
}

void CDVDInputStreamFile::SetReadRate(uint32_t rate)
{
  // Increase requested rate by 10%:
  uint32_t maxrate = static_cast<uint32_t>(1.1 * rate);

  if (m_pFile->IoControl(IOControl::CACHE_SETRATE, &maxrate) >= 0)
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamFile::SetReadRate - set cache throttle rate to {} bytes per second",
              maxrate);
}
