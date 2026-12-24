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
#include <optional>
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

// Active filters for each speaker. REW writes up to 20 and Peace 31.
constexpr size_t MAX_BANDS = 32;
constexpr double MIN_FREQUENCY = 10;
constexpr double MAX_FREQUENCY = 96000; // Excluded. Half of the highest PCM rate.
constexpr double MIN_Q = 0.1;
constexpr double MAX_Q = 100;
constexpr double MAX_GAIN = 30;
constexpr double MIN_PREAMP = -60;
constexpr double MAX_PREAMP = 30;

enum class Shape
{
  PEAK,
  LOW_SHELF,
  HIGH_SHELF
};

struct Band
{
  Shape shape{Shape::PEAK};
  double frequency{};
  double q{};
  double db{};
  bool on{};
  size_t line{};
  bool operator==(const Band&) const = default;
};

struct Channel
{
  AEChannel speaker; // AE_CH_NULL for any speaker that a file cannot name
  bool named{}; // The file has a section for this speaker, not only for all of them.
  double preDb{};
  size_t preampLine{}; // zero for the default unity gain
  std::vector<Band> effects{};
};

// The whole file, for any output. An output uses the entries of its own speakers.
struct Profile
{
  std::vector<Channel> channels;

  const Channel& For(AEChannel speaker) const
  {
    const auto found = std::find_if(channels.begin(), channels.end(), [&](const Channel& channel) {
      return channel.speaker == speaker;
    });
    return found == channels.end() ? channels.back() : *found;
  }

  // The same for a speaker of an output. With one pair of surrounds, some
  // systems call it the back and others the side: a file that only names the
  // other pair means this one.
  const Channel& For(AEChannel speaker, std::span<const AEChannel> output) const
  {
    static constexpr std::pair<AEChannel, AEChannel> surrounds[]{{AE_CH_BL, AE_CH_SL},
                                                                 {AE_CH_BR, AE_CH_SR}};
    const auto& own = For(speaker);
    for (const auto& [back, side] : surrounds)
    {
      if (own.named || (speaker != back && speaker != side))
        continue;
      const auto& other = For(speaker == back ? side : back);
      if (other.named && std::find(output.begin(), output.end(), other.speaker) == output.end())
        return other;
    }
    return own;
  }
};

enum class Code
{
  TOO_LARGE,
  LINE_TOO_LONG,
  INVALID_TEXT,
  EMPTY,
  UNKNOWN_DIRECTIVE,
  INVALID_CHANNEL,
  INVALID_PREAMP,
  INVALID_FILTER,
  UNSUPPORTED_FILTER,
  FREQUENCY,
  GAIN,
  QUALITY,
  TOO_MANY_FILTERS
};

