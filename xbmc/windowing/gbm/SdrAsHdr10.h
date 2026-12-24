/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Hdr10Menus.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: an SDR video sent in HDR10 (videoscreen.hadessdrashdr10, off by default, Expert): for a display that
 *        takes HDR10 and no Dolby Vision, what "SDR videos in Dolby Vision too" does with Dolby Vision
 *
 * The renderer draws the SDR picture as it draws any (BT.709, full range) into a framebuffer of 10 bits, and the
 * composite shader of the GUI makes it PQ in BT.2020 with the white of "GUI and subtitle brightness in HDR", exactly
 * (ITU-R BT.2408, its white at 203 cd/m2 by default), or taken up towards the peak of the display on the curve of
 * brighter than mastered (dvbridge_graphics_range_expanded_shaped()): the same arithmetic and the same curve that
 * Dolby Vision for the menus uses for it, not another. From there on it is an HDR10 video to everything else: its
 * signalling, the menus composed over it, and SDR again when it ends.
 *
 * It is a matter of taste: SDR as SDR, the default, is what the film was made for. With the setting off nothing here
 * is asked for more than that it is off.
 *
 * This class decides only, with nothing of Kodi in it, so that it can be tested by itself. Fail closed: anything that
 * is not known to be right leaves the video in SDR, as without the setting.
 */
class CSdrAsHdr10
{
public:
  //! the setting (named here rather than in Settings.h: only the window system of GBM reads it)
  static constexpr const char* SETTING = "videoscreen.hadessdrashdr10";

  //! its values
  enum Mode
  {
    OFF = 0,
    EXACT = 1, //!< as it was mastered: PQ says the light that SDR says
    HIGHLIGHTS = 2, //!< its brightest tones taken up (DVBRIDGE_BRIGHTER_HIGHLIGHTS)
    MIDTONES = 3, //!< every tone from 10 cd/m2 (DVBRIDGE_BRIGHTER_MIDTONES)
  };
  static Mode ModeOf(int setting)
  {
    return setting >= EXACT && setting <= MIDTONES ? static_cast<Mode>(setting) : OFF;
  }
  //! ... as the expansion of dvbridge_graphics.h: 0 none, 1 highlights, 2 highlights and mid-tones
  static int ExpansionOf(Mode mode) { return mode == HIGHLIGHTS ? 1 : mode == MIDTONES ? 2 : 0; }

  //! Why an SDR video is not sent in HDR10 (NONE: it is), the first reason in this order
  enum class Why
  {
    NONE,
    SETTING, //!< the setting is off
    HDR_OFF, //!< Kodi's HDR output is turned off ("Use HDR display capabilities")
    AS_SDR, //!< HDR10 videos are sent as SDR ("Play HDR videos as SDR"): this one is not sent as HDR10 either
    STEREO, //!< the output is in stereoscopic 3D
    DISPLAY, //!< the display does not declare HDR10 (static metadata, PQ), or the output cannot tell it
    SHADER, //!< the conversion is not exact on this GPU (no highp, OpenGL ES 2)
  };

  struct State
  {
    Mode mode = OFF;
    bool hdrOn = false;
    bool asSdr = false;
    bool stereo = false;
    bool display = false; //!< as in CHdr10Menus::State
    bool gles3 = false; //!< the framebuffer of 10 bits and the exact conversion need OpenGL ES 3
  };

  static Why Check(const State& s)
  {
    if (s.mode == OFF)
      return Why::SETTING;
    if (!s.hdrOn)
      return Why::HDR_OFF;
    if (s.asSdr)
      return Why::AS_SDR;
    if (s.stereo)
      return Why::STEREO;
    if (!s.display)
      return Why::DISPLAY;
    if (!s.gles3)
      return Why::SHADER;
    return Why::NONE;
  }

  static const char* Text(Why why)
  {
    switch (why)
    {
      case Why::NONE:
        return "it is";
      case Why::SETTING:
        return "the setting is off";
      case Why::HDR_OFF:
        return "Kodi's HDR output is turned off (\"Use HDR display capabilities\")";
      case Why::AS_SDR:
        return "HDR10 videos are sent as SDR (\"Play HDR videos as SDR\")";
      case Why::STEREO:
        return "the output is in stereoscopic 3D";
      case Why::DISPLAY:
        return "the display does not declare HDR10 (static metadata with PQ), or its connector cannot be told HDR "
               "metadata";
      case Why::SHADER:
        return "this GPU does not convert it exactly (it needs OpenGL ES 3 with highp in its fragment shaders)";
    }
    return "";
  }

  //! The peak of the display that the curve goes towards, in cd/m2: the one set by hand where the user mapped HDR to
  //! the display (videoscreen.hadesdvhdr10peak), else the one its EDID declares, else PEAK_UNKNOWN: many displays
  //! declare none, and that is the peak that most HDR10 is mastered at, which a display of HDR10 maps by itself
  static constexpr double PEAK_UNKNOWN = 1000.0;
  static double PeakOf(double byHand, double declared)
  {
    if (std::isfinite(byHand) && byHand > 0.0)
      return std::min(byHand, 10000.0);
    if (std::isfinite(declared) && declared > 0.0)
      return std::min(declared, 10000.0);
    return PEAK_UNKNOWN;
  }

  /*!
   * \brief The static metadata that the display is told with it: those of the menus in HDR10
   *        (CHdr10Menus::MetadataOf()), what the picture is and nothing measured, with its brightest level that of
   *        the curve where it is taken up. Its colours stay within BT.709 there too: the curve adds the same to the
   *        three PQ signals, which takes a colour towards white.
   * \param whitePercent the white of the GUI, as the composite uses it (25 to 300 %)
   * \param topNits what that white is taken up to, in cd/m2; 0 where nothing is taken up
   */
  static CHdr10Menus::Metadata MetadataOf(int whitePercent, double topNits)
  {
    CHdr10Menus::Metadata m = CHdr10Menus::MetadataOf(whitePercent);
    if (std::isfinite(topNits) && topNits > m.maxCll)
    {
      const auto top = static_cast<uint16_t>(std::lround(std::min(topNits, 10000.0)));
      m.maxLuminance = std::max(m.maxLuminance, top);
      m.maxCll = top;
      m.maxFall = top;
    }
    return m;
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
