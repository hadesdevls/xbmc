/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the part of the coded picture that a file says is shown. Matroska has it as the PixelCrop
// elements of a video track (mkvmerge --cropping writes them: the black bars of a scope film taken
// off without coding the picture again), which FFmpeg's demuxer gives as the stream's side data
// AV_PKT_DATA_FRAME_CROPPING: four little-endian 32-bit numbers, top, bottom, left and right
// (matroska_parse_tracks() in libavformat/matroskadec.c). The display size of such a track is that
// of the part shown: the demuxer takes the sample aspect ratio from it. FFmpeg's decoders do not
// apply it (only the ffmpeg program does, in fftools/ffmpeg_demux.c), so the picture was shown
// whole, bars and all (its pixels of the right shape).
//
// Kodi now shows the part: the demuxer reads it (CDemuxStreamVideo::crop) and gives the display
// aspect ratio of the part; VideoPlayer gives each 2D picture the crop and the display size of the
// part (VideoPicture::crop); the renderer draws the part as its source rectangle
// (CBaseRenderer::ManageRenderArea()), which every way of drawing a picture takes as it takes a
// zoom (native Dolby Vision through the part of the picture shown, DVBRIDGE::ViewGeometry(), the
// conversions of the bridge, the upscalers, captures); a subtitle placed in the whole coded picture
// is moved with it (OVERLAY::CRenderer::SetContainerCrop()). A 3D picture (whose eyes share the
// coded picture) and a picture of another size than the stream said are shown whole, as before.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>

namespace KODI::CONTAINER_CROP
{

//! Pixels taken off each edge of the coded picture
struct Crop
{
  int left{0};
  int top{0};
  int right{0};
  int bottom{0};

  constexpr bool Any() const { return left != 0 || top != 0 || right != 0 || bottom != 0; }
  constexpr bool operator==(const Crop&) const = default;
};

//! A size in pixels
struct Size
{
  int width{0};
  int height{0};
};

//! Whether the crop leaves a picture of width x height: no edge below 0, a pixel left each way
constexpr bool Leaves(const Crop& crop, int width, int height)
{
  return width > 0 && height > 0 && crop.left >= 0 && crop.top >= 0 && crop.right >= 0 &&
         crop.bottom >= 0 && static_cast<long long>(crop.left) + crop.right < width &&
         static_cast<long long>(crop.top) + crop.bottom < height;
}

//! The crop for a picture of width x height: as given where it leaves a picture of that size,
//! none otherwise
constexpr Crop For(const Crop& crop, int width, int height)
{
  return Leaves(crop, width, height) ? crop : Crop{};
}

//! The crop of AV_PKT_DATA_FRAME_CROPPING (data, size) for a stream of width x height: none where
//! there is none, it is short, or it leaves no picture of that size
inline Crop FromSideData(const uint8_t* data, size_t size, int width, int height)
{
  if (!data || size < 16)
    return {};
  const auto le32 = [data](size_t at)
  {
    return static_cast<uint32_t>(data[at]) | static_cast<uint32_t>(data[at + 1]) << 8 |
           static_cast<uint32_t>(data[at + 2]) << 16 | static_cast<uint32_t>(data[at + 3]) << 24;
  };
  // (no coded picture is 65536 pixels wide or tall: a larger number is no crop of one)
  constexpr uint32_t LIMIT{1u << 16};
  const uint32_t top{le32(0)};
  const uint32_t bottom{le32(4)};
  const uint32_t left{le32(8)};
  const uint32_t right{le32(12)};
  if (top >= LIMIT || bottom >= LIMIT || left >= LIMIT || right >= LIMIT)
    return {};
  return For({static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
              static_cast<int>(bottom)},
             width, height);
}

//! The width and the height of the part shown of a picture of width x height
constexpr int ShownWidth(const Crop& crop, int width)
{
  return width - crop.left - crop.right;
}
constexpr int ShownHeight(const Crop& crop, int height)
{
  return height - crop.top - crop.bottom;
}

//! The display size of the part shown at a display aspect ratio, as VideoPlayer fits a picture to
//! one: its height shown and the width of the aspect ratio, or its width shown where that is wider
inline Size ShownSizeAt(const Crop& crop, int width, int height, double aspect)
{
  const int w{ShownWidth(crop, width)};
  const int h{ShownHeight(crop, height)};
  if (aspect <= 0.0 || w <= 0 || h <= 0)
    return {w, h};
  Size size{static_cast<int>(std::lround(h * aspect)), h};
  if (size.width > w)
    size = {w, static_cast<int>(std::lround(w / aspect))};
  return size;
}

//! The display size of the part shown of a picture of width x height whose display size whole is
//! displayWidth x displayHeight (the pixels of the part have the shape of those of the whole)
inline Size ShownDisplaySize(
    const Crop& crop, int width, int height, int displayWidth, int displayHeight)
{
  if (!Leaves(crop, width, height) || displayWidth <= 0 || displayHeight <= 0)
    return {displayWidth, displayHeight};
  // the shape of a pixel: the display aspect ratio of the whole over the ratio of its pixels
  const double pixel{(static_cast<double>(displayWidth) / displayHeight) /
                     (static_cast<double>(width) / height)};
  return ShownSizeAt(crop, width, height,
                     pixel * ShownWidth(crop, width) / ShownHeight(crop, height));
}


//! Whether the display size that a file gives the part shown is that of the whole picture: the
//! sample aspect ratio sarNum:sarDen, which the demuxer computes from the display size and the size
//! of the part, makes the part exactly the shape of the whole picture at square pixels. Matroska's
//! DisplayWidth and DisplayHeight are of the part left by PixelCrop; a file that keeps those of the
//! whole picture (written before the crop, or kept by the tool that added it) stretches the part
//! back to the shape of the whole: a scope film shown at 16:9, its crop undone. A crop that keeps
//! the shape of the whole (the same share off each way) is never such a case: its pixels are
//! square either way.
constexpr bool DisplaySizeOfTheWhole(
    const Crop& crop, int width, int height, int sarNum, int sarDen)
{
  if (!crop.Any() || !Leaves(crop, width, height) || sarNum <= 0 || sarDen <= 0)
    return false;
  // the sample aspect ratio that makes the part shownWidth x shownHeight look width x height
  const long long num{static_cast<long long>(ShownHeight(crop, height)) * width};
  const long long den{static_cast<long long>(ShownWidth(crop, width)) * height};
  if (num == den)
    return false;
  const long long g{std::gcd(num, den)};
  const int gs{std::gcd(sarNum, sarDen)};
  return sarNum / gs == num / g && sarDen / gs == den / g;
}
} // namespace KODI::CONTAINER_CROP
