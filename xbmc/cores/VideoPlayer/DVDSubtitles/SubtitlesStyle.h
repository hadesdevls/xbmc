/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/ColorUtils.h"

#include <string>

namespace KODI
{
namespace SUBTITLES
{
namespace STYLE
{

constexpr double VIEWPORT_HEIGHT = 1080.0;
constexpr double VIEWPORT_WIDTH = 1920.0;
constexpr int MARGIN_VERTICAL = 75;

enum class HorizontalAlign
{
  DISABLED = 0,
  LEFT,
  CENTER,
  RIGHT
};

enum class FontAlign
{
  TOP_LEFT = 0,
  TOP_CENTER,
  TOP_RIGHT,
  MIDDLE_LEFT,
  MIDDLE_CENTER,
  MIDDLE_RIGHT,
  SUB_LEFT,
  SUB_CENTER,
  SUB_RIGHT
};

enum class FontStyle
{
  NORMAL = 0,
  BOLD,
  ITALIC,
  BOLD_ITALIC
};

enum class BorderType
{
  OUTLINE_NO_SHADOW,
  OUTLINE,
  BOX,
  SQUARE_BOX
};

enum class OverrideStyles
{
  DISABLED = 0,
  POSITIONS,
  STYLES,
  STYLES_POSITIONS
};

enum class MarginsMode
{
  // Use style margins only
  DEFAULT,
  // Apply margins to position text within the video area (cropped videos)
  INSIDE_VIDEO,
  // Disable any kind of margin
  DISABLED
};

struct style
{
  std::string fontName; // Font family name
  double fontSize; // Font size in pixel
  FontStyle fontStyle = FontStyle::NORMAL;
  UTILS::COLOR::Color fontColor = UTILS::COLOR::WHITE;
  int fontBorderSize = 15; // In %
  UTILS::COLOR::Color fontBorderColor = UTILS::COLOR::BLACK;
  int fontOpacity = 100; // In %
  BorderType borderStyle = BorderType::OUTLINE;
  UTILS::COLOR::Color backgroundColor = UTILS::COLOR::BLACK;
  int backgroundOpacity = 0; // In %
  int shadowSize = 0; // In %
  UTILS::COLOR::Color shadowColor = UTILS::COLOR::BLACK;
  int shadowOpacity = 100; // In %
  FontAlign alignment = FontAlign::TOP_LEFT;
  // Override styles to native ASS/SSA format type only
  OverrideStyles assOverrideStyles = OverrideStyles::DISABLED;
  // Override fonts to native ASS/SSA format type only
  bool assOverrideFont = false;
  // Vertical margin value in pixels scaled for VIEWPORT_HEIGHT
  int marginVertical = MARGIN_VERTICAL;
  int blur = 0; // In %
  int lineSpacing = 0;
};

struct subtitleOpts
{
  bool useMargins = false;
  int marginLeft;
  int marginRight;
  int marginVertical;
};

struct renderOpts
{
  float frameWidth;
  float frameHeight;
  // Video size width, may be influenced by video settings (e.g. zoom)
  float videoWidth;
  // Video size height, may be influenced by video settings (e.g. zoom)
  float videoHeight;
  float sourceWidth;
  float sourceHeight;
  float m_par; // Set the pixel aspect ratio
  MarginsMode marginsMode = MarginsMode::DEFAULT;
  // Vertical line position of subtitles in percentage
  // only for bottom alignment, 0 = bottom (no change), 100 = on top
  double position = 0;
  HorizontalAlign horizontalAlignment = HorizontalAlign::DISABLED;
};

/*!
 * \brief Hades: the pixel aspect ratio that libass is given (ass_set_pixel_aspect()) for Kodi's
 *        pixel ratio of the resolution (renderOpts::m_par, RESOLUTION_INFO::fPixelRatio)
 *
 * Kodi's pixel ratio is the width of a pixel of the frame over its height as it is shown (the
 * aspect of the display over that of its pixels, CResolutionInfo): 2 for each eye of a 3D output
 * side by side, whose half of the width the display stretches back, 0.5 top and bottom
 * (CGraphicContext::GetResInfo()). libass's pixel aspect ratio is the other way round: that of the
 * picture that a script was made for over the frame it renders into ((d_w / d_h) / (s_w / s_h),
 * ass.h), and it draws the glyphs and lays out the lines that much wider (libass 0.17.5,
 * ass_render.c: the outline transform multiplies x by par_scale_x, and a line wraps at the frame
 * width over par_scale_x). So libass is given 1 / ratio: each eye gets its subtitles drawn half as
 * wide side by side (twice as wide top and bottom), with the lines of the 2D picture, and the
 * display shows them in their shape.
 *
 * Kodi gave libass 2 - ratio, which is 1 / ratio near 1 only: side by side 0, libass's default,
 * which is square here (no storage size): glyphs twice as wide and half the words on a line. 1.2.2
 * gave the ratio itself: four times as wide, a quarter of the words. A ratio that is not known (0 or
 * less) is square.
 */
constexpr double LibassPixelAspect(float pixelRatio)
{
  return pixelRatio > 0.0f ? 1.0 / static_cast<double>(pixelRatio) : 1.0;
}

} // namespace STYLE
} // namespace SUBTITLES
} // namespace KODI
