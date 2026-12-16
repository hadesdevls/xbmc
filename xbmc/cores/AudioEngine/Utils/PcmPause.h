/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: decoded sound (PCM) of the video player, paused and resumed without losing or repeating
// any of it, and without playing it with the picture stopped.
//
// What Kodi does. A pause flushes the engine (CActiveAE, PAUSESTREAM, FlushEngine()): what the
// engine had sent to the sink and the sink had not written goes back to its pool unplayed (up to
// the water level, 200 ms), and what the device holds (up to 200 ms) plays with the picture
// stopped. The resume starts the sync again as for a new stream (SYNC_START): the stream is silent
// while its error is averaged (100 ms), and the error of what was lost is then corrected, by the
// player moving its clock. Measured on the simulated device (48 kHz, the device kept alive as by
// default), each pause lost 525 ms of sound, played 214 ms with the picture stopped and 765 ms of
// picture without sound, and the clock of the picture jumped 150 ms.
//
// What this does (CActiveAE::HoldPcmStream(), ResumePcmStream(); CActiveAESink, HOLDPCM and
// RESUMEGAP), for a stream of the video player (one with a clock) that plays alone, on an output
// that can take back what it was given and has not played (IAESink::TakeBack(), ALSA):
//  - when the pause comes, the sink stops waiting for room in the device (it waited up to a period,
//    50 ms, while the sound went on), takes back from the device what has not played, and gives it
//    back with what it had not written, in order (the newest frames it wrote are kept for that,
//    CWrittenTail); the engine keeps copies of it all and of what it had for the sink, in the
//    format of the sink, and its pools go back to work;
//  - while paused, the device is kept alive with its silence as before;
//  - at the resume the copies go out first, and the stream takes up its sync where it was (no
//    SYNC_START, nothing muted, the clock of the picture left alone). Before the first copy the
//    sink puts silence, or takes back the silence that the device holds, to the frame, so that it
//    plays when the picture reaches it: what played after the picture stopped (the time the pause
//    took to reach the device) less what the picture moved since (ResumeGapFrames());
// On an output that cannot take back (Pulse), or not all (ALSA through a plugin that cannot rewind),
// what the device keeps plays out with the picture stopped, as with passthrough (PassthroughPause.h),
// and the silence of the pause is held a period under it, so that the gap at the resume is never
// less than nothing (HeldSilenceWaitMs()).
// A seek, a flush, a stop and a change of the output let the copies go, as for passthrough. A
// stream without a clock is not held: the music player (PAPlayer) fades its sound out before it
// pauses and in when it resumes, and the fade that the engine has already mixed would come back.
// One that faded itself out is not flushed either (PlaysOutAtPause(), CActiveAE::
// PlaysOutPcmStream()). The flush threw away what the engine had mixed of it and the device had
// not played, the fade-out with it: the sound stopped at once, and the resume went on from what
// the stream still had, past all that was never heard. Now what was mixed plays out, the fade and
// then the silence of the mix, and the resume goes on from the stream: what is lost is what the
// engine mixed of it at no volume after the fade, less than a period of the output.
//
// Nothing of Kodi is included: tested on the host (TestPcmPause.cpp).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <vector>

namespace AE
{
namespace PCMPAUSE
{
//! The newest frames that the sink wrote to the device, as it wrote them, and which of them were
//! its own silence: what the device gives back (IAESink::TakeBack()) is the newest of them
class CWrittenTail
{
public:
  //! keeps up to capacity frames of frameSize bytes; 0 keeps nothing
  void Reset(unsigned int frameSize, unsigned int capacity)
  {
    m_frameSize = frameSize;
    m_capacity = frameSize > 0 ? capacity : 0;
    m_ring.assign(static_cast<size_t>(m_capacity) * m_frameSize, 0);
    m_runs.clear();
    m_frames = 0;
    m_end = 0;
  }

  //! frames written after the ones before (own: the sink's own silence)
  void Add(const uint8_t* data, unsigned int frames, bool own)
  {
    if (m_capacity == 0 || frames == 0)
      return;
    if (frames > m_capacity)
    {
      data += static_cast<size_t>(frames - m_capacity) * m_frameSize;
      frames = m_capacity;
    }
    for (unsigned int done = 0; done < frames;)
    {
      const unsigned int n = std::min(frames - done, m_capacity - m_end);
      memcpy(m_ring.data() + static_cast<size_t>(m_end) * m_frameSize,
             data + static_cast<size_t>(done) * m_frameSize, static_cast<size_t>(n) * m_frameSize);
      m_end = (m_end + n) % m_capacity;
      done += n;
    }
    if (!m_runs.empty() && m_runs.back().own == own)
      m_runs.back().frames += frames;
    else
      m_runs.push_back({frames, own});
    m_frames += frames;
    // the oldest go
    while (m_frames > m_capacity)
    {
      const unsigned int over = m_frames - m_capacity;
      if (m_runs.front().frames <= over)
      {
        m_frames -= m_runs.front().frames;
        m_runs.pop_front();
      }
      else
      {
        m_runs.front().frames -= over;
        m_frames -= over;
      }
    }
  }

