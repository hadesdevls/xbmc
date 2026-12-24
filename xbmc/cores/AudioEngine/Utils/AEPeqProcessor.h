/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqDesign.h"

namespace AE::PEQ
{
// Filters the program in place, one block after another. It is made and
// destroyed away from playback, and allocates nothing while it plays.
class Processor
{
public:
  // One path for each speaker.
  explicit Processor(std::vector<Path> paths);

  // One plane of interleaved samples, or one plane for each speaker. Give it
  // only what the program supplies, before notifications and volume.
  void Process(std::span<float* const> planes, size_t speakers, size_t frames);
  // The next block does not follow the last one.
  void Discontinuity();

private:
  struct State
  {
    double x{}, y{};
  };
  struct Speaker
  {
    Path path;
    std::vector<State> states;
    double Next(float sample);
  };
  std::vector<Speaker> m_speakers;
};
} // namespace AE::PEQ
