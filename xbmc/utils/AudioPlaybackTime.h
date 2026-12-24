/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace KODI::UTILS::AUDIO_TIME
{
// Subtract in the wrapping RTP clock, then widen before scaling to milliseconds.
constexpr int64_t RtpMilliseconds(uint32_t start, uint32_t timestamp, int rate)
{
  return rate > 0 ? static_cast<int64_t>(timestamp - start) * 1000 / rate : -1;
}

inline double Milliseconds(int64_t frames, unsigned int rate, double delay = 0.0)
{
  return (static_cast<double>(frames) / rate - delay) * 1000.0;
}

// Return the first sample whose whole-millisecond playback time reaches the
// requested position. Use the same clock, including the output delay, both ways.
inline int64_t FrameForPosition(double time, unsigned int rate, double delay = 0.0)
{
  constexpr double limit = static_cast<double>(std::numeric_limits<int64_t>::max());
  const double frames = (time / 1000.0 + delay) * rate;
  if (!rate || !(time >= 0.0 && time < limit && frames >= 0.0 && frames < limit))
    return -1;

  const int64_t nearest = std::llround(frames);
  return Milliseconds(nearest, rate, delay) < time ? nearest + 1 : nearest;
}

// Track boundaries count complete samples. A long track must not trigger an
// early transition if the number of samples exceeds the counter's range.
inline int64_t WholeFrames(int64_t time, unsigned int rate)
{
  if (time <= 0)
    return 0;

  const double frames = static_cast<double>(time) * rate / 1000.0;
  return frames < static_cast<double>(std::numeric_limits<int64_t>::max())
             ? static_cast<int64_t>(frames)
             : std::numeric_limits<int64_t>::max();
}
} // namespace KODI::UTILS::AUDIO_TIME
