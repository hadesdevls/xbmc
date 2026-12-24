/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AERoomConvolver.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace AE::ROOM
{
// What to do with the sound of an output. A speaker that is in no path plays its own
// sound, at a level and with a delay.
struct Plan
{
  struct Plain
  {
    size_t delay{0};
    float gain{1};
    bool operator==(const Plain&) const = default;
  };
  std::vector<Plain> speakers;
  std::vector<std::vector<float>> filters{}; // At the rate of the output.
  std::vector<Convolver::Path> paths{};
  size_t delay{0}; // What the program takes to come out, in frames.
  size_t length{1}; // How long one frame of it is heard.
  bool Neutral() const
  {
    return paths.empty() && delay == 0 &&
           std::all_of(speakers.begin(), speakers.end(),
                       [](const Plain& speaker) { return speaker == Plain{}; });
  }
};

// Plays a plan in place, one block after another. It is made and destroyed away from
// playback, and allocates nothing while it plays.
//
// A filter can take half a second to give its main sound. When one takes over from
// another, both play the same moment of the program while one fades into the other.
// For that, the new one can need sound that has not come in yet: then it takes some
// without giving any. Or it is ahead, and gives what it still has without taking
// any. Latency() counts that too: it does not jump, and the program does not either.
//
// A start is the same: it takes in what the filter needs to know, and the first thing
// that comes out is the start of the sound. Nobody waits for the filter.
class Processor
{
public:
  // Refused: it stands for one that this computer cannot play in time.
  Processor(Plan plan, unsigned int sampleRate, bool refused = false);
  bool Refused() const { return m_refused; }

  // Takes over from the version that plays, or from the untouched sound if there is
  // none: little by little, or at once. Returns what nobody needs any more, which the
  // audio thread must leave for another one to destroy.
  std::unique_ptr<Processor> Follow(std::unique_ptr<Processor> previous, bool fade);
  bool Fading() const { return m_fadeLeft > 0 || Ahead() < 0; }
  // The sound stays as it is.
  bool Idle() const { return m_now->plan.Neutral() && m_fadeLeft == 0 && Ahead() == 0; }

  // How long the next frame that comes in takes to come out, in frames.
  size_t Latency() const;
  // Frames that can come out before any other comes in.
  size_t Surplus() const;
  // Frames that have to come in before any can come out.
  size_t Needs() const { return static_cast<size_t>(std::max<int64_t>(0, -Ahead())); }
  // Frames that have to come out until all that came in has been heard.
  size_t Rest() const;

  // One plane of interleaved samples, or one plane for each speaker. Returns the frames
  // that come out, from the start of the block: all of them, but for the changes above.
  size_t Process(std::span<float* const> planes, size_t frames);
  // The same without any coming in, up to Surplus().
  size_t Release(std::span<float* const> planes, size_t frames);
  // Takes a block and gives nothing: what it has more than it needs is its surplus.
  void Take(std::span<float* const> planes, size_t frames);
  // Leaves out what would come out next, up to Latency(). Not while it is heard.
  void Skip(size_t frames);
  // The next block does not follow the last one.
  void Discontinuity();

  // The processor time that it takes, for each second of sound.
  double Cost();

private:
  // One plan, and the place of the sound where it is.
  struct Voice
  {
    explicit Voice(Plan what);
    void Start(const Ring& ring, int64_t from);
    void Play(const Ring& ring, size_t frames, std::span<float* const> to);
    size_t Room() const;
    Plan plan;
    std::unique_ptr<Convolver> convolver;
    std::vector<bool> filtered;
    int64_t at{0};
  };
  // How many frames came in that it has not reached. Less than none: it needs them.
  int64_t Ahead() const { return m_ring->End() - m_now->at; }
  size_t Play(std::span<float* const> planes, size_t frames);

  unsigned int m_rate;
  bool m_refused;
  std::unique_ptr<Ring> m_ring;
  std::unique_ptr<Voice> m_now;
  std::unique_ptr<Voice> m_last; // The one that fades out, or the untouched sound.
  size_t m_fadeFrames;
  size_t m_fadeLeft{0};
  std::vector<float> m_samples; // Room for a part of a block of both.
  std::vector<float*> m_to;
  std::vector<float*> m_from;
};
} // namespace AE::ROOM
