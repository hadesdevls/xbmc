/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

enum class RenderStereoView
{
  OFF,
  LEFT,
  RIGHT,
};

enum class RenderStereoMode
{
  OFF,
  SPLIT_HORIZONTAL,
  SPLIT_VERTICAL,
  ANAGLYPH_RED_CYAN,
  ANAGLYPH_GREEN_MAGENTA,
  ANAGLYPH_YELLOW_BLUE,
  INTERLACED,
  CHECKERBOARD,
  HARDWAREBASED,
  MONO,
  COUNT,

  // Pseudo modes
  AUTO = 100,
  //! Hades: side by side with each eye whole, in a mode twice as wide as a picture (AR glasses at
  //! 3840x1080 or 3840x1200, a display that takes 7680x2160): chosen by the user, drawn as
  //! SPLIT_VERTICAL (KODI::GUILIB::STEREO_OUTPUT::DrawnFor())
  SPLIT_VERTICAL_FULL = 101,
  UNDEFINED = 999,
};
