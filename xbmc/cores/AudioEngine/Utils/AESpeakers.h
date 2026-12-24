/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmControl.h"
#include "AEPeqDesign.h"
#include "AERoomProcessor.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::SPEAKERS
{
constexpr double MAX_DB = 12;
constexpr double MIN_METRES = 0.3;
constexpr double MAX_METRES = 20;
constexpr double USUAL_METRES = 3;
constexpr double METRES_PER_SECOND = 343; // Sound, in air at 20 degrees.
constexpr unsigned int MIN_CUT = 40;
constexpr unsigned int MAX_CUT = 200;

// The speakers that are of the same kind in a room.
enum class Group
{
  FRONT,
  CENTRE,
  SIDE,
  BACK,
  COUNT
};
[[nodiscard]] std::optional<Group> GroupOf(AEChannel speaker); // None: the subwoofer.
// "FL", as the files of this name them. None: it is not one that an output can have.
[[nodiscard]] std::string_view NameOf(AEChannel speaker);

// What the user says of the speakers of one output.
struct SpeakerSet
{
  struct Speaker
  {
    double db{0};
    double metres{USUAL_METRES}; // From where people sit.
    bool operator==(const Speaker&) const = default;
  };
  std::map<AEChannel, Speaker> speakers; // Those that are not as usual.
  // Small ones: under this frequency (Hz) their sound goes to the subwoofer. 0: it stays.
  std::array<unsigned int, static_cast<size_t>(Group::COUNT)> cuts{};
  // Films and receivers count on a subwoofer that plays its channel 10 dB louder than the
  // others: what comes from them goes in that much lower. False: this one does not.
  bool louder{true};

  Speaker Of(AEChannel speaker) const;
  void Put(AEChannel speaker, const Speaker& how);
  // Small speakers, and what their bass needs.
  bool MovesBass() const;
  // How far down everything goes, so that none gets louder than it was.
  double LoweredDb() const;
  bool ChangesSound() const;
  bool operator==(const SpeakerSet&) const = default;
};

// Moves the bass of the small speakers to the subwoofer, in place. Two filters of fourth
// order (Linkwitz and Riley) split it: what they leave in each one adds up to the same level
// at every frequency.
class Bass
{
public:
  Bass(const SpeakerSet& setup, std::span<const AEChannel> speakers, unsigned int sampleRate);
  bool Neutral() const { return m_low.empty(); }
  // One plane of interleaved samples, or one for each speaker.
  void Process(std::span<float* const> planes, size_t frames);
  void Discontinuity();

private:
  struct Filter // One section after another, twice the same.
  {
    PEQ::Biquad section;
    double states[2][2]{};
    double Next(double value);
    void Settle();
  };
  struct Speaker
  {
    size_t place;
    size_t cut;
    Filter high;
  };
  size_t m_count;
  size_t m_subwoofer{0};
  double m_level{1};
  std::vector<Speaker> m_speakers;
  std::vector<Filter> m_low; // One for each frequency.
  std::vector<double> m_sums;
};

// All of it, before and after what the other parts do to the sound: the bass first, and at
// the end the level and the distance. A nearer speaker waits for the farthest one, which
// does not: nothing gets later for the picture.
class Processor
{
public:
  Processor(const SpeakerSet& setup, std::span<const AEChannel> speakers, unsigned int sampleRate);
  std::unique_ptr<Processor> Follow(std::unique_ptr<Processor> previous, bool fade);
  bool Fading() const { return m_left > 0 || m_trim->Fading(); }
  bool Neutral() const { return m_neutral; }
  void MoveBass(std::span<float* const> planes, size_t frames);
  void Trim(std::span<float* const> planes, size_t frames) { m_trim->Process(planes, frames); }
  size_t Rest() const { return m_trim->Rest(); }
  void Discontinuity();

private:
  bool m_neutral;
  std::unique_ptr<Bass> m_bass;
  std::unique_ptr<Bass> m_last; // The one that fades out.
  std::unique_ptr<ROOM::Processor> m_trim;
  size_t m_count;
  size_t m_settle; // The low filters start from nothing, and need this to be as they should.
  size_t m_fade;
  size_t m_left{0};
  std::vector<float> m_samples; // Room for a part of a block.
};

struct Trimmed
{
  using Content = SpeakerSet;
  using Processor = SPEAKERS::Processor;
  static std::unique_ptr<Processor> Make(const SpeakerSet* setup, const SOUND::Output& output);

  static constexpr std::string_view TITLE = "# LibreELEC Hades PCM speakers 1 ";
  static constexpr size_t MAX_FILE = 4096;
  static std::string Write(const SOUND::Choice<SpeakerSet>& choice);
  static std::optional<SOUND::Choice<SpeakerSet>> Parse(std::string text);
};
using Choice = SOUND::Choice<SpeakerSet>;
using Control = SOUND::Control<Trimmed>;
} // namespace AE::SPEAKERS

extern template class AE::SOUND::Control<AE::SPEAKERS::Trimmed>;
