/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/StereoOutputChoice.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace STEREO
{

/*!
 * \brief Stereoscopic 3D over HDMI: what is decided
 *
 * A 3D display takes the two eyes of a picture in one of the layouts of HDMI 1.4: frame
 * packing (both eyes whole, one above the other with a gap between them, in a frame of twice
 * the lines), top-and-bottom and side-by-side (half) (each eye squeezed into half of an
 * ordinary frame). It knows which one it is given from the HDMI vendor InfoFrame, and then
 * shows it as 3D by itself; without it, it shows the two halves as they come.
 *
 * The drivers tell the display through the mode: a DRM mode carries the layout in its flags,
 * the display's EDID says which modes exist with which layout, and the driver sends the
 * InfoFrame of the mode it is given. Kodi draws the eyes where the layout has them. Where a
 * driver has no such modes and takes the bytes of the vendor InfoFrame from its user
 * (nvidia-drm), the two half layouts, which change nothing in the frame, are told that way.
 *
 * Only what is decided is here, with nothing of DRM or of Kodi in it, so that it can be tested
 * by itself: what the flags of a mode say, the size of a frame-packed frame, which modes the
 * display offers for a picture, which of them is used, what the EDID says of 3D and the bytes
 * of the InfoFrame.
 */

//! The flags of a DRM mode that matter here, with their values in drm_mode.h
inline constexpr uint32_t FLAG_INTERLACE = 1u << 4;
inline constexpr uint32_t FLAG_DBLSCAN = 1u << 5;
//! The 3D layout is a number in five bits of the flags, not a bit for each layout:
//! top-and-bottom is 7 and frame packing is 1, so the bit of the one is also set in the other.
inline constexpr uint32_t FLAG_3D_MASK = 0x1fu << 14;
inline constexpr uint32_t FLAG_3D_FRAME_PACKING = 1u << 14;
inline constexpr uint32_t FLAG_3D_TOP_AND_BOTTOM = 7u << 14;
inline constexpr uint32_t FLAG_3D_SIDE_BY_SIDE_HALF = 8u << 14;

enum class Layout
{
  NONE, //!< an ordinary mode
  FRAME_PACKING,
  TOP_AND_BOTTOM,
  SIDE_BY_SIDE_HALF,
  OTHER, //!< a layout that is not drawn here (field or line alternative, full side-by-side...)
};

constexpr Layout LayoutOf(uint32_t flags)
{
  switch (flags & FLAG_3D_MASK)
  {
    case 0:
      return Layout::NONE;
    case FLAG_3D_FRAME_PACKING:
      return Layout::FRAME_PACKING;
    case FLAG_3D_TOP_AND_BOTTOM:
      return Layout::TOP_AND_BOTTOM;
    case FLAG_3D_SIDE_BY_SIDE_HALF:
      return Layout::SIDE_BY_SIDE_HALF;
    default:
      return Layout::OTHER;
  }
}

constexpr const char* LayoutName(Layout layout)
{
  switch (layout)
  {
    case Layout::FRAME_PACKING:
      return "frame packing";
    case Layout::TOP_AND_BOTTOM:
      return "top-and-bottom";
    case Layout::SIDE_BY_SIDE_HALF:
      return "side-by-side (half)";
    case Layout::OTHER:
      return "another 3D layout";
    default:
      return "none";
  }
}

/*!
 * \brief A DRM mode (drmModeModeInfo), in its units
 */
struct Mode
{
  uint32_t clock{0}; //!< kHz
  uint16_t hdisplay{0};
  uint16_t hsyncStart{0};
  uint16_t hsyncEnd{0};
  uint16_t htotal{0};
  uint16_t hskew{0};
  uint16_t vdisplay{0};
  uint16_t vsyncStart{0};
  uint16_t vsyncEnd{0};
  uint16_t vtotal{0};
  uint16_t vscan{0};
  uint32_t flags{0};

  bool operator==(const Mode&) const = default;
};

/*!
 * \brief The lines that are scanned out with a mode
 *
 * A 3D mode has the timing of the 2D mode it comes from. For frame packing the driver doubles
 * it when the mode is set (the kernel: drm_mode_set_crtcinfo() with CRTC_STEREO_DOUBLE): the
 * first eye, as many lines as the 2D mode has of vertical blanking, the second eye. 1080p24
 * becomes 1920x2205 with a gap of 45 lines, 720p50 and 720p60 become 1280x1470 with one of
 * 30. That is the framebuffer the driver wants. The other layouts keep the lines of the mode.
 */
constexpr int ScanoutHeight(const Mode& mode)
{
  return LayoutOf(mode.flags) == Layout::FRAME_PACKING ? mode.vdisplay + mode.vtotal
                                                       : mode.vdisplay;
}

//! \brief The lines between the two eyes of a frame-packed frame; none in any other mode
constexpr int ActiveSpace(const Mode& mode)
{
  return LayoutOf(mode.flags) == Layout::FRAME_PACKING && mode.vtotal > mode.vdisplay
             ? mode.vtotal - mode.vdisplay
             : 0;
}

//! \brief Frames (fields of an interlaced mode) in a second, as Kodi works it out for a mode
inline double RefreshRate(const Mode& mode)
{
  if (mode.htotal == 0 || mode.vtotal == 0)
    return 0.0;

  double denominator = static_cast<double>(mode.vtotal) * mode.htotal;
  if (mode.flags & FLAG_INTERLACE)
    denominator /= 2;
  if (mode.flags & FLAG_DBLSCAN)
    denominator *= 2;
  if (mode.vscan > 1)
    denominator *= mode.vscan;
  return mode.clock * 1000.0 / denominator;
}

//! \brief Whether two modes are the same but for their 3D layout
constexpr bool SameTiming(const Mode& a, const Mode& b)
{
  return a.clock == b.clock && a.hdisplay == b.hdisplay && a.hsyncStart == b.hsyncStart &&
         a.hsyncEnd == b.hsyncEnd && a.htotal == b.htotal && a.hskew == b.hskew &&
         a.vdisplay == b.vdisplay && a.vsyncStart == b.vsyncStart && a.vsyncEnd == b.vsyncEnd &&
         a.vtotal == b.vtotal && a.vscan == b.vscan &&
         (a.flags & ~FLAG_3D_MASK) == (b.flags & ~FLAG_3D_MASK);
}

/*!
 * \brief Whether the mode that an output is in is a mode that was set
 * \param set the mode that was set
 * \param output the mode that the kernel says the output is in
 *
 * By what the kernel gives back of a mode as it was given, and tells the modes of a display
 * apart: the clock, the size and the totals, and what the flags say of interlacing, of double
 * scan and of the 3D layout. (The flags of the picture's aspect ratio are told to a program
 * only if it asked for them.)
 */
constexpr bool IsOutputMode(const Mode& set, const Mode& output)
{
  constexpr uint32_t FLAGS = FLAG_INTERLACE | FLAG_DBLSCAN | FLAG_3D_MASK;
  return set.clock == output.clock && set.hdisplay == output.hdisplay &&
         set.htotal == output.htotal && set.vdisplay == output.vdisplay &&
         set.vtotal == output.vtotal && (set.flags & FLAGS) == (output.flags & FLAGS);
}

/*!
 * \brief What the display offers for one of its 2D modes
 */
struct Offer
{
  int base{-1}; //!< the index of the 2D mode
  int width{0};
  int height{0};
  double refresh{0.0};
  bool interlaced{false};
  //! The index of the mode that sends that timing in each layout, or -1 when there is none.
  //! Never a frame-packed mode of interlaced or double-scanned timing: its frame is not one
  //! picture above another, and it is not drawn here.
  int framePacking{-1};
  int topAndBottom{-1};
  int sideBySide{-1};
  //! Where the driver has no mode for a half layout: whether the display says that it takes
  //! it with this timing, and the driver can be given the InfoFrame that tells it. Set by
  //! whoever knows the driver and the EDID (see Parse() and Supports()).
  bool infoFrameTopAndBottom{false};
  bool infoFrameSideBySide{false};
  //! Where the user has a whitelist of modes: this 2D mode is one of it. Set by whoever
  //! knows the whitelist (see Allowed::otherSize).
  bool whitelisted{false};
};

/*!
 * \brief The 2D modes of a display, each with the modes that send it in a 3D layout
 * \param modes the modes of the connector, in its order: the indices are into it
 */
inline std::vector<Offer> Offers(std::span<const Mode> modes)
{
  std::vector<Offer> offers;
  for (std::size_t i = 0; i < modes.size(); ++i)
  {
    const Mode& mode = modes[i];
    if (LayoutOf(mode.flags) != Layout::NONE)
      continue;

    Offer offer;
    offer.base = static_cast<int>(i);
    offer.width = mode.hdisplay;
    offer.height = mode.vdisplay;
    offer.refresh = RefreshRate(mode);
    offer.interlaced = (mode.flags & FLAG_INTERLACE) != 0;

    for (std::size_t j = 0; j < modes.size(); ++j)
    {
      if (!SameTiming(mode, modes[j]))
        continue;

      const int index = static_cast<int>(j);
      switch (LayoutOf(modes[j].flags))
      {
        case Layout::FRAME_PACKING:
          if (offer.framePacking < 0 && !(mode.flags & (FLAG_INTERLACE | FLAG_DBLSCAN)))
            offer.framePacking = index;
          break;
        case Layout::TOP_AND_BOTTOM:
          if (offer.topAndBottom < 0)
            offer.topAndBottom = index;
          break;
        case Layout::SIDE_BY_SIDE_HALF:
          if (offer.sideBySide < 0)
            offer.sideBySide = index;
          break;
        default:
          break;
      }
    }
    offers.push_back(offer);
  }
  return offers;
}

/*!
 * \brief How Kodi draws the two eyes: one above the other, or one beside the other
 *
 * Its split stereoscopic modes of the GUI. A frame-packed frame is drawn as the first, with the
 * gap between the eyes.
 */
enum class Arrangement
{
  TOP_AND_BOTTOM,
  SIDE_BY_SIDE,
};

/*!
 * \brief What may be used
 */
struct Allowed
{
  bool framePacking{true};
  bool halfModes{true}; //!< the modes of top-and-bottom and of side-by-side (half)
  bool infoFrame{true}; //!< those layouts told by the InfoFrame alone
  //! A mode of another size than the one Kodi chose, at the same refresh rate, whichever it
  //! is: where the user has no whitelist of modes. (The 3D mode of a mode of the whitelist is
  //! that mode, sent another way; a mode of another size is another mode.) With a whitelist,
  //! only the timing of a 2D mode that the whitelist has (Offer::whitelisted): a film of two
  //! whole pictures side by side is as wide as a 2160p mode, which Kodi then chooses, and
  //! frame packing is of 1080p.
  bool otherSize{true};
  //! The rate of the pictures that are shown, in pictures a second, where it is known (a video
  //! plays); 0 where it is not. See Choose(), for a 3D mode at twice the refresh rate.
  double pictureRate{0.0};
  //! A 3D mode at twice the refresh rate that Kodi chose may be taken (Choose()): as Kodi's own
  //! choice of a mode for a video takes one, always without a whitelist of modes, and with one
  //! where it allows double refresh rates. With a whitelist, only the timing of a 2D mode that
  //! the whitelist has (Offer::whitelisted).
  bool doubleRate{true};
  //! Hades: a half layout at a timing of fewer lines than Kodi's mode (1080p from a 2160p mode) may
  //! be taken where the display takes none at the size of Kodi's mode, so that the display is told
  //! and switches to 3D by itself ("Switch the display to 3D (HDMI)": Automatic, the default; most
  //! 3D TVs declare 3D only up to 1080p). Each eye then has half the lines and half the width or
  //! height of the 1080p frame. Off ("Automatic, keep 2160p"): the half layout keeps the lines of
  //! Kodi's mode, each eye 1920x2160 or 3840x1080 of a 2160p one, untold where the display has no
  //! 3D at that size, and the display is switched to 3D by hand. Never fewer lines than a 3D film
  //! has (1080), unless Kodi's mode has fewer itself.
  bool fewerLines{true};
};

//! Hades: the values of "Switch the display to 3D (HDMI)" (videoscreen.hades3doutput)
inline constexpr int OUTPUT_OFF = 0;
inline constexpr int OUTPUT_AUTOMATIC = 1;
inline constexpr int OUTPUT_AUTOMATIC_KEEP_LINES = 2;

/*!
 * \brief The output for what Kodi draws
 */
struct Choice
{
  Layout layout{Layout::NONE}; //!< none: the 2D mode, as without any of this
  int base{-1}; //!< the 2D mode whose size is drawn
  //! the mode to set: the 3D one or, where the display is told by the InfoFrame, the 2D one
  int mode{-1};
  bool infoFrame{false};

  bool operator==(const Choice&) const = default;
};

namespace DETAIL
{
/*!
 * \brief The choice among the timings of one refresh rate (see Choose())
 * \param own the 2D mode that Kodi chose
 * \param rate the refresh rate of own, or twice it
 */
inline Choice ChooseAtRate(std::span<const Offer> offers,
                           const Offer& own,
                           double rate,
                           Arrangement arrangement,
                           const Allowed& allowed)
{
  const auto sameRate = [&own, rate](const Offer& offer)
  { return offer.interlaced == own.interlaced && std::fabs(offer.refresh - rate) < 0.01; };
  const auto area = [](const Offer& offer) { return offer.width * offer.height; };
  const auto enoughLines = [&own](const Offer& offer)
  {
    constexpr int FILM_LINES = 1080;
    return offer.height >= (own.height < FILM_LINES ? own.height : FILM_LINES);
  };
  // (a timing of another size than the one Kodi chose)
  const auto otherSize = [&allowed](const Offer& offer)
  { return allowed.otherSize || offer.whitelisted; };

  // The timing of the size of Kodi's mode at that rate: Kodi's mode itself or, at twice its
  // rate, the 2D mode of that size there, which is another mode (of the whitelist, where there
  // is one)
  const Offer* first = &own;
  if (!sameRate(own))
  {
    first = nullptr;
    for (const Offer& offer : offers)
    {
      if (sameRate(offer) && offer.width == own.width && offer.height == own.height &&
          otherSize(offer))
      {
        first = &offer;
        break;
      }
    }
  }

  if (arrangement == Arrangement::TOP_AND_BOTTOM && allowed.framePacking && !own.interlaced)
  {
    if (first && first->framePacking >= 0)
      return {Layout::FRAME_PACKING, first->base, first->framePacking, false};

    const Offer* best = nullptr;
    for (const Offer& offer : offers)
    {
      if (otherSize(offer) && offer.framePacking >= 0 && sameRate(offer) && enoughLines(offer) &&
          (!best || area(offer) > area(*best)))
        best = &offer;
    }
    if (best)
      return {Layout::FRAME_PACKING, best->base, best->framePacking, false};
  }

  const Layout layout = arrangement == Arrangement::TOP_AND_BOTTOM ? Layout::TOP_AND_BOTTOM
                                                                  : Layout::SIDE_BY_SIDE_HALF;
  const auto half = [&](const Offer& offer) -> Choice
  {
    const int mode =
        arrangement == Arrangement::TOP_AND_BOTTOM ? offer.topAndBottom : offer.sideBySide;
    if (allowed.halfModes && mode >= 0)
      return {layout, offer.base, mode, false};

    const bool told = arrangement == Arrangement::TOP_AND_BOTTOM ? offer.infoFrameTopAndBottom
                                                                 : offer.infoFrameSideBySide;
    if (allowed.infoFrame && told)
      return {layout, offer.base, offer.base, true};
    return {};
  };

  if (first)
  {
    if (const Choice choice = half(*first); choice.layout != Layout::NONE)
      return choice;
  }

  const Offer* best = nullptr;
  for (const Offer& offer : offers)
  {
    if (otherSize(offer) && sameRate(offer) && area(offer) <= area(own) &&
        (allowed.fewerLines || offer.height >= own.height) && enoughLines(offer) &&
        half(offer).layout != Layout::NONE && (!best || area(offer) > area(*best)))
      best = &offer;
  }
  if (best)
    return half(*best);

  return {};
}
} // namespace DETAIL

/*!
 * \brief Chooses the output for what Kodi draws
 * \param offers what the display offers (Offers())
 * \param base the index of the 2D mode that Kodi chose, by its own rules, for what it shows
 * \param arrangement how Kodi draws the two eyes
 *
 * The refresh rate is the one of the mode that Kodi chose, always: nothing here changes the
 * cadence.
 *
 * - Frame packing, when the eyes are drawn one above the other: each eye keeps all of its
 *   lines. With the timing that Kodi chose or, where another size may be taken, with the
 *   largest timing of that refresh rate that the display takes frame packed (HDMI has it for
 *   1080p at 24 Hz and for 720p at 50 and 60 Hz: a 3D display that shows a 2160p desktop takes
 *   3D films at 1080p).
 * - Else the half layout that is drawn, with the timing that Kodi chose or, where another size
 *   may be taken, with the largest timing of that refresh rate, not larger than the one Kodi
 *   chose, that the display takes in that layout. By a mode where the driver has one, else by
 *   the InfoFrame. (Hades: where the display takes that layout only at fewer lines, 1080p from a
 *   2160p mode, as most 3D TVs declare it, that timing is taken by default so that the display is
 *   told and switches to 3D by itself, although each eye has half the lines; with
 *   Allowed::fewerLines off, the layout keeps the lines of Kodi's mode, each eye at 1920x2160 of
 *   a 2160p one, untold, and the display is switched to 3D by hand.)
 * - Else nothing: the 2D mode, in which the display shows the two halves as they are and is
 *   switched to 3D by hand, as it always was.
 *
 * A timing of another size is never one of fewer lines than a 3D film has (1080), unless the
 * mode that Kodi chose has fewer itself: the 720p that HDMI has at 50 and 60 Hz would take
 * lines from a picture that is shown at 1080p or 2160p, where sending the two halves as they
 * are takes none. (What the picture itself has is not known here.)
 *
 * Only where none of that exists at the refresh rate that Kodi chose, and where that rate is
 * the rate of the pictures (Allowed::pictureRate: the mode shows one picture a refresh), the
 * same is looked for at exactly twice the refresh rate. Each picture is then shown twice, one
 * refresh after the other, and nothing is made between them: the picture rate stays what it
 * was, a 30p film at 60 Hz, a 25p one at 50 Hz. (HDMI makes no 3D layout mandatory at 1080p30
 * or 1080p25, and 3D displays often take side-by-side (half) at 1080p60 and 1080p50.) Where
 * the picture rate is not known, or is not the refresh rate of Kodi's mode, there is no such
 * mode, as there is none where Allowed::doubleRate says no.
 */
inline Choice Choose(std::span<const Offer> offers,
                     int base,
                     Arrangement arrangement,
                     const Allowed& allowed)
{
  const auto found =
      std::ranges::find_if(offers, [base](const Offer& offer) { return offer.base == base; });
  if (base < 0 || found == offers.end())
    return {};
  const Offer& own = *found;

  if (const Choice choice = DETAIL::ChooseAtRate(offers, own, own.refresh, arrangement, allowed);
      choice.layout != Layout::NONE)
    return choice;

  // Twice the refresh rate, each picture shown twice: only where Kodi's mode shows one picture
  // a refresh (a picture rate that is not known, 0, is never that)
  if (!allowed.doubleRate || std::fabs(allowed.pictureRate - own.refresh) >= 0.01)
    return {};
  return DETAIL::ChooseAtRate(offers, own, 2.0 * own.refresh, arrangement, allowed);
}

//! Hades: whether the display is told of a 3D picture in the mode that Kodi chose, or in the one that
//! Choose() takes for it, drawn either way (a mode made for a video, "Try 48 Hz on this display", is
//! told of none)
inline bool Told(std::span<const Offer> offers, int base, const Allowed& allowed)
{
  return Choose(offers, base, Arrangement::SIDE_BY_SIDE, allowed).layout != Layout::NONE ||
         Choose(offers, base, Arrangement::TOP_AND_BOTTOM, allowed).layout != Layout::NONE;
}

/*!
 * \brief Hades: the 2D mode for side by side with each eye whole, for a mode of the display: twice as
 * wide, as tall, at its refresh rate and as progressive as it, and a frame that holds two whole
 * pictures (KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame()): 3840x1080 for 1920x1080, 3840x1200 for
 * 1920x1200, 7680x2160 for 3840x2160. With a whitelist, only one of it (Offer::whitelisted). -1 where
 * the display has none (most TVs and projectors: their EDID names no such mode). Nothing tells the
 * display: such a mode is a 2D mode, whose halves it shows to each eye (AR glasses) or as it does.
 */
inline int WholeEyesMode(std::span<const Offer> offers, int base, const Allowed& allowed)
{
  const auto own =
      std::ranges::find_if(offers, [base](const Offer& offer) { return offer.base == base; });
  if (base < 0 || own == offers.end())
    return -1;
  for (const Offer& offer : offers)
  {
    if (offer.width == 2 * own->width && offer.height == own->height &&
        offer.interlaced == own->interlaced && std::fabs(offer.refresh - own->refresh) < 0.01 &&
        KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(offer.width, offer.height) &&
        (allowed.otherSize || offer.whitelisted))
      return offer.base;
  }
  return -1;
}

/*!
 * \brief Hades: the 2D mode for interlaced, for a mode of the display: of the display's own size (the
 * size of its preferred mode, which a passive 3D TV gives as that of its screen), at the refresh rate
 * of the mode and as progressive as it, so that each line of the frame is a line of the screen (a
 * display that scales the picture puts lines of both eyes into one, and shows no 3D). -1 where the
 * mode is of that size already, or the display has none of it at that rate (with a whitelist, none of
 * it: Offer::whitelisted)
 * \param preferred the index of the display's preferred mode (CDRMUtils::GetPreferredModeIndex())
 */
inline int OwnSizeMode(std::span<const Offer> offers,
                       int base,
                       int preferred,
                       const Allowed& allowed)
{
  const auto own =
      std::ranges::find_if(offers, [base](const Offer& offer) { return offer.base == base; });
  const auto native = std::ranges::find_if(offers, [preferred](const Offer& offer)
                                           { return offer.base == preferred; });
  if (base < 0 || preferred < 0 || own == offers.end() || native == offers.end() ||
      (own->width == native->width && own->height == native->height))
    return -1;
  for (const Offer& offer : offers)
  {
    if (offer.width == native->width && offer.height == native->height &&
        offer.interlaced == own->interlaced && std::fabs(offer.refresh - own->refresh) < 0.01 &&
        (allowed.otherSize || offer.whitelisted))
      return offer.base;
  }
  return -1;
}

/*!
 * \brief Whether the eyes are to be drawn one above the other although they were asked for
 * beside each other: where that gives frame packing, which no side-by-side drawing can be sent
 * as. The picture is the same either way: each eye is cut from the source by the layout of the
 * source, whatever the layout of the output.
 */
inline bool PrefersTopAndBottom(std::span<const Offer> offers, int base, const Allowed& allowed)
{
  return Choose(offers, base, Arrangement::TOP_AND_BOTTOM, allowed).layout ==
         Layout::FRAME_PACKING;
}

/*!
 * \brief Frame packing where the driver makes a surface for each eye out of the one buffer
 *
 * nvidia-drm takes a frame-packed frame as the other drivers do, in one buffer of
 * ScanoutHeight() lines, and gives NVKMS, whose hardware does the packing, the lines of each
 * eye as a surface of its own. The second eye begins at line vtotal of the buffer, pitch x
 * vtotal bytes into it, and NVKMS takes a surface only at an offset that is a multiple of
 * 1024 bytes. With 4 bytes for a pixel, a buffer 1280 pixels wide has such an offset at line
 * 750 (720p); one 1920 pixels wide has none at line 1125 (1080p), and one 2048 wide does.
 * The buffer of such a mode is made that wide, and the 1920 columns of the mode are shown.
 * The lines also have to lie one after another in memory, not in blocks: the buffer is made
 * with DRM_FORMAT_MOD_LINEAR, and its framebuffer says so.
 */
inline constexpr uint32_t NVKMS_SURFACE_OFFSET_ALIGNMENT = 1024;

//! \brief Whether the second eye of a frame-packed frame, in a buffer of this pitch, begins at
//! an offset that is a multiple of alignment
constexpr bool SecondEyeAligned(uint32_t pitch, const Mode& mode, uint32_t alignment)
{
  return pitch != 0 && alignment != 0 &&
         (static_cast<uint64_t>(pitch) * mode.vtotal) % alignment == 0;
}

/*!
 * \brief The width to make the buffer of a frame-packed mode with, for SecondEyeAligned()
 * \param bytesPerPixel of its format: the pitch is taken to be the width times this, which is
 *        then asked of the buffer that was made
 * \return the smallest such width that is not less than that of the mode; 0 without one
 */
constexpr int FramePackedBufferWidth(const Mode& mode, uint32_t bytesPerPixel, uint32_t alignment)
{
  if (mode.hdisplay == 0 || bytesPerPixel == 0 || alignment == 0)
    return 0;

  // (one of any 'alignment' widths in a row is a multiple of it)
  for (uint32_t width = mode.hdisplay; width < mode.hdisplay + alignment; ++width)
  {
    if (SecondEyeAligned(width * bytesPerPixel, mode, alignment))
      return static_cast<int>(width);
  }
  return 0;
}

/*!
 * \brief Hades: frame packing from a block-linear buffer of NVIDIA, which the GPU draws into
 *
 * NVIDIA's EGL draws into no buffer whose lines lie one after another (its GBM makes none for
 * scanout and rendering, and a dumb buffer of nvidia-drm imported into it is no target of GL:
 * issue #33, RTX 4080 SUPER, "storage error 0x502"), so a frame drawn by the GPU is in a
 * block-linear buffer, whose lines lie in block rows of 8 << log2GobsPerBlockY lines (the last
 * four bits of the modifier). nvidia-drm with Hades' patch (nvidia-open-kernel-modules-9087)
 * takes a frame-packed frame from such a buffer too, uncompressed: the left eye from its first
 * line, the right eye from the first line at or after vtotal that begins a block row and lies
 * a multiple of 1024 bytes into the buffer (BlockLinearRightEyeRow(), which the kernel computes
 * the same way: nv_drm_frame_packed_block_linear_row()). The lines between the eyes are never
 * read: the display engine makes the active space of the signal itself. Kodi draws the frame as
 * for any frame-packed mode, the right eye from line vtotal, and the GPU puts each eye where the
 * buffer holds it (COwnScanout::EyesBlit()).
 */
inline constexpr uint64_t NVIDIA_MODIFIER_VENDOR = 0x03; // DRM_FORMAT_MOD_VENDOR_NVIDIA
inline constexpr uint32_t BLOCK_LINEAR_MAX_LOG2_GOBS = 5; // nvidia-drm offers 0 to 5
inline constexpr uint32_t GOB_LINES = 8;
inline constexpr uint32_t GOB_BYTES_WIDE = 64;

//! \brief Whether a modifier is an uncompressed block-linear one of NVIDIA (DRM_FORMAT_MOD_NVIDIA_
//! BLOCK_LINEAR_2D: the vendor, bit 4, no compression in bits 23-25, a block of at most 32 GOBs)
constexpr bool IsNvidiaBlockLinear(uint64_t modifier)
{
  return (modifier >> 56) == NVIDIA_MODIFIER_VENDOR && (modifier & 0x10) != 0 &&
         ((modifier >> 23) & 0x7) == 0 && (modifier & 0xf) <= BLOCK_LINEAR_MAX_LOG2_GOBS;
}

/*!
 * \brief The first line of the right eye in a block-linear buffer of this modifier and pitch (in
 *        bytes, a multiple of the 64 bytes of a GOB) for a frame-packed mode
 * \return the first line at or after vtotal that begins a block row and whose offset
 *         (pitch x line) is a multiple of alignment; 0 without one
 */
constexpr uint32_t BlockLinearRightEyeRow(const Mode& mode,
                                          uint64_t modifier,
                                          uint32_t pitch,
                                          uint32_t alignment)
{
  if (!IsNvidiaBlockLinear(modifier) || pitch == 0 || pitch % GOB_BYTES_WIDE != 0 ||
      alignment == 0 || mode.vtotal == 0 || mode.vtotal <= mode.vdisplay)
    return 0;
  const uint32_t blockLines = GOB_LINES << (modifier & 0xf);
  uint32_t row = (static_cast<uint32_t>(mode.vtotal) + blockLines - 1) / blockLines * blockLines;
  // (a pitch of 64 bytes or more puts every 16th line on 1024 bytes: two steps at most)
  for (int step = 0; step < 64; ++step, row += blockLines)
  {
    if ((static_cast<uint64_t>(pitch) * row) % alignment == 0)
      return row;
  }
  return 0;
}

//! \brief The lines of a block-linear buffer of a frame-packed mode: room for the right eye
//! after the largest block row that nvidia-drm offers (32 GOBs, 256 lines); 0 for no such mode
constexpr int BlockLinearBufferHeight(const Mode& mode)
{
  if (mode.vtotal == 0 || mode.vtotal <= mode.vdisplay)
    return 0;
  constexpr int largest = static_cast<int>(GOB_LINES << BLOCK_LINEAR_MAX_LOG2_GOBS);
  return (mode.vtotal + largest - 1) / largest * largest + mode.vdisplay;
}

/*!
 * \brief The video format number of CTA-861 (VIC) of a 2D mode, of those that an EDID names in 3D
 * \return the number of its 16:9 form (of 3840x2160; 256:135 of 4096x2160), or 0 for any other
 *         mode
 *
 * The EDID names the formats that a display takes in 3D by these numbers: its 3D_Structure_ALL
 * and 3D_MASK cover the first sixteen video formats that it lists, whatever they are, and its
 * 2D_VIC_order entries point at any of them. A display that lists a 2160p format among them names
 * it so (the kernel makes 3D modes of such entries as of any other: drm_edid.c,
 * add_3d_struct_modes()).
 */
inline uint8_t VicOf(const Mode& mode)
{
  if ((mode.flags & FLAG_DBLSCAN) != 0 || mode.vscan > 1)
    return 0;

  struct Rate
  {
    double nominal;
    bool video; //!< it also comes as 1000/1001 of itself, which is the same format
    uint8_t p720;
    uint8_t p1080;
    uint8_t i1080; //!< by its field rate
    uint8_t p2160; //!< 3840x2160
    uint8_t p2160dci; //!< 4096x2160
  };
  constexpr std::array<Rate, 5> RATES = {{{24.0, true, 60, 32, 0, 93, 98},
                                          {25.0, false, 61, 33, 0, 94, 99},
                                          {30.0, true, 62, 34, 0, 95, 100},
                                          {50.0, false, 19, 31, 20, 96, 101},
                                          {60.0, true, 4, 16, 5, 97, 102}}};

  const double rate = RefreshRate(mode);
  const bool interlaced = (mode.flags & FLAG_INTERLACE) != 0;
  for (const Rate& row : RATES)
  {
    if (std::fabs(rate - row.nominal) >= 0.02 &&
        !(row.video && std::fabs(rate - row.nominal * 1000.0 / 1001.0) < 0.02))
      continue;

    if (mode.hdisplay == 1280 && mode.vdisplay == 720 && !interlaced)
      return row.p720;
    if (mode.hdisplay == 1920 && mode.vdisplay == 1080)
      return interlaced ? row.i1080 : row.p1080;
    if (mode.vdisplay == 2160 && !interlaced)
    {
      if (mode.hdisplay == 3840)
        return row.p2160;
      if (mode.hdisplay == 4096)
        return row.p2160dci;
    }
  }
  return 0;
}

/*!
 * \brief Hades: the size and rate of a format that VicOf() gives, as kodi.log names it
 *        ("3840x2160@60"); "VIC n" for any other
 */
inline std::string VicName(uint8_t vic)
{
  struct Named
  {
    uint8_t vic;
    const char* name;
  };
  static constexpr std::array<Named, 22> NAMES = {
      {{4, "1280x720@60"},    {5, "1920x1080i@60"}, {16, "1920x1080@60"}, {19, "1280x720@50"},
       {20, "1920x1080i@50"}, {31, "1920x1080@50"}, {32, "1920x1080@24"}, {33, "1920x1080@25"},
       {34, "1920x1080@30"},  {60, "1280x720@24"},  {61, "1280x720@25"},  {62, "1280x720@30"},
       {93, "3840x2160@24"},  {94, "3840x2160@25"}, {95, "3840x2160@30"}, {96, "3840x2160@50"},
       {97, "3840x2160@60"},  {98, "4096x2160@24"}, {99, "4096x2160@25"}, {100, "4096x2160@30"},
       {101, "4096x2160@50"}, {102, "4096x2160@60"}}};
  for (const Named& named : NAMES)
    if (named.vic == vic)
      return named.name;
  return "VIC " + std::to_string(vic);
}

/*!
 * \brief Whether HDMI has a format number of its own (HDMI_VIC) for a 2D mode
 *
 * The 2160p formats of HDMI 1.4: 3840x2160 at 24, 25 and 30 Hz (and at 1000/1001 of them) and
 * 4096x2160 at 24 Hz. A driver tells the display of such a mode in the HDMI vendor InfoFrame,
 * the one that also tells of a 3D layout.
 */
inline bool HasHdmiVic(const Mode& mode)
{
  if ((mode.flags & (FLAG_INTERLACE | FLAG_DBLSCAN)) != 0 || mode.vscan > 1 ||
      mode.vdisplay != 2160 || (mode.hdisplay != 3840 && mode.hdisplay != 4096))
    return false;

  const double rate = RefreshRate(mode);
  const auto is = [rate](double nominal)
  {
    return std::fabs(rate - nominal) < 0.02 || std::fabs(rate - nominal * 1000.0 / 1001.0) < 0.02;
  };
  return is(24.0) || (mode.hdisplay == 3840 && (is(25.0) || is(30.0)));
}

/*!
 * \brief What the EDID of a display says of 3D (HDMI 1.4, in its HDMI vendor block)
 */
struct Edid3D
{
  //! An HDMI vendor block was found and read: without one nothing is known, and nothing is
  //! told to the display
  bool read{false};
  //! 3D_present: the display takes the formats that are mandatory for a 3D display (those
  //! whose 2D format it has): 1080p at 24 Hz and 720p at 50 and 60 Hz frame packed and
  //! top-and-bottom, 1080i at 50 and 60 Hz side-by-side (half)
  bool present{false};

  struct Format
  {
    uint8_t vic{0};
    //! bit 0: frame packing, bit 6: top-and-bottom, bit 8: side-by-side (half)
    uint16_t structures{0};
  };
  std::vector<Format> listed; //!< the formats that it lists with a 3D structure of their own
};

inline constexpr uint16_t STRUCTURE_FRAME_PACKING = 1u << 0;
inline constexpr uint16_t STRUCTURE_TOP_AND_BOTTOM = 1u << 6;
inline constexpr uint16_t STRUCTURE_SIDE_BY_SIDE_HALF = 1u << 8;

/*!
 * \brief Reads what an EDID says of 3D
 * \param edid all of its blocks
 *
 * An EDID that cannot be read, or that has no HDMI vendor block, says nothing (Edid3D::read
 * stays false). The fields are those of HDMI 1.4b, 8.3.2: 3D_present, 3D_Multi_present with
 * 3D_Structure_ALL and 3D_MASK over the first sixteen video formats of the EDID, and the
 * entries of 2D_VIC_order with a 3D_Structure of their own. Only frame packing, top-and-bottom
 * and side-by-side (half) with horizontal sub-sampling are kept.
 */
inline Edid3D Parse(std::span<const uint8_t> edid)
{
  constexpr std::size_t BLOCK = 128;
  constexpr std::array<uint8_t, 8> HEADER = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

  const auto sumsToZero = [](std::span<const uint8_t> block)
  {
    unsigned int sum = 0;
    for (const uint8_t byte : block)
      sum += byte;
    return (sum & 0xFF) == 0;
  };

  Edid3D result;
  if (edid.size() < 2 * BLOCK || !std::equal(HEADER.begin(), HEADER.end(), edid.begin()) ||
      !sumsToZero(edid.first(BLOCK)))
    return result;

  // The video formats in the order of the EDID, and its HDMI vendor block (the first one): a
  // 3D structure names a format by its place among them, wherever the vendor block comes.
  std::vector<uint8_t> vics;
  std::span<const uint8_t> hdmi;
  for (std::size_t at = BLOCK; at + BLOCK <= edid.size(); at += BLOCK)
  {
    const std::span<const uint8_t> block = edid.subspan(at, BLOCK);
    // a CTA-861 extension of revision 3: the one that has data blocks
    if (block[0] != 0x02 || block[1] < 3 || !sumsToZero(block))
      continue;

    // The data blocks lie between byte 4 and the first detailed timing, whose place byte 2
    // tells. Less than 4 says that there are none; a place past the checksum is no extension
    // to read, and the kernel does not read such a one either.
    if (block[2] < 4 || block[2] > BLOCK - 1)
      continue;
    const std::size_t end = block[2];
    for (std::size_t i = 4; i < end;)
    {
      const unsigned int tag = block[i] >> 5;
      const std::size_t length = block[i] & 0x1F;
      if (i + 1 + length > end)
        break;

      if (tag == 2) // video data block
      {
        for (std::size_t n = 1; n <= length; ++n)
        {
          const uint8_t svd = block[i + n];
          // (the formats 1 to 64 can carry a mark for "native" in their top bit)
          vics.push_back((svd >= 1 && svd <= 64) || (svd >= 129 && svd <= 192) ? svd & 0x7F
                                                                              : svd);
        }
      }
      else if (tag == 3 && length >= 3 && hdmi.empty() && block[i + 1] == 0x03 &&
               block[i + 2] == 0x0C && block[i + 3] == 0x00) // vendor block of HDMI Licensing
      {
        hdmi = block.subspan(i, 1 + length);
      }
      i += 1 + length;
    }
  }

  if (hdmi.empty())
    return result;
  result.read = true;

  // db[n] is byte n of the block, db[0] its header; the last byte is db[length]
  const std::span<const uint8_t> db = hdmi;
  const std::size_t length = db.size() - 1;
  if (length < 8 || !(db[8] & 0x20)) // no HDMI_Video_present
    return result;

  // latency fields, when present, come before the 3D fields
  std::size_t at = 9;
  if (db[8] & 0x80)
    at += db[8] & 0x40 ? 4 : 2;
  if (at + 1 > length) // the byte of 3D_present and the one of the lengths
    return result;

  result.present = (db[at] & 0x80) != 0;
  const unsigned int multi = result.present ? (db[at] & 0x60) >> 5 : 0;
  ++at;
  const std::size_t vicLength = db[at] >> 5;
  const std::size_t length3D = db[at] & 0x1F;
  at += 1 + vicLength; // past the lengths and the HDMI_VIC entries: the first byte of the 3D part

  const std::size_t multiLength = multi == 1 ? 2 : multi == 2 ? 4 : 0;
  if (length3D < multiLength || at + length3D > length + 1)
    return result;

  constexpr uint16_t KEPT =
      STRUCTURE_FRAME_PACKING | STRUCTURE_TOP_AND_BOTTOM | STRUCTURE_SIDE_BY_SIDE_HALF;
  const auto add = [&](std::size_t index, uint16_t structures)
  {
    structures &= KEPT;
    if (index >= vics.size() || structures == 0)
      return;
    for (Edid3D::Format& format : result.listed)
    {
      if (format.vic == vics[index])
      {
        format.structures |= structures;
        return;
      }
    }
    result.listed.push_back({vics[index], structures});
  };

  if (multiLength > 0)
  {
    const uint16_t all = static_cast<uint16_t>(db[at] << 8 | db[at + 1]);
    const uint16_t mask =
        multi == 2 ? static_cast<uint16_t>(db[at + 2] << 8 | db[at + 3]) : uint16_t{0xFFFF};
    for (std::size_t i = 0; i < 16; ++i)
    {
      if (mask & (1u << i))
        add(i, all);
    }
  }
  at += multiLength;

  // 2D_VIC_order and 3D_Structure, with a second byte (3D_Detail) for the structures from 8 on
  const std::size_t entries = length3D - multiLength;
  for (std::size_t i = 0; i < entries; ++i)
  {
    const uint8_t entry = db[at + i];
    const unsigned int structure = entry & 0x0F;
    const bool detailed = structure >= 8;
    if (detailed && i + 1 >= entries)
      break;

    if (structure == 0)
      add(entry >> 4, STRUCTURE_FRAME_PACKING);
    else if (structure == 6)
      add(entry >> 4, STRUCTURE_TOP_AND_BOTTOM);
    else if (structure == 8 && (db[at + i + 1] >> 4) == 1) // horizontal sub-sampling
      add(entry >> 4, STRUCTURE_SIDE_BY_SIDE_HALF);

    if (detailed)
      ++i;
  }

  return result;
}

/*!
 * \brief Whether the EDID says that the display takes a format in a 3D layout
 * \param vic the format (VicOf()); 0 is none
 */
inline bool Supports(const Edid3D& edid, uint8_t vic, Layout layout)
{
  const uint16_t structure = layout == Layout::FRAME_PACKING       ? STRUCTURE_FRAME_PACKING
                             : layout == Layout::TOP_AND_BOTTOM    ? STRUCTURE_TOP_AND_BOTTOM
                             : layout == Layout::SIDE_BY_SIDE_HALF ? STRUCTURE_SIDE_BY_SIDE_HALF
                                                                   : uint16_t{0};
  if (!edid.read || vic == 0 || structure == 0)
    return false;

  if (edid.present)
  {
    if ((vic == 32 || vic == 4 || vic == 19) &&
        (layout == Layout::FRAME_PACKING || layout == Layout::TOP_AND_BOTTOM))
      return true;
    if ((vic == 5 || vic == 20) && layout == Layout::SIDE_BY_SIDE_HALF)
      return true;
  }

  return std::ranges::any_of(edid.listed, [vic, structure](const Edid3D::Format& format)
                             { return format.vic == vic && (format.structures & structure); });
}

//! (Hades) the property of nvidia-drm on a connector whose driver names the format of a mode that
//! HDMI has a number of its own for by its CTA-861 number in the AVI InfoFrame, next to a half
//! layout of the HDMI vendor InfoFrame from its user (nvidia-open-kernel-modules-9086)
inline constexpr const char* NVIDIA_3D_AVI_CTA_VIC = "NV_HDMI_3D_AVI_CTA_VIC";

/*!
 * \brief Whether the display is told the format of a 2D mode next to a half layout that the HDMI
 *        vendor InfoFrame from Kodi tells (nvidia-drm, which lists no 3D modes)
 * \param aviCtaVic the connector has NVIDIA_3D_AVI_CTA_VIC
 *
 * In a mode that HDMI has a format number of its own for (HasHdmiVic(): 2160p at 24 to 30 Hz) the
 * driver tells that number in its own vendor InfoFrame, in whose place Kodi's goes, and none in
 * the AVI InfoFrame: the display would be told a layout of no format. With NVIDIA_3D_AVI_CTA_VIC the
 * driver puts the CTA-861 number of the mode in the AVI InfoFrame there, as the kernel signals a
 * mode with a 3D layout (drm_mode_hdmi_vic() gives none to it), where the EDID of the display
 * declares that layout for that number (Supports(), asked as well): the same rule as the driver's,
 * nvHadesStereoAviCtaVic(), and as the kernel's for i915 and amdgpu, whatever the HDMI version of
 * the display (a format declared in 3D is listed in its video data block, and
 * vic_for_avi_infoframe() keeps a listed number).
 */
inline bool FormatNamed(const Mode& mode, bool aviCtaVic)
{
  return !HasHdmiVic(mode) || aviCtaVic;
}

/*!
 * \brief Whether the driver tells the display of a mode itself, in a vendor InfoFrame of its own
 *        that one from here would be sent in place of: a mode with a 3D layout, and one that HDMI
 *        has a format number of its own for (2160p at 24 to 30 Hz) where the driver does not name
 *        that format next to a layout from here (FormatNamed())
 * \param plain whether the mode has no 3D layout
 * \param aviCtaVic whether the driver names those formats by their CTA-861 number
 *        (NV_HDMI_3D_AVI_CTA_VIC on the connector)
 */
inline bool DriverTells(const Mode& mode, bool plain, bool aviCtaVic)
{
  return !plain || !FormatNamed(mode, aviCtaVic);
}

/*!
 * \brief Hades: the half layouts that the HDMI vendor InfoFrame from Kodi tells of in the 2D modes of
 *        the display, for the timings that its EDID says it takes in that layout, where the driver
 *        lists no mode for it
 * \param offers Offers() of modes
 * \param aviCtaVic the connector has NVIDIA_3D_AVI_CTA_VIC (FormatNamed())
 */
inline void AddInfoFrameOffers(std::vector<Offer>& offers,
                               std::span<const Mode> modes,
                               const Edid3D& edid,
                               bool aviCtaVic)
{
  for (Offer& offer : offers)
  {
    if (offer.base < 0 || static_cast<std::size_t>(offer.base) >= modes.size())
      continue;
    const Mode& mode = modes[static_cast<std::size_t>(offer.base)];
    const uint8_t vic = FormatNamed(mode, aviCtaVic) ? VicOf(mode) : uint8_t{0};
    offer.infoFrameTopAndBottom =
        offer.topAndBottom < 0 && Supports(edid, vic, Layout::TOP_AND_BOTTOM);
    offer.infoFrameSideBySide =
        offer.sideBySide < 0 && Supports(edid, vic, Layout::SIDE_BY_SIDE_HALF);
  }
}

/*!
 * \brief Whether a display says that it takes stereoscopic 3D
 * \param modes the modes of its connector: a driver that has 3D lists those of the display that
 *        have a 3D layout
 * \param edid what its EDID says (Parse()), for a driver that lists no such modes
 */
inline bool TakesStereo(std::span<const Mode> modes, const Edid3D& edid)
{
  const bool listed = std::ranges::any_of(modes, [](const Mode& mode)
  {
    const Layout layout = LayoutOf(mode.flags);
    return layout == Layout::FRAME_PACKING || layout == Layout::TOP_AND_BOTTOM ||
           layout == Layout::SIDE_BY_SIDE_HALF;
  });
  return listed || (edid.read && (edid.present || !edid.listed.empty()));
}

/*!
 * \brief Hades: the modes that the driver lists with a 3D layout, for kodi.log: "frame packing at
 *        1920x1080@23.976, 1280x720@60.000; top-and-bottom at ...; side-by-side (half) at ...", or
 *        empty where it lists none (nvidia-drm, which lists no 3D modes). A layout that is not
 *        listed at the size of Kodi's mode is not used at it (Choose()): where a display declares
 *        3D at 1080p only, side by side and top and bottom of a 2160p mode go out untold.
 */
inline std::string DeclaredLayouts(std::span<const Mode> modes);

/*!
 * \brief Hades: what an EDID declares of 3D (Parse(), Supports()), for kodi.log: "frame packing at
 *        1920x1080@24, 1280x720@60; top-and-bottom at ...; side-by-side (half) at 1920x1080@60,
 *        3840x2160@60", or empty where it declares nothing. For a driver that lists no 3D modes
 *        (nvidia-drm), the formats whose half layouts Kodi can tell by the HDMI vendor InfoFrame.
 */
inline std::string EdidLayouts(const Edid3D& edid)
{
  std::vector<uint8_t> vics = {4,  5,  16, 19, 20, 31, 32, 33, 34,  60,  61,
                               62, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102};
  for (const Edid3D::Format& format : edid.listed)
    if (std::ranges::find(vics, format.vic) == vics.end())
      vics.push_back(format.vic);
  std::string text;
  for (const Layout layout :
       {Layout::FRAME_PACKING, Layout::TOP_AND_BOTTOM, Layout::SIDE_BY_SIDE_HALF})
  {
    std::string names;
    for (const uint8_t vic : vics)
      if (Supports(edid, vic, layout))
        names += (names.empty() ? "" : ", ") + VicName(vic);
    if (names.empty())
      continue;
    text += text.empty() ? "" : "; ";
    text += LayoutName(layout);
    text += " at ";
    text += names;
  }
  return text;
}

inline std::string DeclaredLayouts(std::span<const Mode> modes)
{
  std::string text;
  for (const Layout layout :
       {Layout::FRAME_PACKING, Layout::TOP_AND_BOTTOM, Layout::SIDE_BY_SIDE_HALF})
  {
    std::vector<std::string> sizes;
    for (const Mode& mode : modes)
    {
      if (LayoutOf(mode.flags) != layout)
        continue;
      char one[48];
      std::snprintf(one, sizeof(one), "%ux%u%s@%.3f", static_cast<unsigned int>(mode.hdisplay),
                    static_cast<unsigned int>(mode.vdisplay),
                    (mode.flags & FLAG_INTERLACE) ? "i" : "", RefreshRate(mode));
      if (std::ranges::find(sizes, one) == sizes.end())
        sizes.emplace_back(one);
    }
    if (sizes.empty())
      continue;
    text += text.empty() ? "" : "; ";
    text += LayoutName(layout);
    text += " at ";
    for (size_t i = 0; i < sizes.size(); ++i)
      text += (i ? ", " : "") + sizes[i];
  }
  return text;
}

/*!
 * \brief What a driver is given to send as the HDMI vendor InfoFrame of a half layout
 */
struct InfoFramePayload
{
  uint8_t size{0}; //!< 0: there is none for this layout
  std::array<uint8_t, 6> bytes{};
};

/*!
 * \brief The contents of the HDMI vendor InfoFrame that tells a display of a half layout
 *
 * From the registration number of HDMI Licensing (00-0C-03, its low byte first) on, without
 * the header and the checksum, which the driver adds: HDMI_Video_Format 2 (a 3D format
 * follows), then the 3D_Structure, 8 for side-by-side (half) and 6 for top-and-bottom. Only
 * side-by-side (half) has a further byte, 3D_Ext_Data, 0 for horizontal sub-sampling.
 *
 * None for frame packing, which changes the timing: a driver that has it sends its InfoFrame
 * with its mode, and one that is given these bytes sends them in place of its own.
 */
constexpr InfoFramePayload HalfLayoutInfoFrame(Layout layout)
{
  switch (layout)
  {
    case Layout::SIDE_BY_SIDE_HALF:
      return {6, {0x03, 0x0C, 0x00, 0x40, 0x80, 0x00}};
    case Layout::TOP_AND_BOTTOM:
      return {5, {0x03, 0x0C, 0x00, 0x40, 0x60, 0x00}};
    default:
      return {};
  }
}

/*!
 * \brief The contents of the HDMI vendor InfoFrame that tells a display that there is no 3D
 *        layout (any more)
 *
 * HDMI_Video_Format 0, with nothing after it. A display is told so when a 3D layout ends,
 * rather than left to notice that the InfoFrame of the layout stopped coming, which some do
 * not (HDMI 2.0, appendix F; the kernel's HDMI code sends this InfoFrame in every 2D mode to a
 * display that takes one).
 */
constexpr InfoFramePayload NoLayoutInfoFrame()
{
  return {4, {0x03, 0x0C, 0x00, 0x00}};
}

//! What is done about the HDMI vendor InfoFrame that a driver takes from its user, with the
//! commit of a mode
enum class InfoFrameStep
{
  LEAVE, //!< nothing is given or taken: what the driver has from here, if anything, stays
  GIVE_LAYOUT, //!< the driver is given the InfoFrame of the half layout that is wanted
  GIVE_NO_LAYOUT, //!< the driver is given the InfoFrame that says "no 3D"
  TAKE_AWAY, //!< the property is emptied
};

/*!
 * \brief What is done about that InfoFrame with the commit of a mode
 * \param held the half layout whose InfoFrame the driver has from here; none: it has none of a
 *        layout
 * \param holdsNoLayout the driver has the InfoFrame that says "no 3D" from here (and none of a
 *        layout)
 * \param wanted the half layout that the display is to be told of with this mode; none: none
 * \param driverTells the driver sends a vendor InfoFrame of its own for this mode, which one
 *        from here would be sent in place of: a mode with a 3D layout, or one that HDMI has a
 *        format number of its own for (HasHdmiVic()) where the driver does not name its format
 *        next to a layout from here (FormatNamed())
 * \param noLayoutRefused the driver did not take the InfoFrame that says "no 3D" before
 * \param leavesLayoutMode (Hades) the output leaves a mode with a 3D layout, which the driver told
 *        the display of itself (frame packing above all: nvidia-drm turns its InfoFrame off with
 *        the next 2D mode, and says nothing more)
 *
 * - A layout is told from here only in a mode for which the driver tells nothing itself.
 * - The InfoFrame of a layout that is no longer wanted never stays. Its place is taken by the
 *   one that says "no 3D", so that the display is told that the layout ended; where the driver
 *   tells the display itself, or did not take that InfoFrame before, the property is emptied.
 * - The one that says "no 3D" stays in the modes that follow, until a layout is wanted again
 *   or a mode comes for which the driver tells the display itself.
 * - Where the driver has nothing from here and no layout is wanted, nothing is touched, but where
 *   the output leaves a mode with a 3D layout for one that the driver tells nothing of: the display
 *   is told that the layout ended, as when a half layout ends (issue #33: after frame packing on
 *   NVIDIA the InfoFrame stopped coming and nothing said "no 3D").
 */
constexpr InfoFrameStep NextInfoFrameStep(Layout held,
                                          bool holdsNoLayout,
                                          Layout wanted,
                                          bool driverTells,
                                          bool noLayoutRefused,
                                          bool leavesLayoutMode = false)
{
  if (driverTells || HalfLayoutInfoFrame(wanted).size == 0)
    wanted = Layout::NONE;

  if (wanted != Layout::NONE)
    return !holdsNoLayout && wanted == held ? InfoFrameStep::LEAVE : InfoFrameStep::GIVE_LAYOUT;
  if (holdsNoLayout)
    return driverTells ? InfoFrameStep::TAKE_AWAY : InfoFrameStep::LEAVE;
  if (HalfLayoutInfoFrame(held).size == 0)
    return leavesLayoutMode && !driverTells && !noLayoutRefused ? InfoFrameStep::GIVE_NO_LAYOUT
                                                                : InfoFrameStep::LEAVE;
  return driverTells || noLayoutRefused ? InfoFrameStep::TAKE_AWAY
                                        : InfoFrameStep::GIVE_NO_LAYOUT;
}

/*!
 * \brief Hades: whether the vendor InfoFrame that the driver has from Kodi has a step to take with the
 *        commit of a 2D mode while no layout is wanted (the eyes are not drawn split) and the output
 *        does not leave a mode of a 3D layout: NextInfoFrameStep() is not LEAVE then
 *
 * The one that says "no 3D", which stays after a 3D layout ended (as the kernel's HDMI code sends it
 * in every 2D mode to a display that takes it: drm_hdmi_vendor_infoframe_from_display_mode(), after
 * HDMI 2.0 appendix F), has nothing to do in a mode for which the driver tells the display nothing
 * itself: it stays as it is, and such a change of mode can be held for the output of the video that
 * opens (CModeChangeHold::Possible(), stereoBusy) or left in place (RESOLUTION_IN_PLACE) as one
 * with no InfoFrame from here can. Issue #33 (Khazar321, 1.3): counted as work whenever it was held,
 * every video after a frame packing had its mode set on its own, before its output was known: a 3D
 * film of HDR10 that goes out as SDR got an HDR mode at 12 bits first, then the SDR one, and its
 * frame-packed window was made before the output of the video, at 8 bits.
 * \param held, holdsNoLayout, driverTells, noLayoutRefused as NextInfoFrameStep() takes them
 */
constexpr bool InfoFrameStepWithPlainMode(Layout held,
                                          bool holdsNoLayout,
                                          bool driverTells,
                                          bool noLayoutRefused)
{
  return NextInfoFrameStep(held, holdsNoLayout, Layout::NONE, driverTells, noLayoutRefused,
                           false) != InfoFrameStep::LEAVE;
}

/*!
 * \brief Hades: the 3D output, as the player information says it
 *
 * What goes out, not what was asked for: a frame-packed or half mode that the driver did not take is not it.
 */
enum class Shown
{
  NONE, //!< no 3D output: the eyes are not drawn split
  FRAME_PACKING, //!< in a frame-packed mode: both eyes in full, in one frame of ScanoutHeight() lines
  TOP_AND_BOTTOM, //!< the display is told top-and-bottom (by the mode, or by the vendor InfoFrame)
  SIDE_BY_SIDE_HALF, //!< the display is told side-by-side (half), likewise
  OTHER, //!< in a mode of another 3D layout, which is not drawn here
  OVER_UNDER_UNTOLD, //!< the eyes are drawn one above the other, and the display is told nothing
  SIDE_BY_SIDE_UNTOLD, //!< the eyes are drawn side by side, and the display is told nothing
};

/*!
 * \brief Hades: the 3D output, from what is known of it
 * \param output the layout of the mode that the kernel says the output is in (not that of a mode
 *        that was asked for)
 * \param infoFrame the half layout of the HDMI vendor InfoFrame that the driver has from Kodi with
 *        a 2D mode (none while it has none, or the one that says "no 3D")
 * \param split the eyes are drawn split (over/under or side by side)
 * \param topAndBottom ... one above the other
 *
 * The mode first: of a mode with a 3D layout the driver tells the display itself. With a 2D mode,
 * the InfoFrame that the driver sends. Without either, eyes drawn split go out as an ordinary 2D
 * picture, and the display has to be switched to 3D by hand.
 */
constexpr Shown ShownOf(Layout output, Layout infoFrame, bool split, bool topAndBottom)
{
  switch (output)
  {
    case Layout::FRAME_PACKING:
      return Shown::FRAME_PACKING;
    case Layout::TOP_AND_BOTTOM:
      return Shown::TOP_AND_BOTTOM;
    case Layout::SIDE_BY_SIDE_HALF:
      return Shown::SIDE_BY_SIDE_HALF;
    case Layout::OTHER:
      return Shown::OTHER;
    case Layout::NONE:
      break;
  }
  if (infoFrame == Layout::TOP_AND_BOTTOM)
    return Shown::TOP_AND_BOTTOM;
  if (infoFrame == Layout::SIDE_BY_SIDE_HALF)
    return Shown::SIDE_BY_SIDE_HALF;
  if (!split)
    return Shown::NONE;
  return topAndBottom ? Shown::OVER_UNDER_UNTOLD : Shown::SIDE_BY_SIDE_UNTOLD;
}

/*!
 * \brief Hades: whether a vendor InfoFrame that the driver holds, which is not Kodi's own one of a
 *        3D layout, is taken away with the commit of a mode (issue #33)
 *
 * nvidia-drm refuses a mode with a 3D layout while the connector holds a vendor InfoFrame
 * (nv_drm_crtc_atomic_check_frame_packed()): the driver tells the display of the layout with one
 * of its own, which the one from the property would take the place of. Kodi's own one is taken
 * away by NextInfoFrameStep(); one of anyone else (left by a Dolby Vision output, or by a Kodi
 * before this one) only here, and only with such a mode.
 * \param layoutMode the mode has a 3D layout
 * \param held the blob that the driver holds (0: none)
 * \param own the blob of Kodi's own InfoFrame of a 3D layout (0: none)
 */
constexpr bool TakeAwayHeldInfoFrame(bool layoutMode, uint64_t held, uint64_t own)
{
  return layoutMode && held != 0 && held != own;
}

/*!
 * \brief Hades: the properties of a connector of nvidia-drm that carry a vendor InfoFrame from its
 *        user: Kodi's HDMI vendor InfoFrame (NV_HDMI_VSIF_METADATA, the first) and that of HDR10+
 *        (HDR10PLUS_VSIF)
 *
 * nvidia-drm refuses a mode with a 3D layout while either is set on the connector
 * (nv_drm_crtc_atomic_check_frame_packed(), nvidia-open-kernel-modules-9084): its InfoFrame would
 * take the place of the one that the driver tells the display of the layout with.
 */
inline constexpr std::array<const char*, 2> NVIDIA_VENDOR_INFOFRAMES{"NV_HDMI_VSIF_METADATA",
                                                                     "HDR10PLUS_VSIF"};

//! Hades: the driver refuses a mode with a 3D layout while a vendor InfoFrame from its user is set
//! (NVIDIA_VENDOR_INFOFRAMES): nvidia-drm (its connectors have NV_HDMI_VSIF_METADATA)
constexpr bool RefusesVendorInfoFrames(bool layoutMode, bool nvidiaDrm)
{
  return layoutMode && nvidiaDrm;
}

/*!
 * \brief Hades: whether one of NVIDIA_VENDOR_INFOFRAMES is emptied with the commit of a mode, and in
 *        every test of that commit: one decision for both (CDRMAtomic::AddLayoutModeInfoFramesOff())
 *
 * Issue #33 (Khazar321, 1.3, a DENON AVR to a projector): asked apart, the test of a frame-packed
 * mode (CDRMAtomic::AskFramePacked(), made with the window of the mode, before its commit) carried
 * the InfoFrame that says "no 3D", which Kodi leaves after a frame packing that ended and which the
 * commit of the mode empties (CWinSystemGbm::PrepareStereoInfoFrame()). The driver refused every
 * buffer in that test, the frame went out in the window's buffer, which it does not scan out, and
 * frame packing was not used for any video after the first one.
 * \param layoutMode the mode has a 3D layout
 * \param nvidiaDrm the connector is one of nvidia-drm
 * \param value what the commit would carry in the property: the value in its request, else the one
 *        that the kernel keeps (0: none)
 */
constexpr bool EmptiedWithMode(bool layoutMode, bool nvidiaDrm, uint64_t value)
{
  return RefusesVendorInfoFrames(layoutMode, nvidiaDrm) && value != 0;
}

/*!
 * \brief Hades: the arrangement that the next 3D layout is chosen for (Choose())
 *
 * A side-by-side source (an MVC film too) is drawn one above the other only while frame packing
 * is what the display takes (CWinSystemGbm::GetStereoOutputArrangement()). Once the driver refused
 * frame packing, the eyes go back to side by side from the next frame on, and the layout chosen
 * for the frame drawn before (top and bottom) would last only until then: NTM-3D saw it on four
 * NVIDIA cards, top and bottom for 3.4 s, then side by side half, two changes of mode where one
 * does. A source that is top and bottom itself is drawn so whatever the display takes.
 * \param topAndBottom the last frame drew the eyes one above the other
 * \param forFramePacking ... only because frame packing was preferred, for a side-by-side source
 * \param framePackingRefused frame packing was refused since
 */
constexpr Arrangement ArrangementToChoose(bool topAndBottom, bool forFramePacking,
                                          bool framePackingRefused)
{
  if (topAndBottom && !(forFramePacking && framePackingRefused))
    return Arrangement::TOP_AND_BOTTOM;
  return Arrangement::SIDE_BY_SIDE;
}

/*!
 * \brief Hades: what decides whether a change of the way the eyes are drawn leaves the output as it
 *        is (CWinSystemGbm::SetStereoModeInPlace())
 *
 * Kodi sets the resolution again, forced, whenever the way the eyes are drawn changes
 * (CGraphicContext::Flip()), so that the window system can give the display the 3D output of the
 * new way: a mode of a 3D layout (frame packing, the half layouts of i915/xe and amdgpu), the HDMI
 * vendor InfoFrame of a half layout in a 2D mode (nvidia-drm), a 2D mode of the display's own size
 * (interlaced) or one twice as wide (side by side, each eye whole), and the way back from them.
 * Where the output has none of that to do (the eyes go out split in the mode on the screen, as on
 * a display with no 3D mode for them, which shows the two halves as they come), the same mode was
 * set again all the same: every subsystem was told that the display was lost (the audio engine
 * closed its HDMI output and listed its outputs again, the player paused its clock) and the mode
 * was committed again, at the start and at the end of every 3D video that goes out as two halves.
 * At the start of one (issue #33), that second change of mode came while the audio engine still
 * listed its outputs after the first one, and a picture was skipped, 287 ms late.
 *
 * In place only where every fact says that the change of mode would leave the output as it is;
 * anything else, and anything not known, sets the resolution as before.
 */
struct InPlaceFacts
{
  bool atomic{false}; //!< atomic modesetting, which knows the mode on the output, and it is on
  bool sameWindow{false}; //!< res has the size of the window
  bool modeOfRes{false}; //!< res names a mode of the connector
  bool sameMode{false}; //!< ... with the timing of the selected mode
  bool selectedCommitted{false}; //!< the selected mode is on the output, no modeset pending
  bool layoutMode{false}; //!< the selected mode, or that of res, has a 3D layout
  bool layoutShown{false}; //!< the output was last seen in a mode of a 3D layout
  bool infoFrameHeld{false}; //!< the driver has a vendor InfoFrame from Kodi, or one is pending
  bool infoFrameWanted{false}; //!< res, drawn the new way, takes the InfoFrame of a half layout
  bool lostSent{false}; //!< a change of mode has told of itself already
  bool held{false}; //!< a change of mode is held, or its announcement waits
  bool outputBusy{false}; //!< native Dolby Vision output has the output
};

constexpr bool InPlace(const InPlaceFacts& f)
{
  return f.atomic && f.sameWindow && f.modeOfRes && f.sameMode && f.selectedCommitted &&
         !f.layoutMode && !f.layoutShown && !f.infoFrameHeld && !f.infoFrameWanted && !f.lostSent &&
         !f.held && !f.outputBusy;
}

} // namespace STEREO
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
