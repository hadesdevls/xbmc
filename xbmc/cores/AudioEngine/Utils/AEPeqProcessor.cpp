/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqProcessor.h"

#include <limits>

namespace AE::PEQ
{
namespace
{
bool Overlaps(const float* a, const float* b, size_t bytes)
{
  const uintptr_t x = reinterpret_cast<uintptr_t>(a);
  const uintptr_t y = reinterpret_cast<uintptr_t>(b);
  return x < y ? y - x < bytes : x - y < bytes;
}

bool Valid(std::span<const Plane> planes, size_t length)
{
  if (length > std::numeric_limits<size_t>::max() / sizeof(float))
    return false;
  const size_t bytes = length * sizeof(float);
  for (size_t i = 0; i < planes.size(); ++i)
  {
    const auto& plane = planes[i];
    if (plane.original.size() < length || plane.processed.size() < length)
      return false;
    for (const auto& other : planes)
      if (Overlaps(plane.processed.data(), other.original.data(), bytes))
        return false;
    for (const auto& other : planes.first(i))
      if (Overlaps(plane.processed.data(), other.processed.data(), bytes) ||
          Overlaps(plane.original.data(), other.original.data(), bytes))
        return false;
  }
  return true;
}
} // namespace

std::unique_ptr<Processor> Processor::Create(const Selection& selection)
{
  auto view = selection.Current();
  if (!view || !selection.m_output ||
      std::all_of(view->paths.begin(), view->paths.end(), [](const Path& p) { return p.Neutral(); }))
    return {};
  return std::unique_ptr<Processor>(new Processor(*selection.m_output, std::move(view)));
}

Processor::Processor(Output output, Selection::View profile)
  : m_output(std::move(output)), m_profile(std::move(profile)), m_states(m_profile->paths.size())
{
  for (size_t i = 0; i < m_states.size(); ++i)
    m_states[i].resize(m_profile->paths[i].sections.size());
}

void Processor::Discontinuity()
{
  for (auto& channel : m_states)
    std::fill(channel.begin(), channel.end(), State{});
}

Stamp Processor::Render(const Output& current, std::span<const Plane> planes, size_t frames)
{
  return RenderProgram(current, planes, frames, frames);
}

Stamp Processor::RenderProgram(const Output& current,
                               std::span<const Plane> planes,
                               size_t frames,
                               size_t programFrames)
{
  if (m_retired || m_output != current)
  {
    m_retired = true;
    return {};
  }
  if (programFrames > frames)
  {
    Discontinuity();
    return {};
  }
  if (!programFrames)
    return {};

  const size_t count = m_states.size();
  const size_t stride = planes.size() == 1 ? count : 1;
  if ((planes.size() != 1 && planes.size() != count) ||
      frames > std::numeric_limits<size_t>::max() / stride || !Valid(planes, frames * stride))
  {
    Discontinuity();
    return {};
  }

  if (programFrames < frames)
  {
    for (const auto& plane : planes)
    {
      const auto padding =
          plane.original.subspan(programFrames * stride, (frames - programFrames) * stride);
      if (std::any_of(padding.begin(), padding.end(), [](float value) { return value != 0.f; }))
      {
        Discontinuity();
        return {};
      }
      std::copy(padding.begin(), padding.end(), plane.processed.data() + programFrames * stride);
    }
  }

  for (size_t channel = 0; channel < count; ++channel)
  {
    const auto& path = m_profile->paths[channel];
    auto& states = m_states[channel];
    const auto& plane = planes[stride == 1 ? channel : 0];
    const size_t first = stride == 1 ? 0 : channel;
    for (size_t frame = 0, i = first; frame < programFrames; ++frame, i += stride)
    {
      const float original = plane.original[i];
      if (!std::isfinite(original))
      {
        Discontinuity();
        return {};
      }
      double value = static_cast<double>(original) * path.gain;
      for (size_t j = 0; j < states.size(); ++j)
      {
        const auto& b = path.sections[j];
        auto& state = states[j];
        const double filtered = b.b0 * value + state.x;
        state.x = b.b1 * value + state.y - b.a1 * filtered;
        state.y = b.b2 * value - b.a2 * filtered;
        value = filtered;
      }
      // The path never amplifies a peak, but a lossy decoder can already give
      // one above full scale. Leave it to the output, like in the original.
      plane.processed[i] = static_cast<float>(value);
    }
    // Let tails below the range of float samples settle without changing
    // the floating-point environment of the engine.
    for (auto& state : states)
      if (std::abs(state.x) < 1.e-60 && std::abs(state.y) < 1.e-60)
        state = {};
  }
  return {current.account, current.opening};
}
} // namespace AE::PEQ
