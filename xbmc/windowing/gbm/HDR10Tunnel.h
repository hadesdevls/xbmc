/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string_view>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: when HDR is sent over the tunnel as YCbCr 4:2:2 at 12 bits
 * (DVBRIDGE_HDR10_TUNNEL_LAB,
 *        linux-9973 to 9975), and why not
 *
 * The tunnel carries the picture packed as YCbCr 4:2:2 at 12 bits in RGB 8 bpc pixels, which the
 * display reads as HDR in 4:2:2 (the AVI InfoFrame says so, and the HDR static metadata goes with
 * it). It is for what the ordinary output cannot carry as well: where the link does not fit RGB at
 * 10 bits and the driver sends RGB at 8 bits or YCbCr 4:2:0 at 10 (linux-9939, 9941, 9942). Over
 * HDMI 2.0 that is 3840x2160 at 50 and 60 Hz; where the port or the display stops at a TMDS clock of
 * 300 MHz or so, 3840x2160 at 24 Hz too, as RGB at 10 bits asks for 371 MHz there (Intel HD and UHD
 * 6xx: films went out at 8 bits). Where the driver itself sends 4:2:2 at 10 bits or more (amdgpu on
 * DCN that can, linux-9945), or RGB at 10 or 12, the ordinary output is as good or better and the
 * tunnel is not used.
 *
 * In every mode (Input::everyMode, videoscreen.hadeshdr10tunnelall: an expert setting, off by
 * default), the tunnel also takes the place of RGB at 10 bits or more, in any mode the window has.
 * On these drivers Kodi draws HDR into a buffer of 10 bits, which rounds each pixel after its
 * conversion from YCbCr to RGB, whatever the depth of the link: measured against 10-bit masters,
 * 0.22 to 0.29 delta E ITP on average and never 1, where 4:2:2 at 12 bits carries a 10-bit video
 * exactly. What is drawn over the video then has half the horizontal colour detail of RGB. The
 * driver's own 4:2:2 (made from the same buffer, by a subsampling not measured here), a link not
 * known and no mode at all stay "no".
 *
 * Fail closed: the format of the ordinary output must be known (DVBRIDGE_LINK_FORMAT, asked with a
 * test commit) and worse than the tunnel's; anything not known is "no". Not on an output whose card
 * the last check of the Dolby Vision output found to change the pixels of the tunnel
 * (OutputCheckVerdict.h): an RX 550 (DCE 11.2, issue 20) showed HLG over the tunnel green, and its
 * check said "not-exact", while the ordinary output (YCbCr 4:2:0) showed it right. The rule is this
 * header alone, so that a test runs it on the host.
 *
 * What is NOT here: the engine that makes the picture for the tunnel (it is the one of native Dolby
 * Vision, which takes Dolby Vision streams only: DVBRIDGE::Eligible()). See docs.
 */
