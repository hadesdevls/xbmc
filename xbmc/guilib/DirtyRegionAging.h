/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/RenderSystemTypes.h"

/*!
 * \brief Hades: the dirty regions of the GUI age once a presented frame, also in a 3D output
 *
 * CGUIWindowManager::Render() ages the marked regions when the frame before was presented, and then
 * draws where a region marked within the age of the buffer (and one more) says so. In a 3D output it
 * is called once for each eye (KODI::RENDERING::STEREO_VIEWS::ForEachView()), and the left eye's call
 * says the frame was presented: the right eye's call aged them a second time in the same frame. A
 * region that the left eye still drew from could then be too old for the right eye, which kept what
 * the buffer had from an older frame: that frame went to the screen with the GUI of the frame before
 * in the right eye, and stayed there while nothing else changed (the pointer of the mouse left where
 * it was a few frames before, Ryudoadema, 1.2.1). Both eyes of a frame now draw from the same regions:
 * only the call that starts a frame ages them.
 */
namespace KODI::GUILIB::DIRTY_REGION_AGING
{

//! \brief Whether a call of Render() in this view starts a frame (no 3D, or the first eye): only
//!        such a call ages the regions and forgets that the frame before was presented
constexpr bool StartsFrame(RenderStereoView view)
{
  return view != RenderStereoView::RIGHT;
}

} // namespace KODI::GUILIB::DIRTY_REGION_AGING
