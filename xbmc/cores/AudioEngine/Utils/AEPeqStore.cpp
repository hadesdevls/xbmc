/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqStore.h"

#if defined(TARGET_LINUX)
#include "platform/posix/utils/FileHandle.h"

#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace AE::PEQ
{
namespace
{
using KODI::UTILS::POSIX::CFileHandle;

// The first line is a comment for whoever opens the file as filters: this
// title, a checksum of all that follows it, "on" or "off", and the tenths of a
// dB that the user agreed to lower. The text of the filters is not changed.
constexpr std::string_view TITLE = "# LibreELEC Hades PCM equalizer 1 ";
constexpr size_t DIGITS = 16;
constexpr size_t MAX_LINE = 128;

// A file that was cut short can still be valid filters, and much louder ones.
std::string Checksum(std::string_view text)
{
  uint64_t sum = 0xcbf29ce484222325; // FNV-1a
  for (const char c : text)
    sum = (sum ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  std::array<char, DIGITS + 1> digits;
  std::snprintf(digits.data(), digits.size(), "%016llx", static_cast<unsigned long long>(sum));
  return digits.data();
}

std::optional<Choice> Parse(std::string_view text)
{
  if (!text.starts_with(TITLE))
    return {};
  text.remove_prefix(TITLE.size());
  if (text.size() < DIGITS || text.substr(0, DIGITS) != Checksum(text.substr(DIGITS)))
    return {};
  text.remove_prefix(DIGITS);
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

bool Write(const std::string& path, std::string_view text)
{
  const CFileHandle file(
      open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
  if (!file)
    return false;
  while (!text.empty())
  {
    const auto done = write(file, text.data(), text.size());
    if (done > 0)
      text.remove_prefix(done);
    else if (done == 0 || errno != EINTR)
      return false;
  }
  return fsync(file) == 0;
}
} // namespace

Saved LoadChoice(const std::string& file)
{
  // Not a link, and never a wait for something that is not a file.
  const CFileHandle input(open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (!input)
    return {{}, errno != ENOENT};
  struct stat info{};
  if (fstat(input, &info) != 0 || !S_ISREG(info.st_mode))
    return {{}, true};
  std::string text(MAX_BYTES + MAX_LINE + 1, '\0');
  size_t size = 0;
  while (size < text.size())
  {
    const auto done = read(input, text.data() + size, text.size() - size);
    if (done > 0)
      size += done;
    else if (done == 0)
      break;
    else if (errno != EINTR)
      return {{}, true};
  }
  if (size == text.size())
    return {{}, true};
  auto choice = Parse(std::string_view(text).substr(0, size));
  return choice ? Saved{std::move(*choice)} : Saved{{}, true};
}

bool SaveChoice(const std::string& file, const Choice& choice)
{
  const CFileHandle folder(
      open(file.substr(0, file.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (!folder)
    return false;
  if (LoadChoice(file).damaged && rename(file.c_str(), (file + ".damaged").c_str()) != 0)
    return false;
  if (!choice.filters)
    return (unlink(file.c_str()) == 0 || errno == ENOENT) && fsync(folder) == 0;

  const auto body = (choice.on ? " on " : " off ") +
                    std::to_string(std::lround(choice.filters->loweredDb * 10)) + "\n" +
                    choice.filters->text;
  const auto next = file + ".new";
  unlink(next.c_str());
  if (Write(next, std::string(TITLE) + Checksum(body) + body) &&
      rename(next.c_str(), file.c_str()) == 0)
    return fsync(folder) == 0;
  unlink(next.c_str());
  return false;
}
} // namespace AE::PEQ
#endif
