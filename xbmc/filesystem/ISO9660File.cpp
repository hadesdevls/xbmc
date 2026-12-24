/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ISO9660File.h"

#include "URL.h"

#include <algorithm>
#include <array>
#include <cstring>

using namespace XFILE;

CISO9660File::CISO9660File() : m_iso(new ISO9660::IFS())
{
}

bool CISO9660File::Open(const CURL& url)
{
  if (m_iso && m_stat)
    return true;

  if (!m_iso->open(url.GetHostName().c_str()))
    return false;

  m_stat.reset(m_iso->stat(url.GetFileName().c_str()));

  if (!m_stat)
    return false;

  if (!m_stat->p_stat)
    return false;

  m_start = m_stat->p_stat->lsn;
  m_position = 0;

  return true;
}

int CISO9660File::Stat(const CURL& url, struct __stat64* buffer)
{
  if (!m_iso)
    return -1;

  if (!m_stat)
    return -1;

  if (!m_stat->p_stat)
    return -1;

  if (!buffer)
    return -1;

  *buffer = {};
  // not size, which is that of the first extent alone: a file over 4 GB has more than one
  buffer->st_size = m_stat->p_stat->total_size;

  switch (m_stat->p_stat->type)
  {
    case 2:
      buffer->st_mode = S_IFDIR;
      break;
    case 1:
    default:
      buffer->st_mode = S_IFREG;
      break;
  }

  return 0;
}

ssize_t CISO9660File::Read(void* buffer, size_t size)
{
  if (!m_stat || !m_stat->p_stat)
    return -1;

  const int64_t length{GetLength()};
  if (size == 0 || m_position >= length)
    return 0;

  // libcdio reads whole blocks: those that fit go straight to the buffer, and the first and the
  // last one, when only a part of them is asked for, go through a block of their own
  auto* out = static_cast<uint8_t*>(buffer);
  size_t left = static_cast<size_t>(
      std::min<uint64_t>(static_cast<uint64_t>(length - m_position), static_cast<uint64_t>(size)));
  size_t total = 0;
  while (left > 0)
  {
    const lsn_t lsn = m_start + static_cast<lsn_t>(m_position / ISO_BLOCKSIZE);
    const size_t offset = static_cast<size_t>(m_position % ISO_BLOCKSIZE);
    size_t count = 0;
    if (offset == 0 && left >= ISO_BLOCKSIZE)
    {
      constexpr size_t MAX_BLOCKS = 1024;
      const long blocks = static_cast<long>(std::min<size_t>(left / ISO_BLOCKSIZE, MAX_BLOCKS));
      const long read = m_iso->seek_read(out + total, lsn, blocks);
      if (read > 0)
        count = static_cast<size_t>(read);
    }
    else
    {
      std::array<uint8_t, ISO_BLOCKSIZE> block;
      const long read = m_iso->seek_read(block.data(), lsn, 1);
      if (read > static_cast<long>(offset))
      {
        count = std::min(left, static_cast<size_t>(read) - offset);
        std::memcpy(out + total, block.data() + offset, count);
      }
    }
    if (count == 0)
      break;
    total += count;
    left -= count;
    m_position += count;
  }

  return total > 0 ? static_cast<ssize_t>(total) : -1;
}

int64_t CISO9660File::Seek(int64_t filePosition, int whence)
{
  if (!m_stat || !m_stat->p_stat)
    return -1;

  int64_t position = filePosition;
  if (whence == SEEK_CUR)
    position += m_position;
  else if (whence == SEEK_END)
    position += GetLength();
  else if (whence != SEEK_SET)
    return -1;

  if (position < 0 || position > GetLength())
    return -1;

  m_position = position;
  return m_position;
}

int64_t CISO9660File::GetLength()
{
  return m_stat->p_stat->total_size;
}

int64_t CISO9660File::GetPosition()
{
  return m_position;
}

bool CISO9660File::Exists(const CURL& url)
{
  return Open(url);
}

int CISO9660File::GetChunkSize()
{
  return ISO_BLOCKSIZE;
}
