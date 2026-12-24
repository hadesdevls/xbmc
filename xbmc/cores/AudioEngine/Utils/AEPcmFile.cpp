/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPcmFile.h"

#include <array>
#include <cstdint>
#include <cstdio>

#if defined(TARGET_LINUX)
#include "platform/posix/utils/FileHandle.h"

#include <cerrno>
#include <memory>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace AE::SOUND
{
namespace
{
constexpr size_t DIGITS = 16;
} // namespace

std::string Digits(std::string_view text)
{
  uint64_t sum = 0xcbf29ce484222325;
  for (const char c : text)
    sum = (sum ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  std::array<char, DIGITS + 1> digits;
  std::snprintf(digits.data(), digits.size(), "%016llx", static_cast<unsigned long long>(sum));
  return digits.data();
}

#if defined(TARGET_LINUX)
namespace
{
using KODI::UTILS::POSIX::CFileHandle;

bool Write(const std::string& path, std::string_view head, std::string_view text)
{
  const CFileHandle file(
      open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
  if (!file)
    return false;
  for (auto part : {head, text})
    while (!part.empty())
    {
      const auto done = write(file, part.data(), part.size());
      if (done > 0)
        part.remove_prefix(done);
      else if (done == 0 || errno != EINTR)
        return false;
    }
  return fsync(file) == 0;
}
} // namespace

Stored LoadFile(const std::string& file, std::string_view title, size_t maxBytes)
{
  // Not a link, and never a wait for something that is not a file.
  const CFileHandle input(open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (!input)
    return {{}, errno != ENOENT};
  struct stat info{};
  if (fstat(input, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
      static_cast<size_t>(info.st_size) > maxBytes)
    return {{}, true};
  // (one more, to see that it ends there)
  std::string text(static_cast<size_t>(info.st_size) + 1, '\0');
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
  const size_t head = title.size() + DIGITS;
  if (size == text.size() || size < head || !text.starts_with(title))
    return {{}, true};
  text.pop_back();
  // A file that was cut short can still be a valid one, and much louder.
  if (text.compare(title.size(), DIGITS, Digits(std::string_view(text).substr(head))) != 0)
    return {{}, true};
  text.erase(0, head);
  return {std::move(text), false};
}

bool SaveFile(const std::string& file,
              std::string_view title,
              const std::optional<std::string>& text,
              bool damaged)
{
  const CFileHandle folder(
      open(file.substr(0, file.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (!folder)
    return false;
  if (damaged && rename(file.c_str(), (file + ".damaged").c_str()) != 0)
    return false;
  if (!text)
    return (unlink(file.c_str()) == 0 || errno == ENOENT) && fsync(folder) == 0;
  const auto next = file + ".new";
  unlink(next.c_str());
  if (Write(next, std::string(title) + Digits(*text), *text) &&
      rename(next.c_str(), file.c_str()) == 0)
    return fsync(folder) == 0;
  unlink(next.c_str());
  return false;
}

std::string OwnFile(const std::string& file, const std::string& key)
{
  return key.empty() ? file : std::string(file).insert(file.rfind('.'), '-' + key);
}

std::map<std::string, std::string> OwnFiles(const std::string& file)
{
  std::map<std::string, std::string> files;
  const auto folder = file.substr(0, file.rfind('/') + 1);
  const size_t place = file.rfind('.') + 1; // Of the key.
  const std::unique_ptr<DIR, decltype([](DIR* d) { closedir(d); })> names(opendir(folder.c_str()));
  while (const auto* entry = names ? readdir(names.get()) : nullptr)
  {
    const std::string path = folder + entry->d_name;
    if (path.size() != file.size() + 1 + DIGITS)
      continue;
    const auto key = path.substr(place, DIGITS);
    if (path == OwnFile(file, key) && key.find_first_not_of("0123456789abcdef") == key.npos)
      files[key] = path;
  }
  return files;
}
#endif
} // namespace AE::SOUND
