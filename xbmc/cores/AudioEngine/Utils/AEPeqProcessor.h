/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqDesign.h"

#include <memory>

namespace AE::PEQ
{
// How long one version takes to give way to the next. A tone of 101 Hz that
// loses 4.4 dB at once jumps 30 times its own largest step, and that is a loud
// click. From 5 ms on no step is larger than those of the tone. What is left
// above 1 kHz, where nothing hides it, is then at most -62 dB of the tone, -74
// dB in 10 ms and -86 dB in 20 ms, also for steep filters and 20 dB. That is
// too quiet to hear, and a longer change would only answer the user later.
inline constexpr double FADE_SECONDS = 0.02;

// Filters the program in place, one block after another. It is made and
// destroyed away from playback, and allocates nothing while it plays.
class Processor
{
public:
  // One path for each speaker. Without paths the sound stays as it is.
  Processor(std::vector<Path> paths, unsigned int sampleRate);

  // Takes over from the version that plays, or from the untouched sound if
  // there is none: little by little, or at once. Returns what nobody needs any
  // more, which the audio thread must leave for another one to destroy.
  std::unique_ptr<Processor> Follow(std::unique_ptr<Processor> previous, bool fade);
  bool Fading() const { return m_fadeLeft > 0; }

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
  // None where the sound stays as it is.
  Speaker* Active(size_t speaker);
  std::vector<Speaker> m_speakers;
  std::unique_ptr<Processor> m_previous;
  size_t m_fadeFrames;
  size_t m_fadeLeft{0};
};
} // namespace AE::PEQ
