/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDOverlay.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

struct AVFrame;

/*!
 * \brief Hades: a picture of the window that a disc shows over its film (the picture-in-picture
 *        commentary of a Blu-ray: CDiscPip), as it was decoded: planar YUV 4:2:0 of 8 bits.
 *
 * It is under the subtitles and the menus, and nothing that places or dims subtitles touches it.
 * The renderer scales it once, to the pixels of the screen (OVERLAY::COverlayPipGLES).
 */
class CDVDOverlayPip : public CDVDOverlay
{
public:
  explicit CDVDOverlayPip(std::shared_ptr<const AVFrame> frame)
    : CDVDOverlay(DVDOVERLAY_TYPE_PIP),
      picture(std::move(frame))
  {
    bForced = true; // whether subtitles are shown, and their delay, are not of the window
  }

  const std::shared_ptr<const AVFrame> picture;
  // where it is, in pixels of the film
  int x{0};
  int y{0};
  int width{0};
  int height{0};
  std::optional<uint8_t> lumaKey; //!< that luma or darker is transparent
};
