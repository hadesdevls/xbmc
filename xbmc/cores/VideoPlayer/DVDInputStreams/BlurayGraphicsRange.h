/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "PlatformDefs.h"

namespace KODI::BLURAYGRAPHICS
{
/*!
 * \brief (Hades) The range the graphics of a Blu-ray disc are made in: its menus (the interactive
 * graphics of HDMV) and what its BD-J application draws
 *
 * A disc's graphics are made for the video they go over. On an Ultra HD Blu-ray whose playlist
 * plays HDR10 or Dolby Vision video, the graphics are made the same way as its subtitles (PGS,
 * which Kodi already takes as PQ there): BT.2020 colours in the ST 2084 (PQ) signal, so that the
 * player lays them over the video as they are. Taken as sRGB, as Kodi took them, their white
 * (about 200 cd/m2 in PQ) came out as a grey well under the GUI's white over HDR, and the colours
 * were made wider a second time; on an SDR display they came out dark. The range is the one of
 * the video the playlist gives (its STN table, dynamic_range_type), and, before a playlist is
 * known (what a BD-J disc draws while it starts), the one the disc declares for its start
 * (index.bdmv, initial_dynamic_range_type). An SDR playlist, or a Blu-ray before Ultra HD (whose
 * fields are 0), keeps everything as it was.
 */
enum class Range
{
  SDR,
  PQ,
};

//! The range of graphics made for a video of this dynamic_range_type (bd_dynamic_range_type_e:
//! 0 SDR, 1 HDR10, 2 Dolby Vision; other values are reserved and taken as SDR)
constexpr Range RangeOfVideo(uint8_t dynamicRangeType)
{
  return dynamicRangeType == 1 || dynamicRangeType == 2 ? Range::PQ : Range::SDR;
}

//! The text of a range for kodi.log
constexpr const char* RangeName(Range range)
{
  return range == Range::PQ ? "PQ (BT.2020, ST 2084)" : "SDR";
}

/*!
 * \brief (Hades) The matrix of the Y'CbCr of the palettes of a disc's graphics in SDR
 *
 * The colours of a palette of a disc's graphics are in the matrix of the video they go over:
 * "Y, Cr and Cb have the same color matrix as the associated video stream" (libbluray, overlay.h,
 * BD_PG_PALETTE_ENTRY), as the Blu-ray specification has it for its palette definition segment:
 * ITU-R BT.601 for 525-60 and 625-50 video, ITU-R BT.709 for 1080i and 720p. FFmpeg's PGS decoder,
 * which decodes the subtitles of the same disc in Kodi, takes BT.709 for a video over 576 lines.
 * Kodi decoded the palettes of the menus libbluray draws (HDMV's interactive graphics; Kodi decodes
 * the subtitles itself) with the coefficients of BT.601 on every disc: on a Blu-ray of HD video
 * their colours were not the disc's, nor the ones of its subtitles. A disc of SD video, or one
 * whose video is not known, keeps them as they were.
 */
enum class Matrix
{
  BT601, //!< ITU-R BT.601, as Kodi has always converted them: 480i, 576i, 480p, 576p, not known
  BT709, //!< ITU-R BT.709: 720p, 1080i, 1080p, and a clip that declares BT.709
  BT2020, //!< ITU-R BT.2020 (non-constant luminance): a clip that declares it (Ultra HD Blu-ray)
};

//! The matrix of the video of a clip: the colour space an Ultra HD Blu-ray clip declares
//! (bd_color_space_e: 1 BT.709, 2 BT.2020; 0 on a Blu-ray before Ultra HD), else its format
//! (bd_video_format_e: 4 1080i, 5 720p and 6 1080p are BT.709; 1 480i, 2 576i, 3 480p, 7 576p,
//! and a format not known, are BT.601 as they were)
constexpr Matrix MatrixOfVideo(uint8_t format, uint8_t colorSpace)
{
  if (colorSpace == 2)
    return Matrix::BT2020;
  if (colorSpace == 1 || format == 4 || format == 5 || format == 6)
    return Matrix::BT709;
  return Matrix::BT601;
}

//! The text of a matrix for kodi.log
constexpr const char* MatrixName(Matrix matrix)
{
  return matrix == Matrix::BT709 ? "BT.709" : (matrix == Matrix::BT2020 ? "BT.2020" : "BT.601");
}

namespace DETAIL
{
constexpr uint8_t Clamp(double v)
{
  return v > 255.0 ? 255 : (v < 0.0 ? 0 : static_cast<uint8_t>(v + 0.5));
}

constexpr uint32_t Pack(uint8_t t, double r, double g, double b)
{
  return static_cast<uint32_t>(t) << PIXEL_ASHIFT | static_cast<uint32_t>(Clamp(r)) << PIXEL_RSHIFT |
         static_cast<uint32_t>(Clamp(g)) << PIXEL_GSHIFT |
         static_cast<uint32_t>(Clamp(b)) << PIXEL_BSHIFT;
}

//! A limited-range Y'CbCr of the matrix of Kr and Kb (non-constant luminance) as R'G'B'
constexpr uint32_t FromMatrix(uint8_t y, uint8_t cr, uint8_t cb, uint8_t t, double kr, double kb)
{
  const double kg = 1.0 - kr - kb;
  const double luma = 255.0 / 219.0 * (y - 16);
  const double pb = 255.0 / 224.0 * (cb - 128);
  const double pr = 255.0 / 224.0 * (cr - 128);
  return Pack(t, luma + 2.0 * (1.0 - kr) * pr,
              luma - 2.0 * kb * (1.0 - kb) / kg * pb - 2.0 * kr * (1.0 - kr) / kg * pr,
              luma + 2.0 * (1.0 - kb) * pb);
}
} // namespace DETAIL

/*!
 * \brief The colour of an entry of a palette of a disc's graphics (Y, Cr, Cb and its alpha T, as
 * BD_PG_PALETTE_ENTRY has them), packed as Kodi's overlays are (PIXEL_*SHIFT)
 *
 * PQ: with the coefficients of ITU-R BT.2020 (non-constant luminance, Kr 0.2627, Kb 0.0593),
 * limited range, as the subtitles of the same video (FFmpeg's PGS decoder, told the video's BT.2020
 * matrix). SDR: in the matrix of the video (MatrixOfVideo); BT.601 as Kodi has always converted
 * them, byte for byte; BT.709 (Kr 0.2126, Kb 0.0722) and BT.2020 from their definitions, limited
 * range.
 */
constexpr uint32_t PaletteEntryToRGBA(
    uint8_t y, uint8_t cr, uint8_t cb, uint8_t t, Range range, Matrix matrix)
{
  if (range == Range::PQ || matrix == Matrix::BT2020)
  {
    constexpr double kr = 0.2627;
    constexpr double kb = 0.0593;
    return DETAIL::FromMatrix(y, cr, cb, t, kr, kb);
  }
  if (matrix == Matrix::BT709)
  {
    constexpr double kr = 0.2126;
    constexpr double kb = 0.0722;
    return DETAIL::FromMatrix(y, cr, cb, t, kr, kb);
  }
  return DETAIL::Pack(t, 1.164 * (y - 16) + 1.596 * (cr - 128),
                      1.164 * (y - 16) - 0.391 * (cb - 128) - 0.813 * (cr - 128),
                      1.164 * (y - 16) + 2.018 * (cb - 128));
}

//! (Hades) An entry of a palette as the disc gives it, kept with the image it colours
//! (CDVDOverlayImage::paletteSource), so that the colours can be made again for another range
constexpr uint32_t PaletteSourceEntry(uint8_t y, uint8_t cr, uint8_t cb, uint8_t t)
{
  return static_cast<uint32_t>(y) | static_cast<uint32_t>(cr) << 8 |
         static_cast<uint32_t>(cb) << 16 | static_cast<uint32_t>(t) << 24;
}

//! (Hades) The colours of a palette kept as the disc gave it (PaletteSourceEntry()), for a range
//! and a matrix
inline std::vector<uint32_t> PaletteFromSource(const std::vector<uint32_t>& source,
                                               Range range,
                                               Matrix matrix)
{
  std::vector<uint32_t> palette;
  palette.reserve(source.size());
  for (const uint32_t e : source)
    palette.push_back(PaletteEntryToRGBA(static_cast<uint8_t>(e), static_cast<uint8_t>(e >> 8),
                                         static_cast<uint8_t>(e >> 16),
                                         static_cast<uint8_t>(e >> 24), range, matrix));
  return palette;
}

/*!
 * \brief (Hades) An image of the disc's graphics that is shown already, as the range and the matrix
 *        the disc's graphics are taken in now make it: a copy where it is not that, else nothing
 *
 * libbluray draws a page of a menu once, and draws it again only when the page changes. A BD-J
 * application (or a menu of HDMV) that shows a page before the first play item of a playlist draws
 * it in the range the disc declares for its start (index.bdmv), and some Ultra HD discs declare SDR
 * there although their film, and the graphics they draw, are HDR10 (issue #211 of CroqueMr's build,
 * by fandangos: The Call of the Wild, Avatar: Fire and Ash, The Devil Wears Prada 2). When the play
 * item then tells PQ, the page stayed as it was drawn, taken as SDR: its white a grey at about a
 * quarter of its brightness, until the disc drew it again. An image whose colours come from a
 * palette has them made again from the palette as the disc gave it (CDVDOverlayImage::paletteSource);
 * without that (an image made before it was kept), only its range is told again. The image the
 * player has is never changed (the renderer may be drawing it): the plane takes the copy, and the
 * player is given the planes again.
 * \return the copy, or nullptr where the image is as the range and the matrix make it
 */
template<typename Image>
std::shared_ptr<Image> Remade(const Image& image, Range range, Matrix matrix)
{
  const bool pq = range == Range::PQ;
  std::vector<uint32_t> palette;
  const bool fromSource = image.paletteSource && !image.palette.empty() &&
                          image.paletteSource->size() == image.palette.size();
  if (fromSource)
    palette = PaletteFromSource(*image.paletteSource, range, matrix);
  if (image.m_isHDROverlay == pq && (!fromSource || palette == image.palette))
    return nullptr;
  auto copy = std::make_shared<Image>(image, image.x, image.y, image.width, image.height);
  copy->m_isHDROverlay = pq;
  if (fromSource)
    copy->palette = std::move(palette);
  return copy;
}
} // namespace KODI::BLURAYGRAPHICS
