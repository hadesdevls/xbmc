/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

#include <drm_fourcc.h>
#include <drm_mode.h>

/*
 * Hades: the modifiers of a framebuffer (drmModeAddFB2WithModifiers()) made fit for the kernel.
 *
 * The kernel refuses a framebuffer that gives a plane a modifier other than 0 without
 * DRM_MODE_FB_MODIFIERS ("bad fb modifier", framebuffer_check() in drm_framebuffer.c), and libdrm
 * sends the modifiers it is given whatever the flags say. A buffer made without modifiers says
 * DRM_FORMAT_MOD_INVALID: its layout is the one its driver gave it, which is what a framebuffer
 * without modifiers means (the implicit layout). Kodi gave INVALID without the flag in three
 * places: the GUI framebuffer (CDRMUtils::DrmFbGetFromBo(), whose second try, without modifiers,
 * made it), the opaque view of it that native Dolby Vision scans out
 * (CDRMUtils::DrmOpaqueFbGetFromBo(), with no second try: "Cannot create opaque transport
 * framebuffer", and the video went on on the ordinary output) and the framebuffer of a DRM PRIME
 * picture (CVideoLayerBridgeDRMPRIME, no second try either). YBLOD (dangerouslaser) found the one of
 * the opaque view on amdgpu. Pure: a test builds it on the host.
 */
namespace DRM_FB_MODIFIERS
{
/*!
 * \brief The flags for the modifiers of a buffer, which are made fit with them: INVALID becomes no
 *        modifier at all (0 in every plane, no flag); DRM_FORMAT_MOD_LINEAR, which is 0, goes
 *        without the flag too (the implicit layout, as Kodi has always made it) unless
 *        explicitLinear; any other modifier goes with the flag, as it is.
 */
inline uint32_t Fit(uint64_t (&modifiers)[4], bool explicitLinear = false)
{
  if (modifiers[0] == DRM_FORMAT_MOD_INVALID)
  {
    for (uint64_t& modifier : modifiers)
      modifier = 0;
    return 0;
  }
  if (modifiers[0] != DRM_FORMAT_MOD_LINEAR)
    return DRM_MODE_FB_MODIFIERS;
  return explicitLinear ? DRM_MODE_FB_MODIFIERS : 0;
}
} // namespace DRM_FB_MODIFIERS
