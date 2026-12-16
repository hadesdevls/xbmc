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

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: the depth of the link to the display ("max bpc") for what the output carries
 *
 * Where nothing asks for a depth, the drivers send as many bits per component as the display and
 * the mode take. nvidia-drm leaves it to NVKMS, which takes 10 (its max_output_color_depth) and
 * goes over HDMI FRL as soon as TMDS does not carry the mode at that depth, without trying a lower
 * one (GetDfpHdmiProtocol()); i915 takes 12, 10 or 8, the first that TMDS carries
 * (intel_hdmi_compute_bpc()). So the GUI at 2160p60 went out over FRL at 10 bits on an RTX 40, and
 * at 2160p24 to 30 over TMDS at 371.25 MHz (445.5 MHz on Intel, at 12 bits) with scrambling, for a
 * picture of 8 bits per component: Kodi draws the GUI in a buffer of 8 bits, and an SDR video of 8
 * bits too. Windows sends SDR at 8 bits there (2160p60 over TMDS at 594 MHz).
 *
 * SDR goes out at 8 bits where the picture has 8 (LinkContent::SDR) on an HDMI link of nvidia-drm
 * (with NV_OUTPUT_BPC: the Hades patches) or of i915 and xe. An SDR picture of more than 8 bits (a
 * video of 10 bits in a half-float or 10-bit buffer, SDR_DEEP) keeps the drivers' choice, so that
 * no code of it is lost. HDR keeps the drivers' choice, or 8 bits where the user chose that
 * ("HDR output depth", videoscreen.hadeshdrdepth, nvidia-drm only). Native Dolby Vision sets 8
 * bits for its transport itself (COutputHandover) and puts back what it found.
 *
 * Not amdgpu: its display core dithers an 8-bit stream by default (DITHER_OPTION_SPATIAL8) and
 * not a 12-bit one (resource_build_bit_depth_reduction_params()), so the GUI at 2160p24 goes out
 * at 12 bits with its codes as they are, and at 8 bits it would be dithered. Except through a
 * passive DisplayPort dual-mode (DP++) adaptor (PassiveAdaptorSdrAt8()): there amdgpu sends the
 * deepest colour that the display declares and the adaptor's TMDS clock carries
 * (link_validate_mode_timing()), 12 bits at 1080p60 through a 300 MHz adaptor, while Windows and
 * Intel graphics send SDR at 8 bits through the same adaptors; an A10-8730B (issue 26) had no
 * picture at 1080p60 and in frame packing through one, with a display that the same adaptor
 * shows at 8 bits from Intel graphics, and 4K30, which only fits at 8 bits, worked. There SDR of
 * 8 bits goes out at 8 bits, with the dither of amdgpu, which the setting "Maximum bit depth"
 * can still undo.
 *
 * (Hades, 2.0) SDR of more than 8 bits goes out at 8 bits there too, dithered by amdgpu: what
 * failed through the adaptor was deep colour, not the clock (12 bits at 222.75 MHz gave no
 * picture, 8 bits at 297 MHz did), and a 10-bit picture asked for it. A 3D MV-HEVC of 10 bits in
 * frame packing at 1080p23.976 went out so at 12 bits (222.5 MHz) from the same A10-8730B through
 * a passive adaptor to a Philips 3D TV that declares 36-bit deep colour and 225 MHz, and the TV
 * had no signal, while a 3D Blu-ray of 8 bits in the same mode (148.35 MHz) played (forum,
 * 2026-12). The setting "Deep colour through a passive DisplayPort adaptor" sends it at the
 * driver's depth, as before (PassiveAdaptorDeepAt8()). HDR keeps the driver's depth: on DCN,
 * amdgpu sends HDR in YCbCr 4:2:2 at 12 bits where RGB would leave at 8 (linux-9945), which
 * carries no deep colour on the link and needs "max bpc" 10 or more; holding it at 8 would take
 * that away.
 *
 * A change of "max bpc" is a modeset in the kernel (drm_atomic_helper_check_modeset():
 * connectors_changed), and on nvidia-drm a modeset of NVKMS that sets the head again
 * (NvKmsKapiApplyModeSetConfig(): colorBpcChanged). So the depth changes only in a request that
 * sets the head again anyway (setsHead): a change of mode, the first commit on an output, a
 * change of the HDR signalling (on nvidia-drm the HDR InfoFrame and the colorimetry are a modeset
 * where the GPU has no flip-synchronized InfoFrames, which is every GPU with a DisplayPort
 * connector, and Turing to Blackwell in any case: nvkms-evo.c, SetCoreFid; on i915 and amdgpu the
 * HDR signalling on or off is a full modeset), and the end of native Dolby Vision. A lower depth
 * that would come in another request waits for the next such one. A higher one is for a picture
 * that has more bits: it goes with the request that needs it, which becomes a modeset where it was
 * not (an SDR video of 10 bits that starts without a change of mode).
 *
 * Nothing of DRM is here: a test runs it on the host.
 */

