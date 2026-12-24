/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

/*!
 * \file
 * \brief Hades (3.0): the shape of the user's screen: a projector's of 2.35:1 or 2.40:1 that a frame of 16:9 falls on, or a
 *        TV or a screen whose edges are hidden (videoscreen.hadesscreenshape, videoscreen.hadesscreenat,
 *        videoscreen.hadesedge*; kept for each display: gbm/DisplayValues.h).
 *
 * Kodi's own Video calibration already says which part of the frame is seen, and all that is drawn takes it from there:
 * the film, the menus, the subtitles, the photographs. This makes that part smaller, and nothing else is told apart: it
 * is given in the shape of the screen and in hundredths of the frame, so that one value is right for every display mode
 * and for each eye of 3D, and Kodi's calibration, which is made mode by mode in pixels, stays as it is below it.
 *
 * The film fits whole in the part (CBaseRenderer::ManageRenderArea(), and without the bars that it carries inside its
 * picture: VideoRenderers/ActiveAreaZoom.h). The menus keep the proportions that they have on the whole frame, at the
 * centre of the part: they are not stretched to its shape. The film of native Dolby Vision, whose codes the display maps,
 * goes in where nothing of it is lost with it, and otherwise only where the user asks (NativeFit). Pure logic: a host
 * test runs it (tools/regress of LibreELEC, kodi-host: screen_shape_test.cpp).
 */
namespace KODI::WINDOWING::SCREEN_SHAPE
{

//! Where a screen lower than the frame is in it
enum class At
{
  CENTRE = 0,
  TOP = 1,
  BOTTOM = 2,
};

//! The shapes that can be set, in hundredths of the width of the screen by its height
constexpr int MIN_SHAPE = 100;
constexpr int MAX_SHAPE = 400;
//! ... and those of the screens that are sold, which are offered by name
constexpr std::array<int, 9> SOLD_SHAPES{185, 200, 220, 235, 237, 239, 240, 255, 276};
//! The most of the frame that is left out at an edge, in thousandths of its width or height
constexpr int MAX_EDGE = 150;

struct Shape
{
  int ratio = 0; //!< its width by its height, in hundredths; 0: the frame's own
  At at = At::CENTRE;
  //! what is left out at each edge of the frame, in thousandths of its height (top, bottom) or width (left, right)
  int top = 0;
  int bottom = 0;
  int left = 0;
  int right = 0;
  //! a film of native Dolby Vision that only goes in made smaller goes in so, instead of staying where it comes
  bool smaller = false;

