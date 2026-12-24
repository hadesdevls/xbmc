/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureMetadata.h"

#include "rendering/capture/CaptureTypes.h"
#include "windowing/WinSystem.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

ImageColorMetadata GetOutputColorMetadata(CWinSystemBase& winSystem)
{
  // Tag color as the display interpreted it where that's known: PQ/HLG from
  // the winsystem HDR state. SDR is tagged sRGB, the coding the GUI and games
  // are drawn in, as whether an SDR display decodes it as sRGB or BT.1886
  // isn't known.
  using KODI::UTILS::Colorimetry;
  using KODI::UTILS::Eotf;
  ImageColorMetadata color;
  // With native Dolby Vision output a capture is of the picture before it is packed for the
  // link (CWinSystemBase::HasCaptureFramebuffer()), not of what the display mode says.
  // (Hades: HDR over the tunnel of an HLG video holds it in HLG there, as the output signals it)
  if (winSystem.HasCaptureFramebuffer())
  {
    color.primaries = AVCOL_PRI_BT2020;
    color.transfer =
        winSystem.GetEotf() == Eotf::HLG ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_SMPTE2084;
    color.range = AVCOL_RANGE_JPEG;
    return color;
  }
  color.primaries = AVCOL_PRI_BT709;
  const Colorimetry colorimetry = winSystem.GetColorimetry();
  if (colorimetry == Colorimetry::BT2020_RGB || colorimetry == Colorimetry::BT2020_YCC ||
      colorimetry == Colorimetry::BT2020_CYCC)
    color.primaries = AVCOL_PRI_BT2020;
  const Eotf eotf = winSystem.GetEotf();
  if (eotf == Eotf::PQ)
    color.transfer = AVCOL_TRC_SMPTE2084;
  else if (eotf == Eotf::HLG)
    color.transfer = AVCOL_TRC_ARIB_STD_B67;
  //! @todo tag AVCOL_TRC_BT2020_12 once a >10-bit output surface exists:
  //! 16-bit unorm AR48/AB48 (DRM_FORMAT_ARGB16161616/ABGR16161616) or
  //! 16-bit float AR4H/AB4H (DRM_FORMAT_ARGB16161616F/ABGR16161616F)
  else if (color.primaries == AVCOL_PRI_BT2020)
    color.transfer = AVCOL_TRC_BT2020_10;
  else
    color.transfer = AVCOL_TRC_IEC61966_2_1;

  // Display output is limited-range whenever videoscreen.limitedrange is on.
  color.range = winSystem.UseLimitedColor() ? AVCOL_RANGE_MPEG : AVCOL_RANGE_JPEG;
  color.rangeBits = winSystem.GetOutputCodeBits();
  return color;
}

bool FillOutputHdrMetadata(CWinSystemBase& winSystem, CaptureResult& result)
{
  // (an HLG picture is relative to the display that shows it: no metadata gives its peak)
  if (result.color.transfer != AVCOL_TRC_SMPTE2084)
    return false;
  return winSystem.FillCaptureHdrMetadata(result);
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