struct Failure
{
  Code code;
  size_t line; // one-based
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

inline bool Digit(char c)
{
  return c >= '0' && c <= '9';
}

// Compare ASCII without its case, whatever the language of the system.
inline bool Is(std::string_view word, std::string_view name)
{
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(word.begin(), word.end(), name.begin(), name.end(),
                    [&](char a, char b) { return lower(a) == lower(b); });
}

// A point is always decimal. A single comma is too, unless it can also
// separate thousands: 63,8 is a frequency, but 1,000 could be one or another.
inline bool Decimal(std::string_view word, double& value, bool thousands)
{
  constexpr size_t LONGEST = 32;
  const bool negative = word.starts_with('-');
  if (word.starts_with('+'))
    word.remove_prefix(1);
  const auto digits = word.substr(negative ? 1 : 0);
  if (digits.empty() || word.size() > LONGEST || !Digit(digits.front()) || !Digit(digits.back()))
    return false;
  char text[LONGEST];
  std::copy(word.begin(), word.end(), text);
  const auto comma = digits.find(',');
  if (comma != digits.npos)
  {
    if (thousands && digits.size() - comma == 4 && comma <= 3 && digits.front() != '0')
      return false;
    if (digits.find('.') != digits.npos)
      return false;
    text[comma + negative] = '.';
  }
  const char* end = text + word.size();
  const auto parsed = std::from_chars(text, end, value, std::chars_format::fixed);
  return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(value);
}

inline bool HasUnit(std::string_view word, std::string_view unit)
{
  return word.size() > unit.size() && Digit(word[word.size() - unit.size() - 1]) &&
         Is(word.substr(word.size() - unit.size()), unit);
}

// The unit can touch the number. Some programs leave no blank before it.
inline bool Quantity(std::string_view& text, std::string_view unit, double& value)
{
  auto word = Next(text);
  if (HasUnit(word, unit))
    word.remove_suffix(unit.size());
  else if (!Is(Next(text), unit))
    return false;
  return Decimal(word, value, unit == "Hz");
}

inline AEChannel Speaker(std::string_view name)
{
  static constexpr std::pair<std::string_view, AEChannel> names[]{
      {"L", AE_CH_FL},   {"R", AE_CH_FR},   {"C", AE_CH_FC},   {"SUB", AE_CH_LFE},
      {"RL", AE_CH_BL},  {"RR", AE_CH_BR},  {"SL", AE_CH_SL},  {"SR", AE_CH_SR},
      {"FL", AE_CH_FL},  {"FR", AE_CH_FR},  {"FC", AE_CH_FC},  {"LFE", AE_CH_LFE},
      {"BL", AE_CH_BL},  {"BR", AE_CH_BR},  {"BC", AE_CH_BC},  {"RC", AE_CH_BC}};
  for (const auto& [label, speaker] : names)
    if (Is(name, label))
      return speaker;
  return AE_CH_NULL;
}

// REW starts its files with a title, a date, notes and the name of the
// measurement. Only text that cannot stand for a setting may be passed over.
inline bool IsHeading(std::string_view line)
{
  const bool field = line.find(':') != line.npos;
  auto head = line.substr(0, line.find(':'));
  const auto first = Next(head);
  if (field)
  {
    for (const auto name : {"Dated", "Notes", "Equaliser", "Equalizer"})
      if (Is(first, name) && Next(head).empty())
        return true;
    // Instructions of Equalizer APO that change the sound or what is read.
    for (const auto name : {"Preamp", "Filter", "Channel", "Include", "Device", "Stage", "Copy",
                            "Delay", "GraphicEQ", "Convolution", "LoudnessCorrection", "VSTPlugin",
                            "Eval", "If", "ElseIf", "Else", "EndIf"})
      if (Is(first, name))
        return false;
  }
  else
  {
    const auto second = Next(head);
    if (Is(first, "Preamp") || Is(first, "GraphicEQ") ||
        (Is(first, "Filter") &&
         (Is(second, "ON") || Is(second, "OFF") || (!second.empty() && Digit(second.front())))))
      return false;
  }
  for (auto rest = line; !rest.empty();)
  {
    const auto word = Next(rest);
    for (const auto unit : {"dB", "Hz"})
      if ((Is(word, unit) || HasUnit(word, unit)) && (field || Is(unit, "dB")))
        return false;
  }
  return true;
}
} // namespace detail

