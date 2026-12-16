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
#include <optional>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: the state of the CRTC that a program which had the display before Kodi may have
 *        left, and that Kodi never sets, so that nothing in it would put it back
 *
 * Kodi holds DRM master from the start of the process to its end: a Wayland session (a Flatpak
 * application that Kodi's add-on starts after it stopped, VacuumTube) is another process, and what
 * it leaves is what Kodi finds when it starts. The kernel keeps the state of a connector and a CRTC
 * across the programs that use it. Kodi's commits set what the picture needs (the mode, the planes,
 * the HDR metadata and the colorimetry, the depth of the link: LinkDepth.h, the range: RgbRange.h)
 * and none of the rest, so a colour matrix or a gamma or degamma table of a compositor that does
 * colour management or a night light, or variable refresh on, stays on the output under Kodi's
 * picture, for SDR and for HDR10 (native Dolby Vision saves and clears them itself:
 * COutputHandover). A connector or a CRTC that none had before Kodi has none of them.
 *
 * Only what is set is cleared: a property that is there and zero is not part of the commit, so a
 * start on an output that nothing used goes out as before this existed.
 *
 * Nothing of DRM is here: a test runs it on the host.
 */
namespace FOREIGN_STATE
{

//! The properties of the CRTC that Kodi puts back to nothing when it finds one set
//! (the blobs: the id of the table, 0 is none; VRR_ENABLED: 1 is on)
constexpr std::array<std::string_view, 4> CRTC_PROPERTIES = {"CTM", "GAMMA_LUT", "DEGAMMA_LUT",
                                                             "VRR_ENABLED"};

//! What the CRTC has of each property of CRTC_PROPERTIES: nothing where it has no such property
using CrtcValues = std::array<std::optional<uint64_t>, CRTC_PROPERTIES.size()>;

//! The properties to set to 0 in the first commit on the output
inline std::vector<std::string_view> ToClear(const CrtcValues& found)
{
  std::vector<std::string_view> clear;
  for (size_t i = 0; i < found.size(); ++i)
    if (found[i] && *found[i] != 0)
      clear.push_back(CRTC_PROPERTIES[i]);
  return clear;
}

} // namespace FOREIGN_STATE
} // namespace KODI::WINDOWING::GBM