  bool Any() const { return ratio != 0 || top != 0 || bottom != 0 || left != 0 || right != 0; }
  bool operator==(const Shape&) const = default;
};

//! Whether a value is one of a shape: 0, or within the limits
constexpr bool RatioValid(int ratio)
{
  return ratio == 0 || (ratio >= MIN_SHAPE && ratio <= MAX_SHAPE);
}

//! A shape of the settings, each value held within its limits
inline Shape ShapeOf(int ratio, int at, double top, double bottom, double left, double right, bool smaller = false)
{
  // (the edges are in hundredths of the frame, in steps of a tenth)
  const auto edge = [](double hundredths)
  { return std::clamp(static_cast<int>(std::lround(std::isfinite(hundredths) ? hundredths * 10.0 : 0.0)), 0, MAX_EDGE); };
  Shape shape;
  shape.ratio = RatioValid(ratio) ? ratio : 0;
  shape.at = at == static_cast<int>(At::TOP)      ? At::TOP
             : at == static_cast<int>(At::BOTTOM) ? At::BOTTOM
                                                  : At::CENTRE;
  shape.top = edge(top);
  shape.bottom = edge(bottom);
  shape.left = edge(left);
  shape.right = edge(right);
  shape.smaller = smaller;
  return shape;
}

//! A shape in one word, which one thread writes while others read it; 0: none
constexpr uint64_t Pack(const Shape& s)
{
  return static_cast<uint64_t>(s.ratio) | static_cast<uint64_t>(s.at) << 10 | static_cast<uint64_t>(s.top) << 12 |
         static_cast<uint64_t>(s.bottom) << 20 | static_cast<uint64_t>(s.left) << 28 |
         static_cast<uint64_t>(s.right) << 36 | static_cast<uint64_t>(s.smaller ? 1 : 0) << 44;
}
constexpr Shape Unpack(uint64_t word)
{
  const auto part = [word](int from, int bits) { return static_cast<int>(word >> from & ((1u << bits) - 1)); };
  return {part(0, 10), static_cast<At>(part(10, 2)), part(12, 8), part(20, 8), part(28, 8), part(36, 8), part(44, 1) != 0};
}

//! Where the film of native Dolby Vision is with a shape set, and why (VideoRenderers/ActiveAreaZoom.h: ForNative())
enum class NativeFit
{
  NONE, //!< there is no such film, or no shape
  UNKNOWN, //!< where the film is in its picture is not known yet: it stays where it comes
  THERE, //!< it is in the shape already, where it comes
  MOVED, //!< moved into it, at the size at which it comes
  LARGER, //!< in it at another size, and drawn no smaller than its samples: nothing of it is lost
  STAYS, //!< it would go in only made smaller: it stays where it comes
  SMALLER, //!< ... and it is, as the user asked (Shape::smaller)
  NOT_SMOOTH, //!< ... and it was, did not play smoothly, and stays where it comes in this video (gbm/NativeFit.h)
};

//! ... in kodi.log
constexpr const char* NativeWords(NativeFit fit)
{
  switch (fit)
  {
    case NativeFit::NONE:
      break;
    case NativeFit::UNKNOWN:
      return "stays where it comes: where the film is in its picture is not known yet";
    case NativeFit::THERE:
      return "is in it where it comes";
    case NativeFit::MOVED:
      return "goes in at the size at which it comes";
    case NativeFit::LARGER:
      return "goes in, drawn no smaller than its samples";
    case NativeFit::STAYS:
      return "stays where it comes: it goes in only made smaller";
    case NativeFit::SMALLER:
      return "goes in made smaller, as the user asked";
    case NativeFit::NOT_SMOOTH:
      return "stays where it comes: made smaller it did not play smoothly";
  }
  return "";
}

/*!
 * \brief The part of a frame that a screen of that shape shows, as Kodi's calibration says it: info.Overscan made smaller,
 *        with the menus in their own proportions inside it (info.guiInsets) and the line of the subtitles on it
 * \tparam Info RESOLUTION_INFO: of a whole frame, or of one eye (KODI::GUILIB::STEREO_OUTPUT::EyeOf())
 * \return whether anything changed
 */
template<typename Info>
bool Into(Info& info, const Shape& shape)
{
  if (!shape.Any() || info.iWidth <= 0 || info.iHeight <= 0)
    return false;
  const double pixel = info.fPixelRatio > 0.0f ? static_cast<double>(info.fPixelRatio) : 1.0;
  int left = info.Overscan.left, right = info.Overscan.right, top = info.Overscan.top, bottom = info.Overscan.bottom;
  const double fullWidth = right - left - static_cast<double>(info.guiInsets.left + info.guiInsets.right);
  const double fullHeight = bottom - top - static_cast<double>(info.guiInsets.top + info.guiInsets.bottom);
  if (fullWidth < 16.0 || fullHeight < 16.0)
    return false;

  const auto edge = [](int thousandths, int size) { return static_cast<int>(std::lround(thousandths / 1000.0 * size)); };
  left += edge(shape.left, info.iWidth);
  right -= edge(shape.right, info.iWidth);
  top += edge(shape.top, info.iHeight);
  bottom -= edge(shape.bottom, info.iHeight);
  if (right - left < 16 || bottom - top < 16)
    return false;

  if (shape.ratio != 0)
  {
    const double ratio = shape.ratio / 100.0;
    const int width = right - left, height = bottom - top;
    // (never larger than the screen, and what is left out the same on both sides: a film of the screen's width that has
    // its picture at the centre of the frame stays where it is, pixel by pixel)
    if (width * pixel / height < ratio)
    {
      const int out = 2 * static_cast<int>(std::ceil((height - width * pixel / ratio) / 2.0 - 1e-6));
      top += shape.at == At::TOP ? 0 : shape.at == At::BOTTOM ? out : out / 2;
      bottom = top + height - out;
    }
    else
    {
      const int out = 2 * static_cast<int>(std::ceil((width - height * ratio / pixel) / 2.0 - 1e-6));
      left += out / 2;
      right -= out / 2;
    }
    if (right - left < 16 || bottom - top < 16)
      return false;
  }

  // the menus, as wide by as high as they are on the whole frame
  const double menus = fullWidth / fullHeight;
  const double width = right - left, height = bottom - top;
  const double inside = width / height > menus ? (width - height * menus) / 2.0 : 0.0;
  const double above = width / height < menus ? (height - width / menus) / 2.0 : 0.0;
  info.guiInsets.left = info.guiInsets.right = static_cast<float>(inside);
  info.guiInsets.top = info.guiInsets.bottom = static_cast<float>(above);
  info.Overscan.left = left;
  info.Overscan.right = right;
  info.Overscan.top = top;
  info.Overscan.bottom = bottom;
  info.iSubtitles = std::clamp(info.iSubtitles, top + 1, bottom);
  return true;
}

} // namespace KODI::WINDOWING::SCREEN_SHAPE
