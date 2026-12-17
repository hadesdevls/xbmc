/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace KODI::BLURAYGRAPHICS
{
/*!
 * \brief (Hades) The largest plane of a disc's graphics that is drawn
 *
 * The graphics of HDMV (subtitles and menus) are made for the video they go over: their plane is
 * the size of that video (the video descriptor of the graphics, which libbluray opens the plane
 * with), and no Blu-ray has a video larger than 3840x2160. The sizes come from the disc, 16 bits
 * each way: a plane or an image up to 65535x65535 would be pixels of gigabytes to allocate.
 */
constexpr unsigned MAX_PLANE_WIDTH = 3840;
constexpr unsigned MAX_PLANE_HEIGHT = 2160;

//! The part of an image that its plane shows: its first width x height pixels (from its top left)
struct PartShown
{
  unsigned width = 0;
  unsigned height = 0;

  bool Empty() const { return width == 0 || height == 0; }
  bool operator==(const PartShown&) const = default;
};

/*!
 * \brief The part of an image at x, y of width x height that its plane of planeWidth x planeHeight
 * shows. What is outside the plane is never drawn; a plane larger than the largest one drawn
 * shows its top left 3840x2160, and a plane that was never opened (0 x 0) is taken as that.
 */
inline PartShown ShownOf(unsigned x,
                         unsigned y,
                         unsigned width,
                         unsigned height,
                         unsigned planeWidth,
                         unsigned planeHeight)
{
  const bool opened = planeWidth > 0 && planeHeight > 0;
  const unsigned pw = opened ? std::min(planeWidth, MAX_PLANE_WIDTH) : MAX_PLANE_WIDTH;
  const unsigned ph = opened ? std::min(planeHeight, MAX_PLANE_HEIGHT) : MAX_PLANE_HEIGHT;
  PartShown part;
  part.width = x < pw ? std::min(width, pw - x) : 0;
  part.height = y < ph ? std::min(height, ph - y) : 0;
  if (part.Empty())
    part = PartShown();
  return part;
}

/*!
 * \brief The pixels of the part shown of an image given as runs of one colour index, row after
 * row (part.width bytes a row)
 *
 * The runs are libbluray's (BD_PG_RLE_ELEM: len, color): width x height pixels in all, read in
 * order; a run of length 0 ends a line and is skipped. libbluray gives exactly width x height
 * pixels (its decoder refuses an object with more or fewer, and the client of the isolated BD-J
 * host makes them so), so reading stops once the last row shown is filled and never goes on past
 * the pixels of the image. The size allocated is the part shown, never the size the disc gives.
 */
template<typename Run>
void PixelsShown(const Run* runs,
                 unsigned width,
                 unsigned height,
                 const PartShown& part,
                 std::vector<uint8_t>& pixels)
{
  pixels.clear();
  if (part.Empty() || part.width > width || part.height > height)
    return;
  pixels.resize(static_cast<size_t>(part.width) * part.height);
  // only the rows shown are read
  const uint64_t end = static_cast<uint64_t>(width) * part.height;
  uint64_t pos = 0;
  for (const Run* run = runs; pos < end; ++run)
  {
    const uint64_t runEnd = std::min<uint64_t>(pos + run->len, end);
    while (pos < runEnd)
    {
      const uint64_t row = pos / width;
      const uint64_t column = pos % width;
      const uint64_t lineEnd = std::min<uint64_t>(runEnd, (row + 1) * width);
      if (column < part.width)
      {
        const uint64_t count = std::min<uint64_t>(lineEnd - pos, part.width - column);
        std::memset(pixels.data() + row * part.width + column, run->color,
                    static_cast<size_t>(count));
      }
      pos = lineEnd;
    }
  }
}
} // namespace KODI::BLURAYGRAPHICS
