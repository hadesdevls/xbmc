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
Processor::Processor(std::vector<Path> paths, unsigned int sampleRate)
  : m_fadeFrames(static_cast<size_t>(FADE_SECONDS * sampleRate))
{
  m_speakers.reserve(paths.size());
  for (auto& path : paths)
  {
    std::vector<State> states(path.sections.size());
    m_speakers.push_back({std::move(path), std::move(states)});
  }
}

std::unique_ptr<Processor> Processor::Follow(std::unique_ptr<Processor> previous, bool fade)
{
  if (!fade)
    return previous;
  m_fadeLeft = m_fadeFrames;
  m_previous = std::move(previous);
  return m_previous ? std::move(m_previous->m_previous) : nullptr;
}

void Processor::Discontinuity()
{
  m_fadeLeft = 0;
  for (auto& speaker : m_speakers)
    std::fill(speaker.states.begin(), speaker.states.end(), State{});
}

Processor::Speaker* Processor::Active(size_t speaker)
{
  return speaker < m_speakers.size() && !m_speakers[speaker].path.Neutral() ? &m_speakers[speaker]
                                                                          : nullptr;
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
  const size_t fade = std::min(frames, m_fadeLeft);
  for (size_t i = 0; i < speakers; ++i)
  {
    auto* const next = Active(i);
    auto* const last = fade && m_previous ? m_previous->Active(i) : nullptr;
    if (!next && !last)
      continue;
    float* sample = planes.size() == 1 ? planes[0] + i : planes[i];
    // A peak can pass full scale, as it can without filters. The output limits both.
    size_t n = 0;
    for (; n < fade; ++n, sample += stride)
    {
      const double same = std::isfinite(*sample) ? static_cast<double>(*sample) : 0;
      const double from = last ? last->Next(*sample) : same;
      const double to = next ? next->Next(*sample) : same;
      // Starts and ends without a corner, which would be heard as well.
      const double t = 1 - static_cast<double>(m_fadeLeft - n) / static_cast<double>(m_fadeFrames);
      *sample = static_cast<float>(from + t * t * (3 - 2 * t) * (to - from));
    }
    if (!next)
      continue;
    for (; n < frames; ++n, sample += stride)
      *sample = static_cast<float>(next->Next(*sample));
    // Let tails below the range of float samples settle without changing
    // the floating-point environment of the engine.
    for (auto& state : next->states)
      if (std::abs(state.x) < 1.e-60 && std::abs(state.y) < 1.e-60)
        state = {};
  }
  m_fadeLeft -= fade;
}
} // namespace AE::PEQ
