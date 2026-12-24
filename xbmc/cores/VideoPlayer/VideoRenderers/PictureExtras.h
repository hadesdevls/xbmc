/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/ChromaStepDown.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

/*!
 * \file
 * \brief Hades: what a picture is given besides being drawn as it is: the bands of an 8-bit SDR video smoothed, its
 *        sharpness, and the stretch that widens the edges of a 4:3 picture more than its middle.
 *
 * Which of them a picture has, why not, and which is taken back where the graphics do not keep up. Nothing of them is
 * for native Dolby Vision, whose output is bit for bit what the specification composes. Nothing of GL, of the settings or of
 * the window system is here: the host tests build it alone (tools/regress/kodi-host, extras).
 */
namespace KODI::PICTURE_EXTRAS
{

//! videoscreen.hadesdeband
enum class Bands
{
  OFF = 0,
  AUTOMATIC = 1,
};

//! What the bands of a picture are decided by
struct BandsFacts
{
  int setting = 0; //!< Bands, with the value of the picture profile
  bool hdr = false; //!< the picture is not SDR
  bool planes = false; //!< 4:2:0 in planes that the pass reads
  int depth = 0; //!< the bits of its samples
  bool field = false; //!< a field of an interlaced picture
  bool deep = false; //!< what it is drawn into has more than 8 bits
  bool dither = false; //!< ... or it can be dithered into the 8 it has
  bool failed = false; //!< the GPU did not take the pass
  bool slow = false; //!< taken back in this video (CMeter)
};

enum class BandsWhy
{
  USE,
  OFF,
  HDR,
  DEPTH,
  PLANES,
  FIELD,
  OUTPUT,
  FAILED,
  SLOW,
};

//! Whether the bands are smoothed, or the first reason why not
constexpr BandsWhy Decide(const BandsFacts& f)
{
  if (f.setting != static_cast<int>(Bands::AUTOMATIC))
    return BandsWhy::OFF;
  if (f.hdr)
    return BandsWhy::HDR;
  if (!f.planes)
    return BandsWhy::PLANES;
  if (f.depth != 8)
    return BandsWhy::DEPTH;
  if (f.field)
    return BandsWhy::FIELD;
  if (!f.deep && !f.dither)
    return BandsWhy::OUTPUT;
  if (f.failed)
    return BandsWhy::FAILED;
  if (f.slow)
    return BandsWhy::SLOW;
  return BandsWhy::USE;
}

//! For kodi.log
constexpr const char* WhyText(BandsWhy why)
{
  switch (why)
  {
    case BandsWhy::USE:
      return "the bands of this 8-bit video are smoothed, never more than half a code from what it carries";
    case BandsWhy::OFF:
      return "off in the settings";
    case BandsWhy::HDR:
      return "the video is HDR";
    case BandsWhy::DEPTH:
      return "the video has more than 8 bits";
    case BandsWhy::PLANES:
      return "the video is not 4:2:0 in planes that the pass reads";
    case BandsWhy::FIELD:
      return "the pictures are drawn a field at a time";
    case BandsWhy::OUTPUT:
      return "the output has 8 bits and cannot be dithered on this GPU: the values between its codes would be lost";
    case BandsWhy::FAILED:
      return "the pass could not be drawn on this GPU";
    case BandsWhy::SLOW:
      return "the graphics did not keep up with it earlier in this video";
  }
  return "";
}

//! What the player information (key O) says of one of them
enum class Shown
{
  NONE, //!< nothing: not asked for, or not for this video
  ON,
  SLOW, //!< taken back: the graphics did not keep up
  FAILED, //!< this GPU does not run it
  NATIVE_DV, //!< the video goes out as native Dolby Vision, which nothing changes
};

//! What the pictures of the video are drawn with now, for the player information
struct Told
{
  BandsWhy bands{BandsWhy::OFF};
  Shown edges{Shown::NONE};
  Shown sharpened{Shown::NONE};
  float sharpness{0.0f}; //!< as asked for
  bool stretched{false}; //!< more at the sides than in the middle
};

/*!
 * \brief The sharpness of a picture, 0 (none) to 1
 * \param video what the video settings of the player keep for this video (below 0 is of other renderers: none)
 * \param profile what the picture profile of the video gives, in %
 * \param comparing two profiles are compared: the profile's goes first, or both would look the same
 */
constexpr float Sharpness(float video, std::optional<int> profile, bool comparing)
{
  // (written so that a value that is no number is none)
  const float own = video > 0.0f ? std::min(video, 1.0f) : 0.0f;
  const float given = profile ? static_cast<float>(std::clamp(*profile, 0, 100)) / 100.0f : 0.0f;
  if (comparing && profile)
    return given;
  return own > 0.0f ? own : given;
}

//! How red, green and blue weigh in the luma of what is drawn in these primaries (ITU-R BT.709, BT.2020; DCI-P3 with
//! the white of D65)
enum class Primaries
{
  BT709,
  BT2020,
  P3_D65,
};

constexpr std::array<float, 3> Luma(Primaries primaries)
{
  switch (primaries)
  {
    case Primaries::BT2020:
      return {0.2627f, 0.6780f, 0.0593f};
    case Primaries::P3_D65:
      return {0.2290f, 0.6917f, 0.0793f};
    case Primaries::BT709:
      break;
  }
  return {0.2126f, 0.7152f, 0.0722f};
}

/*!
 * \brief The levels that a sharpened picture is written with, dithered, where they are fewer than those of the
 *        framebuffer (0: those of the framebuffer; dvbridge_gl_copier_levels())
 *
 * It is what Kodi's own dither would have quantized the picture to: the shaders that draw it leave their dither
 * out while the picture is sharpened (sharpening the dither would be grain), and the copy that sharpens puts it there.
 *
 * \param linkQuant the codes that the link carries, in the scale of the window, where it drops bits of it (LinkDither.h)
 * \param userDither videoscreen.dither
 * \param userDepth videoscreen.ditherdepth (0: automatic)
 * \param hdrDisplay the depth of the window is that of the display (Kodi takes 8 bits for an SDR one)
 * \param windowBits the bits of the window
 */
constexpr float SharpenedLevels(float linkQuant, bool userDither, unsigned int userDepth, bool hdrDisplay, int windowBits)
{
  if (linkQuant > 0.0f)
    return linkQuant;
  if (!userDither)
    return 0.0f;
  const int depth = userDepth ? static_cast<int>(userDepth) : hdrDisplay ? windowBits : 8;
  return depth > 0 && depth < windowBits ? static_cast<float>((1 << depth) - 1) : 0.0f;
}

/*!
 * \brief Where the source is read for a place across the picture, both from 0 at its left edge to 1 at its right one:
 *        the non-linear stretch of Kodi's OpenGL renderer (gl_yuv2rgb_basic.glsl), which keeps the middle closer to its own
 *        shape and takes what is missing from the edges
 * \param stretch the pixel ratio of the view mode to the power of <nonlinearstretchratio> (advancedsettings.xml);
 *        1: linear
 */
constexpr double StretchedAt(double place, double stretch)
{
  const double x = place - 0.5;
  const double bent = 2.0 * x * (x < 0.0 ? -x : x);
  return bent + (x - bent) * stretch + 0.5;
}

/*!
 * \brief The steps across the picture that the stretch is drawn in: between two of them the source is read in a
 *        straight line. The curve bends by 4 |1 - stretch| at most: with this many the line is never further from it
 *        than |1 - stretch| / 131072 of the width, 0.02 of a sample of a picture 3840 wide stretched by 1.7.
 */
constexpr int STRETCH_STEPS = 256;

//! Whether a pixel ratio is stretched by the curve (as Kodi's OpenGL renderer asks)
constexpr bool Stretches(bool asked, float pixelRatio)
{
  return asked && pixelRatio > 0.0f && (pixelRatio < 0.999f || pixelRatio > 1.001f);
}

inline double StretchOf(float pixelRatio, float ratio)
{
  return std::pow(static_cast<double>(pixelRatio), static_cast<double>(ratio));
}

//! What can be taken back where the graphics do not keep up
enum class Extra
{
  BANDS,
  SHARPNESS,
  COLOUR, //!< (3.0) the colour that the user gives the film (its saturation and its hue: dvbridge_colour.h)
};

/*!
 * \brief What is taken back where the GPU does not keep up with the pictures of a video that have any of these
 *
 * Measured as the filter of the chroma is (KODI::CHROMA::CStepDown: the GPU time of whole pictures or, without a
 * timer, the refreshes that they miss; the same windows and the same marks). While a picture has any of them its
 * time says nothing about the chroma or the upscaler alone, so these go first, one at a time and measured again after each: the bands,
 * which nobody asked for by hand, then the sharpness, and last the colour that the user gave the film. What is drawn as the
 * video has it never pays for them. A thing taken back stays so until the video ends.
 */
class CMeter
{
public:
  using Measure = KODI::CHROMA::CStepDown::Measure;

