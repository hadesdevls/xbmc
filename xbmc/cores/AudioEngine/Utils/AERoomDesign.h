/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPcmControl.h"
#include "AERoomFile.h"
#include "AERoomProcessor.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace AE::ROOM
{
// What an output does with a correction, at its rate and for its speakers. A speaker
// without a filter waits for the others. Nothing: it sends sound to a speaker that this
// output does not have, or it is for none of them. Not for the audio thread.
[[nodiscard]] std::optional<Plan> Prepare(const Room& room,
                                          std::span<const AEChannel> speakers,
                                          unsigned int sampleRate);

// Which filter each speaker has, for people. Nothing, as above.
struct Heard
{
  const Version* version;
  std::vector<std::vector<const Route*>> speakers; // The routes that end in each one.
};
[[nodiscard]] std::optional<Heard> Listen(const Room& room,
                                          std::span<const AEChannel> speakers,
                                          unsigned int sampleRate);

// What a speaker of those makes of its own sound at some frequencies, for a drawing: in dB, each
// one with a twelfth of an octave around it. One that has only the sound of others: of the
// first of these. Not for the GUI thread. Empty: it has no filter.
constexpr double SILENCE_DB = -60; // And nothing less.
[[nodiscard]] std::vector<double> Response(const Heard& heard,
                                           size_t speaker,
                                           std::span<const double> hertz);

// How far the volume has to go down, in steps of 0.1 dB, so that no speaker gets louder
// at any frequency.
[[nodiscard]] double MissingDb(const Room& room);

// A processor busy for more than this with one thing cannot be trusted to reach the end
// of a film without a cut.
constexpr double MAX_COST = 0.5;

struct Correction
{
  using Content = Room;
  using Processor = ROOM::Processor;
  static std::unique_ptr<Processor> Make(const Room* room, const SOUND::Output& output);

  static constexpr std::string_view TITLE = "LibreELEC Hades room correction 1 ";
  static constexpr size_t MAX_FILE = MAX_BYTES + 1024 * 1024;
  static std::string Write(const SOUND::Choice<Room>& choice);
  static std::optional<SOUND::Choice<Room>> Parse(std::string text);
};
using Choice = SOUND::Choice<Room>;
using Control = SOUND::Control<Correction>;
} // namespace AE::ROOM

extern template class AE::SOUND::Control<AE::ROOM::Correction>;
