/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "UDFBlockInput.h"

#include "HttpSourceMemory.h"
#include "URL.h"
#include "filesystem/File.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include <udfread/udfread.h>

int CUDFBlockInput::Close(udfread_block_input* bi)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);

  std::unique_lock lock(m_bi->lock);
  if (!m_bi->fp)
    return 0;

  if (m_bi->open)
    m_bi->fp->Close();
  m_bi->open = false;
  m_bi->fp.reset();

  // Hades: what the pieces kept did for this mount of the volume (ReadThroughPieces())
  if (!m_bi->pieces.empty() && m_bi->reads > 0)
    CLog::Log(LOGINFO,
              "CUDFBlockInput: of {} small reads of the volume of {}, {} were answered from the "
              "pieces kept; {} piece(s) of {} KiB read from the image",
              m_bi->reads, XFILE::CHttpSourceMemory::ShortForLog(m_bi->path), m_bi->readsFromMemory,
              m_bi->piecesRead, PIECE_BYTES / 1024);

  return 0;
}

uint32_t CUDFBlockInput::Size(udfread_block_input* bi)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);

  // (as it was when the image was opened: the image may be closed now, see Suspend())
  return static_cast<uint32_t>(m_bi->length / UDF_BLOCK_SIZE);
}

bool CUDFBlockInput::OpenAgain(UDF_BI& bi)
{
  // Hades: the image was closed while nothing read the volume (Suspend()): opened again
  if (bi.open)
    return true;

  if (!bi.fp->Open(bi.path))
  {
    CLog::Log(LOGERROR, "CUDFBlockInput::Read - the image {} could not be opened again",
              CURL::GetRedacted(bi.path));
    return false;
  }
  bi.open = true;
  CLog::Log(LOGDEBUG, "CUDFBlockInput::Read - the image {} opened again for a read of its volume",
            CURL::GetRedacted(bi.path));
  return true;
}

int CUDFBlockInput::ReadThroughPieces(UDF_BI& bi, int64_t pos, uint8_t* out, int64_t size)
{
  // Hades: (PIECE_BYTES) the blocks asked for, from the pieces kept; a piece that is not kept is
  // read from the image in place of the one used longest ago. The image does not change while it
  // is mounted, so a piece kept stays right.
  bi.reads++;
  bool allKept = true;
  int64_t done = 0;
  while (done < size)
  {
    const int64_t at = pos + done;
    if (at >= bi.length)
      break;
    const int64_t start = at - at % PIECE_BYTES;

    bool whole = true;
    auto piece = std::ranges::find(bi.pieces, start, &Piece::start);
    if (piece == bi.pieces.end())
    {
      allKept = false;
      piece = std::ranges::min_element(bi.pieces, {}, &Piece::used);
      piece->start = -1;
      const int64_t want = std::min(PIECE_BYTES, bi.length - start);
      piece->data.resize(static_cast<std::size_t>(want));
      if (!OpenAgain(bi) || bi.fp->Seek(start, SEEK_SET) != start)
        return done > 0 ? static_cast<int>(done / UDF_BLOCK_SIZE) : -1;
      const ssize_t got = bi.fp->Read(piece->data.data(), static_cast<size_t>(want));
      if (got <= 0)
        return done > 0 ? static_cast<int>(done / UDF_BLOCK_SIZE) : static_cast<int>(got);
      piece->data.resize(static_cast<std::size_t>(got));
      bi.piecesRead++;
      // a piece that came short (a read that failed on the way) answers this read only
      whole = got == want;
      if (whole)
        piece->start = start;
    }
    piece->used = whole ? ++bi.tick : 0;

    const int64_t offset = at - start;
    const int64_t have = static_cast<int64_t>(piece->data.size()) - offset;
    if (have <= 0)
      break;
    const int64_t n = std::min(size - done, have);
    std::memcpy(out + done, piece->data.data() + offset, static_cast<std::size_t>(n));
    done += n;
    if (!whole)
      break;
  }
  if (allKept)
    bi.readsFromMemory++;

  return static_cast<int>(done / UDF_BLOCK_SIZE);
}

int CUDFBlockInput::Read(
    udfread_block_input* bi, uint32_t lba, void* buf, uint32_t blocks, int flags)
{
  auto m_bi = reinterpret_cast<UDF_BI*>(bi);
  std::unique_lock lock(m_bi->lock);

  if (!m_bi->fp)
    return -1;

  int64_t pos = static_cast<int64_t>(lba) * UDF_BLOCK_SIZE;
  ssize_t size = blocks * UDF_BLOCK_SIZE;

  // Hades: a small read of an image that is not on a local disk, from the pieces kept
  if (!m_bi->pieces.empty() && size < PIECE_BYTES)
    return ReadThroughPieces(*m_bi, pos, static_cast<uint8_t*>(buf), size);

  if (!OpenAgain(*m_bi))
    return -1;

  if (m_bi->fp->Seek(pos, SEEK_SET) != pos)
    return -1;

  ssize_t read = m_bi->fp->Read(buf, size);
  if (read > 0)
    return static_cast<int>(read / UDF_BLOCK_SIZE);

  return static_cast<int>(read);
}

udfread_block_input* CUDFBlockInput::GetBlockInput(const std::string& file)
{
  auto fp = std::make_shared<XFILE::CFile>();

  if (fp->Open(file))
  {
    m_bi = std::make_unique<UDF_BI>();
    if (m_bi)
    {
      m_bi->fp = fp;
      m_bi->path = file;
      m_bi->length = fp->GetLength();
      m_bi->open = true;
      m_bi->bi.close = CUDFBlockInput::Close;
      m_bi->bi.read = CUDFBlockInput::Read;
      m_bi->bi.size = CUDFBlockInput::Size;

      // Hades: (PIECE_BYTES) an image that is not on a local disk, and whose length is known, is
      // read through pieces kept; their memory is taken as they are read
      if (!URIUtils::IsHD(file) && m_bi->length > 0)
      {
        m_bi->pieces.resize(PIECES_KEPT);
        CLog::Log(LOGINFO,
                  "CUDFBlockInput: the image {} is not on a local disk: its volume is read in "
                  "pieces of {} KiB, the last {} kept",
                  XFILE::CHttpSourceMemory::ShortForLog(file), PIECE_BYTES / 1024, PIECES_KEPT);
      }

      return &m_bi->bi;
    }

    fp->Close();
  }

  return nullptr;
}

void CUDFBlockInput::Shutdown()
{
  // A late libudfread close sees an empty file pointer and does nothing.
  if (m_bi)
    Close(&m_bi->bi);
}

void CUDFBlockInput::Suspend()
{
  if (!m_bi)
    return;

  std::unique_lock lock(m_bi->lock);
  if (m_bi->open)
    m_bi->fp->Close();
  m_bi->open = false;
}
