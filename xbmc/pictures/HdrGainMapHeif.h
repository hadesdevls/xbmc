/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: an AVIF or a HEIF photo with a gain map of ISO 21496-1 (a 'tmap' item: a base picture, a gain map and the
// parameters that take one to the other) shown as it is made for the display: FFmpeg reads the file and its
// parameters (AV_STREAM_GROUP_PARAMS_GAIN_MAP, AVGainMapParams), decodes the base and the map, and Hades applies the
// gain map (GainMapMath.h) for the headroom of the display, in either direction (a base of SDR towards HDR, a base of
// HDR towards SDR), and makes the result a picture for HDRSTILL::Make() (HDR, in PQ) or for the slideshow's textures
// (SDR). Nothing of Kodi in here but FFmpeg's types: the tests of LibreELEC Hades build it on the host
// (tools/regress/kodi-host/gainmapheif). The gain map of Apple's own kind (an auxiliary picture and values of its
// EXIF maker note, which FFmpeg also reads as a gain map) is not taken: its arithmetic is not that of ISO 21496-1.

#include "pictures/GainMapMath.h"
#include "pictures/HdrStill.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

extern "C"
{
#include <libavutil/frame.h>
}

namespace KODI::PICTURES::HDRGAINMAPHEIF
{
//! What a file says of its gain map
struct Facts
{
  //! its picture (its primary item, or a 'tmap' that is) has a gain map of ISO 21496-1 that FFmpeg reads
  bool gainMap{false};
  //! the file names a 'tmap' item (whether or not FFmpeg could read it from these bytes: a head of the file may end
  //! before the item's parameters)
  bool tmapItem{false};
  //! the parameters, where gainMap
  GAINMAPMATH::Params params;
  //! the base picture is of HDR (its headroom above the alternate's: the map leads to SDR)
  bool BaseHdr() const { return gainMap && params.baseHeadroom > params.alternateHeadroom; }
};

//! What a file of that format ("avif" or "heic") says of its gain map, from its bytes (all of it, or its head)
Facts Inspect(const uint8_t* data, size_t size, const char* format);

//! How the slideshow shows a photo: one with a gain map in HDR (PQ) wherever HDR10 goes out, whatever its base (its
//! rendition for the display's headroom); one with a gain map and a base of HDR elsewhere drawn by the slideshow from
//! its SDR rendition (NONE: CFFmpegImage makes it); every other photo as its base says (baseSignal: its PQ or HLG,
//! NONE for SDR), as before
HDRSTILL::Signal SignalFor(const Facts& facts, bool hdr10Out, HDRSTILL::Signal baseSignal);

//! What the rendition is made as
enum class Target
{
  //! HDR: BT.2020, PQ (the SDR white at 203 cd/m2), Y'CbCr 4:4:4 at 16 bits (yuv444p16), limited range, with its
  //! MaxCLL and MaxFALL, for HDRSTILL::Make()
  PQ,
  //! SDR: BT.709, sRGB, R'G'B' at 8 bits (rgb24), for a texture
  SRGB,
};

//! What was made, for the log and the tests
struct Made
{
  double weight{0.0}; //!< the weight the gain map was applied with
  int width{0}, height{0}; //!< of the picture
  int mapWidth{0}, mapHeight{0}; //!< of the gain map
  int orientation{1}; //!< EXIF orientation, 1 to 8: that of the 'tmap' item (its display matrix), else the base's
  std::string base; //!< how the base was read (its transfer, primaries, Y'CbCr), in words
  std::string primaries; //!< those the gain map was applied in, in words
};

//! The largest picture made, in pixels (as HDRGAINMAP::MAX_PIXELS)
constexpr int64_t MAX_PIXELS = 52000000;

/*!
 * \brief The rendition of a photo with a gain map for a display of that headroom (log2 of its peak over 203 cd/m2;
 * INFINITY where the peak is not known: the whole of the brighter rendition), made as target says.
 * \param data, size the whole file
 * \param format "avif" or "heic"
 * \return the picture (av_frame_free() frees it), or nullptr with the reason in why
 */
AVFrame* Render(const uint8_t* data,
                size_t size,
                const char* format,
                double headroom,
                Target target,
                std::string& why,
                Made* made = nullptr);

// ------------------------------------------------------------------------------------------- for the tests
//! The colour of an item as its 'colr' properties say: nclx (H.273 codes, range) and an ICC profile
struct ItemColour
{
  bool nclx{false};
  int primaries{2}, transfer{2}, matrix{2};
  bool full{false};
  std::vector<uint8_t> icc;
};

//! The items of a HEIF file's 'meta' box: their types, and the colour of the item asked for (false: no 'meta' box,
//! or one that cannot be read; every length is checked against size)
bool ReadItems(const uint8_t* data,
               size_t size,
               uint32_t colourOf,
               std::vector<std::pair<uint32_t, uint32_t>>& types,
               ItemColour& colour);

//! The primaries and transfer an ICC profile of RGB says, where they are those of a known set (BT.709, Display P3,
//! BT.2020; colorants adapted to D50 as ICC.1 has them, to 0.003) and its tone curves are sRGB's, a gamma or linear
bool IccColour(const uint8_t* icc, size_t size, GAINMAPMATH::Primaries& p, GAINMAPMATH::Transfer& t);
} // namespace KODI::PICTURES::HDRGAINMAPHEIF
