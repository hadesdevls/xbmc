/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

/*!
 * \brief Hades: the limited range of an RGB signal, as Kodi draws it where it compresses the range itself
 *        (CWinSystemBase::UseLimitedColor())
 *
 * CTA-861 puts black and white of a signal of n bits at the codes 16 and 235 times 2^(n - 8): 16 and 235 of 255, 64
 * and 940 of 1023, 256 and 3760 of 4095. As parts of the whole they are not the same at each depth: the values of 10
 * bits drawn into 8 put white at 234 and black just below 16 (a dither made some of its pixels 15), and those of 8 bits
 * drawn into 10 put white at 943.
 *
 * Nothing of the output is here: a test runs it on the host.
 */
namespace KODI::UTILS::LIMITED_RANGE
{

//! The bits of the codes that an output of this many bits per component takes. Values of floating-point components
//! (16) become codes in the link: 10 bits where nothing says another depth (CWinSystemBase::GetOutputCodeBits()).
constexpr int CodeBits(int bits)
{
  if (bits > 12)
    return 10;
  return bits < 8 ? 8 : bits;
}

//! What a value from 0 to 1 is multiplied by, and what is added to it
struct Range
{
  float scale;
  float black;
};

constexpr Range Of(int bits)
{
  const int step = 1 << (CodeBits(bits) - 8);
  const float top = static_cast<float>(256 * step - 1);
  return {static_cast<float>(219 * step) / top, static_cast<float>(16 * step) / top};
}

//! The same for Kodi's shaders of the GUI on OpenGL ES
inline std::string Defines(int bits)
{
  const int step = 1 << (CodeBits(bits) - 8);
  const std::string top = std::to_string(256 * step - 1);
  return "#define KODI_LIMITED_RANGE 1\n"
         "#define KODI_LIMITED_SCALE (" +
         std::to_string(219 * step) + ".0 / " + top +
         ".0)\n"
         "#define KODI_LIMITED_BLACK (" +
         std::to_string(16 * step) + ".0 / " + top + ".0)\n";
}

} // namespace KODI::UTILS::LIMITED_RANGE
