/*
 *  Copyright (C) 2026-present Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: a bitmap subtitle (PGS, DVB, VobSub) that is kept to its own shape on the screen (aligned to
// the screen with its aspect ratio: COverlay::ALIGN_SCREEN_AR, a subtitle canvas of another shape than
// the video), as it is shown. The pixels of the view are shown as wide as the pixel ratio of the
// resolution says (RESOLUTION_INFO::fPixelRatio: the width of a pixel over its height as it is shown),
// which is 2 for each eye of a 3D output side by side (each eye is drawn into half the width and the
// display stretches it back) and 0.5 top and bottom. The canvas is fitted into the view as it is shown,
// and drawn that much narrower or wider: in 2D on square pixels nothing changes. Fitted in the pixels of
// the view, a canvas of 1920x1080 in an eye of 960x1080 side by side was drawn at half its size both
// ways and shown at its width but half its height.

#include <algorithm>

namespace OVERLAY
{
//! The scale of the width and of the height of a canvas of sourceWidth x sourceHeight fitted into a view
//! of viewWidth x viewHeight pixels whose pixels are shown pixelRatio times as wide as they are tall (a
//! ratio that is not known, 0 or less, is square)
struct ScreenArScale
{
  float width{1.0f};
  float height{1.0f};
};

inline ScreenArScale FitShownScale(
    float viewWidth, float viewHeight, float sourceWidth, float sourceHeight, float pixelRatio)
{
  const float ratio = pixelRatio > 0.0f ? pixelRatio : 1.0f;
  if (!(sourceWidth > 0.0f) || !(sourceHeight > 0.0f))
    return {};
  // (fitted into the view as it is shown: its width in square pixels is viewWidth * ratio)
  const float fit = std::min(viewWidth * ratio / sourceWidth, viewHeight / sourceHeight);
  return {fit / ratio, fit};
}
} // namespace OVERLAY
