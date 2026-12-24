/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::UTILS
{

/*!
 * \brief Hades: the EDID declares YCbCr 4:2:2 in a CTA-861 extension block (byte 3, bit 4), as the
 *        kernel reads it (drm_edid.c: EDID_CEA_YCRCB422), which is what the tunnel of HDR as
 *        YCbCr 4:2:2 asks of the display (drm_dvbridge_hdr10t.h)
 *
 * The kernel of this build (drm_parse_cea_ext() of Linux 7.3) sets the colour formats again from
 * each CTA block in turn, so that of an EDID with more than one it is the last block that says.
 * A block with a wrong checksum counts for nothing (DRM takes such blocks out before a driver reads
 * the EDID). The 4:2:2 bit that EDID 1.4 has in its base block is not read: where only that says
 * it, the kernel says yes and this says no, which keeps the tunnel off, the safe side.
 */
inline bool EdidDeclaresYcbcr422(const std::vector<uint8_t>& edid)
{
  const size_t size = edid.size();
  if (size < 256 || size % 128)
    return false;
  bool declared = false;
  for (size_t block = 1; block < size / 128; ++block)
  {
    const uint8_t* b = edid.data() + block * 128;
    unsigned int sum = 0;
    for (unsigned int i = 0; i < 128; ++i)
      sum += b[i];
    if ((sum & 0xff) == 0 && b[0] == 0x02)
      declared = (b[3] & 0x10) != 0;
  }
  return declared;
}

} // namespace KODI::UTILS
