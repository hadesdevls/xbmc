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
#include <utility>
#include <vector>

/*!
 * \brief Where each photo goes in the picture of a folder of photos, and what is seen of it: every
 * place is filled, and no place is left empty (CPicture::CreateMosaicThumb()).
 */
namespace KODI::PICTURES::MOSAIC
{
struct Area
{
  unsigned int x{0};
  unsigned int y{0};
  unsigned int width{0};
  unsigned int height{0};

  bool operator==(const Area&) const = default;
};

/*!
 * \brief The places of a number of photos in a square
 *
 * One fills it. Two share it side by side. Of three, the first takes one half whole, and the others
 * share the other half. From four on they go in rows, and the photos of a row share its whole width.
 * \param count how many photos
 * \param size the side of the square, in pixels
 * \param gap what is left between two of them, in pixels
 */
inline std::vector<Area> Places(size_t count, unsigned int size, unsigned int gap)
{
  std::vector<Area> places;
  if (count == 0 || size == 0)
    return places;

  // the parts of a length that are shared by some, the gaps left out: they end where it ends
  const auto part = [gap](unsigned int length, size_t of, size_t which)
  {
    const unsigned int parts = static_cast<unsigned int>(of);
    const unsigned int gaps = gap * (parts - 1);
    const unsigned int whole = length > gaps + parts ? length - gaps : parts;
    const unsigned int index = static_cast<unsigned int>(which);
    const unsigned int from = whole * index / parts;
    const unsigned int to = whole * (index + 1) / parts;
    return std::pair{from + gap * index, to - from};
  };

  if (count == 3)
  {
    const auto [left, leftWidth] = part(size, 2, 0);
    const auto [right, rightWidth] = part(size, 2, 1);
    places.push_back({left, 0, leftWidth, size});
    for (size_t i = 0; i < 2; ++i)
    {
      const auto [top, height] = part(size, 2, i);
      places.push_back({right, top, rightWidth, height});
    }
    return places;
  }

  size_t across = 1;
  while (across * across < count)
    ++across;
  const size_t down = (count + across - 1) / across;
  for (size_t row = 0; row < down; ++row)
  {
    const auto [top, height] = part(size, down, row);
    const size_t inRow = std::min(across, count - row * across);
    for (size_t i = 0; i < inRow; ++i)
    {
      const auto [left, width] = part(size, inRow, i);
      places.push_back({left, top, width, height});
    }
  }
  return places;
}

/*! \brief The orientations that lay a photo on its side (CTexture::GetOrientation(): that of EXIF
 * less one): its width and its height are the other way round until it is turned */
inline bool IsOnItsSide(int orientation)
{
  return orientation >= 4 && orientation <= 7;
}

/*! \brief The middle of a photo, as large as it can be with the shape of a place */
inline Area Middle(unsigned int width,
                   unsigned int height,
                   unsigned int toWidth,
                   unsigned int toHeight)
{
  if (width == 0 || height == 0 || toWidth == 0 || toHeight == 0)
    return {};

  const auto share = [](unsigned int length, unsigned int to, unsigned int of)
  {
    const uint64_t rounded = (static_cast<uint64_t>(length) * to + of / 2) / of;
    return std::max(1u, static_cast<unsigned int>(rounded));
  };
  Area middle{0, 0, width, height};
  if (static_cast<uint64_t>(width) * toHeight > static_cast<uint64_t>(height) * toWidth)
    middle.width = std::min(width, share(height, toWidth, toHeight));
  else
    middle.height = std::min(height, share(width, toHeight, toWidth));
  middle.x = (width - middle.width) / 2;
  middle.y = (height - middle.height) / 2;
  return middle;
}
} // namespace KODI::PICTURES::MOSAIC
