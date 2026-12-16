/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: a JPEG photo with a gain map (Ultra HDR, Adobe's gain map, ISO 21496-1) shown in HDR: its HDR rendition, made
// by libultrahdr (Google's implementation of the format, Apache-2.0 or MIT), as a picture that HdrStill.h makes a still
// of, so that it goes out through the video player as an AVIF or a HEIF of HDR does (HdrPicture.h). On a display
// without HDR10, and wherever the HDR rendition cannot be made, the slideshow draws the JPEG itself (its SDR picture),
// as before. Nothing of Kodi in here but FFmpeg's types: the tests of LibreELEC Hades build it on the host
// (tools/regress/kodi-host/gainmap).
//
// This product includes Gain Map technology under license by Adobe.

#include "pictures/HdrStill.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C"
{
#include <libavutil/frame.h>
}

namespace KODI::PICTURES::HDRGAINMAP
{
//! What the segments of a JPEG before its first scan say
struct JpegFacts
{
  //! it starts as a JPEG does
  bool jpeg{false};
  //! its segments were read up to the first scan: more bytes would not change this
  bool complete{false};
  //! its picture says it has a gain map: the XMP of the gain map (hdrgm), or the APP2 of ISO 21496-1
  bool gainMap{false};
  //! EXIF orientation, 1 to 8 (1 where it has none, or none that can be read)
  int orientation{1};
};

//! The segments of the first bytes of a file (all of it, or its head): never read past size
JpegFacts ScanJpeg(const uint8_t* data, size_t size);

//! What the slideshow does with a photo of that extension (lower case, with its dot): a JPEG whose picture says it has
//! a gain map is shown in HDR (PQ) where the display takes HDR10 and this Kodi has libultrahdr; anything else is NONE,
//! drawn by the slideshow as before
HDRSTILL::Signal SignalOf(const std::string& extension,
                          const JpegFacts& facts,
                          bool displayHdr10,
                          bool decoder);

//! Whether this Kodi was built with libultrahdr
bool HasDecoder();

//! The reference white of the HDR rendition in cd/m2: the SDR picture's white (ITU-R BT.2408, where libultrahdr puts
//! it in PQ)
constexpr float SDR_WHITE_NITS = 203.0f;

//! The largest picture decoded, in pixels (a picture of 50 megapixels: 8 + 6 bytes a pixel while it is made)
constexpr int64_t MAX_PIXELS = 52000000;

/*!
 * \brief The HDR rendition of a JPEG with a gain map, as a picture for HDRSTILL::Make(): libultrahdr applies the gain
 * map with the weight of ISO 21496-1 for a display of that headroom, in linear light; its primaries (those of the gain
 * map's rendition: BT.709, Display P3 or BT.2100) converted to BT.2020, its SDR white at SDR_WHITE_NITS, in PQ, as
 * Y'CbCr 4:4:4 at 16 bits (yuv444p16), limited range, BT.2020 non-constant luminance; with its MaxCLL and MaxFALL
 * (CTA-861.3: the largest and the mean of max(R, G, B), in cd/m2).
 * \param headroom the display's headroom, log2 of its peak over SDR_WHITE_NITS (GAINMAPMATH::Headroom()): given to
 * libultrahdr as the display's boost, 2 to that power. The base of a JPEG is its SDR picture: at 0 the rendition is
 * that picture, from the headroom of the file's alternate rendition on it is the whole map, linear in the headroom
 * between them. INFINITY, a display whose peak is not known: the whole map, the largest boost the file gives.
 * \param weight where not null: the weight that libultrahdr applies (UltraHdr::applyGainMap(): 1 where the display's
 * boost reaches the alternate's, else the place of its log2 between the two headrooms, in [0, 1]; for a JPEG, whose
 * base is SDR, GAINMAPMATH::Weight() wherever the two headrooms differ)
 * \return the picture (av_frame_free() frees it), or nullptr with the reason in why
 */
AVFrame* DecodeToPq(const uint8_t* data,
                    size_t size,
                    double headroom,
                    std::string& why,
                    double* weight = nullptr);
} // namespace KODI::PICTURES::HDRGAINMAP