//! What the output carries, as far as the depth of its link goes
enum class LinkContent
{
  SDR, //!< no HDR signalling, a picture of 8 bits per component (the GUI's buffer, an 8-bit video)
  SDR_DEEP, //!< no HDR signalling, a picture of more (a video of 10 bits, in a deeper buffer)
  HDR, //!< HDR signalling: HDR10, HLG, HDR10+, Dolby Vision rebuilt as HDR10
  DV, //!< native Dolby Vision: its transport sets 8 bits itself
};

//! The output, as LinkDepthFor() looks at it (read when Kodi takes it)
struct LinkDepthOutput
{
  //! Kodi sets "max bpc" on this output: a connector of nvidia-drm with NV_OUTPUT_BPC, or an HDMI
  //! connector of i915 or xe
  bool managed = false;
  //! ... and SDR of 8 bits goes out at 8 bits there: an HDMI link (an HDMI connector, or a
  //! dual-mode DisplayPort one that nvidia-drm drives as HDMI)
  bool sdrAt8 = false;
  //! the top of the range of "max bpc": the drivers' own choice
  uint64_t maximum = 0;
  //! the kernel gives this connector the top of the range at its start, and nothing in Kodi
  //! lowers it: amdgpu, i915 and xe (drm_connector_attach_max_bpc_property() sets
  //! max_requested_bpc to the maximum). Where another program that had the output before Kodi
  //! (a Wayland compositor: Flatpak applications that Kodi starts after it stopped) left it lower,
  //! the first commit of Kodi on the output puts it back, as it is on a connector that none had.
  bool defaultsToMaximum = false;
  //! ... and SDR of more than 8 bits goes out at 8 bits too, dithered by the driver: a passive
  //! dual-mode adaptor of amdgpu, unless the user asks for deep colour through it
  //! (PassiveAdaptorDeepAt8())
  bool deepAt8 = false;
};

/*!
 * \brief Hades: SDR of 8 bits at 8 bits on an output of amdgpu on a DisplayPort connector (SST),
 *        while a passive dual-mode adaptor is behind it (DVBRIDGE_DUAL_MODE 1, one that says HDMI,
 *        or 2, any other); not without one, nor for a value this Kodi does not know
 */
constexpr bool PassiveAdaptorSdrAt8(bool amdgpuDisplayPort, std::optional<uint64_t> dualMode)
{
  return amdgpuDisplayPort && dualMode.has_value() && (*dualMode == 1 || *dualMode == 2);
}

/*!
 * \brief Hades (2.0): SDR of more than 8 bits at 8 bits through the passive dual-mode adaptor of
 *        PassiveAdaptorSdrAt8() too, unless the setting "Deep colour through a passive
 *        DisplayPort adaptor" is on (then as before: the driver's depth)
 */
constexpr bool PassiveAdaptorDeepAt8(bool passiveSdrAt8, bool deepChosen)
{
  return passiveSdrAt8 && !deepChosen;
}

//! "max bpc" holds the link at 8 bits (below 10: nvidia-drm asks NVKMS for 8 there and for
//! nothing from 10 on, nv_drm_connector_requested_bpc(); Kodi sets only 8 or the maximum)
constexpr bool LinkHeldAt8(uint64_t maxBpc)
{
  return maxBpc < 10;
}

//! What the depth of the link is for this content: 8, or the drivers' choice (the maximum)
//! \param hdrSetting the setting "HDR output depth": 8 holds HDR at 8 bits, anything else does not
constexpr uint64_t LinkDepthWanted(const LinkDepthOutput& out, LinkContent content, int hdrSetting)
{
  switch (content)
  {
    case LinkContent::HDR:
      return hdrSetting == 8 ? 8 : out.maximum;
    case LinkContent::SDR_DEEP:
      return out.deepAt8 ? 8 : out.maximum;
    case LinkContent::SDR:
    case LinkContent::DV:
      break;
  }
  return out.sdrAt8 ? 8 : out.maximum;
}

