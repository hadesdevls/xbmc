/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string_view>

namespace KODI::WINDOWING::GBM::DEEP_RGB
{

/*!
 * \brief Hades (2.0): HDR as RGB at 12 bits from buffers of 16 bits per component, on amdgpu
 *        (videoscreen.hadeshdrrgb12, an expert setting, off)
 *
 * Kodi draws HDR into a buffer of 10 bits on amdgpu (the window of EGL: FormatBits()), which
 * rounds each pixel to 10 bits after its conversion from YCbCr to RGB, also where the link carries
 * 12 (3840x2160 at 24, 25 and 30 Hz and 1080p over HDMI TMDS, with a display that declares
 * 36-bit deep colour). Here, instead, Kodi's own buffers of 16-bit unsigned normalized components
 * (DRM_FORMAT_XBGR16161616/ABGR16161616, COwnScanout) take the place of the window's, so that the
 * display pipe gets more than the link carries:
 * - amdgpu offers those formats on its primary planes (amdgpu_dm_plane.c, rgb_formats[]) and DC
 *   reads them as ARGB16161616 UNORM (amdgpu_dm.c, fill_dc_plane_info_and_addr(); the DPP's format
 *   converter, pixel format 26, in dcn10_dpp.c, dcn20_dpp.c, dcn30_dpp.c, dcn401_dpp.c and
 *   dcn42_dpp.c), red and blue put in place by the crossbar of the HUBP (dcn20_hubp.c);
 * - with RGB input the input CSC is bypassed (dpp3_cnv_setup(): INPUT_CSC_SELECT_BYPASS), a CRTC
 *   without a gamma table has its output transfer function bypassed
 *   (amdgpu_dm_set_atomic_regamma(): TF_TYPE_BYPASS), and Kodi sets no table, CTM or plane
 *   colour property for HDR;
 * - at 12 bits and more the output formatter neither truncates nor dithers
 *   (resource_build_bit_depth_reduction_params(): DITHER_OPTION_DISABLE above 10 bits), while at
 *   10 it dithers spatially (DITHER_OPTION_SPATIAL10): so only where the link carries RGB at 12
 *   bits or more, as the kernel says it (DVBRIDGE_LINK_FORMAT, after the HDR signalling is on).
 * What the pipe does between the 16 bits of the buffer and the 12 of the link (truncation or
 * rounding) is not documented. Measured against 10-bit PQ masters, every such rule errs 0.06 to
 * 0.12 delta E ITP on average where the 10-bit buffer errs 0.22 to 0.29 (both below 1, what can
 * be seen); the colour of what is drawn over the video keeps the full detail of RGB.
 *
 * Only on a display core of amdgpu that the Hades kernel has reviewed for the pipe of the tunnel:
 * the connector has DVBRIDGE_HDR10_TUNNEL_LAB (amdgpu_dm_dvbridge_reviewed(): DCN, not 2.0.1 nor
 * 6.0) and the kernel was not told to offer it on DCE (amdgpu.dvbridge_dce). Not on i915 and xe:
 * HDMI at 12 bits is off there from display version 11 on (linux-9800: intel_hdmi.c,
 * intel_hdmi_source_bpc_possible(), for 4K at 23.976 Hz with HBR audio), and before that FP16 is
 * the only deep scanout format (11 significant bits). Not on nvidia-drm: its half-float output
 * already goes out at 12 bits where the link carries them (FloatOutputUsable()).
 *
 * Nothing of DRM or GL is here: a test runs it on the host.
 */

//! What the decision looks at (read on the thread that presents, after the depth question)
struct Facts
{
  bool setting = false; //!< videoscreen.hadeshdrrgb12 is on
  std::string_view driver; //!< "amdgpu", "i915", "nvidia-drm"...
  bool reviewedCore = false; //!< the connector has DVBRIDGE_HDR10_TUNNEL_LAB
  bool dceRequested = false; //!< amdgpu.dvbridge_dce is on (or could not be read as off)
  bool gles = false; //!< the GLES window system (Kodi's own buffers are GLES only)
  bool hdr = false; //!< PQ or HLG signalling on the output
  bool dv = false; //!< native Dolby Vision (its own transport)
  bool tunnel = false; //!< HDR goes over the tunnel (YCbCr 4:2:2 in RGB at 8 bits)
  bool framePacked = false; //!< a frame-packed (3D) mode, which has buffers of its own
  int videoBits = 0; //!< the depth of the video (VideoPicture::colorBits)
  std::string_view linkFormat; //!< DVBRIDGE_LINK_FORMAT: "rgb", "ycbcr422"... (empty: not said)
  unsigned int linkBpc = 0; //!< ... and its bits per component (0: not said)
};

//! The answer, and why not
enum class Why
{
  USE, //!< buffers of 16 bits for this output
  SETTING, //!< the setting is off
  DRIVER, //!< not amdgpu
  CORE, //!< a display core that the kernel has not reviewed for it, or DCE on request
  GL, //!< not GLES
  NOT_HDR, //!< no HDR signalling
  DOLBY_VISION, //!< native Dolby Vision
  TUNNEL, //!< HDR over the tunnel
  FRAME_PACKED, //!< a frame-packed mode
  VIDEO, //!< a video of 8 bits (nothing more to keep)
  LINK_UNKNOWN, //!< the kernel did not say what the link carries
  LINK_NOT_RGB, //!< the link carries YCbCr
  LINK_SHALLOW, //!< the link carries fewer than 12 bits (dithered at 10 on amdgpu)
};

//! Checked in this order: the first that fails is the reason
constexpr Why Decide(const Facts& f)
{
  if (!f.setting)
    return Why::SETTING;
  if (f.driver != "amdgpu")
    return Why::DRIVER;
  if (!f.reviewedCore || f.dceRequested)
    return Why::CORE;
  if (!f.gles)
    return Why::GL;
  if (!f.hdr)
    return Why::NOT_HDR;
  if (f.dv)
    return Why::DOLBY_VISION;
  if (f.tunnel)
    return Why::TUNNEL;
  if (f.framePacked)
    return Why::FRAME_PACKED;
  if (f.videoBits <= 8)
    return Why::VIDEO;
  if (f.linkFormat.empty() || f.linkBpc == 0)
    return Why::LINK_UNKNOWN;
  if (f.linkFormat != "rgb")
    return Why::LINK_NOT_RGB;
  if (f.linkBpc < 12)
    return Why::LINK_SHALLOW;
  return Why::USE;
}

constexpr bool Use(const Facts& f)
{
  return Decide(f) == Why::USE;
}

//! For the log line that says why not, where the setting is on
constexpr const char* WhyText(Why why)
{
  switch (why)
  {
    case Why::USE:
      return "it is used";
    case Why::SETTING:
      return "the setting is off";
    case Why::DRIVER:
      return "the graphics driver is not amdgpu";
    case Why::CORE:
      return "the display core is not one that the kernel reviewed for it (DCN with the tunnel; "
             "not DCE, also with amdgpu.dvbridge_dce)";
    case Why::GL:
      return "Kodi runs with desktop OpenGL";
    case Why::NOT_HDR:
      return "the output has no HDR signalling";
    case Why::DOLBY_VISION:
      return "native Dolby Vision has its own transport";
    case Why::TUNNEL:
      return "HDR goes over the tunnel";
    case Why::FRAME_PACKED:
      return "the mode is frame-packed 3D";
    case Why::VIDEO:
      return "the video has 8 bits";
    case Why::LINK_UNKNOWN:
      return "the kernel did not say what the link carries";
    case Why::LINK_NOT_RGB:
      return "the link carries YCbCr, not RGB";
    case Why::LINK_SHALLOW:
      return "the link carries fewer than 12 bits per component (amdgpu dithers at 10)";
  }
  return "";
}

} // namespace KODI::WINDOWING::GBM::DEEP_RGB
