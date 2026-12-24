/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <limits>

namespace KODI::UTILS::AUDIO_TIME
{
// Only the CUE reader can establish these indices. A chapter in a container
// can have the same millisecond offsets as a track in a sheet.
struct CueIndices
{
  int start{-1};
  int end{0}; // Zero means the last track in the recording.

  static constexpr int64_t Milliseconds(int index) { return int64_t{index} * 1000 / 75; }

  constexpr bool Matches(int64_t startMs, int64_t endMs) const
  {
    constexpr auto max = std::numeric_limits<int>::max();
    return start >= 0 && startMs <= max && Milliseconds(start) == startMs &&
           (end ? end > start && endMs <= max && Milliseconds(end) == endMs : endMs == 0);
  }

  // Matches bounds each index to 161,061,273 before the multiplication.
  static constexpr int64_t Frame(int index, unsigned int rate)
  {
    return int64_t{index} * rate / 75;
  }
};
} // namespace KODI::UTILS::AUDIO_TIME
