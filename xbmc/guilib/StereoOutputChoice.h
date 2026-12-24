/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/RenderSystemTypes.h"

#include <span>

namespace KODI::GUILIB::STEREO_OUTPUT
{
/*!
 * \brief (Hades) Whether the eyes of a side-by-side layout may be drawn one above the other, so
 * that a display that takes frame packing is sent it (CWinSystem::GetStereoOutputArrangement())
 *
 * Only in the automatic mode ("Same as movie"), where the layout drawn is the video's own and
 * Hades chooses how it goes out: frame packing keeps every line of both eyes, and nothing drawn
 * side by side can be sent as it. A layout that the user chose (the preferred 3D mode, the
 * choice when a 3D video starts, one picked while it plays, a key or a builtin) is drawn and
 * sent as it was chosen: side by side goes out side by side, with the HDMI signal of side by
 * side, also where the display takes frame packing, and stays so through seeks, stream changes
 * and the next video (issue #33).
 * \param wanted the layout to draw, the automatic mode resolved already
 * \param automatic it is the layout of the video, from the automatic mode
 */
constexpr bool MayDrawForFramePacking(RenderStereoMode wanted, bool automatic)
{
  return automatic && wanted == RenderStereoMode::SPLIT_VERTICAL;
}

/*!
 * \brief (Hades) Whether a split mode applied is said as frame packing: over/under drawn in place
 * of side by side because the display takes frame packing. The notification of the mode says
 * what goes to the display: "Over / Under" made users take a full side-by-side video for one
 * detected as over/under (issue #33).
 * \param applied the layout drawn
 * \param wanted the layout of the automatic mode, before the window system chose how to draw it
 */
constexpr bool DrawnForFramePacking(RenderStereoMode applied, RenderStereoMode wanted)
{
  return applied == RenderStereoMode::SPLIT_HORIZONTAL &&
         wanted == RenderStereoMode::SPLIT_VERTICAL;
}

/*!
 * \brief (Hades) Whether the mode in use is still over/under drawn for frame packing after a change
 * of the setting of the mode (CStereoscopicsManager::OnSettingChanged()). A change that
 * SetStereoMode() made keeps what it decided for as long as that mode is in use, so that the
 * notification, the list of 3D modes, the setting and JSON-RPC all name it the same way. A change
 * from anywhere else (the list of the setting, JSON-RPC) is the mode it is. It was kept for the
 * notification alone: every later reader named the mode of a side-by-side video "Over / Under"
 * (issue #33).
 * \param drawnForFramePacking what SetStereoMode() decided for the mode that it set
 * \param fromSetStereoMode the change was made by SetStereoMode()
 */
constexpr bool KeptForFramePacking(bool drawnForFramePacking, bool fromSetStereoMode)
{
  return drawnForFramePacking && fromSetStereoMode;
}

/*!
 * \brief (Hades) The entry of the list of 3D modes ("Select stereoscopic 3D mode") that stands for
 * the mode in use: the one preselected, and the one kept when the list is closed without a choice.
 * Over/under drawn for frame packing is the automatic mode's entry ("Same as movie", named with the
 * output): the video is side by side. "Over / Under" preselected made a side-by-side video look
 * detected as over/under (issue #33), and picked, or kept by closing the list, it turned the
 * automatic mode into a choice of over/under by the user. Every other mode is its own entry.
 * (Hades, 1.3.1) So is every mode that the automatic mode set: where the driver refused frame
 * packing, the automatic mode draws a side-by-side video side by side, and the list preselected
 * "Left/Right" (issue #33, Khazar321): the automatic mode looked replaced by a choice, and "Same as
 * movie" picked there changed nothing. It is the entry preselected now, named with the output and
 * with the refusal (CStereoscopicsManager::GetStereoModeByUserChoice()), and picking it tries
 * frame packing again (CWinSystem::RetryRefusedStereoOutput()).
 * \param inUse the mode in use (the setting of the mode)
 * \param drawnForFramePacking it is over/under drawn for frame packing
 * \param automatic it is the mode that the automatic mode set (SetStereoMode() with AUTO), and
 *        nothing set the setting since
 */
constexpr RenderStereoMode EntryOfModeInUse(RenderStereoMode inUse,
                                            bool drawnForFramePacking,
                                            bool automatic = false)
{
  return automatic || (inUse == RenderStereoMode::SPLIT_HORIZONTAL && drawnForFramePacking)
             ? RenderStereoMode::AUTO
             : inUse;
}

/*!
 * \brief (Hades) How the automatic mode ("Same as movie") is named among the choices of a 3D mode (the list
 * of 3D modes, the choice when a 3D video starts), so that the name says what goes out. Kodi's rule of the
 * mode is kept: a side-by-side video goes out as frame packing where the display takes frame packing
 * (MayDrawForFramePacking(), CWinSystem::GetStereoOutputArrangement()). "Same as movie (Frame packing)" was
 * read as if the file were frame packing, and "Same as movie (Side by side)" as if it went out side by side
 * (issue #33, Khazar321 with 1.3.1, whose chain declares frame packing only):
 *  - in use, and drawn for frame packing: SENT_AS_FRAME_PACKING ("sent to the display as frame packing");
 *  - in use otherwise: OUTPUT, the mode as it goes out (LabelOfOutput(), as before);
 *  - not in use, for a side-by-side video: MOVIE_FRAME_PACKING_IF_TAKEN, its layout and "sent as frame
 *    packing if the display takes it" (which it is is known once the resolution of the video is set);
 *  - not in use otherwise: MOVIE, the layout of the video, where the choice names it (as before).
 * \param movie the layout of the video (GetStereoModeOfPlayingVideo())
 * \param inUse the automatic mode is the mode in use (EntryOfModeInUse() is AUTO)
 * \param drawnForFramePacking the mode in use is over/under drawn for frame packing
 */
enum class AutomaticName
{
  MOVIE,
  MOVIE_FRAME_PACKING_IF_TAKEN,
  OUTPUT,
  SENT_AS_FRAME_PACKING,
};

constexpr AutomaticName NameOfAutomatic(RenderStereoMode movie, bool inUse, bool drawnForFramePacking)
{
  if (inUse)
    return drawnForFramePacking ? AutomaticName::SENT_AS_FRAME_PACKING : AutomaticName::OUTPUT;
  return MayDrawForFramePacking(movie, true) ? AutomaticName::MOVIE_FRAME_PACKING_IF_TAKEN
                                             : AutomaticName::MOVIE;
}

/*!
 * \brief (Hades) Whether a choice of a 3D mode by the user tries again what the driver refused for
 *        the 3D output (frame packing, a half layout's mode or InfoFrame): every choice of a 3D
 *        mode, the automatic one too; not 2D, nor off
 *
 * A refusal lasts until the eyes are next drawn other than split (CWinSystemGbm::CheckStereoOutput()),
 * so that a video does not try again what was refused every time its resolution is set; a choice of
 * the user is a reason to try again (issue #33).
 */
constexpr bool ChoiceRetriesRefused(RenderStereoMode chosen)
{
  return chosen != RenderStereoMode::OFF && chosen != RenderStereoMode::MONO &&
         chosen != RenderStereoMode::UNDEFINED;
}

/*!
 * \brief (Hades) The shift of each eye's interface over a 3D video, in front of what the picture
 * shows (CGraphicContext::SetGuiDepthOverVideo()), as "Stereoscopic 3D effect strength"
 * (lookandfeel.stereostrength) has it: 0 none, as the setting says its zero does ("disables the
 * stereoscopic 3D effect of the GUI"); its default, 5, and above, the whole of it (which never comes
 * nearer than a comfortable reading, CPlanner); in between, that share. The setting was not asked:
 * the interface came forward over a 3D video at any value, also at 0.
 * \param pixels the shift measured for the interface
 * \param strength the setting's value, 0 to 10
 */
constexpr float GuiDepthOverVideo(float pixels, int strength)
{
  constexpr int WHOLE = 5;
  const int share = strength < 0 ? 0 : (strength > WHOLE ? WHOLE : strength);
  return pixels * static_cast<float>(share) / static_cast<float>(WHOLE);
}

/*!
 * \brief (Hades) The layout drawn for a mode asked for: side by side with each eye whole
 * (SPLIT_VERTICAL_FULL, which says how it goes out) is drawn side by side; every other is drawn as
 * it is (the automatic mode is resolved before)
 */
constexpr RenderStereoMode DrawnFor(RenderStereoMode asked)
{
  return asked == RenderStereoMode::SPLIT_VERTICAL_FULL ? RenderStereoMode::SPLIT_VERTICAL : asked;
}

/*!
 * \brief (Hades) Whether a frame holds two whole pictures side by side: one at least three times as
 * wide as it is tall (3840x1080, 3840x1200, 5120x1440, 7680x2160)
 *
 * Each half of it is an eye of its own shape, shown as it is: AR glasses show each half to one eye,
 * and a display that takes 7680x2160 side by side does the same. A half of an ordinary frame (side
 * by side (half)) is stretched by the display to the whole width, which is why the eyes of side by
 * side are drawn with pixels twice as wide (CGraphicContext::GetResInfo()); in such a frame they are
 * drawn with the frame's own. No ordinary picture is that wide (2.76:1, the widest film format, is
 * less), so a frame of such a mode is one for two pictures.
 */
constexpr bool WholeEyesFrame(int width, int height)
{
  return height > 0 && width >= 3 * height;
}

//! (Hades) The size of a 2D mode of the display (ShowsTwoPictures())
struct FrameSize
{
  int width{0};
  int height{0};
};

/*!
 * \brief (Hades) Whether the display shows two pictures side by side by itself, one to each eye: every
 * 2D mode that it names is a frame of two whole pictures (WholeEyesFrame()), and it does not say that
 * it takes stereoscopic 3D
 *
 * AR glasses switched to 3D come back as another display, whose EDID names that one frame (3840x1080,
 * 3840x1200) and no 3D: each half of it goes to one eye. On such a display nothing drawn across the
 * frame is seen whole: the menus, and a 2D video, are cut in two, one half to each eye. A display that
 * also shows 2D names modes of an ordinary shape next to such a frame (a 32:9 monitor names 16:9 and
 * older modes too, a TV that takes 7680x2160 names 3840x2160), and a 3D TV or projector says that it
 * takes 3D: none of them is taken for one. The second view of a 3D video (the automatic setting of the
 * two views, KODI::MULTIVIEW::Allowed()) and the interface side by side
 * (CStereoscopicsManager::SetStereoMode(), OnTwoPictureDisplay()) follow it.
 * \param modes the sizes of the display's 2D modes
 * \param takesStereo the display says that it takes stereoscopic 3D (CWinSystem::HasStereoDisplay())
 */
constexpr bool ShowsTwoPictures(std::span<const FrameSize> modes, bool takesStereo)
{
  if (takesStereo || modes.empty())
    return false;
  for (const FrameSize& mode : modes)
  {
    if (!WholeEyesFrame(mode.width, mode.height))
      return false;
  }
  return true;
}

/*!
 * \brief (Hades) The layout drawn on a display that shows two pictures (ShowsTwoPictures()), where the
 * setting lets the interface follow it (videoscreen.hadestwopictures): no 3D (off) is drawn side by
 * side, so that each eye sees the whole interface, and a 2D video whole, each eye whole in its half;
 * the automatic mode ("Same as movie") draws a 3D video side by side too, the one layout that such a
 * display shows (each eye is cut from the video by the video's own layout, whatever the layout it is
 * drawn in). A mode that the user chose is drawn as chosen (another 3D mode, 2D of one view).
 * \param drawn the layout that would be drawn
 * \param twoPictures the display shows two pictures and the setting lets the interface follow it
 * \param automatic the layout is the one of the automatic mode
 */
constexpr RenderStereoMode OnTwoPictureDisplay(RenderStereoMode drawn,
                                               bool twoPictures,
                                               bool automatic)
{
  if (!twoPictures)
    return drawn;
  if (drawn == RenderStereoMode::OFF ||
      (automatic && drawn == RenderStereoMode::SPLIT_HORIZONTAL))
    return RenderStereoMode::SPLIT_VERTICAL;
  return drawn;
}

/*!
 * \brief (Hades) The way of drawing the menus once a playback stopped, where 3D is turned off then
 * (videoplayer.quitstereomodeonstop): no 3D as the stereoscopics manager draws it
 * (OnTwoPictureDisplay()), side by side on a display that shows two pictures.
 * CGraphicContext::SetFullScreenVideo() sets it with the resolution of the menus, and the manager
 * then finds it in use (CStereoscopicsManager::OnPlaybackStopped()). Off set there, on AR glasses in
 * 3D, left the interface across the whole frame, with the manager's mode side by side still, and the
 * next 3D video was drawn in it with no 3D (issue #47).
 * \param twoPictures the display shows two pictures and the setting lets the interface follow it
 */
constexpr RenderStereoMode MenusAfterStop(bool twoPictures)
{
  return OnTwoPictureDisplay(RenderStereoMode::OFF, twoPictures, false);
}

/*!
 * \brief (Hades) Whether the eyes are drawn one above the other: over/under, and interlaced where its
 * lines are interleaved when the frame goes out (CRenderSystemBase::DrawsInterlacedAsTopAndBottom())
 */
constexpr bool DrawnTopAndBottom(RenderStereoMode drawn, bool interlacedAsTopAndBottom)
{
  return drawn == RenderStereoMode::SPLIT_HORIZONTAL ||
         (interlacedAsTopAndBottom && drawn == RenderStereoMode::INTERLACED);
}

/*!
 * \brief (Hades) The part of a frame that one eye is drawn in, as CGraphicContext::GetResInfo() tells
 * it: half the lines one above the other, half the columns side by side, its pixels as the display
 * shows them
 * \tparam Info RESOLUTION_INFO
 * \param flagTopAndBottom, flagSideBySide D3DPRESENTFLAG_MODE3DTB and D3DPRESENTFLAG_MODE3DSBS: set
 *        where the frame is one of a mode with that layout, whose pixels are those of an eye already
 */
template<typename Info>
void EyeOf(Info& info,
           RenderStereoMode drawn,
           bool interlacedAsTopAndBottom,
           unsigned int flagTopAndBottom,
           unsigned int flagSideBySide)
{
  if (DrawnTopAndBottom(drawn, interlacedAsTopAndBottom))
  {
    if ((info.dwFlags & flagTopAndBottom) == 0)
    {
      info.fPixelRatio /= 2;
      info.iBlanking = 0;
      info.dwFlags |= flagTopAndBottom;
    }
    info.iHeight = (info.iHeight - info.iBlanking) / 2;
    info.Overscan.top /= 2;
    info.Overscan.bottom = (info.Overscan.bottom - info.iBlanking) / 2;
    info.iSubtitles = (info.iSubtitles - info.iBlanking) / 2;
  }

  if (drawn == RenderStereoMode::SPLIT_VERTICAL)
  {
    if ((info.dwFlags & flagSideBySide) == 0)
    {
      // (each eye whole in a frame twice as wide, of no 3D layout: its pixels are the frame's)
      if ((info.dwFlags & flagTopAndBottom) != 0 ||
          !WholeEyesFrame(info.iScreenWidth, info.iScreenHeight))
        info.fPixelRatio *= 2;
      info.iBlanking = 0;
      info.dwFlags |= flagSideBySide;
    }
    info.iWidth = (info.iWidth - info.iBlanking) / 2;
    info.Overscan.left /= 2;
    info.Overscan.right = (info.Overscan.right - info.iBlanking) / 2;
  }
}

/*!
 * \brief (Hades) What a calibration made in the part of one eye (EyeOf()) is of the whole frame, as
 * CGraphicContext::SetResInfo() keeps it
 * \param frame the frame's information, with the eye's calibration copied into it already
 * \param eye the eye's information that was calibrated
 */
template<typename Info>
void CalibrationOfEye(Info& frame,
                      const Info& eye,
                      unsigned int flagTopAndBottom,
                      unsigned int flagSideBySide)
{
  if (eye.dwFlags & flagSideBySide)
  {
    frame.Overscan.right = eye.Overscan.right * 2 + eye.iBlanking;
    if ((frame.dwFlags & flagSideBySide) == 0 &&
        ((frame.dwFlags & flagTopAndBottom) != 0 ||
         !WholeEyesFrame(frame.iScreenWidth, frame.iScreenHeight)))
      frame.fPixelRatio /= 2.0f;
  }

  if (eye.dwFlags & flagTopAndBottom)
  {
    frame.Overscan.bottom = eye.Overscan.bottom * 2 + eye.iBlanking;
    frame.iSubtitles = eye.iSubtitles * 2 + eye.iBlanking;
    if ((frame.dwFlags & flagTopAndBottom) == 0)
      frame.fPixelRatio *= 2.0f;
  }
}

/*!
 * \brief (Hades) Whether each eye is given a picture of its own in this mode: any 3D mode but the one
 * that shows a 3D video in 2D
 */
constexpr bool TwoEyes(RenderStereoMode mode)
{
  return mode != RenderStereoMode::OFF && mode != RenderStereoMode::MONO &&
         mode != RenderStereoMode::UNDEFINED;
}

/*!
 * \brief (Hades) Whether a 3D video that starts is going to be shown in 3D, as far as is known before
 * CStereoscopicsManager::OnStreamChange() sets the mode for it: what depends on it is ready with the first
 * picture. Once the mode is set, what it is counts
 * \param now the mode in use
 * \param playback the setting videoplayer.stereoscopicplaybackmode: 0 asks, 1 the preferred mode, 2 in 2D,
 *        and any other leaves the mode as it is
 * \param leaves 3D ends with each video (videoplayer.quitstereomodeonstop)
 */
constexpr bool StartsIn3D(RenderStereoMode now, int playback, RenderStereoMode preferred, bool leaves)
{
  if ((now != RenderStereoMode::OFF && !leaves) || (playback != 1 && playback != 2))
    return TwoEyes(now);
  return playback == 1 && TwoEyes(preferred);
}

/*!
 * \brief (Hades) The eye whose place a view goes to: its own, or the other one's with the eyes swapped
 * (ACTION_STEREO_SWAP_EYES)
 *
 * Active glasses that follow the flashes of the picture (DLP-Link) may take one eye for the other each
 * time they are turned on. Everything drawn is right then, and seen the wrong way round: the film, the
 * subtitles over it and the menus. So the views stay what they are, each with its half of the video and
 * its side of the depth of the subtitles and of the menus, and only the place where each goes is the
 * other one's: the half of the frame, the lines, the colours of an anaglyph (CGraphicContext::
 * StereoCorrection(), CRenderSystemBase::SetStereoMode()). A film whose own two pictures are the wrong way
 * round is another matter, a setting of that film (STEREO_EYE::Inverted()).
 */
constexpr RenderStereoView PlaceOf(RenderStereoView view, bool swapped)
{
  if (!swapped || view == RenderStereoView::OFF)
    return view;
  return view == RenderStereoView::LEFT ? RenderStereoView::RIGHT : RenderStereoView::LEFT;
}
} // namespace KODI::GUILIB::STEREO_OUTPUT
