/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "utils/DisplayInfo.h"

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
}

namespace KODI
{
namespace UTILS
{

// HDR enums copied from linux include/linux/hdmi.h (not part of uapi)
enum hdmi_metadata_type
{
  HDMI_STATIC_METADATA_TYPE1 = 0,
};

Colorimetry GetColorimetry(const VideoPicture& picture);
const char* ColorimetryToString(Colorimetry colorimetry);

/*!
 * \brief Hades: the colour matrix by which the display is told the colours of a picture that a
 *        renderer draws (GetColorimetry() reads the picture's color_space)
 *
 * The picture's own where its HDR is passed through: it is drawn in its own primaries. None
 * (AVCOL_SPC_UNSPECIFIED, which GetColorimetry() takes as BT.709 for HD video and BT.601 for SD:
 * the default colorimetry of the connector either way) where it is not: the renderer's shaders then
 * draw it in BT.709, converting other primaries (CLinuxRendererGLES::LoadShaders(): the destination
 * primaries are BT.709 without HDR passthrough). Told the picture's own, an SDR picture in BT.2020,
 * an HLG one on an output without HDR, or a PQ one with the tone mapping off, went out in BT.709 with
 * the display told BT.2020, and a display that takes BT.2020 showed its colours too saturated (the
 * fix of Kodi #28468 covers a tone mapped PQ picture alone).
 */
constexpr AVColorSpace DrawnColorSpace(AVColorSpace picture, bool hdrPassedThrough)
{
  return hdrPassedThrough ? picture : AVCOL_SPC_UNSPECIFIED;
}
Eotf GetEOTF(const VideoPicture& picture);
const AVMasteringDisplayMetadata* GetMasteringDisplayMetadata(const VideoPicture& picture);
const AVContentLightMetadata* GetContentLightMetadata(const VideoPicture& picture);

} // namespace UTILS
} // namespace KODI
