/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

/*
 * Hades: nvidia-drm names a connector after the port of the card. A DisplayPort port of the board
 * can be a dual-mode one that the card drives as HDMI itself, through a level shifter: the HDMI
 * port of an HP ZBook 17 G6 (Quadro RTX 4000) is DP-2. With nvidia-open-kernel-modules-9011 such a
 * connector has the HDMI properties of the driver ("max bpc", NV_HDMI_VSIF_METADATA) and
 * NV_DUAL_MODE_TMDS, read-only, which the kernel sets on detection: 1 while the display there is
 * driven through the TMDS output of the card (the card sends HDMI, bit for bit as on an HDMI
 * connector), 0 while it is driven through the DisplayPort output (a DisplayPort display, or an
 * active converter, which is not known to pass the tunnel bit for bit) or there is none.
 * Pure: a test builds it on the host.
 */
namespace NVIDIA_DUAL_MODE
{
constexpr const char* PROPERTY = "NV_DUAL_MODE_TMDS";

//! Whether the card drives the display of the connector as HDMI itself: an HDMI connector, or a
//! DisplayPort one whose NV_DUAL_MODE_TMDS is 1 now. A DisplayPort connector without the property
//! (a driver without the patch), with another value, or whose value could not be read, is not.
inline bool DrivenAsHdmi(std::string_view type, std::optional<uint64_t> dualModeTmds)
{
  if (type == "HDMI-A")
    return true;
  return type == "DP" && dualModeTmds.has_value() && *dualModeTmds == 1;
}
} // namespace NVIDIA_DUAL_MODE
