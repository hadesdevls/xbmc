/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelData.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace AE::ROOM
{
// A correction this long is already more than any room needs, and at 192 kHz in eight
// speakers it is what a fast computer can play.
constexpr double MAX_SECONDS = 3;
constexpr size_t MAX_BYTES = 64 * 1024 * 1024; // Of each file, and of all the filters together.
constexpr size_t MAX_ROUTES = 64;
constexpr size_t MAX_TEXT = 256 * 1024; // Of a text. One of 64 filters does not reach 32 KB.
constexpr size_t MAX_FILES = 64; // Those that a list names.
constexpr unsigned int MIN_RATE = 8000;
constexpr unsigned int MAX_RATE = 384000;

enum class Code
{
  CANCELLED,
  UNREADABLE,
  TOO_LARGE,
  WAVE, // Not a WAV file, or of a kind that has no use here.
  DAMAGED, // It ends too early, or a sample is not a number.
  SILENT,
  TOO_LONG,
  SPEAKERS, // Which speakers it is for is not known.
  LINE, // A line of a text cannot be used.
  MISSING, // A file that a text names is not beside it, or cannot be used.
};

struct Problem
{
  Code code;
  size_t line{0}; // Of a text, one-based.
  std::string name{}; // Of a file that a text names.
};

struct Wave
{
  unsigned int sampleRate{0};
  uint32_t mask{0}; // As WAV files number the speakers. None: it does not say.
  std::vector<std::vector<float>> channels;
};

// The sound of one speaker that goes through a filter to a speaker.
struct Route
{
  AEChannel from; // AE_CH_NULL in both: each speaker to itself.
  AEChannel to;
  size_t filter;
  double level{1};
  double delayMs{0};
  bool operator==(const Route&) const = default;
};

// One of the sample rates that a correction was made for.
struct Version
{
  unsigned int sampleRate{0};
  std::vector<std::vector<float>> filters;
  std::vector<Route> routes;
  bool operator==(const Version&) const = default;
};

struct Room
{
  std::string name; // Of the file, for people.
  std::vector<Version> versions;
  double loweredDb{0}; // What the volume goes down, so that no speaker gets louder.
  bool operator==(const Room&) const = default;
};

[[nodiscard]] std::variant<Problem, Wave> ReadWave(std::string_view bytes);

// The text that Convolver, the program of that name for Windows, reads:
//   rate, number of inputs, number of outputs, mask of the speakers. The mask is that of
//   WAV files, hexadecimal and without "0x": 3f is 5.1. 0: the usual for that number
//   the delay of each input in ms
//   the delay of each output in ms
// and for each filter
//   its WAV file
//   which channel of the file, from 0
//   the inputs, and the outputs, from 0. After the point goes how much of it: 1.5 is
//   half of input 1, 1.0 is all of it, and -1.0 all of it upside down
struct Recipe
{
  struct Part
  {
    std::string file;
    size_t line; // Where it is named.
    size_t channel;
    std::vector<Route> routes;
  };
  unsigned int sampleRate{0};
  std::vector<Part> parts;
};
[[nodiscard]] std::variant<Problem, Recipe> ReadRecipe(std::string_view text);

// The other text of Convolver: the names of the files to choose from, WAV or the text above,
// one in each line. Empty: it is not one of these. Those after MAX_FILES are left out.
struct Listed
{
  std::string file;
  size_t line;
};
[[nodiscard]] std::vector<Listed> ReadList(std::string_view text);

// A WAV file has a filter for all the speakers, for the front ones, or for each one.
[[nodiscard]] std::variant<Problem, Version> ForSpeakers(Wave wave);

// The same name for other sample rates: "Room 48 kHz.wav" and "Room 44.1 kHz.wav".
struct Named
{
  unsigned int sampleRate;
  std::string name;
};
[[nodiscard]] std::vector<Named> OtherRates(std::string_view name, unsigned int sampleRate);

// All of it in bytes, and back. Nothing where they are not as they were written.
[[nodiscard]] std::string Pack(const Room& room);
[[nodiscard]] std::optional<Room> Unpack(std::string_view bytes);

// The bytes of a file, by its name. The names that a text has come here without their folder.
using ReadFile = std::function<std::variant<Problem, std::string>(const std::string& name)>;

// A WAV file or a text, with those of the same name for other rates, or all those of a list. Not for the audio
// or the GUI thread. Only what it needs is kept: the files can go away.
[[nodiscard]] std::variant<Problem, Room> LoadRoom(const std::string& name,
                                                   const ReadFile& read,
                                                   const std::atomic<bool>& stop);
#if defined(TARGET_LINUX)
// ... from the folder where that one is.
[[nodiscard]] std::variant<Problem, Room> LoadRoom(const std::string& path,
                                                   const std::atomic<bool>& stop);
#endif
} // namespace AE::ROOM