namespace HDR10_TUNNEL
{

//! The format of the link, as DVBRIDGE_LINK_FORMAT says it for a request of the ordinary output
enum class Link
{
  UNKNOWN, //!< not asked, or the driver does not say
  RGB8, //!< RGB at 8 bits
  RGB_DEEP, //!< RGB at 10 bits or more
  YCBCR420,
  YCBCR422, //!< at 10 bits or more (the driver's own 4:2:2)
};

struct Input
{
  bool setting = false; //!< the user allows HDR over the tunnel
  //! ... and asks for it in every mode, also where the ordinary output is RGB at 10 bits or more
  //! (videoscreen.hadeshdr10tunnelall)
  bool everyMode = false;
  bool disabled =
      false; //!< a tunnel of this display failed earlier in this session (until it changes)
  //! the frames of the tunnel in this mode did not keep up earlier in this session
  //! (CHdr10TunnelGuard): not
  //! tried again for the mode
  bool tooSlow = false;
  bool formatChosen = false; //!< the user chose a colour format, or RGB at 8 bits for HDR: theirs
  //! the user chose 8 bits as the most for the link (videoscreen.hadesmaxbpc): RGB at 8 bits is
  //! theirs too, but at 3840x2160 50 and 60 Hz, where HDMI 2.0 carries no more of it anyway
  bool eightBitsChosen = false;
  bool kernelBackend = false; //!< the connector has DVBRIDGE_DV_STANDARD_LAB (i915, xe, amdgpu)
  bool hasProperty = false; //!< ... and DVBRIDGE_HDR10_TUNNEL_LAB
  //! the last check of the Dolby Vision output said that this card changes the pixels of the
  //! tunnel on this output, with this kernel and these parameters (OutputCheckVerdict.h)
  bool checkNotExact = false;
  bool hdmiTmds = false; //!< an HDMI connector that the driver drives as TMDS (no FRL)
  bool displayYcbcr422 =
      false; //!< the EDID declares YCbCr 4:2:2 (CDisplayInfo::SupportsYCbCr422())
  bool displayHdr = false; //!< the EDID has an HDR static metadata block
  bool hdrPicture =
      false; //!< what is shown is HDR10, HLG or HDR10+ (not Dolby Vision, which has its own ways)
  //! ... and one that the bridge draws as it is: BT.2020 with the matrix for non-constant
  //! luminance,
  //! progressive and 2D (as for the other pictures that it draws, DVBRIDGE::PlainMappingEligible())
  bool pictureTaken = true;
  bool nativeDolbyVision = false; //!< native Dolby Vision output has the output (the other tunnel)
  int width = 0;
  int height = 0;
  double refresh = 0.0;
  Link ordinary = Link::UNKNOWN;
};

enum class Why
{
  USE,
  SETTING,
  DISABLED, //!< a tunnel failed on this display; not tried again until it changes
  SLOW, //!< its frames did not keep up in this mode; not tried again for it in this session
  CHOICE, //!< the user chose the colour format (or RGB at 8 bits for HDR)
  DRIVER, //!< no kernel backend, or a kernel without the property
  CHECK, //!< the check of the output found that the card changes the pixels of the tunnel here
  LINK, //!< not HDMI over TMDS
  DISPLAY, //!< no 4:2:2 or no HDR in the EDID
  PICTURE, //!< not HDR
  FORMAT, //!< HDR that the bridge does not draw as it is (not BT.2020 NCL, interlaced, 3D)
  DOLBY_VISION, //!< native Dolby Vision has the output
  MODE, //!< no mode known
  ORDINARY, //!< the ordinary output is as good, or not known
};

//! The link of the ordinary output from what DVBRIDGE_LINK_FORMAT says of it
//! (DVBRIDGE::LINK::Format): RGB at
//! 8 bits, RGB at more, YCbCr 4:2:0 and YCbCr 4:2:2 are the ones that the rule knows; 4:4:4, a
//! depth that is
//! not said, anything else: not known (fail closed)
constexpr Link LinkOf(std::string_view format, unsigned bpc)
{
  if (bpc < 8)
    return Link::UNKNOWN;
  if (format == "rgb")
    return bpc == 8 ? Link::RGB8 : Link::RGB_DEEP;
  if (format == "ycbcr420")
    return Link::YCBCR420;
  if (format == "ycbcr422")
    return Link::YCBCR422;
  return Link::UNKNOWN;
}

//! What is shown is HDR10, HLG or HDR10+ (a PQ or an HLG picture), and not Dolby Vision: a Dolby
//! Vision picture
//! goes native or reconstructed as HDR10, its own ways, which this does not take over
constexpr bool IsHdrPicture(bool pq, bool hlg, bool dolbyVision)
{
  return (pq || hlg) && !dolbyVision;
}

//! A picture that the bridge draws as it is (dvbridge_render_plain()): PQ or HLG, BT.2020 primaries
//! with the
//! matrix for non-constant luminance, progressive, 2D
constexpr bool PictureTaken(bool pq, bool hlg, bool bt2020, bool ncl, bool interlaced, bool stereo)
{
  return (pq || hlg) && !(pq && hlg) && bt2020 && ncl && !interlaced && !stereo;
}

//! 3840x2160 at 50 or 60 Hz, fractional rates included: what HDMI 2.0 does not carry as RGB at
//! 10 bits whatever is chosen (CTA VIC 96 and 97)
constexpr bool IsUhd2160p50Or60(int width, int height, double refresh)
{
  return width == 3840 && height == 2160 && refresh >= 49.5 && refresh < 60.5;
}

//! A mode is known: its width, height and refresh rate are not zero (the tunnel is never asked for
//! without one)
constexpr bool IsKnownMode(int width, int height, double refresh)
{
  return width > 0 && height > 0 && refresh > 0.0;
}

constexpr Why Decide(const Input& in)
{
  if (!in.setting)
    return Why::SETTING;
  if (in.disabled)
    return Why::DISABLED;
  if (in.tooSlow)
    return Why::SLOW;
  if (in.formatChosen)
    return Why::CHOICE;
  if (!in.kernelBackend || !in.hasProperty)
    return Why::DRIVER;
  if (in.checkNotExact)
    return Why::CHECK;
  if (!in.hdmiTmds)
    return Why::LINK;
  if (!in.displayYcbcr422 || !in.displayHdr)
    return Why::DISPLAY;
  if (!in.hdrPicture)
    return Why::PICTURE;
  if (!in.pictureTaken)
    return Why::FORMAT;
  if (in.nativeDolbyVision)
    return Why::DOLBY_VISION;
  if (!IsKnownMode(in.width, in.height, in.refresh))
    return Why::MODE;
  if (in.eightBitsChosen && !in.everyMode && in.ordinary == Link::RGB8 &&
      !IsUhd2160p50Or60(in.width, in.height, in.refresh))
    return Why::CHOICE;
  if (in.ordinary != Link::RGB8 && in.ordinary != Link::YCBCR420 &&
      !(in.everyMode && in.ordinary == Link::RGB_DEEP))
    return Why::ORDINARY;
  return Why::USE;
}

//! Whether the output is native Dolby Vision for the player information (what the display is
//! sent, the Dolby Vision page, the badge, the notice of the playback mode): the transport of
//! native output is on (transportOn: its first frame went out) and it is not HDR over the tunnel,
//! which carries an HDR10 or HLG picture as it is, told as such by the static metadata InfoFrame
constexpr bool InfoNativeDolbyVision(bool transportOn, bool tunnel)
{
  return transportOn && !tunnel;
}

//! What the display takes over the tunnel (the AVI InfoFrame says so), for the player information
constexpr unsigned LINK_DEPTH = 12;
constexpr const char* LINK_FORMAT = "ycbcr422";

//! The short form of a verdict, for the log and the player information
constexpr const char* Code(Why why)
{
  switch (why)
  {
    case Why::USE:
      return "use";
    case Why::SETTING:
      return "setting";
    case Why::DISABLED:
      return "disabled";
    case Why::SLOW:
      return "slow";
    case Why::CHOICE:
      return "choice";
    case Why::DRIVER:
      return "driver";
    case Why::CHECK:
      return "check";
    case Why::LINK:
      return "link";
    case Why::DISPLAY:
      return "display";
    case Why::PICTURE:
      return "picture";
    case Why::FORMAT:
      return "format";
    case Why::DOLBY_VISION:
      return "dolbyvision";
    case Why::MODE:
      return "mode";
    case Why::ORDINARY:
      return "ordinary";
  }
  return "";
}

} // namespace HDR10_TUNNEL
} // namespace KODI::WINDOWING::GBM
