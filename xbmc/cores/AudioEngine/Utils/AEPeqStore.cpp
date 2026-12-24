/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqStore.h"

#include <charconv>
#include <cmath>
#include <memory>
#include <string_view>
#include <utility>

namespace AE::PEQ
{
// The first line is a comment for whoever opens the file as filters: the title, a
// checksum of all that follows it, "on" or "off", and the tenths of a dB that the
// user agreed to lower. The text of the filters is not changed.
std::string Equalizer::Write(const Choice& choice)
{
  return (choice.on ? " on " : " off ") +
         std::to_string(std::lround(choice.filters->loweredDb * 10)) + "\n" + choice.filters->text;
}

std::optional<Choice> Equalizer::Parse(std::string file)
{
  std::string_view text = file;
  const bool on = text.starts_with(" on ");
  if (!on && !text.starts_with(" off "))
    return {};
  text.remove_prefix(on ? 4 : 5);
  unsigned int tenths = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), tenths);
  const size_t digits = end - text.data();
  if (error != std::errc() || digits == text.size() || *end != '\n')
    return {};
  text.remove_prefix(digits + 1);
  auto read = Read(text);
  auto* profile = std::get_if<Profile>(&read);
  if (!profile)
    return {};
  // What the user agreed to lower, whatever this version would ask for.
  return Choice{std::make_shared<const Filters>(
                    Filters{std::string(text), std::move(*profile), tenths / 10.}),
                on};
}

#if defined(TARGET_LINUX)
Saved LoadChoice(const std::string& file)
{
  return SOUND::LoadChoice<Equalizer>(file);
}

bool SaveChoice(const std::string& file, const Choice& choice)
{
  return SOUND::SaveChoice<Equalizer>(file, choice);
}

Control::Own LoadOwn(const std::string& file, std::vector<std::string>& damaged)
{
  return SOUND::LoadOwn<Equalizer>(file, damaged);
}
#endif
} // namespace AE::PEQ