  //! What is waited for before one of them goes (CStepDown::AskBefore())
  void AskBefore(KODI::CHROMA::CStepDown::Ask ask) { m_steps.AskBefore(std::move(ask)); }

  //! A new video
  void Start(Measure measure)
  {
    m_measure = measure;
    m_bandsOut = m_sharpnessOut = m_colourOut = false;
    Again();
  }

  bool Out(Extra extra) const
  {
    return extra == Extra::BANDS ? m_bandsOut : extra == Extra::SHARPNESS ? m_sharpnessOut : m_colourOut;
  }
  bool Timing() const { return m_steps.Timing(); }
  bool CountingRefreshes() const { return m_steps.CountingRefreshes(); }
  //! Counts what is measured since what is measured changed: a result of another generation is of something else
  unsigned int Generation() const { return m_generation; }
  const KODI::CHROMA::CStepDown::Window& Last() const { return m_steps.Last(); }

  //! What the pictures have now: measured from the start where it changed
  void Has(bool bands, bool sharpness, bool colour = false)
  {
    if (bands == m_bands && sharpness == m_sharpness && colour == m_colour)
      return;
    m_bands = bands;
    m_sharpness = sharpness;
    m_colour = colour;
    Again();
  }
  bool Any() const { return m_bands || m_sharpness || m_colour; }

