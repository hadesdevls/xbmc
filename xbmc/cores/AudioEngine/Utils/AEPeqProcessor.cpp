/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqProcessor.h"

#include <algorithm>
#include <cmath>

namespace AE::PEQ
{
Processor::Processor(std::vector<Path> paths)
{
  m_speakers.reserve(paths.size());
  for (auto& path : paths)
  {
    std::vector<State> states(path.sections.size());
    m_speakers.push_back({std::move(path), std::move(states)});
  }
}

void Processor::Discontinuity()
{
  for (auto& speaker : m_speakers)
    std::fill(speaker.states.begin(), speaker.states.end(), State{});
}

double Processor::Speaker::Next(float sample)
{
  // One damaged sample must not stay in the filters.
  double value = std::isfinite(sample) ? path.gain * static_cast<double>(sample) : 0;
  for (size_t i = 0; i < states.size(); ++i)
  {
    const auto& b = path.sections[i];
    auto& state = states[i];
    const double filtered = b.b0 * value + state.x;
    state.x = b.b1 * value + state.y - b.a1 * filtered;
    state.y = b.b2 * value - b.a2 * filtered;
    value = filtered;
  }
  return value;
}

void Processor::Process(std::span<float* const> planes, size_t speakers, size_t frames)
{
  const size_t stride = planes.size() == 1 ? speakers : 1;
  for (size_t i = 0; i < std::min(speakers, m_speakers.size()); ++i)
  {
    auto& speaker = m_speakers[i];
    if (speaker.path.Neutral())
      continue;
    float* sample = planes.size() == 1 ? planes[0] + i : planes[i];
    // A peak can pass full scale, as it can without filters. The output limits both.
    for (size_t n = 0; n < frames; ++n, sample += stride)
      *sample = static_cast<float>(speaker.Next(*sample));
    // Let tails below the range of float samples settle without changing
    // the floating-point environment of the engine.
    for (auto& state : speaker.states)
      if (std::abs(state.x) < 1.e-60 && std::abs(state.y) < 1.e-60)
        state = {};
  }
}
} // namespace AE::PEQ
