/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cerrno>
#include <cstdint>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: the time of the last vblank of the CRTC of the output, for Dolby Vision sent as HDR10+
 *        (CDVPlusClock), with the ioctl that names the CRTC by its id first and the legacy one second
 *
 * 1.0 RC4 asked only the legacy vblank ioctl (DRM_IOCTL_WAIT_VBLANK, relative 0), which names the CRTC by
 * its index among the CRTCs of the device, in the high-CRTC bits of the request. On amdgpu (an RX 7600,
 * issue #10 of Hades) the first picture of a video found no vblank to time it by, where on i915 the same
 * code found one (BigRedJim's log of issue #2: "2 not measured by the next refresh, 0 with nothing to time
 * it by"); why that ioctl failed there is not known (no log of its error). DRM_IOCTL_CRTC_GET_SEQUENCE
 * (drmCrtcGetSequence(), Linux 4.15) names the CRTC by its id, gives the time in ns, and is what Kodi's own
 * vsync for GBM asks of every driver (CVideoSyncGbm): it is asked first, and the legacy ioctl only where it
 * fails. What failed, and with which error, is kept for the log (Errors), so that a report says it.
 *
 * Only what is decided is here: the two ioctls are given as callables (seq(crtcId, &sequence, &ns),
 * legacy(type, &sec, &usec), each 0 or an errno), so that a test can run it.
 */
class CDVPlusVBlank
{
public:
  //! the bits of the legacy request (xf86drm.h: DRM_VBLANK_RELATIVE, DRM_VBLANK_HIGH_CRTC_SHIFT and _MASK;
  //! the .cpp that asks the kernel checks them against libdrm's)
  static constexpr uint32_t RELATIVE = 0x1;
  static constexpr uint32_t HIGH_CRTC_SHIFT = 1;
  static constexpr uint32_t HIGH_CRTC_MASK = 0x3e;

  //! the type of the legacy query (relative 0) for the CRTC of index `index` among those of the device;
  //! the kernel reads it as that index for any index, 0 and 1 included (drm_wait_vblank_ioctl())
  static uint32_t LegacyType(uint32_t index)
  {
    return RELATIVE | ((index << HIGH_CRTC_SHIFT) & HIGH_CRTC_MASK);
  }

  struct Errors
  {
    int sequence = 0; //!< errno of CRTC_GET_SEQUENCE, 0 where it gave a time
    int legacy = 0; //!< errno of WAIT_VBLANK, 0 where it gave a time or was not asked
  };

  /*!
   * \brief The time of the last vblank (CLOCK_MONOTONIC, ns), 0 where neither ioctl gives one. A time of 0
   *        counts as none (a CRTC whose vblanks never ran).
   */
  template<typename Seq, typename Legacy>
  static int64_t Last(Seq seq, Legacy legacy, uint32_t crtcId, uint32_t index, Errors* errors)
  {
    Errors e;
    uint64_t sequence = 0, ns = 0;
    const int s = crtcId ? seq(crtcId, &sequence, &ns) : ENODEV;
    if (s == 0 && ns > 0 && ns <= static_cast<uint64_t>(INT64_MAX))
    {
      if (errors)
        *errors = e;
      return static_cast<int64_t>(ns);
    }
    e.sequence = s ? s : EINVAL;
    long sec = 0, usec = 0;
    const int l = legacy(LegacyType(index), &sec, &usec);
    if (l == 0 && (sec > 0 || usec > 0))
    {
      if (errors)
        *errors = e;
      return static_cast<int64_t>(sec) * 1000000000 + static_cast<int64_t>(usec) * 1000;
    }
    e.legacy = l ? l : EINVAL;
    if (errors)
      *errors = e;
    return 0;
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
