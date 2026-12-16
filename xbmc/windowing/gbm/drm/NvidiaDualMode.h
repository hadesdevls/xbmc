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
#include <string>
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

/*
 * Hades: the passive DisplayPort dual-mode adaptor (DP++) behind such a connector, as NVKMS has it
 * from the resource manager of the driver (nvidia-open-kernel-modules-9073, nvidia-legacy-open-9077):
 * NV_DUAL_MODE_ADAPTOR, read-only, which the kernel sets on detection where it sets
 * NV_DUAL_MODE_TMDS. While the display is driven through the TMDS output: 0 no adaptor reported (the
 * port has no means to see one, or saw none: the HDMI port of a laptop wired to such an output
 * through a level shifter, as on the HP ZBook 17 G6, which the card drives as a native one), 1 or 2
 * an adaptor of type 1 or 2 that identifies itself as an HDMI one, 3 one that does not (a DVI one,
 * or one that does not answer at the I2C address of the dual-mode adaptors: NVIDIA's interface says
 * that no HDMI should go through it), 255 where NVKMS did not say. 0 while the display is driven
 * through the DisplayPort output, or there is none.
 */
constexpr const char* ADAPTOR_PROPERTY = "NV_DUAL_MODE_ADAPTOR";

enum class Adaptor : uint64_t
{
  NONE = 0,
  HDMI_TYPE1 = 1,
  HDMI_TYPE2 = 2,
  OTHER = 3,
};

/*!
 * Hades: whether native Dolby Vision is kept off a connector for the adaptor behind it: a
 * DisplayPort connector that the card drives as HDMI (DrivenAsHdmi()) through an adaptor that does
 * not identify itself as an HDMI one (3), or of a value that this Kodi does not know (fail closed;
 * 255: NVKMS did not say). NVKMS refuses the Dolby vendor InfoFrame there too. No adaptor reported,
 * or an HDMI one, is as before (its clock is kept by the modes that the driver lists), and so is a
 * driver without the property (adaptor nothing), an HDMI connector, and a DisplayPort connector
 * driven through its DisplayPort output.
 */
inline bool AdaptorRefusesDV(std::string_view type,
                             std::optional<uint64_t> dualModeTmds,
                             std::optional<uint64_t> adaptor)
{
  if (type != "DP" || !DrivenAsHdmi(type, dualModeTmds) || !adaptor.has_value())
    return false;
  return *adaptor != static_cast<uint64_t>(Adaptor::NONE) &&
         *adaptor != static_cast<uint64_t>(Adaptor::HDMI_TYPE1) &&
         *adaptor != static_cast<uint64_t>(Adaptor::HDMI_TYPE2);
}

//! Hades: the reason of kodi.log where AdaptorRefusesDV() keeps native output off
inline std::string AdaptorReason(uint64_t adaptor)
{
  const std::string value = std::to_string(adaptor);
  if (adaptor == static_cast<uint64_t>(Adaptor::OTHER))
    return "the display is on a DisplayPort port of the NVIDIA graphics behind a passive "
           "dual-mode adaptor (DP++) that does not identify itself as an HDMI one (a DVI one, or "
           "one that does not answer as such; NV_DUAL_MODE_ADAPTOR is " +
           value +
           "): the driver sends no Dolby Vision through it; an HDMI port, or a passive adaptor "
           "that identifies itself as an HDMI one, carries it";
  return "the display is on a DisplayPort port of the NVIDIA graphics, and the driver does not say "
         "what is behind it (NV_DUAL_MODE_ADAPTOR is " +
         value + "): native output is not tried there";
}

