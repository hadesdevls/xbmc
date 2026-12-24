/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dvbridge_placebo.h"

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: the mapping in use with what the picture profile of its video gives now
 *
 * The display was told of the mapping when the video started: its peak, its gamut and whether it goes out
 * as HDR10 or SDR stay as they are until the renderer is configured again, whatever the settings say
 * meanwhile. Only what a picture profile can give changes while the video plays: the curve, the trims,
 * brighter than mastered with its shape, the brightness and the highlights of a plain HDR10 picture, and what the
 * user sets by hand (PictureByHandKodi.h).
 *
 * \param inUse the mapping in use
 * \param read the same mapping, made again now
 * \return inUse with those values of read, or as it was where read is of another kind or cannot be used
 */
inline dvbridge_hdr10_mapping MappingWithProfile(const dvbridge_hdr10_mapping& inUse,
                                                 const dvbridge_hdr10_mapping& read)
{
  if (!inUse.enabled || !read.enabled || inUse.target != read.target)
    return inUse;
  dvbridge_hdr10_mapping made = inUse;
  made.curve = read.curve;
  made.trims = read.trims;
  made.trims_off = read.trims_off;
  made.expand = read.expand;
  made.expand_start = read.expand_start;
  made.expand_held = read.expand_held;
  made.brightness = read.brightness;
  made.highlight_detail = read.highlight_detail;
  // (3.0) the shape of the curve, and the display's own colours as the user measured them: with them, or the gamut that
  // was in use without them
  made.shape = read.shape;
  if (made.target == DVBRIDGE_HDR10_TARGET_SDR)
  {
    made.sdr_own = read.sdr_own;
    std::copy(std::begin(read.sdr_xy), std::end(read.sdr_xy), std::begin(made.sdr_xy));
  }
  else if (read.gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM || inUse.gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM)
  {
    made.gamut = read.gamut;
    std::copy(std::begin(read.target_xy), std::end(read.target_xy), std::begin(made.target_xy));
  }
  return dvbridge_hdr10_mapping_valid(&made) ? made : inUse;
}

} // namespace KODI::WINDOWING::GBM
