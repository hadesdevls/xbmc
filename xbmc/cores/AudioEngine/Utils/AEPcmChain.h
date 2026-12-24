/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AELimiter.h"
#include "AEPeqControl.h"
#include "AERoomDesign.h"
#include "AESpeakers.h"

#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace AE::SOUND
{
// Whether the computer keeps up with what it does to the sound.
class Load
{
public:
  // One more block. True: it takes so long that the sound would end up being cut.
  bool Add(double busySeconds, double soundSeconds);
  void Clear() { *this = {}; }

private:
  double m_busy{0};
  double m_sound{0};
  int m_high{0}; // How many times in a row it was too much.
};

// All that the user can put in the way of decoded sound, in its order: the bass of small
// speakers, the equalizer, the correction of the room, and the level and distance of each
// speaker. None of it is there by default, and then the sound is not touched.
//
// The controls can be used from any thread. The rest belongs to the engine.
class Chain
{
public:
  PEQ::Control& Equalizer() { return m_equalizer; }
  ROOM::Control& Room() { return m_room; }
  SPEAKERS::Control& Speakers() { return m_speakers; }

  enum class Trouble
  {
    REFUSED, // At this rate the room correction takes too long. The sound plays without it.
    TOO_SLOW // It took too long while it played, and has to be turned off.
  };
  using Tell = void (*)(Trouble, unsigned int sampleRate);
  // Who hears of it, from the thread of the engine.
  void OnTrouble(Tell tell) { m_tell = tell; }

  // While the output is set up and nothing plays. No output: it has no decoded sound.
  void Open(std::optional<Output> output, std::optional<Place> place = {});
  void Move(const Place& place);
  // Between two blocks, what the user changed since the last one.
  void Exchange(bool playing);
  // The next block does not follow the last one.
  void Discontinuity();

  // See ROOM::Processor. The rest of it adds no delay.
  size_t Latency() const { return m_roomNow ? m_roomNow->Latency() : 0; }
  size_t Surplus() const { return m_roomNow ? m_roomNow->Surplus() : 0; }
  size_t Needs() const { return m_roomNow ? m_roomNow->Needs() : 0; }
  size_t Rest() const;
  // What comes out is not what goes in at that moment.
  bool Delays() const { return Latency() > 0 || Needs() > 0; }

  // One block of the program, in place, as one plane of interleaved samples or one plane for
  // each speaker. The program itself is in its first `heard` frames, and silence that makes up
  // for time in the others. Volume is what the engine applies after it. Returns the frames that
  // come out, from the start of the block.
  size_t Process(std::span<float* const> planes, size_t heard, size_t frames, float volume);
  // The same with nothing new, up to Surplus().
  size_t Release(std::span<float* const> planes, size_t frames, float volume);

  // The same as Process(), and nothing comes out: for a start that waits for its place. Only
  // while it Needs().
  void Take(std::span<float* const> planes, size_t heard, size_t frames);
  // Leaves out what would come out next, up to Latency().
  void Skip(size_t frames);

private:
  void Enter(std::span<float* const> planes, size_t heard);
  size_t Finish(std::span<float* const> planes, size_t frames, float volume);
  void Limit(std::span<float* const> planes, size_t frames, float volume, bool hold);
  void Refused();

  PEQ::Control m_equalizer;
  ROOM::Control m_room;
  SPEAKERS::Control m_speakers;
  // Those that play.
  std::unique_ptr<PEQ::Processor> m_equalizerNow;
  std::unique_ptr<ROOM::Processor> m_roomNow;
  std::unique_ptr<SPEAKERS::Processor> m_speakersNow;
  size_t m_count{0};
  unsigned int m_rate{0};
  CAELimiter m_limiter;
  bool m_limited{false};
  Load m_load;
  std::atomic<Tell> m_tell{nullptr};
  // What was told, to say it once.
  std::shared_ptr<const ROOM::Room> m_refused;
  unsigned int m_refusedRate{0};
};
} // namespace AE::SOUND
