/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqImport.h"

namespace AE::PEQ
{
// The owner holds both buffers until delivery. Always retain the original
// in case the sink closes or reopens between mixing and the first write.
struct Plane
{
  std::span<const float> original;
  std::span<float> processed;
};

class Stamp
{
public:
  Stamp() = default;
  bool Matches(int account, uint64_t opening) const
  {
    return opening != 0 && account == m_account && opening == m_opening;
  }

private:
  friend class Processor;
  Stamp(int account, uint64_t opening) : m_account(account), m_opening(opening) {}
  int m_account{-1};
  uint64_t m_opening{};
};

class Processor
{
public:
  // Build and retire on the owner thread, never while delivering audio.
  static std::unique_ptr<Processor> Create(const Selection& selection);
  Processor(const Processor&) = delete;
  Processor& operator=(const Processor&) = delete;

  // One plane of interleaved floats, or one plane per speaker. All planes
  // are disjoint. Supply only program audio before GUI sounds and volume.
  // A default stamp means deliver the original, ignoring all scratch data.
  [[nodiscard]] Stamp Render(const Output& current, std::span<const Plane> planes, size_t frames);
  // Only the leading program frames belong to the filter clock. A pause
  // inserted for sync is delivered as silence, without consuming history.
  [[nodiscard]] Stamp RenderProgram(const Output& current,
                                    std::span<const Plane> planes,
                                    size_t frames,
                                    size_t programFrames);
  const Output& Destination() const { return m_output; }
  void Discontinuity();

private:
  struct State
  {
    double x{}, y{};
  };
  Processor(Output output, Selection::View profile);
  const Output m_output;
  const Selection::View m_profile;
  std::vector<std::vector<State>> m_states;
  bool m_retired{};
};
} // namespace AE::PEQ