  unsigned int Frames() const { return m_frames; }

  //! the frames of the sink's own silence that are the newest
  unsigned int OwnAtEnd() const
  {
    return !m_runs.empty() && m_runs.back().own ? m_runs.back().frames : 0;
  }

  //! Takes the newest frames off (the device gave them back): returns, in their order, the bytes of
  //! those that were not the sink's own silence
  std::vector<uint8_t> TakeBack(unsigned int frames)
  {
    frames = std::min(frames, m_frames);
    // what the newest frames were, oldest first
    std::vector<Run> taken;
    for (unsigned int left = frames; left > 0;)
    {
      Run& last = m_runs.back();
      const unsigned int n = std::min(left, last.frames);
      taken.insert(taken.begin(), Run{n, last.own});
      last.frames -= n;
      if (last.frames == 0)
        m_runs.pop_back();
      left -= n;
    }
    std::vector<uint8_t> sound;
    unsigned int at = (m_end + m_capacity - frames) % (m_capacity > 0 ? m_capacity : 1);
    for (const Run& run : taken)
    {
      for (unsigned int done = 0; done < run.frames;)
      {
        const unsigned int n = std::min(run.frames - done, m_capacity - at);
        if (!run.own)
        {
          const uint8_t* from = m_ring.data() + static_cast<size_t>(at) * m_frameSize;
          sound.insert(sound.end(), from, from + static_cast<size_t>(n) * m_frameSize);
        }
        at = (at + n) % m_capacity;
        done += n;
      }
    }
    m_frames -= frames;
    m_end = (m_end + m_capacity - frames) % (m_capacity > 0 ? m_capacity : 1);
    return sound;
  }

private:
  struct Run
  {
    unsigned int frames;
    bool own;
  };
  unsigned int m_frameSize{0};
  unsigned int m_capacity{0};
  unsigned int m_frames{0};
  unsigned int m_end{0}; //!< the frame after the newest, in the ring
  std::vector<uint8_t> m_ring;
  std::deque<Run> m_runs;
};

//! What the device keeps of what it holds when a pause takes the rest back, ms: time for the sink to
//! write its silence after it (or, at the resume, the first frame kept) before the device runs dry,
//! which in ALSA stops the stream (an underrun) and makes a receiver lock on to it again. Taken
//! back to a millisecond, the device ran dry where the sink thread waited for the processor that
//! long (on the simulated device under load: 1 pause in 10). It plays with the picture stopped, and
//! at the resume the silence before the first frame kept is that much longer: nothing is lost.
constexpr double HOLD_KEEP_MS = 5.0;

//! How long, ms, the sink waits before it writes framesMs more to a device that holds deviceMs of
//! cacheMs: 0 when there is room
inline double RoomWaitMs(double deviceMs, double framesMs, double cacheMs)
{
  return std::max(0.0, deviceMs + framesMs - cacheMs);
}

//! The frames of silence that go before the first frame kept at the pause (negative: the frames of
//! the device's own silence to take back), so that it plays when the picture reaches it.
//! \param aheadMs what the device played after the picture stopped, less what the picture moved
//!        before the engine heard of the resume (CActiveAE::ResumePcmStream())
//! \param sinceMs the time since the engine heard of it: the picture has moved that much more
//! \param deviceMs what the device holds now, which plays before the frame
//! \param rate the frames of the output in a second
inline long ResumeGapFrames(double aheadMs, double sinceMs, double deviceMs, unsigned int rate)
{
  return std::lround((aheadMs - sinceMs - deviceMs) * rate / 1000.0);
}

//! While a pause keeps the sound on an output that cannot take it back, the silence that keeps the
//! device alive, written a period at a time, is held a period under what the device held of sound
//! when the pause came (heldMs), which played out with the picture stopped: at the resume the
//! silence in the device is never more than that, and the gap before the sound (ResumeGapFrames())
//! is never less than nothing. nullopt: write the next period now; else ms to wait first.
inline std::optional<double> HeldSilenceWaitMs(double deviceMs, double heldMs, double periodMs)
{
  const double target = heldMs - periodMs;
  if (deviceMs + periodMs <= target)
    return std::nullopt;
  return std::max(1.0, deviceMs + periodMs - target);
}

//! The loudest that a stream may be mixed and still count as faded out: -60 dB (a fade to 0 ends a
//! little off it, from the steps that the engine adds up, CActiveAE::RunStages())
constexpr float FADED_OUT_VOLUME = 0.001f;

//! Whether a pause leaves what the engine mixed of a stream to play out, rather than flushing it:
//! decoded sound (pcm) of a stream without a clock (the music player's; the video player's is held
//! instead), whose fade has ended (not fading) faded out (volume)
inline bool PlaysOutAtPause(bool pcm, bool clock, bool fading, float volume)
{
  return pcm && !clock && !fading && std::fabs(volume) <= FADED_OUT_VOLUME;
}
} // namespace PCMPAUSE
} // namespace AE
