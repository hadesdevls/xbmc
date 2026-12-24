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

/*!
 * Hades: whether native Dolby Vision brings the link of the connector up from scratch: a dual-mode
 * DisplayPort connector that the card drives as HDMI now (DrivenAsHdmi() for "DP"). Through the
 * HDMI port of the HP ZBook 17 G6 (DP-2, issue #4) native output started "at a lottery" after a
 * change of the refresh rate (2 to 12 tries), and with the GUI at another rate than the video the
 * TV showed pink and purple: the tunnel read as RGB, while the DRM state had the mode of the video
 * and its flips came at that rate. Native output started there in the commit of the change of mode
 * (CModeChangeHold, CDVModeMove), and on a running head; leaving it, nvidia-drm turns the head off
 * and on. Through a USB-C to HDMI adapter of the same laptop the change of rate worked. Why the TV
 * does not take the transport there is not known; on such a connector the mode now goes out alone
 * first, and native output enters with the head turned off and on, as it leaves. An HDMI connector
 * is not one: an RTX 4080 SUPER with an LG C5 takes the mode and the transport in one commit.
 */
inline bool LinkFromScratch(std::string_view type, std::optional<uint64_t> dualModeTmds)
{
  return type == "DP" && DrivenAsHdmi(type, dualModeTmds);
}
} // namespace NVIDIA_DUAL_MODE
