/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string_view>

namespace KODI::WINDOWING::GBM::LINK_DITHER
{

/*!
 * \brief Hades (2.0): HDR that leaves an Intel display pipe at 8 bits, dithered by Kodi into
 *        those 8 bits
 *
 * Kodi draws HDR into a window of 10 bits. Where the link carries it at 8 bits (DisplayPort at a
 * link rate and lane count that 10 bits do not fit, a converter that takes no more, HDMI where
 * 8-bit RGB is chosen for HDR), i915 and xe drop the 2 lower bits of each component: their pipe
 * dithers at 6 bits per component only (intel_display.c, intel_modeset_pipe_config(): "Dithering
 * seems to not pass-through bits correctly when it should"). A slow gradient then goes out in
 * bands of a whole 8-bit code, each pixel up to 3/4 of a code below the window. amdgpu dithers an
 * 8-bit stream itself (DITHER_OPTION_SPATIAL8, LinkDepth.h).
 *
 * Here Kodi's own dither (dither.h, gles_dither_body.frag) writes the codes of the link into the
 * window, in the scale of the pipe: floor(rgb * 1023/4 + dither) / (1023/4) puts exactly 4c in
 * the window for the code c, which the pipe sends as c whether it truncates the 2 bits it drops
 * or rounds them (Kodi's usual quantiser of 255 would put 4c + 2 and 4c + 3 there from c = 128
 * on, sent as c + 1 by a pipe that rounds). Measured on the host against the 10-bit picture, the
 * error low-passed over 4 pixels after a global gain and offset (what is left is what can be seen
 * as bands): PQ gradients 0.16 to 0.27 of an 8-bit code truncated, 0.004 to 0.007 dithered; frames
 * of film, animation and text 0.03 to 0.25 truncated, 0.006 to 0.023 dithered. The pattern of the
 * pipe's own dither (PIPE_MISC_DITHER_TYPE_SP) is not documented: modelled, it measured no closer.
 *
 * Never where the output carries what was drawn bit for bit, nor where the link is not as said:
 * native Dolby Vision (Standard or Low-Latency: its transport holds the output, or its signalling
 * is on), HDR over the tunnel, a frame-packed mode (buffers of its own), YCbCr on the link (the
 * pipe converts after the window: the codes Kodi dithers would not be those of the link), a link
 * of other than 8 bits or one that the kernel did not describe, a window of other than 10 bits,
 * an output that Kodi maps to SDR, nor where the user chose a depth for Kodi's own dither
 * (videoscreen.dither with a depth other than automatic).
 *
 * Nothing of DRM or GL is here: a test runs it on the host.
 */

//! What the window system looks at, with each frame on the thread that presents
struct Facts
{
  std::string_view driver; //!< "i915", "xe", "amdgpu", "nvidia-drm"...
  bool hdr = false; //!< PQ or HLG signalling on the ordinary output
  bool dv = false; //!< native Dolby Vision (Standard or Low-Latency): its transport or signalling
  bool tunnel = false; //!< HDR goes over the tunnel (YCbCr 4:2:2 in RGB at 8 bits, bit for bit)
  bool framePacked = false; //!< a frame-packed (3D) mode, which has buffers of its own
  std::string_view linkFormat; //!< DVBRIDGE_LINK_FORMAT: "rgb", "ycbcr422"... (empty: not said)
  unsigned int linkBpc = 0; //!< ... and its bits per component (0: not said)
};

//! The answer, and why not
enum class Why
{
  USE, //!< Kodi dithers HDR into the 8 bits of the link
  DOLBY_VISION, //!< native Dolby Vision
  TUNNEL, //!< HDR over the tunnel
  NOT_HDR, //!< no HDR signalling
  DRIVER, //!< neither i915 nor xe
  FRAME_PACKED, //!< a frame-packed mode
  LINK_UNKNOWN, //!< the kernel did not say what the link carries
  LINK_NOT_RGB, //!< the link carries YCbCr
  LINK_NOT_8, //!< the link carries other than 8 bits per component
};

//! Checked in this order (the outputs carried bit for bit first): the first that fails is why not
constexpr Why Decide(const Facts& f)
{
  if (f.dv)
    return Why::DOLBY_VISION;
  if (f.tunnel)
    return Why::TUNNEL;
  if (!f.hdr)
    return Why::NOT_HDR;
  if (f.driver != "i915" && f.driver != "xe")
    return Why::DRIVER;
  if (f.framePacked)
    return Why::FRAME_PACKED;
  if (f.linkFormat.empty() || f.linkBpc == 0)
    return Why::LINK_UNKNOWN;
  if (f.linkFormat != "rgb")
    return Why::LINK_NOT_RGB;
  if (f.linkBpc != 8)
    return Why::LINK_NOT_8;
  return Why::USE;
}

//! For the log line where it starts, or stops
constexpr const char* WhyText(Why why)
{
  switch (why)
  {
    case Why::USE:
      return "HDR leaves this Intel pipe as RGB at 8 bits: Kodi dithers it into them";
    case Why::DOLBY_VISION:
      return "native Dolby Vision goes out as it is drawn";
    case Why::TUNNEL:
      return "HDR over the tunnel goes out as it is drawn";
    case Why::NOT_HDR:
      return "the output has no HDR signalling";
    case Why::DRIVER:
      return "the graphics driver is neither i915 nor xe";
    case Why::FRAME_PACKED:
      return "the mode is frame-packed 3D";
    case Why::LINK_UNKNOWN:
      return "the kernel did not say what the link carries";
    case Why::LINK_NOT_RGB:
      return "the link carries YCbCr, not RGB";
    case Why::LINK_NOT_8:
      return "the link carries other than 8 bits per component";
  }
  return "";
}

//! The depth of the window in which it holds (GL_RED_BITS): Kodi's window for HDR
constexpr int WINDOW_BITS = 10;

/*!
 * \brief The renderer's part, with each picture: the window system says so (Decide()), the
 *        picture goes out as HDR (passed through, not mapped to SDR by Kodi), into a window of
 *        10 bits, and Kodi's own dither is off or at its automatic depth
 */
constexpr bool Renderer(bool windowSays,
                        bool passthroughHdr,
                        int windowBits,
                        bool userDither,
                        unsigned int userDepth)
{
  return windowSays && passthroughHdr && windowBits == WINDOW_BITS &&
         (!userDither || userDepth == 0);
}

//! The quantiser of the dither: the codes of 8 bits in the scale of a pipe that drops the 2 lower
//! bits of the window (1023 / 4)
constexpr float Quant()
{
  return static_cast<float>((1 << WINDOW_BITS) - 1) / static_cast<float>(1 << (WINDOW_BITS - 8));
}

} // namespace KODI::WINDOWING::GBM::LINK_DITHER
