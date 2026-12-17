/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace UTILS
{

/*!
 * \brief Hades: the primaries and the matrix of a PQ or HLG picture whose stream leaves them unspecified
 *
 * ITU-R BT.2100 defines PQ and HLG with the BT.2020 primaries only, and with the BT.2020 non-constant luminance
 * matrix (or ICtCp or constant luminance, which a stream has to say). Kodi took an unspecified matrix by the size of
 * the picture (BT.709 above 1024x600: SetColParams() of the YUV to RGB shaders, GetColorimetry() for the display)
 * and unspecified primaries as BT.709 (CConvertMatrix), so a PQ or HLG picture that gave its transfer alone was drawn
 * with the BT.709 matrix and primaries, and the display told BT.709. For a PQ or HLG transfer, unspecified primaries
 * are taken as BT.2020, and an unspecified matrix as BT.2020 non-constant luminance where the primaries are BT.2020
 * (given, or taken so). A value that the stream gives is never changed, nor anything of another transfer.
 * Returns whether something was taken.
 */
inline bool InferHdrColour(AVColorTransferCharacteristic transfer,
                           AVColorPrimaries& primaries,
                           AVColorSpace& space)
{
  if (transfer != AVCOL_TRC_SMPTE2084 && transfer != AVCOL_TRC_ARIB_STD_B67)
    return false;
  bool taken = false;
  if (primaries == AVCOL_PRI_UNSPECIFIED)
  {
    primaries = AVCOL_PRI_BT2020;
    taken = true;
  }
  if (space == AVCOL_SPC_UNSPECIFIED && primaries == AVCOL_PRI_BT2020)
  {
    space = AVCOL_SPC_BT2020_NCL;
    taken = true;
  }
  return taken;
}

} // namespace UTILS
} // namespace KODI
