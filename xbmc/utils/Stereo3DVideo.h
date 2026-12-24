/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/RenderSystemTypes.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace KODI
{
namespace UTILS
{
namespace STEREO3D
{

/*!
 * \brief Hades: how a 3D video goes out, and how the Dolby Vision bridge draws its two views
 *
 * A 3D video comes as one picture of two views: side by side or one above the other (a 3D file,
 * and MVC and MV-HEVC as Kodi puts their two views side by side, KODI::MULTIVIEW). Kodi draws each
 * eye from its half of that picture (CBaseRenderer::ManageRenderArea()), in the place of that eye
 * in the window (CGraphicContext::SetStereoView(), StereoCorrection()).
 *
 * The bridge (Dolby Vision rebuilt as HDR10 or SDR, HDR mapped to SDR by the method of a reference
 * display) drew no such picture: it draws a picture from textures of its own size, into a place
 * of the window, and a 3D picture would have been drawn whole, or both eyes into the left one.
 * Here it draws each eye as a picture of its own: the view of that eye copied into textures of
 * the view's size (dvbridge_gl_part_copy()), drawn exactly as the same picture in 2D, into the
 * place of that eye (Parts(), EyePlace()). A Dolby Vision 3D film of profile 20, whose base layer
 * is no picture by itself, goes out in 3D so, rebuilt as HDR10 or mapped to SDR.
 *
 * Choice: videoscreen.hades3dcolour, how a 3D video goes out. Automatic (the default) decides for each
 * display, by what is known of it (Hades, 1.2.2; before, HDR wherever the display takes the HDR of the
 * video). A projector that takes HDR10 refused the 3D mode of an HDR10 picture with "3D settings are
 * not supported in HDR video": an EDID says what a display takes in 2D, and nothing that a display
 * sends tells whether it takes HDR in 3D. So, until "Check this setup" has found it on that display
 * (its card "3D: HDR": a short HDR 3D clip in the display's 3D layout, and the user says what it
 * showed; kept for each display by the make and model of its EDID, HdrIn3D), Automatic sends SDR, the
 * form that every 3D display shows, as 3D Blu-ray discs are; in BT.2020 where the display declares
 * BT.2020 in its EDID and the driver can send it (an HDR film's colours are BT.2020, and the colour
 * space is part of every SDR signal, not of HDR: no HDR signalling goes out), else in BT.709, which
 * every display takes (CWinSystemGbmGLESContext::SdrMappedContainer() decides it). Where the check
 * found that the display shows HDR in 3D, Automatic sends HDR there; where it found that it does not,
 * SDR. The others ask for HDR (for a display that takes HDR in 3D), SDR in BT.2020 or SDR in BT.709
 * for every HDR video in 3D, whatever the check found.
 */

//! The values of videoscreen.hades3dcolour
enum class Choice
{
  AUTOMATIC = 0,
  HDR = 1, //!< HDR as the video is: HDR10 (PQ), HLG for an HLG video, Dolby Vision rebuilt as HDR10
  SDR_BT2020 = 2, //!< mapped to SDR, in BT.2020
  SDR_BT709 = 3, //!< mapped to SDR, in BT.709
};

constexpr Choice ChoiceOfSetting(int value)
{
  return value == 1   ? Choice::HDR
         : value == 2 ? Choice::SDR_BT2020
         : value == 3 ? Choice::SDR_BT709
                      : Choice::AUTOMATIC;
}

constexpr const char* ChoiceName(Choice choice)
{
  switch (choice)
  {
    case Choice::HDR:
      return "HDR";
    case Choice::SDR_BT2020:
      return "SDR in BT.2020";
    case Choice::SDR_BT709:
      return "SDR in BT.709";
    default:
      return "Automatic";
  }
}

/*!
 * \brief What "Check this setup" found of HDR in 3D on a display (its card "3D: HDR"), kept for each
 *        display by the make and model of its EDID (GBM::DISPLAY_MODES::Key()) in HDR_IN_3D_FILE, as
 *        the mode of the menus of each display is (DisplayModeMemory.h): lines of "key<TAB>value",
 *        the value "hdr" (the display showed HDR in 3D), "sdr" (it did not) or "told" (not checked,
 *        and the user was told once of the check). The add-on writes the answers; Kodi writes "told".
 */
enum class HdrIn3D
{
  NOT_CHECKED,
  WORKS, //!< the display showed HDR in 3D
  REFUSED, //!< it did not (no 3D, no picture, or no HDR)
};

inline constexpr const char* HDR_IN_3D_FILE = "special://profile/hades-3d-hdr.txt";
inline constexpr const char* HDR_IN_3D_TOLD = "told";

constexpr HdrIn3D HdrIn3DOf(std::string_view kept)
{
  return kept == "hdr" ? HdrIn3D::WORKS : kept == "sdr" ? HdrIn3D::REFUSED : HdrIn3D::NOT_CHECKED;
}

/*!
 * \brief Whether an HDR picture of a 3D video goes out as SDR on an output that takes its HDR
 * \param display what Check this setup found of HDR in 3D on the display that plays it
 *
 * The choice for 3D is about 3D video, so it stands for "Play HDR videos as SDR" there. Automatic:
 * HDR only where the check found that the display shows HDR in 3D. (The user's choice for the video
 * itself, "As SDR", stands for both: the caller asks it first.)
 */
constexpr bool AsSdr(Choice choice, HdrIn3D display)
{
  return choice == Choice::AUTOMATIC ? display != HdrIn3D::WORKS : choice != Choice::HDR;
}

//! The choice sends HDR 3D video as SDR on this display (AsSdr())
constexpr bool ChoosesSdr(Choice choice, HdrIn3D display)
{
  return AsSdr(choice, display);
}

//! Why Automatic sends what it sends, for kodi.log
constexpr const char* AutomaticWhy(HdrIn3D display)
{
  switch (display)
  {
    case HdrIn3D::WORKS:
      return "HDR: Check this setup found that this display shows HDR in 3D";
    case HdrIn3D::REFUSED:
      return "SDR: Check this setup found that this display shows no HDR in 3D";
    default:
      return "SDR, the form that every 3D display shows: whether this display shows HDR in 3D has "
             "not been checked (Check this setup, \"3D: HDR\"), and nothing that a display sends "
             "tells it";
  }
}

/*!
 * \brief The container of an HDR picture of a 3D video mapped to SDR (KODI::UTILS::SDRWIDE: 0
 *        BT.709, 1 BT.2020, 2 DCI-P3 (D65))
 * \param gamutSetting videoscreen.hadessdrhdrgamut
 *
 * Automatic asks for BT.2020, which SdrMappedContainer() gives only where the display declares
 * BT.2020 in its EDID and the driver can send it, else BT.709.
 */
constexpr int Container(Choice choice, int gamutSetting)
{
  return choice == Choice::SDR_BT2020  ? 1
         : choice == Choice::SDR_BT709 ? 0
         : choice == Choice::AUTOMATIC ? 1
                                       : gamutSetting;
}

/*!
 * \brief Whether the user is told, as an HDR 3D video goes out as SDR at Automatic on a display that
 *        takes HDR, that HDR in 3D can be checked there (once a display: told is what was kept)
 */
constexpr bool TellsOfCheck(Choice choice, HdrIn3D display, bool told)
{
  return choice == Choice::AUTOMATIC && display == HdrIn3D::NOT_CHECKED && !told;
}

/*!
 * \brief What the player information says of how an HDR 3D video went out (hades.out.stereo3dby)
 * \param hdrVideo the video is HDR (the choice is about HDR video only)
 * \param had what was chosen went out
 */
constexpr const char* ByCode(Choice choice, HdrIn3D display, bool hdrVideo, bool had)
{
  if (!hdrVideo)
    return "";
  if (choice == Choice::AUTOMATIC)
    return display == HdrIn3D::WORKS     ? "hdrworks"
           : display == HdrIn3D::REFUSED ? "nohdr"
                                         : "notchecked";
  return had ? "chosen" : "notpossible";
}

//! The ways of Kodi of showing a 3D picture that put both eyes into one picture, each eye drawn
//! through a mask (the colours of anaglyph glasses, squares of the screen)
//! (Hades: not interlaced, which the window system of GBM, the one Hades is built with, draws as
//! over/under and interleaves as the frame goes out: CRenderSystemBase::DrawsInterlacedAsTopAndBottom())
constexpr bool MixesEyes(RenderStereoMode mode)
{
  return mode == RenderStereoMode::ANAGLYPH_RED_CYAN ||
         mode == RenderStereoMode::ANAGLYPH_GREEN_MAGENTA ||
         mode == RenderStereoMode::ANAGLYPH_YELLOW_BLUE || mode == RenderStereoMode::CHECKERBOARD ||
         mode == RenderStereoMode::HARDWAREBASED;
}

constexpr bool SplitsEyes(RenderStereoMode mode)
{
  return mode == RenderStereoMode::SPLIT_HORIZONTAL || mode == RenderStereoMode::SPLIT_VERTICAL ||
         mode == RenderStereoMode::INTERLACED;
}

/*!
 * \brief Hades: whether a picture may go out natively (native Dolby Vision, or HDR over the tunnel
 *        of HDR10Tunnel.h) in this 3D mode of the window
 *
 * Native output draws one picture into the whole frame that goes out, at the place Kodi gives it
 * in the eye it draws. Where the window is split between the eyes (the GUI side by side or top and
 * bottom, interlaced drawn top and bottom), a 2D video is drawn once in each eye (PlainEyePlace()),
 * which native output cannot do: its picture would go into the left or top eye only, with nothing
 * but the GUI in the other, and a display in a 3D mode takes no Dolby Vision. There, the picture
 * goes Kodi's ordinary way or the bridge's own ways into the window, which draw it in each eye. A
 * 3D video never goes out natively anyway (NativeDVEligible(), HDR10_TUNNEL::PictureTaken()). The
 * modes that mix the eyes draw a 2D video whole, once, as without 3D: not refused here.
 */
constexpr bool NativeOutputTakes(RenderStereoMode mode)
{
  return !SplitsEyes(mode);
}

/*!
 * \brief Whether the bridge draws a 3D picture (whose layout is one it can cut: Packing)
 * \param noPicture its base layer is no picture by itself (Dolby Vision profile 5, and 20 with
 *        compatibility 0): shown as it is its colours are wrong, so the bridge draws it whatever
 *        the way of showing it (in a way that mixes the eyes, the view of the left eye alone, in
 *        2D: the bridge's copy into the window takes no mask)
 *
 * Any other picture where the eyes are not mixed, as the same picture in 2D is: the rules of 2D then
 * decide whether and how it is drawn (HDR passed through where the display takes it; mapped to SDR
 * by the tone mapping method of the video, the reference method of the bridge by default, by Kodi's
 * shaders with Kodi's own methods), in Automatic too, so that a 3D video is never mapped otherwise
 * than in 2D. (Automatic with BT.709 kept Kodi's own tone mapping for 3D at first, which is not the
 * default of 2D.) Where the eyes are mixed, Kodi's own way, which draws through the masks.
 */
constexpr bool BridgeTakes(bool noPicture, RenderStereoMode mode)
{
  return noPicture || !MixesEyes(mode);
}

//! How the two views of a 3D picture lie in it: the layouts that Kodi draws each eye from a half
//! of (GetFlagsStereoMode(): CONF_FLAGS_STEREO_MODE_SBS, CONF_FLAGS_STEREO_MODE_TAB)
enum class Packing
{
  NONE,
  SIDE_BY_SIDE,
  TOP_AND_BOTTOM,
};

//! The packing of a picture by its stereo mode, in the words of Matroska as Kodi has them
constexpr Packing PackingOf(std::string_view mode)
{
  if (mode == "left_right" || mode == "right_left")
    return Packing::SIDE_BY_SIDE;
  if (mode == "top_bottom" || mode == "bottom_top")
    return Packing::TOP_AND_BOTTOM;
  return Packing::NONE;
}

/*!
 * \brief Whether a picture of this stereo mode is one of a 3D video: not one without a stereo mode,
 *        nor one that says it is 2D, "mono", as Kodi has it (CStereoscopicsManager,
 *        GetFlagsStereoMode(): drawn whole, the display left in 2D)
 *
 * Such is the base view alone of a stream of two views whose decoder of both was given up, its 3D
 * gone back to 2D where the processor could not keep up (KODI::MULTIVIEW::BASE_ONLY_STEREO_MODE): it
 * is the same picture as that of the stream played in 2D from its start, and goes to the Dolby
 * Vision bridge as that one does. Taken for a 3D picture, it went nowhere: a Dolby Vision 3D film of
 * profile 20 showed its base layer in IPT-PQ-c2 as it is (green and purple).
 */
constexpr bool IsStereo(std::string_view mode)
{
  return !mode.empty() && mode != "mono";
}

//! The size of one view of a picture of width x height (the whole picture where it is not packed)
struct Size
{
  int width = 0;
  int height = 0;
};

constexpr Size ViewSize(Packing packing, int width, int height)
{
  return packing == Packing::SIDE_BY_SIDE     ? Size{width / 2, height}
         : packing == Packing::TOP_AND_BOTTOM ? Size{width, height / 2}
                                              : Size{width, height};
}

/*!
 * \brief Whether each view of a packed picture can be cut out for the bridge: two views of even
 *        sizes (a view of 4:2:0 begins and ends on a chroma sample), each within the largest picture
 *        the bridge takes in (maxWidth x maxHeight, DVBRIDGE::SOURCE_MAX_WIDTH and _HEIGHT)
 */
constexpr bool ViewsFit(Packing packing, int width, int height, int maxWidth, int maxHeight)
{
  if (packing == Packing::NONE || width < 4 || height < 4)
    return false;
  const Size view = ViewSize(packing, width, height);
  const bool exact = packing == Packing::SIDE_BY_SIDE ? width % 4 == 0 && height % 2 == 0
                                                      : height % 4 == 0 && width % 2 == 0;
  return exact && view.width <= maxWidth && view.height <= maxHeight;
}

//! A rectangle from the top left, as Kodi's renderer gives the part of the picture it shows and
//! where (CRect)
struct Rect
{
  float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

//! One part of a draw: what of one view is drawn, and where
struct Part
{
  int view = 0; //!< 0 the left or top half of the picture, 1 the right or bottom one
  int x = 0, y = 0; //!< where that view begins in the picture
  Size size; //!< ... and its size
  Rect source; //!< the part of the view that is drawn, in the view's own pixels
  Rect dest; //!< where it goes, as Kodi gave the destination (the place in the eye)
};

/*!
 * \brief The parts of one draw of a packed picture: the part of the picture that Kodi shows
 *        (source) cut at the seam between its views, each part with the part of the destination
 *        that it fills
 * \return how many parts (0 where there is nothing to draw, or the picture is not packed): one in
 *         the place of an eye (Kodi takes that eye's half), two where Kodi shows the whole
 *         picture (a 3D video without a 3D way of showing it: both views side by side as they are)
 */
inline int Parts(
    Packing packing, int width, int height, const Rect& source, const Rect& dest, Part out[2])
{
  if (packing == Packing::NONE || width < 2 || height < 2 || !(source.x2 > source.x1) ||
      !(source.y2 > source.y1) || !(dest.x2 > dest.x1) || !(dest.y2 > dest.y1))
    return 0;
  const bool sideBySide = packing == Packing::SIDE_BY_SIDE;
  const Size size = ViewSize(packing, width, height);
  const float seam = static_cast<float>(sideBySide ? size.width : size.height);
  const float s1 = sideBySide ? source.x1 : source.y1;
  const float s2 = sideBySide ? source.x2 : source.y2;
  const float d1 = sideBySide ? dest.x1 : dest.y1;
  const float d2 = sideBySide ? dest.x2 : dest.y2;
  const float scale = (d2 - d1) / (s2 - s1);
  // (less than a hundredth of a pixel of a view is none of it: the half that Kodi takes ends on the
  // seam exactly)
  constexpr float NOTHING = 0.01f;
  int count = 0;
  for (int view = 0; view < 2; ++view)
  {
    const float from = view == 0 ? s1 : std::max(s1, seam);
    const float to = view == 0 ? std::min(s2, seam) : s2;
    if (!(to - from > NOTHING))
      continue;
    Part& part = out[count++];
    part.view = view;
    part.size = size;
    part.x = sideBySide && view ? size.width : 0;
    part.y = !sideBySide && view ? size.height : 0;
    const float origin = view ? seam : 0.0f;
    const float dFrom = d1 + (from - s1) * scale;
    const float dTo = to == s2 ? d2 : d1 + (to - s1) * scale;
    part.source = source;
    part.dest = dest;
    if (sideBySide)
    {
      part.source.x1 = from - origin;
      part.source.x2 = to - origin;
      part.dest.x1 = dFrom;
      part.dest.x2 = dTo;
    }
    else
    {
      part.source.y1 = from - origin;
      part.source.y2 = to - origin;
      part.dest.y1 = dFrom;
      part.dest.y2 = dTo;
    }
  }
  return count;
}

/*!
 * \brief The place of a part in the window: its destination (in the coordinates of the eye that
 *        Kodi draws, from its top left) cut to that eye (eyeWidth x eyeHeight; the source cut by
 *        the same part), then moved to where that eye lies in the window (originX, originY:
 *        CGraphicContext::StereoCorrection() of the eye's corner; 0 where nothing is split)
 * \return false where nothing of it is within the eye
 *
 * Kodi draws an eye through the viewport of that eye: what it draws past the eye is cut away there.
 * The bridge draws into the window, so the eye's edge is the edge here (a zoomed picture would
 * otherwise reach into the other eye).
 */
inline bool EyePlace(
    Rect& source, Rect& dest, float eyeWidth, float eyeHeight, float originX, float originY)
{
  if (!(dest.x2 > dest.x1) || !(dest.y2 > dest.y1) || !(source.x2 > source.x1) ||
      !(source.y2 > source.y1) || !(eyeWidth > 0) || !(eyeHeight > 0))
    return false;
  if (dest.x1 >= eyeWidth || dest.y1 >= eyeHeight || dest.x2 <= 0 || dest.y2 <= 0)
    return false;
  const float perX = (source.x2 - source.x1) / (dest.x2 - dest.x1);
  const float perY = (source.y2 - source.y1) / (dest.y2 - dest.y1);
  if (dest.x1 < 0)
  {
    source.x1 -= dest.x1 * perX;
    dest.x1 = 0;
  }
  if (dest.y1 < 0)
  {
    source.y1 -= dest.y1 * perY;
    dest.y1 = 0;
  }
  if (dest.x2 > eyeWidth)
  {
    source.x2 -= (dest.x2 - eyeWidth) * perX;
    dest.x2 = eyeWidth;
  }
  if (dest.y2 > eyeHeight)
  {
    source.y2 -= (dest.y2 - eyeHeight) * perY;
    dest.y2 = eyeHeight;
  }
  dest.x1 += originX;
  dest.x2 += originX;
  dest.y1 += originY;
  dest.y2 += originY;
  return true;
}

/*!
 * \brief The place of a picture of a 2D video where Kodi splits the window between the eyes
 *        (SplitsEyes(): the GUI side by side or top and bottom, as for AR glasses) and draws the
 *        picture once for each eye: cut to that eye in the eye's own coordinates (EyePlace() with
 *        no origin), and the shift that takes it to where that eye lies in the window (originX,
 *        originY: CGraphicContext::StereoCorrection() of the eye's corner)
 * \return false where nothing of it is within the eye; true, with nothing changed and no shift,
 *         where the window is not split or no eye is being drawn
 *
 * The bridge places a picture in the window's pixels (DVBRIDGE::PlaceConversion()) and copies it
 * where it was placed. Kodi gives the same destination for both eyes, in the coordinates of the
 * eye, and moves the right one through its viewport, which the bridge does not draw through: placed
 * as given, the right eye's picture went into the left eye again and the right eye stayed black.
 * Placed in the eye's coordinates and moved as it is copied, the picture is drawn once (the right
 * eye asks for the same place again) and shown in both.
 */
inline bool PlainEyePlace(RenderStereoMode mode,
                          RenderStereoView view,
                          Rect& source,
                          Rect& dest,
                          float eyeWidth,
                          float eyeHeight,
                          float originX,
                          float originY,
                          float& shiftX,
                          float& shiftY)
{
  shiftX = 0.0f;
  shiftY = 0.0f;
  if (!SplitsEyes(mode) || view == RenderStereoView::OFF)
    return true;
  if (!EyePlace(source, dest, eyeWidth, eyeHeight, 0.0f, 0.0f))
    return false;
  shiftX = originX;
  shiftY = originY;
  return true;
}

//! What one draw of the bridge is of a frame, for the GPU timer of a picture rebuilt from Dolby
//! Vision (CDVConvertStep): a picture of a 3D video is drawn in two or more draws (an eye each),
//! and the frame's time is that of all of them
enum class Role
{
  NONE, //!< no picture of a 3D video: as before
  ALONE, //!< the only draw of the frame
  FIRST, //!< the first of more: the timer begins, the level of the step-down is taken
  MIDDLE, //!< between: neither
  LAST, //!< the last: the timer ends; the level of the first stays
  SKIPPED, //!< nothing is drawn: the right eye where the eyes are mixed (BridgeTakes())
};

/*!
 * \param view the eye that Kodi draws now (CGraphicContext::GetStereoView())
 * \param part which part of this draw (Parts()), of parts
 */
constexpr Role RoleOf(RenderStereoMode mode, RenderStereoView view, int part, int parts)
{
  if (MixesEyes(mode) && view == RenderStereoView::RIGHT)
    return Role::SKIPPED;
  const bool split = SplitsEyes(mode) && view != RenderStereoView::OFF;
  const bool first = part == 0 && (!split || view == RenderStereoView::LEFT);
  const bool last = part == parts - 1 && (!split || view == RenderStereoView::RIGHT);
  return first && last ? Role::ALONE : first ? Role::FIRST : last ? Role::LAST : Role::MIDDLE;
}

constexpr bool TimerBegins(Role role)
{
  return role == Role::NONE || role == Role::ALONE || role == Role::FIRST;
}

constexpr bool TimerEnds(Role role)
{
  return role == Role::NONE || role == Role::ALONE || role == Role::LAST;
}

} // namespace STEREO3D
} // namespace UTILS
} // namespace KODI
