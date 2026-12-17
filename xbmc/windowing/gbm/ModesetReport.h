/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HotplugRelink.h"

#include <cstdint>
#include <optional>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: what kodi.log says of each change of mode that nvidia-drm takes
 *        (CDRMAtomic::DrmAtomicCommit())
 *
 * On 2026-11-12 the RTX 4080 SUPER hung three times at the change of mode from a video's TMDS mode
 * back to 3840x2160 at 120 Hz over HDMI FRL: the commit took 3.2 to 6.4 s and no flip came after
 * it. kodi.log said how long the change of mode took, but not over which link the output went
 * before and after it, which the kernel log says in its own clock. One line for each change of mode
 * of a connector that has NV_OUTPUT_LINK (nvidia-open-kernel-modules-9057) says both, with the time
 * the commit took; from SLOW_MS a warning that points at the kernel's lines ("Hades: head ...",
 * nvidia-open-kernel-modules-9072). nvidia-drm waits up to 3 s for the flip of a commit that waits,
 * and NVKMS up to 3 s for the display engine to finish a mode set. In the kodi.log files of
 * 2026-11-12 the 4080's changes of mode took 86 to 755 ms where nothing went wrong (the commits
 * that left native Dolby Vision, 274 to 329 ms), and 3130 ms or more where a flip did not come or
 * the display engine hung (the two such commits that left Dolby Vision, 3256 and 3289 ms).
 *
 * This class only words and decides.
 */
class CModesetReport
{
public:
  //! a commit that changes the mode and takes this long, or longer, is said as a warning
  static constexpr double SLOW_MS = 2500.0;

  static bool Slow(double ms) { return ms >= SLOW_MS; }

  //! NV_OUTPUT_LINK in words: "TMDS", "TMDS, scrambled", "FRL, 4 lanes at 8 Gb/s"...
  static std::string LinkText(std::optional<uint64_t> value)
  {
    using HOTPLUG_RELINK::Link;
    const Link link = HOTPLUG_RELINK::LinkOf(value);
    if (link != Link::FRL)
      return HOTPLUG_RELINK::Name(link);
    unsigned int lanes = 0;
    unsigned int gbps = 0;
    switch (HOTPLUG_RELINK::FrlRateOf(value))
    {
      case 1:
        lanes = 3;
        gbps = 3;
        break;
      case 2:
        lanes = 3;
        gbps = 6;
        break;
      case 3:
        lanes = 4;
        gbps = 6;
        break;
      case 4:
        lanes = 4;
        gbps = 8;
        break;
      case 5:
        lanes = 4;
        gbps = 10;
        break;
      case 6:
        lanes = 4;
        gbps = 12;
        break;
      default:
        return "FRL";
    }
    return "FRL, " + std::to_string(lanes) + " lanes at " + std::to_string(gbps) + " Gb/s";
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
