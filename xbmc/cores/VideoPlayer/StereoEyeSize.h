/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string_view>

namespace KODI::STEREO_EYE
{
//! The widest and the narrowest picture of one eye of the 3D films released, at any resolution:
//! 2.39:1 and 1.43:1 (IMAX) are within these, with room
inline constexpr double MAX_SIDE_BY_SIDE_EYE = 2.6;
inline constexpr double MIN_TOP_AND_BOTTOM_EYE = 1.3;

inline bool SideBySide(std::string_view mode)
{
  return mode == "left_right" || mode == "right_left";
}

inline bool TopAndBottom(std::string_view mode)
{
  return mode == "top_bottom" || mode == "bottom_top";
}

/*!
 * \brief The layout of a video with its two views the other way round, for a film made or marked so
 *        ("Invert stereoscopic 3D mode (flip eyes)", CVideoSettings::m_StereoInvert)
 *
 * Kodi inverted only the layout that the user had set for the video by hand: for one that the file, its
 * name or the decoder gives (MVC and MV-HEVC too) the setting did nothing.
 * \return the same for a layout without another way round, 2D for one
 */
inline std::string_view Inverted(std::string_view mode)
{
  constexpr std::string_view LAYOUTS[][2]{
      {"left_right", "right_left"},
      {"top_bottom", "bottom_top"},
      {"checkerboard_lr", "checkerboard_rl"},
      {"row_interleaved_lr", "row_interleaved_rl"},
      {"col_interleaved_lr", "col_interleaved_rl"},
      {"block_lr", "block_rl"},
  };
  for (const auto& layout : LAYOUTS)
  {
    if (mode == layout[0])
      return layout[1];
    if (mode == layout[1])
      return layout[0];
  }
  return mode;
}

/*!
 * \brief Whether the one eye that is shown of a 3D film has to stay the one it is, whatever the setting
 *        above says: the metadata that its picture is made with are those of that eye
 *
 * A Dolby Vision film whose two views are coded apart (MV-HEVC, profile 20) has an RPU for each, and the
 * one of the base view is read. Both views side by side in one coded frame share theirs: either will do.
 * \param coded how the stream is coded (CDVDStreamInfo::stereo_mode)
 */
inline bool EyeOfItsMetadata(std::string_view coded, bool dolbyVision, bool oneEye)
{
  return dolbyVision && oneEye && (coded == "block_lr" || coded == "block_rl");
}

/*!
 * \brief The display size of a picture of two views is the size of one eye: the renderer takes its
 *        aspect for the eye's (CBaseRenderer::ManageRenderArea()). That holds for a half frame of
 *        side by side or top and bottom, for a container that gives the size of one eye, and for
 *        the views that Hades puts side by side itself (a sample aspect halved, MultiviewChoice.h).
 *        A full frame given the size of the whole frame made each eye twice as wide (side by side)
 *        or half as wide (top and bottom) as it is. An eye wider or narrower than any 3D film is
 *        such a frame: its size is halved, in the direction of the two views.
 * \return true where the size was changed
 */
inline bool FullFrameEye(std::string_view stereoMode,
                         unsigned int& displayWidth,
                         unsigned int& displayHeight)
{
  if (displayWidth == 0 || displayHeight == 0)
    return false;
  const double eye = static_cast<double>(displayWidth) / displayHeight;
  if (SideBySide(stereoMode) && eye > MAX_SIDE_BY_SIDE_EYE)
  {
    displayWidth /= 2;
    return true;
  }
  if (TopAndBottom(stereoMode) && eye < MIN_TOP_AND_BOTTOM_EYE)
  {
    displayHeight /= 2;
    return true;
  }
  return false;
}
} // namespace KODI::STEREO_EYE