  //! A picture timed. \return what was taken back with it
  std::optional<Extra> Timed(double ms, double periodMs)
  {
    return Any() && m_steps.Timed(ms, periodMs) ? Take() : std::nullopt;
  }
  //! ... or presented, on a GPU without a timer
  std::optional<Extra> Presented(bool late, double periodMs)
  {
    return Any() && m_steps.Presented(late, periodMs) ? Take() : std::nullopt;
  }
  //! Taken back for another reason (the pictures of the upscaler found too slow). \return what was, if anything
  std::optional<Extra> Take()
  {
    if (!Any())
      return std::nullopt;
    const Extra extra = m_bands ? Extra::BANDS : m_sharpness ? Extra::SHARPNESS : Extra::COLOUR;
    (extra == Extra::BANDS ? m_bandsOut : extra == Extra::SHARPNESS ? m_sharpnessOut : m_colourOut) = true;
    (extra == Extra::BANDS ? m_bands : extra == Extra::SHARPNESS ? m_sharpness : m_colour) = false;
    m_last = m_steps.Last();
    Again();
    return extra;
  }
  //! The window that took the last one back
  const KODI::CHROMA::CStepDown::Window& Decided() const { return m_last; }

private:
  void Again()
  {
    m_steps.Start(-1, m_measure);
    ++m_generation;
  }

  KODI::CHROMA::CStepDown m_steps;
  KODI::CHROMA::CStepDown::Window m_last;
  Measure m_measure = Measure::NONE;
  unsigned int m_generation = 0;
  bool m_bands = false;
  bool m_sharpness = false;
  bool m_colour = false;
  bool m_bandsOut = false;
  bool m_sharpnessOut = false;
  bool m_colourOut = false;
};

} // namespace KODI::PICTURE_EXTRAS
