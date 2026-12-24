/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Picture.h"

extern "C"
{
#include "dvbridge_lut.h"
}

#include <algorithm>
#include <array>
#include <cmath>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{
// $[0]: the signal; $[1]: the middle of the output, and half of the width and of the height of the window. The same from
// the top or from the bottom of the output, whichever its rows are counted from
constexpr const char* WINDOW_GLSL =
    "highp vec2 away = abs(gl_FragCoord.xy - $[1].xy);\n"
    "c = away.x < $[1].z && away.y < $[1].w ? $[0].rgb : vec3(0.0);\n";

void WindowAt(const float (*values)[4], double c[3])
{
  for (int i = 0; i < 3; ++i)
    c[i] = static_cast<double>(values[0][i]);
}

void Free(const dvbridge_lut* lut)
{
  auto* one = const_cast<dvbridge_lut*>(lut);
  dvbridge_lut_free(&one);
}
} // namespace

std::shared_ptr<const dvbridge_lut> LutOf(const std::string& text, std::string& why)
{
  std::array<char, 256> said{};
  const dvbridge_lut* lut =
      dvbridge_lut_parse(text.data(), text.size(), "calibration.cube", {0.0f, 255.0f}, said.data(), said.size());
  if (!lut)
  {
    why = said.data();
    return nullptr;
  }
  return {lut, Free};
}

std::shared_ptr<dvbridge_lut> MakeWindow()
{
  dvbridge_lut* step = dvbridge_lut_step_math(WINDOW_GLSL, WindowAt, 2);
  return step ? std::shared_ptr<dvbridge_lut>(step, Free) : nullptr;
}

void PlaceWindow(dvbridge_lut& window, const Patch& patch, int width, int height)
{
  for (size_t i = 0; i < 3; ++i)
    window.values[0][i] = static_cast<float>(std::clamp(patch.signal[i], 0.0, 1.0));
  // (of the shape of the output, as those of the patterns and of other programs)
  const double side = std::sqrt(std::clamp(patch.window, 0.0, 1.0)) / 2.0;
  window.values[1][0] = 0.5f * static_cast<float>(width);
  window.values[1][1] = 0.5f * static_cast<float>(height);
  window.values[1][2] = static_cast<float>(side * width);
  window.values[1][3] = static_cast<float>(side * height);
}

void ChainOf(const Picture& picture, const dvbridge_lut& window, dvbridge_lut_chain& chain)
{
  chain = {};
  // (where a film has the colour that the user gives it, which is the first of the steps)
  chain.part[DVBRIDGE_LUT_PART_COLOUR] = &window;
  if (picture.patch.with == With::ALL)
    chain.part[DVBRIDGE_LUT_PART_FILE] = picture.cube.get();
  if (picture.patch.with != With::NOTHING)
    chain.part[DVBRIDGE_LUT_PART_GREYS] = picture.greys.get();
}

} // namespace KODI::WINDOWING::GBM::MEASURE
