/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/AudioPlaybackTime.h"
#include "utils/CueIndices.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace KODI::UTILS::AUDIO_TIME
{
// First seek exactly as for a chapter. Retain the sub-millisecond tail in
// the PCM ring until every packet up to the first wanted sample checks out.
class CueCut
{
public:
  bool Begin(CueIndices cue,
             int64_t position,
             unsigned int rate,
             unsigned int stride,
             unsigned int capacity)
  {
    Cancel();
    if (!rate || !stride || cue.start < 0 || position < cue.Milliseconds(cue.start) ||
        position > std::numeric_limits<int>::max() ||
        (cue.end && position >= cue.Milliseconds(cue.end)))
      return false;

    const int64_t coarse = WholeFrames(position, rate);
    const int64_t target =
        position == cue.Milliseconds(cue.start) ? cue.Frame(cue.start, rate) : coarse;
    const int64_t last = cue.end ? cue.Frame(cue.end, rate) : -1;
    const int64_t delta = target - coarse;
    if (delta < 0 || delta >= capacity / stride ||
        delta > std::numeric_limits<int>::max() / stride || (last >= 0 && last <= target))
      return false;

    m_state = State::PACKET;
    m_rate = rate;
    m_stride = stride;
    m_expected = coarse;
    m_target = target;
    m_end = last;
    m_skip = static_cast<int>(delta * stride);
    return true;
  }

  // Continue only while the next converted frame maps to a known packet.
  // In particular, a decoder draining delayed output cannot prove this.
  bool Inspect(double pts,
               double duration,
               unsigned int rate,
               unsigned int samples,
               uint64_t bytes,
               std::size_t prefix)
  {
    if (m_state != State::PACKET)
      return false;

    constexpr double tolerance = 0.0001; // Fraction of one sample.
    const double first = pts / DVD_TIME_BASE * rate;
    const double count = duration / DVD_TIME_BASE * rate;
    if (!samples || rate != m_rate || bytes != uint64_t{samples} * m_stride ||
        prefix > samples || !(pts >= 0 && std::abs(first + prefix - m_expected) <= tolerance &&
                              std::abs(count - samples) <= tolerance))
    {
      Cancel();
      return false;
    }
    m_expected += samples - static_cast<unsigned int>(prefix);
    if (m_expected <= m_target)
      return true;

    m_state = State::READY;
    return false;
  }

  // A decoded frame can arrive in several writes. Discard the leading
  // samples once, and only if the queue contains the target as well.
  template<class Buffer>
  bool Apply(Buffer& buffer, int64_t& remaining, bool ending)
  {
    if (m_state == State::READY &&
        buffer.getMaxReadSize() >= static_cast<unsigned int>(m_skip) + m_stride)
    {
      if (!m_skip || buffer.SkipBytes(m_skip))
      {
        remaining = m_end < 0 ? -1 : m_end - m_target;
        m_state = State::PLAYING;
      }
      else
        Cancel();
    }
    else if (ending)
      Cancel();
    return !Pending();
  }

  // On a shared decoder the first sample is already at the preceding
  // boundary. Never trim again, even when the next item is a chapter.
  void Continue(CueIndices cue, int64_t endMs, int64_t& remaining)
  {
    const bool playing = m_state == State::PLAYING;
    Cancel();
    if (!playing || m_end < 0 || endMs <= 0)
      return;

    if (cue.start >= 0 && cue.end && cue.Frame(cue.start, m_rate) == m_end)
    {
      const auto end = cue.Frame(cue.end, m_rate);
      remaining = end - m_end;
      m_end = end;
      m_state = State::PLAYING;
    }
    else
      remaining = std::max<int64_t>(0, WholeFrames(endMs, m_rate) - m_end);
  }

  void Cancel() { m_state = State::NONE; }
  bool Pending() const { return m_state == State::PACKET || m_state == State::READY; }

private:
  enum class State : uint8_t
  {
    NONE,
    PACKET,
    READY,
    PLAYING,
  };
  State m_state{State::NONE};
  unsigned int m_rate{0};
  unsigned int m_stride{0};
  int m_skip{0};
  int64_t m_expected{0};
  int64_t m_target{0};
  int64_t m_end{-1};
};
} // namespace KODI::UTILS::AUDIO_TIME
