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
 * The information page reports the presence of AMD's CTA vendor block.
 * Only a complete block with FreeSync enabled supplies playback limits.
 * As in DRM, the last complete block wins. Do not use the compatibility
 * maximum on version 3 monitors, where it can stop at 240 Hz.
 */
struct FreeSyncInfo
{
  bool declared{false};
  int minHz{0};
  int maxHz{0};
};

inline FreeSyncInfo ReadFreeSync(const std::vector<uint8_t>& edid)
{
  FreeSyncInfo info;
  if (edid.size() % 128)
    return info;

  // Include extensions beyond the base block's count (HDMI Forum EEODB).
  for (std::size_t offset = 128; offset < edid.size(); offset += 128)
  {
    const uint8_t* block = edid.data() + offset;
    const unsigned int end = block[2];
    if (block[0] != 2 || block[1] < 3 || end < 4 || end > 127)
      continue;
    unsigned int sum = 0;
    for (unsigned int i = 0; i < 128; ++i)
      sum += block[i];
    if (sum & 0xff)
      continue;

    for (unsigned int pos = 4; pos < end;)
    {
      const uint8_t tag = block[pos++];
      const unsigned int size = tag & 31u;
      if (size > end - pos)
        break;
      const uint8_t* data = block + pos;
      pos += size;
      if ((tag >> 5) != 3 || size < 3 || data[0] != 0x1a || data[1] || data[2])
        continue;

      info.declared = true;
      // drm_edid.c accepts 8..21 bytes, with the v3 layout also used
      // for later versions. Only the longest form has bits 10 and 11.
      if (size < 8 || size > 21 || !data[3])
        continue;
      const unsigned int version = data[3];
      if ((version == 2 && size < 13) || (version >= 3 && size < 15))
        continue;

      int maximum = data[6];
      if (version >= 3)
      {
        maximum = data[13] + ((data[14] & 3) << 8);
        if (size == 21)
          maximum += (data[20] & 3) << 10;
      }
      const bool enabled = (data[4] & 1) && data[5] && maximum > data[5];
      info.minHz = enabled ? data[5] : 0;
      info.maxHz = enabled ? maximum : 0;
    }
  }
  return info;
}
} // namespace KODI::UTILS
