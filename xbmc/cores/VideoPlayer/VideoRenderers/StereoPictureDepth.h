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
#include <cmath>

/*!
 * \file
 * \brief Hades: the depth of a whole 3D picture (the setting videoplayer.hades3ddepth): the picture of
 *        each eye is moved to one side, half of the way each, so that all of the film comes nearer or
 *        goes farther. Nothing of Kodi is here: a host test runs it.
 *
 * Why: how far a thing is seen depends on the distance between its two pictures as they lie on the
 * screen. The film gives it as a share of the width, so on a wide screen all of it moves behind the
 * plane that its makers chose, and on a small one it comes together. A film can also come with its two
 * pictures badly placed.
 *
 * Where one eye's picture is moved to a side, that eye has nothing to see at the other one. Nothing is
 * made up there, no picture is enlarged to cover it, and it is not left black in one eye alone, which
 * the eyes would fight over: both eyes lose the same strip at each side, half of the move, at most a
 * hundredth of the width. All that is left is seen by both, in the same frame. The move is of whole pixels of
 * the output, so a picture drawn one pixel to one stays so.
 */
namespace KODI::STEREODEPTH
{

//! The setting goes from minus this (farther) to this (nearer), in thousandths of the width of the picture. With 2 %
//! more behind the screen than the film has, what the film shows at infinity is still within the distance between
//! two eyes on a screen 1.5 m wide; the same 2 % is the most in front of the screen that a subtitle is brought to
//! (PlannerParams::comfort)
constexpr int PICTURE_DEPTH_LIMIT = 20;

//! The value of the setting as a crossed disparity: a share of the width of the picture, more is nearer
constexpr float PictureDepth(int setting)
{
  return static_cast<float>(std::clamp(setting, -PICTURE_DEPTH_LIMIT, PICTURE_DEPTH_LIMIT)) / 1000.0f;
}

/*!
 * \brief How far the picture of an eye is moved to the right (to the left where negative), in whole pixels
 *        of the output: 0 where the two eyes are not both shown
 * \param width the width of the picture of an eye as it is drawn
 */
inline float EyeMove(RenderStereoMode mode, RenderStereoView view, float depth, float width)
{
  if (depth == 0.0f || (view != RenderStereoView::LEFT && view != RenderStereoView::RIGHT) ||
      mode == RenderStereoMode::OFF || mode == RenderStereoMode::MONO)
    return 0.0f;
  const float move = std::round(0.5f * depth * width);
  return view == RenderStereoView::LEFT ? move : -move;
}

/*!
 * \brief The picture of an eye moved: what of it is drawn, and where
 * \param sourceX1, sourceX2 of the eye's picture, in its own pixels
 * \param destX1, destX2 where it is drawn, in pixels of the output
 * \return false where nothing changes
 */
inline bool MoveEye(RenderStereoMode mode,
                    RenderStereoView view,
                    float depth,
                    float& sourceX1,
                    float& sourceX2,
                    float& destX1,
                    float& destX2)
{
  const float width = destX2 - destX1;
  const float move = EyeMove(mode, view, depth, width);
  const float cut = std::abs(move);
  if (cut == 0.0f || width <= 4.0f * cut)
    return false;
  const float scale = (sourceX2 - sourceX1) / width;
  sourceX1 += (cut - move) * scale;
  sourceX2 -= (cut + move) * scale;
  destX1 += cut;
  destX2 -= cut;
  return true;
}

} // namespace KODI::STEREODEPTH
