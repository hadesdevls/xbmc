/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: a photo of HDR (PQ or HLG: an AVIF or a HEIF; the HDR rendition of a JPEG with a gain map) shown by Kodi's
// video player, through the same output as an HDR video: the decoded picture made a Matroska file of uncompressed
// video, 10 bits 4:2:0, its colour as it is, shown at time 0 and again a while later, so that it stays on the screen
// that long (VideoPlayer holds the pictures of a still: KODI::PICTURES::HDRSTILL::IsHeldStill()). Nothing of Kodi in
// here but FFmpeg's types: the tests build it on the host (tools/regress/hdrstill).

#include <cstdint>
#include <string>
#include <vector>

extern "C"
{
#include <libavutil/frame.h>
}

namespace KODI::PICTURES::HDRSTILL
{
enum class Signal
{
  NONE,
  PQ,
  HLG
};

//! The HDR signal of a decoded picture: its transfer, PQ (SMPTE ST 2084) or HLG (ARIB STD-B67); NONE otherwise
Signal SignalOf(const AVFrame* frame);
const char* SignalName(Signal signal);

struct Options
{
  int maxWidth{3840}; //!< the largest picture the output takes (never made larger)
  int maxHeight{2160};
  int fpsNum{
      60}; //!< the frame rate the file says, that of the display: no change of mode for a photo
  int fpsDen{1};
  int64_t holdMs{5000}; //!< how long the picture stays
  int orientation{1}; //!< EXIF orientation, 1 to 8 (1: as it is)
};

/*!
 * \brief The picture as a Matroska file of one track of uncompressed video (V_UNCOMPRESSED, yuv420p10le): the
 * cropped picture (a grid's crop applied), turned as its orientation says, made smaller to fit the output if it is
 * larger (Lanczos, in its own colour: Y'CbCr to Y'CbCr, nothing converted), 4:2:0 at 10 bits; its colour (matrix,
 * range, transfer, primaries) and, where the picture has them, its mastering display and light levels in the
 * track's Colour. One picture at time 0 and the same at holdMs.
 * \return false with the reason in why (a picture of no HDR signal, a size or format that cannot be made)
 */
bool Make(const AVFrame* frame,
          const Options& options,
          std::vector<uint8_t>& out,
          std::string& why,
          int* width = nullptr,
          int* height = nullptr);
} // namespace KODI::PICTURES::HDRSTILL
