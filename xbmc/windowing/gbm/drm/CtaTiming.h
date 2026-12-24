/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdint>

/*
 * Hades: whether a mode is one that the Dolby Vision tunnel of i915, xe and amdgpu takes: the
 * kernel names it in the AVI InfoFrame by its CTA VIC, and refuses native output in a mode without
 * one. A display may list the same size at the same refresh rate twice: its own detailed timing,
 * often the preferred one that the menus use, with another blanking or the opposite sync polarity,
 * and the CTA one. (The idea of taking the listed CTA timing comes from CroqueMr's CB1.)
 * Pure: a test builds it on the host.
 */
namespace CTA_TIMING
{
struct Timing
{
  uint32_t clock; //!< kHz
  uint16_t hdisplay, hsyncStart, hsyncEnd, htotal;
  uint16_t vdisplay, vsyncStart, vsyncEnd, vtotal;
};

//! CTA-861: VIC 32, 33, 34, 31, 16 and 93 to 97, all of them with both sync polarities positive
inline constexpr std::array<Timing, 10> TUNNEL{{
    {74250, 1920, 2558, 2602, 2750, 1080, 1084, 1089, 1125},
    {74250, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125},
    {74250, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125},
    {148500, 1920, 2448, 2492, 2640, 1080, 1084, 1089, 1125},
    {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125},
    {297000, 3840, 5116, 5204, 5500, 2160, 2168, 2178, 2250},
    {297000, 3840, 4896, 4984, 5280, 2160, 2168, 2178, 2250},
    {297000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250},
    {594000, 3840, 4896, 4984, 5280, 2160, 2168, 2178, 2250},
    {594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250},
}};
inline constexpr uint32_t POSITIVE_SYNCS = 0x1 | 0x4; //!< DRM_MODE_FLAG_PHSYNC and PVSYNC

//! The mode (a drmModeModeInfo) has the timing of a VIC of the tunnel, as drm_match_cea_mode()
//! compares it: the clock in whole picoseconds, at 1000/1001 of it too (not at 25 and 50 Hz), the
//! rest exactly
template<typename Mode>
bool HasTunnelVic(const Mode& mode)
{
  if (!mode.clock || mode.flags != POSITIVE_SYNCS || mode.hskew || mode.vscan > 1)
    return false;
  const auto picoseconds = [](uint32_t kHz) { return 1000000000U / kHz; };
  for (const auto& t : TUNNEL)
  {
    if (mode.hdisplay != t.hdisplay || mode.hsync_start != t.hsyncStart ||
        mode.hsync_end != t.hsyncEnd || mode.htotal != t.htotal || mode.vdisplay != t.vdisplay ||
        mode.vsync_start != t.vsyncStart || mode.vsync_end != t.vsyncEnd || mode.vtotal != t.vtotal)
      continue;
    const bool ntsc = t.htotal != 2640 && t.htotal != 5280;
    if (picoseconds(mode.clock) == picoseconds(t.clock) ||
        (ntsc && picoseconds(mode.clock) == picoseconds((t.clock * 1000 + 500) / 1001)))
      return true;
  }
  return false;
}
} // namespace CTA_TIMING
