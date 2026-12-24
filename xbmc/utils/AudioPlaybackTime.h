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

constexpr int64_t TrackDuration(int64_t start, int64_t end)
{
  return start >= 0 && end > start ? end - start : 0;
}

// A known track end bounds a relative seek. For a stream of unknown length
// a nonnegative position is still meaningful.
constexpr int64_t TrackPosition(int64_t time, int64_t duration)
{
  if (time < 0)
    return 0;
  return duration > 0 && time > duration ? duration : time;
}

// The track clock is in milliseconds. The configured steps are in seconds
// and whole percentage points. On short tracks use the proportional step.
constexpr int64_t RelativeSeek(int64_t time,
                               int64_t duration,
                               bool useTime,
                               int largeStepSeconds,
                               int seconds,
                               int percent)
{
  if (duration <= 0)
    return 0;

  int64_t delta;
  if (useTime && duration > 2000LL * largeStepSeconds)
    delta = 1000LL * seconds;
  else
  {
    if (percent < -100 || percent > 100)
      return TrackPosition(time, duration);

    // Truncate the final position to a whole millisecond. A backward step
    // can have a negative remainder. Split the product to avoid overflow.
    const int64_t fraction = duration % 100 * percent;
    delta = duration / 100 * percent + fraction / 100 - (fraction % 100 < 0 ? 1 : 0);
  }

  if (delta > 0 && time >= duration - delta)
    return duration;
  if (delta < 0 && time <= -delta)
    return 0;
  return TrackPosition(time + delta, duration);
}

// Decoder offsets are absolute, while a requested percentage is relative to
// the song. An unknown end only permits seeking to its start.
inline int64_t CuePosition(int64_t start, int64_t end, double percent)
{
  if (start < 0 || end <= start || !(percent > 0 && percent <= 100))
    return start;

  const double offset = static_cast<double>(end - start) * percent / 100.0;
  return percent == 100 || offset >= static_cast<double>(end - start)
             ? end
             : start + static_cast<int64_t>(offset);
}

// Each complete passthrough unit spans an integral number of source samples.
// Round the unit before adding it to the (potentially long) track counter.
inline int64_t PacketFrames(double duration, unsigned int rate)
{
  const double frames = duration / 1000.0 * rate;
  return frames >= 0.0 && frames < static_cast<double>(std::numeric_limits<int64_t>::max())
             ? static_cast<int64_t>(frames + 0.5)
             : 0;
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
