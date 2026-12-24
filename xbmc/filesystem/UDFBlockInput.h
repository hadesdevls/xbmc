/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <udfread/blockinput.h>

namespace XFILE
{
class CFile;
}

class CUDFBlockInput
{
public:
  CUDFBlockInput() = default;
  ~CUDFBlockInput() = default;

  udfread_block_input* GetBlockInput(const std::string& file);

  /*!
   * \brief Hades: closes the image while nothing reads the volume (CUDFContext keeps the volume of
   *        an image that is not on a local disk mounted for a while after its last reader let go);
   *        the next read opens it again. Nothing of the image is held meanwhile: no connection to
   *        a server, no handle on a file.
   */
  void Suspend();

  //! Finish reads and close the image permanently, even if a file still holds the volume.
  void Shutdown();

  /*!
   * \brief Hades: an image that is not on a local disk is read in pieces of this size, and the
   *        last PIECES_KEPT of them are kept (1 MiB): a read of fewer bytes is answered from them.
   *        The readers of a volume read a block or a few at a time and can take turns at two
   *        places of the image (measured while a Blu-ray image opened: 2 KiB at each turn); from
   *        a server that allows one connection, each turn was a new request (325 requests and 29 s
   *        to open an image of 173 MB, measured in a VM).
   */
  static constexpr int64_t PIECE_BYTES = 128 * 1024;
  static constexpr std::size_t PIECES_KEPT = 8;

private:
  static int Close(udfread_block_input* bi);
  static uint32_t Size(udfread_block_input* bi);
  static int Read(udfread_block_input* bi, uint32_t lba, void* buf, uint32_t nblocks, int flags);

  struct Piece
  {
    int64_t start{-1};
    std::vector<uint8_t> data;
    uint64_t used{0};
  };

  struct UDF_BI
  {
    struct udfread_block_input bi;
    std::shared_ptr<XFILE::CFile> fp{nullptr};
    CCriticalSection lock;
    //! Hades: the image, to open again after Suspend(); its length, as it was when it was opened
    std::string path;
    int64_t length{0};
    bool open{false};
    //! Hades: the pieces kept (PIECE_BYTES; none for an image on a local disk) and what they did
    std::vector<Piece> pieces;
    uint64_t tick{0};
    uint64_t reads{0};
    uint64_t readsFromMemory{0};
    uint64_t piecesRead{0};
  };

  static bool OpenAgain(UDF_BI& bi);
  static int ReadThroughPieces(UDF_BI& bi, int64_t pos, uint8_t* out, int64_t size);

  std::unique_ptr<UDF_BI> m_bi{nullptr};
};