//! Hades: what kodi.log says of the adaptor in the status of native output on such a connector
inline std::string_view AdaptorWay(std::optional<uint64_t> adaptor)
{
  if (!adaptor.has_value())
    return {};
  switch (*adaptor)
  {
    case static_cast<uint64_t>(Adaptor::NONE):
      return ", with no passive dual-mode adaptor reported by the driver, as on an HDMI port of "
             "the board (NV_DUAL_MODE_ADAPTOR is 0)";
    case static_cast<uint64_t>(Adaptor::HDMI_TYPE1):
      return ", through a passive dual-mode adaptor of type 1 that identifies itself as an HDMI "
             "one (NV_DUAL_MODE_ADAPTOR is 1)";
    case static_cast<uint64_t>(Adaptor::HDMI_TYPE2):
      return ", through a passive dual-mode adaptor of type 2 that identifies itself as an HDMI "
             "one (NV_DUAL_MODE_ADAPTOR is 2)";
    default:
      return {};
  }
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

/*!
 * Hades: whether native Dolby Vision enters now on a connector whose link it brings up from
 * scratch (LinkFromScratch()): only in the mode on the output, never with a change of it.
 * modeOnCrtc: what the kernel has now (the CRTC active and its MODE_ID the selected mode, by
 * timing: CDRMAtomic::SelectedModeOnCrtc()), nullopt where it could not be read; modeCommitted:
 * what Kodi's commits put there (CDRMAtomic::SelectedModeOnOutput(), CCommittedMode), whatever is
 * pending since. The kernel's word goes first.
 *
 * 1.0 RC4 asked instead whether the selected mode was committed and no modeset was pending
 * (CDRMAtomic::IsSelectedModeCommitted()). A modeset is asked for also by what changes no mode:
 * the renderer of the video sets the colorimetry of its picture (CWinSystemGbm::SetColorimetry():
 * the Colorspace property, SetActive(true)) after the change of mode has gone out alone and before
 * the first frame of native output. While native output waits, nothing else commits: the modeset
 * stayed pending, the entry waited for good, and native output ended after two seconds of frames,
 * with every video (issue #4, HP ZBook 17 G6, 1.0 RC4: "native Dolby Vision waits: the mode
 * 3840x2160 (296700 kHz) that it would go out in is not the one on the output yet", and the
 * kernel's log has that mode set 0.8 s before). What is pending goes out with the entry, which is
 * a modeset in the mode on the output. A change of mode that is pending, or that the driver refused
 * (the kernel has the mode before it), keeps it waiting, as before.
 */
inline bool EntersInMode(std::optional<bool> modeOnCrtc, bool modeCommitted)
{
  return modeOnCrtc.value_or(modeCommitted);
}

/*!
 * Hades: whether a change of mode on this connector goes out with the head turned off and on, so
 * that NVKMS brings the head and the link up from scratch in the new mode, as native Dolby Vision
 * enters and leaves there: a DisplayPort connector that the card drives as HDMI
 * (LinkFromScratch()), the output meant to be on, another mode, and video/dualmoderestart on (the
 * default). Through the HDMI port of the HP ZBook 17 G6 (issue #4) a change of the refresh rate
 * made on a running head did not reach the TV, which went on showing the rate before (a 23.976 Hz
 * video at 60 Hz) while the DRM state had the new mode; through a USB-C to HDMI adapter of the same
 * laptop it did; and with 1.0 RC4, whose exit from native output turned the head off and on in the
 * mode of the video, the rate was taken at least sometimes. An HDMI connector is not one.
 */
inline bool ModeChangeRestarts(std::string_view type, std::optional<uint64_t> dualModeTmds,
                               bool setting, bool active, bool otherTiming)
{
  return setting && active && otherTiming && LinkFromScratch(type, dualModeTmds);
}

/*!
 * Hades: whether the restoration of the ordinary output after native Dolby Vision turns the head
 * off and on (CWinSystemGbm::FlipDVBridgePage(); nvidia, the backend that was captured; active, the
 * output meant to be on). On its own, in the mode on the output, it does. With the mode that Kodi
 * sets next (withMode) only where every change of mode does (fromScratch: the link started from
 * scratch for native output, and a change of mode restarts it, CWinSystemGbm::ModeFromScratch());
 * elsewhere that restoration goes out in place, in one commit with the mode: that mode is another
 * one, so the head is set from scratch anyway.
 */
inline bool RestoreRestarts(bool withMode, bool fromScratch, bool active, bool nvidia)
{
  return nvidia && active && (!withMode || fromScratch);
}
} // namespace NVIDIA_DUAL_MODE
