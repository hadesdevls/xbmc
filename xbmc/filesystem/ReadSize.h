/*
 *  Copyright (C) 2026 LibreELEC Hades
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace XFILE
{

/*!
 * \brief How much each read of a file over the network asks for (CFileCache)
 *
 * Each read of an SMB file is a question to its server and the wait for its answer. In chunks of
 * 128 KB, most of the time goes in those waits: libsmbclient gave 67 MB/s of a network of 1 Gbit/s
 * with answers after 0.3 ms, and 33 of one of 700 Mbit/s with answers after 2 ms; in reads of 1 MB,
 * 107 and 71 (#51). A read that long from the start would make a jump wait for all of it. So the
 * reads begin at the chunk size after each seek of the reader and grow while they go on in one place:
 * twice as long once GROW_AFTER of them came in a row, each quick; back to half where one is slow, so
 * that a reader that seeks does not wait for a long read of a slow network.
 */
class CReadSize
{
public:
  static constexpr int GROW_AFTER = 4;
  static constexpr std::chrono::milliseconds QUICK{50};
  static constexpr std::chrono::milliseconds SLOW{120};

  //! chunk: the size of the reads of the source; longest: what they may grow to (chunk: they do not)
  void Set(int64_t chunk, int64_t longest)
  {
    m_chunk = chunk;
    m_longest = std::max(chunk, longest);
    Sought();
  }

  //! the reader sought: it waits for the first byte there
  void Sought()
  {
    m_size = m_chunk;
    m_inARow = 0;
  }
  //! the cache moved the source by itself, to fill another place: nobody waits for its first byte
  void Moved()
  {
    m_size = std::min(m_size, GROW_AFTER * m_chunk);
    m_inARow = 0;
  }

  int64_t Size() const { return m_size; }
  //! the size of the next read, where the cache has room for this many bytes
  int64_t Next(int64_t room)
  {
    if (room < m_size)
      m_size = m_chunk;
    return m_size;
  }

  //! a read of what Next() said gave this many bytes in this long
  void Took(int64_t bytes, std::chrono::nanoseconds time)
  {
    if (bytes != m_size)
      return;
    m_inARow += bytes;
    if (time >= SLOW)
      m_size = std::max(m_size / 2, m_chunk);
    else if (time < QUICK && m_inARow >= GROW_AFTER * m_size)
      m_size = std::min(m_size * 2, m_longest);
  }

private:
  int64_t m_chunk = 0;
  int64_t m_longest = 0;
  int64_t m_size = 0;
  int64_t m_inARow = 0;
};

} // namespace XFILE
