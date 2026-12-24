/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace KODI
{
namespace VIDEOPLAYER
{

/*!
 * \brief The most pictures that the decoded picture buffer of an HEVC stream may hold (MaxDpbSize,
 *        ITU-T H.265 A.4.2), from the level and the size of its pictures
 *
 * VAAPI gave an HEVC decoder 16 references whatever the stream, which is the DPB of a picture a
 * fourth of what its level allows. A 3840x2160 picture at level 5.0 to 5.2 allows 6: the other ten
 * surfaces are memory that nothing uses (about 24 MiB each in p010, which nvidia-vaapi-driver
 * allocates for each surface that is decoded into, and which a 2 GB card has no room for beside the
 * rest of a profile 7 film).
 *
 * Only what the Main and Main 10 profiles of the specification say (maxDpbPicBuf = 6). Anything
 * that does not add up (an unknown level, another profile, a picture larger than the level allows,
 * a size that is zero) gives 0, which is "not known": the caller keeps the 16 it always had.
 */
struct CHevcDpb
{
  //! general_level_idc (30 times the level) to MaxLumaPs (Table A.8), 0 where it is not a level of
  //! the specification
  static constexpr uint32_t MaxLumaPs(int level)
  {
    switch (level)
    {
      case 30: // 1
        return 36864;
      case 60: // 2
        return 122880;
      case 63: // 2.1
        return 245760;
      case 90: // 3
        return 552960;
      case 93: // 3.1
        return 983040;
      case 120: // 4
      case 123: // 4.1
        return 2228224;
      case 150: // 5
      case 153: // 5.1
      case 156: // 5.2
        return 8912896;
      case 180: // 6
      case 183: // 6.1
      case 186: // 6.2
        return 35651584;
      default:
        return 0;
    }
  }

  //! profile_idc 1 (Main) and 2 (Main 10): AV_PROFILE_HEVC_MAIN and AV_PROFILE_HEVC_MAIN_10
  static constexpr bool MainProfile(int profile) { return profile == 1 || profile == 2; }

  //! MaxDpbSize of a stream (equation A-2 with maxDpbPicBuf 6), 0 where it is not known
  static constexpr int MaxDpbSize(int profile, int level, int width, int height)
  {
    if (!MainProfile(profile) || width <= 0 || height <= 0 || width > 16384 || height > 16384)
      return 0;
    const uint64_t maxLumaPs = MaxLumaPs(level);
    const uint64_t size = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (maxLumaPs == 0 || size > maxLumaPs)
      return 0;
    constexpr int MAX_DPB_PIC_BUF = 6;
    if (size <= (maxLumaPs >> 2))
      return std::min(4 * MAX_DPB_PIC_BUF, 16);
    if (size <= (maxLumaPs >> 1))
      return std::min(2 * MAX_DPB_PIC_BUF, 16);
    if (size <= ((3 * maxLumaPs) >> 2))
      return std::min((4 * MAX_DPB_PIC_BUF) / 3, 16);
    return MAX_DPB_PIC_BUF;
  }

  //! Spare surfaces over the DPB, which the 6 that Kodi adds to every decoder (the picture being
  //! decoded, those that FFmpeg's output holds, the render queue's) do not cover
  static constexpr int SPARE = 2;

  //! The references for the pool of a stream: its DPB and the spare, never more than the 16 that it
  //! was, and 16 where the DPB is not known
  static constexpr int References(int profile, int level, int width, int height)
  {
    const int dpb = MaxDpbSize(profile, level, width, height);
    return dpb > 0 ? std::min(dpb + SPARE, 16) : 16;
  }
};

} // namespace VIDEOPLAYER
} // namespace KODI
