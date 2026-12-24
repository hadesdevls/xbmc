/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelData.h"

#include <algorithm>
#include <bitset>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace AE::PEQ
{
// Read the entire file, including any final unterminated line. A file reader must detect
// overflow before handing the text to Read(). Never feed it a truncated prefix.
constexpr size_t MAX_BYTES = 64 * 1024;
constexpr size_t MAX_LINE_BYTES = 512;

// The filter designer supplies its own bounds, including the number of slots per speaker.
struct Limits
{
  size_t maxBands;
  double minFrequency;
  double minQ;
  double maxQ;
  double maxAbsGain;
  double minPreamp;
  double maxPreamp;
};

struct Band
{
  double frequency{};
  double q{};
  double db{};
  bool on{};
  size_t line{};
  unsigned int number{}; // zero for an unnumbered filter
};

enum class Syntax
{
  UNIQUE,
  EQUALIZER_APO
};

struct Adjustment
{
  double db;
  size_t line;
};

struct Channel
{
  AEChannel speaker;
  double preDb{};
  size_t preampLine{}; // zero for the default unity gain
  std::vector<Band> effects;
  std::vector<Adjustment> adjustments{};
};

struct Profile
{
  unsigned int sampleRate;
  std::vector<Channel> channels;
};

enum class Code
{
  INVALID_SETUP,
  TOO_LARGE,
  LINE_TOO_LONG,
  INVALID_TEXT,
  EMPTY,
  UNKNOWN_DIRECTIVE,
  INVALID_CHANNEL,
  MISSING_CHANNEL,
  EMPTY_SECTION,
  INVALID_PREAMP,
  DUPLICATE_PREAMP,
  INVALID_FILTER,
  UNSUPPORTED_FILTER,
  DUPLICATE_FILTER,
  FREQUENCY,
  GAIN,
  QUALITY,
  TOO_MANY_FILTERS
};

struct Failure
{
  Code code;
  size_t line; // one-based, zero for an invalid configuration
};

using Result = std::variant<Failure, Profile>;

namespace detail
{
inline std::string_view Next(std::string_view& text)
{
  text.remove_prefix(std::min(text.find_first_not_of(" \t"), text.size()));
  const auto word = text.substr(0, text.find_first_of(" \t"));
  text.remove_prefix(word.size());
  return word;
}

// Decimal point only. A comma can be either a decimal or a thousands separator.
inline bool Decimal(std::string_view word, double& value)
{
  const auto digits = word.substr(word.starts_with('+') || word.starts_with('-') ? 1 : 0);
  if (digits.empty() || digits.front() < '0' || digits.front() > '9' || digits.back() == '.')
    return false;
  if (word.starts_with('+'))
    word.remove_prefix(1);
  const char* end = word.data() + word.size();
  const auto parsed = std::from_chars(word.data(), end, value, std::chars_format::fixed);
  return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(value);
}

inline AEChannel Speaker(std::string_view name)
{
  static constexpr std::pair<std::string_view, AEChannel> names[]{
      {"L", AE_CH_FL},   {"R", AE_CH_FR},   {"C", AE_CH_FC},   {"SUB", AE_CH_LFE},
      {"RL", AE_CH_BL},  {"RR", AE_CH_BR},  {"SL", AE_CH_SL},  {"SR", AE_CH_SR},
      {"FL", AE_CH_FL},  {"FR", AE_CH_FR},  {"FC", AE_CH_FC},  {"LFE", AE_CH_LFE},
      {"BL", AE_CH_BL},  {"BR", AE_CH_BR},  {"BC", AE_CH_BC},  {"RC", AE_CH_BC}};
  for (const auto& [label, speaker] : names)
    if (label == name)
      return speaker;
  return AE_CH_NULL;
}
} // namespace detail

//! Read a preview for this PCM layout. A successful read still needs filter preparation,
//! including stability and peak checks, on the confirmed output before it can be applied.
[[nodiscard]] inline Result Read(std::string_view text,
                                 std::span<const AEChannel> layout,
                                 unsigned int sampleRate,
                                 const Limits& limits,
                                 Syntax syntax = Syntax::UNIQUE)
{
  const bool apo = syntax == Syntax::EQUALIZER_APO;
  using namespace detail;
  if (text.size() > MAX_BYTES)
  {
    const auto lines = std::count(text.begin(), text.begin() + MAX_BYTES, '\n');
    return Failure{Code::TOO_LARGE, 1 + static_cast<size_t>(lines)};
  }
  if (layout.empty() || !sampleRate || !limits.maxBands || !(limits.minFrequency > 0) ||
      !(limits.minFrequency < sampleRate * 0.5) || !(limits.minQ > 0) ||
      !(limits.maxQ >= limits.minQ) || !std::isfinite(limits.maxQ) ||
      !(limits.maxAbsGain >= 0) || !std::isfinite(limits.maxAbsGain) ||
      !(limits.minPreamp <= 0) || !std::isfinite(limits.minPreamp) ||
      !(limits.maxPreamp >= 0) || !std::isfinite(limits.maxPreamp))
    return Failure{Code::INVALID_SETUP, 0};

  Profile profile{sampleRate, {}};
  std::bitset<AE_CH_MAX> available;
  for (AEChannel speaker : layout)
  {
    if (speaker < AE_CH_FL || speaker > AE_CH_BROC || available[speaker])
      return Failure{Code::INVALID_SETUP, 0};
    available.set(speaker);
    profile.channels.push_back({speaker, 0, 0, {}});
  }

  auto selected = available;
  size_t emptySection = 0;
  size_t number = 0;
  bool found = false;
  if (text.starts_with("\xef\xbb\xbf"))
    text.remove_prefix(3);
  while (!text.empty())
  {
    ++number;
    const auto newline = text.find('\n');
    auto line = text.substr(0, newline);
    text.remove_prefix(line.size() + (newline != text.npos));
    if (newline != text.npos && line.ends_with('\r'))
      line.remove_suffix(1);
    if (line.size() > MAX_LINE_BYTES)
      return Failure{Code::LINE_TOO_LONG, number};
    if (std::any_of(line.begin(), line.end(),
                    [](unsigned char c) { return (c < ' ' && c != '\t') || c == 127; }))
      return Failure{Code::INVALID_TEXT, number};

    const auto comment = line.find('#');
    if (comment != line.npos && comment && line[comment - 1] != ' ' && line[comment - 1] != '\t')
      return Failure{Code::INVALID_TEXT, number};
    line = line.substr(0, comment);
    if (line.find_first_not_of(" \t") == line.npos)
      continue;

    const auto colon = line.find(':');
    if (colon == line.npos)
      return Failure{Code::UNKNOWN_DIRECTIVE, number};
    auto head = line.substr(0, colon);
    auto args = line.substr(colon + 1);
    const auto command = Next(head);
    const auto id = Next(head);
    if (command == "Channel" && id.empty())
    {
      if (emptySection)
        return Failure{Code::EMPTY_SECTION, emptySection};
      emptySection = number;
      selected.reset();
      auto name = Next(args);
      if (name == "ALL" || name == "all")
      {
        if (!Next(args).empty())
          return Failure{Code::INVALID_CHANNEL, number};
        selected = available;
        continue;
      }
      do
      {
        const auto speaker = Speaker(name);
        if (speaker == AE_CH_NULL || selected[speaker])
          return Failure{Code::INVALID_CHANNEL, number};
        if (!available[speaker])
          return Failure{Code::MISSING_CHANNEL, number};
        selected.set(speaker);
        name = Next(args);
      } while (!name.empty());
      continue;
    }

    emptySection = 0;
    found = true;
    if (command == "Preamp" && id.empty())
    {
      double db;
      // Equalizer APO sums the offsets for each selected speaker in dB. Bound
      // individual offsets too, but check the net gain after all groups are known.
      const double ceiling = apo ? std::max(-limits.minPreamp, limits.maxPreamp) : limits.maxPreamp;
      if (!Decimal(Next(args), db) || db < limits.minPreamp || db > ceiling ||
          Next(args) != "dB" || !Next(args).empty())
        return Failure{Code::INVALID_PREAMP, number};
      for (auto& channel : profile.channels)
      {
        if (!selected[channel.speaker])
          continue;
        if (!apo && channel.preampLine)
          return Failure{Code::DUPLICATE_PREAMP, number};
        channel.preDb += db;
        if (!std::isfinite(channel.preDb))
          return Failure{Code::INVALID_PREAMP, number};
        channel.adjustments.push_back({db, number});
        channel.preampLine = number;
      }
      continue;
    }

    if (command != "Filter")
      return Failure{Code::UNKNOWN_DIRECTIVE, number};
    Band band;
    band.line = number;
    if (!id.empty())
    {
      const char* end = id.data() + id.size();
      const auto parsed = std::from_chars(id.data(), end, band.number);
      if (parsed.ec != std::errc{} || parsed.ptr != end || !band.number || !Next(head).empty())
        return Failure{Code::INVALID_FILTER, number};
    }
    const auto enabled = Next(args);
    if (enabled != "ON" && enabled != "OFF")
      return Failure{Code::INVALID_FILTER, number};
    band.on = enabled == "ON";
    const auto type = Next(args);
    if (type != "PK" && !(apo && (type == "PEQ" || type == "Modal")))
      return Failure{Code::UNSUPPORTED_FILTER, number};
    if (Next(args) != "Fc" || !Decimal(Next(args), band.frequency) ||
        band.frequency < limits.minFrequency || band.frequency >= sampleRate * 0.5 ||
        Next(args) != "Hz")
      return Failure{Code::FREQUENCY, number};
    if (Next(args) != "Gain" || !Decimal(Next(args), band.db) ||
        std::abs(band.db) > limits.maxAbsGain || Next(args) != "dB")
      return Failure{Code::GAIN, number};
    if (Next(args) != "Q" || !Decimal(Next(args), band.q) || band.q < limits.minQ ||
        band.q > limits.maxQ || !Next(args).empty())
      return Failure{Code::QUALITY, number};

    for (auto& channel : profile.channels)
    {
      if (!selected[channel.speaker])
        continue;
      if (channel.effects.size() >= limits.maxBands)
        return Failure{Code::TOO_MANY_FILTERS, number};
      // In Equalizer APO the number is a label. Repeated labels add stages in order.
      if (!apo && band.number &&
          std::any_of(channel.effects.begin(), channel.effects.end(),
                      [&](const Band& b) { return b.number == band.number; }))
        return Failure{Code::DUPLICATE_FILTER, number};
      channel.effects.push_back(band);
    }
  }

  if (emptySection)
    return Failure{Code::EMPTY_SECTION, emptySection};
  if (!found)
    return Failure{Code::EMPTY, 1};
  for (const auto& channel : profile.channels)
    if (channel.preDb < limits.minPreamp || channel.preDb > limits.maxPreamp)
      return Failure{Code::INVALID_PREAMP, channel.preampLine};
  return profile;
}
} // namespace AE::PEQ