//! Read a file of filters as Equalizer APO, REW, AutoEq or Peace write it. Everything that
//! would change the sound is either understood or refused, with the number of its line.
//! A filter that is off, or that is of no kind, changes nothing whatever it says.
[[nodiscard]] inline Result Read(std::string_view text)
{
  using namespace detail;
  if (text.size() > MAX_BYTES)
  {
    const auto lines = std::count(text.begin(), text.begin() + MAX_BYTES, '\n');
    return Failure{Code::TOO_LARGE, 1 + static_cast<size_t>(lines)};
  }

  Profile profile;
  std::bitset<AE_CH_MAX> selected;
  for (const auto speaker : {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR, AE_CH_SL,
                             AE_CH_SR, AE_CH_BC})
  {
    selected.set(speaker);
    profile.channels.push_back({speaker});
  }
  profile.channels.push_back({AE_CH_NULL});
  bool others = true;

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

    // A comment needs a blank before it. "1#2" is not a number with a comment.
    for (size_t at = line.find('#'); at != line.npos; at = line.find('#', at + 1))
      if (!at || line[at - 1] == ' ' || line[at - 1] == '\t')
      {
        line = line.substr(0, at);
        break;
      }
    if (line.find_first_not_of(" \t") == line.npos || (!found && IsHeading(line)))
      continue;

    const auto colon = line.find(':');
    if (colon == line.npos)
      return Failure{Code::UNKNOWN_DIRECTIVE, number};
    auto head = line.substr(0, colon);
    auto args = line.substr(colon + 1);
    const auto command = Next(head);
    const auto id = Next(head);
    const auto affects = [&](const Channel& channel) {
      return channel.speaker == AE_CH_NULL ? others : selected[channel.speaker];
    };
    if (Is(command, "Channel") && id.empty())
    {
      found = true;
      selected.reset();
      others = false;
      auto name = Next(args);
      if (Is(name, "ALL"))
      {
        if (!Next(args).empty())
          return Failure{Code::INVALID_CHANNEL, number};
        selected.set();
        others = true;
        continue;
      }
      do
      {
        const auto speaker = Speaker(name);
        if (speaker == AE_CH_NULL || selected[speaker])
          return Failure{Code::INVALID_CHANNEL, number};
        selected.set(speaker);
        name = Next(args);
      } while (!name.empty());
      for (auto& channel : profile.channels)
        channel.named |= affects(channel);
      continue;
    }

    if (Is(command, "Preamp") && id.empty())
    {
      found = true;
      // Equalizer APO sums the offsets for each selected speaker in dB. Bound
      // individual offsets too, but check the net gain after all groups are known.
      double db;
      if (!Quantity(args, "dB", db) || std::abs(db) > -MIN_PREAMP || !Next(args).empty())
        return Failure{Code::INVALID_PREAMP, number};
      for (auto& channel : profile.channels)
      {
        if (!affects(channel))
          continue;
        channel.preDb += db;
        channel.preampLine = number;
      }
      continue;
    }

    if (!Is(command, "Filter"))
      return Failure{Code::UNKNOWN_DIRECTIVE, number};
    found = true;
    // The number is a label. Repeated labels add stages in order.
    if (!std::all_of(id.begin(), id.end(), Digit) || !Next(head).empty())
      return Failure{Code::INVALID_FILTER, number};
    Band band;
    band.line = number;
    const auto enabled = Next(args);
    band.on = Is(enabled, "ON");
    if (!band.on && !Is(enabled, "OFF"))
      return Failure{Code::INVALID_FILTER, number};
    const auto type = Next(args);
    if (Is(type, "None"))
      continue;
    const auto error = [&]() -> std::optional<Code> {
      if (Is(type, "LSC") || Is(type, "HSC"))
        band.shape = Is(type, "LSC") ? Shape::LOW_SHELF : Shape::HIGH_SHELF;
      else if (!Is(type, "PK") && !Is(type, "PEQ") && !Is(type, "Modal"))
        return Code::UNSUPPORTED_FILTER;
      // A shelf can give its slope before the frequency. That is another filter.
      const auto label = Next(args);
      if (!Is(label, "Fc"))
        return band.shape == Shape::PEAK ? Code::FREQUENCY : Code::UNSUPPORTED_FILTER;
      if (!Quantity(args, "Hz", band.frequency) || band.frequency < MIN_FREQUENCY ||
          band.frequency >= MAX_FREQUENCY)
        return Code::FREQUENCY;
      if (!Is(Next(args), "Gain") || !Quantity(args, "dB", band.db) || std::abs(band.db) > MAX_GAIN)
        return Code::GAIN;
      if (!Is(Next(args), "Q") || !Decimal(Next(args), band.q, false) || band.q < MIN_Q ||
          band.q > MAX_Q || !Next(args).empty())
        return Code::QUALITY;
      return {};
    }();
    if (error)
    {
      if (band.on)
        return Failure{*error, number};
      continue;
    }

    for (auto& channel : profile.channels)
    {
      if (!affects(channel))
        continue;
      if (band.on && static_cast<size_t>(std::count_if(
                         channel.effects.begin(), channel.effects.end(),
                         [](const Band& other) { return other.on; })) >= MAX_BANDS)
        return Failure{Code::TOO_MANY_FILTERS, number};
      channel.effects.push_back(band);
    }
  }

  if (!found)
    return Failure{Code::EMPTY, 1};
  for (const auto& channel : profile.channels)
    if (channel.preDb < MIN_PREAMP || channel.preDb > MAX_PREAMP)
      return Failure{Code::INVALID_PREAMP, channel.preampLine};
  return profile;
}
} // namespace AE::PEQ