//! What LinkDepthFor() decided
struct LinkDepthStep
{
  //! the value to add to the request now; nothing: "max bpc" is not touched
  std::optional<uint64_t> maxBpc;
  //! a lower depth is wanted, and waits for a request that sets the head again anyway
  bool waits = false;
  //! a higher depth is wanted: the request is a modeset for it, where it was not one already
  bool raises = false;
  //! the depth is the one that the kernel gives the connector, put back on the first commit of
  //! Kodi on it: another program had left a lower one (defaultsToMaximum)
  bool restores = false;
};

/*!
 * \brief The depth of the link with a request
 * \param content what the output carries after the request
 * \param hdrSetting see LinkDepthWanted()
 * \param current "max bpc" in the request being built, or else on the connector (the value of
 *        the last commit that the driver took)
 * \param setsHead the request sets the head again whatever its depth (see above)
 * \param firstCommit the first commit of Kodi on this output (it sets the head, so setsHead too):
 *        what it finds of "max bpc" is what the program before it left, which is put back to the
 *        kernel's own value where that is the top of the range
 *        (LinkDepthOutput::defaultsToMaximum),
 *        in whatever way the link is held, so that a depth below the one of the driver's choice
 *        (10 where 12 goes) or one of 8 does not stay where Kodi asks for a picture that has more
 */
constexpr LinkDepthStep LinkDepthFor(const LinkDepthOutput& out,
                                     LinkContent content,
                                     int hdrSetting,
                                     uint64_t current,
                                     bool setsHead,
                                     bool firstCommit = false)
{
  if (out.maximum < 8)
    return {};
  if (!out.managed)
  {
    // (Kodi does not manage the depth here: only what another program left is put back)
    if (firstCommit && out.defaultsToMaximum && current < out.maximum)
      return {out.maximum, false, false, true};
    return {};
  }
  const uint64_t wanted = LinkDepthWanted(out, content, hdrSetting);
  if (firstCommit && out.defaultsToMaximum && !LinkHeldAt8(wanted) && current != wanted)
    return {wanted, false, false, true};
  if (LinkHeldAt8(wanted) == LinkHeldAt8(current))
    return {};
  if (LinkHeldAt8(wanted))
  {
    if (!setsHead)
      return {std::nullopt, true, false};
    return {wanted, false, false};
  }
  return {wanted, false, !setsHead};
}

//! What a request of SetHDR() leaves on the output: the GUI once the video goes (no picture: its
//! buffer of 8 bits comes back with it), HDR where the request signals it, otherwise an SDR
//! picture of its own depth (deep: more than 8 bits per component, in the picture or the buffer)
constexpr LinkContent LinkContentOfPicture(bool picture, bool hdrSent, bool deep)
{
  if (!picture)
    return LinkContent::SDR;
  if (hdrSent)
    return LinkContent::HDR;
  return deep ? LinkContent::SDR_DEEP : LinkContent::SDR;
}

//! What the change of mode for a video that opens will carry (VideoPlayer told of it):
//! nativeDV the stream goes out natively; hdr it is HDR and the output sends HDR signalling for
//! it; deep the stream has more than 8 bits per component
constexpr LinkContent LinkContentOfVideo(bool nativeDV, bool hdr, bool deep)
{
  if (nativeDV)
    return LinkContent::DV;
  if (hdr)
    return LinkContent::HDR;
  return deep ? LinkContent::SDR_DEEP : LinkContent::SDR;
}

//! (Hades, 1.3, issue #33) What a change of mode carries where it is not the one that a video that
//! opens asked for: what the picture of the video that plays asked for last (\p picture,
//! CWinSystemGbm::QueuePictureLinkDepth()), which its next picture asks for again; without a video,
//! what the output carries now (\p current). A change of mode during a video (into a 3D layout above
//! all) was set at the depth of the window's buffer, 8 bits, and changed again with the next picture
//! of a video of HDR or of more than 8 bits: two changes of mode where one does.
constexpr LinkContent ModeChangeContent(std::optional<LinkContent> picture, LinkContent current)
{
  return picture.value_or(current);
}

//! A request of SetHDR() sets the head again anyway: it turns the HDR signalling on or off, or a
//! change of mode goes in it (the mode selected is not the one on the output)
constexpr bool HDRRequestSetsHead(bool signalledBefore, bool signalledAfter, bool modePending)
{
  return signalledBefore != signalledAfter || modePending;
}

} // namespace KODI::WINDOWING::GBM
