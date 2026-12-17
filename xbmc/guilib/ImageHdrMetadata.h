/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/iimage.h"

#include <algorithm>
#include <cmath>

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
#include <libavutil/rational.h>
}

/*!
 * \brief Hades: the HDR metadata of a screenshot in its PNG, next to its cICP chunk
 *
 * A PQ capture is written with the mastering display (mDCV) and the content light level (cLLI)
 * that the display was told with the picture (CaptureResult::displayMetadata and lightMetadata),
 * so that a viewer that adapts HDR to its screen reads them as a display reads the HDR static
 * metadata InfoFrame. FFmpeg's PNG encoder writes both chunks from the side data of the frame it
 * encodes (with ffmpeg-9340: the offsets of the primaries of mDCV). HLG and SDR get neither: they
 * are the static metadata of HDR10. Only what is decided and done with a frame is here, so that a
 * test runs it with FFmpeg on the host (pngmeta_test.cpp, stage capture of tools/regress/kodi-host
 * of LibreELEC Hades).
 */
namespace KODI::GUILIB::IMAGE_HDR
{

/*!
 * \brief The colour metadata of a capture, with its mastering display and its content light level
 *        where it is PQ and has them
 * \param color what the capture is tagged with (primaries, transfer, range)
 * \param hasDisplay the capture has a mastering display (both its primaries and its luminance are
 *        used: mDCV has no field that may be left out)
 * \param light the content light level: none where both of its values are 0 (not known)
 */
inline ImageColorMetadata WithHdrMetadata(ImageColorMetadata color,
                                          bool hasDisplay,
                                          const AVMasteringDisplayMetadata& display,
                                          bool hasLight,
                                          const AVContentLightMetadata& light)
{
  if (color.transfer != AVCOL_TRC_SMPTE2084)
    return color;
  if (hasDisplay && display.has_primaries && display.has_luminance)
  {
    color.hasMastering = true;
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 2; ++j)
        color.masteringPrimaries[i][j] = av_q2d(display.display_primaries[i][j]);
    color.masteringWhite[0] = av_q2d(display.white_point[0]);
    color.masteringWhite[1] = av_q2d(display.white_point[1]);
    color.masteringMaxLuminance = av_q2d(display.max_luminance);
    color.masteringMinLuminance = av_q2d(display.min_luminance);
  }
  if (hasLight && (light.MaxCLL != 0 || light.MaxFALL != 0))
  {
    color.hasLight = true;
    color.maxCll = light.MaxCLL;
    color.maxFall = light.MaxFALL;
  }
  return color;
}

//! A value in the unit of a chunk (1 / divisor), within [0, high]: chromaticities in 0.00002,
//! luminance in 0.0001 cd/m2, so that FFmpeg's encoder writes it without rounding it again
inline AVRational InUnits(double value, double high, int divisor)
{
  const double kept = std::clamp(std::isfinite(value) ? value : 0.0, 0.0, high);
  return av_make_q(static_cast<int>(std::lround(kept * divisor)), divisor);
}

/*!
 * \brief The side data that FFmpeg's PNG encoder writes as mDCV and cLLI, on the frame it encodes
 * \return false where FFmpeg could not make a part of it (the frame is written without it)
 */
inline bool AttachHdrSideData(AVFrame* frame, const ImageColorMetadata& color)
{
  bool made = true;
  if (color.hasMastering)
  {
    AVMasteringDisplayMetadata* display = av_mastering_display_metadata_create_side_data(frame);
    if (display)
    {
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 2; ++j)
          display->display_primaries[i][j] = InUnits(color.masteringPrimaries[i][j], 1.0, 50000);
      display->white_point[0] = InUnits(color.masteringWhite[0], 1.0, 50000);
      display->white_point[1] = InUnits(color.masteringWhite[1], 1.0, 50000);
      // (10000 cd/m2: the top of PQ)
      display->max_luminance = InUnits(color.masteringMaxLuminance, 10000.0, 10000);
      display->min_luminance = InUnits(color.masteringMinLuminance, 10000.0, 10000);
      display->has_primaries = 1;
      display->has_luminance = 1;
    }
    else
      made = false;
  }
  if (color.hasLight)
  {
    AVContentLightMetadata* light = av_content_light_metadata_create_side_data(frame);
    if (light)
    {
      light->MaxCLL = color.maxCll;
      light->MaxFALL = color.maxFall;
    }
    else
      made = false;
  }
  return made;
}

} // namespace KODI::GUILIB::IMAGE_HDR
