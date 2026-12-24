/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqStore.h"

#if defined(TARGET_LINUX)
#include "AEPeqOutput.h"
#include "platform/posix/utils/FileHandle.h"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string_view>
#include <utility>

#include <dirent.h>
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

std::optional<Choice> Parse(std::string_view text)
{
  if (!text.starts_with(TITLE))
    return {};
  text.remove_prefix(TITLE.size());
  // A file that was cut short can still be valid filters, and much louder ones.
  if (text.size() < DIGITS || text.substr(0, DIGITS) != Digits(text.substr(DIGITS)))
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
  if (Write(next, std::string(TITLE) + Digits(body) + body) &&
      rename(next.c_str(), file.c_str()) == 0)
    return fsync(folder) == 0;
  unlink(next.c_str());
  return false;
}

void CSaveNewest::Want(const std::string& file, Choice choice)
{
  const std::lock_guard lock(m_lock);
  m_wanted.insert_or_assign(file, Wanted{std::move(choice), ++m_turn});
}

bool CSaveNewest::Write(const std::string& file)
{
  const std::lock_guard one(m_writing);
  std::unique_lock lock(m_lock);
  const auto found = m_wanted.find(file);
  if (found == m_wanted.end())
    return true;
  const Wanted wanted = found->second;
  lock.unlock();
  if (!m_save(file, wanted.choice))
    return false;
  lock.lock();
  // (a newer one that came meanwhile is still to be saved)
  if (const auto now = m_wanted.find(file); now != m_wanted.end() && now->second.turn == wanted.turn)
    m_wanted.erase(now);
  return true;
}

bool CSaveNewest::Write()
{
  std::vector<std::string> files;
  {
    const std::lock_guard lock(m_lock);
    for (const auto& [file, wanted] : m_wanted)
      files.push_back(file);
  }
  bool all = true;
  for (const auto& file : files)
    all = Write(file) && all;
  return all;
}

std::string OwnFile(const std::string& file, const std::string& key)
{
  return key.empty() ? file : file.substr(0, file.rfind('.')) + '-' + key + ".txt";
}

Control::Own LoadOwn(const std::string& file, std::vector<std::string>& damaged)
{
  Control::Own own;
  const auto folder = file.substr(0, file.rfind('/') + 1);
  const std::unique_ptr<DIR, decltype([](DIR* d) { closedir(d); })> names(opendir(folder.c_str()));
  while (const auto* entry = names ? readdir(names.get()) : nullptr)
  {
    const std::string path = folder + entry->d_name;
    if (path.size() != OwnFile(file, std::string(DIGITS, '0')).size())
      continue;
    const auto key = path.substr(path.size() - DIGITS - 4, DIGITS);
    if (path != OwnFile(file, key) ||
        key.find_first_not_of("0123456789abcdef") != std::string::npos)
      continue;
    auto saved = LoadChoice(path);
    if (saved.damaged)
      damaged.push_back(path);
    else if (saved.choice.filters)
      own[key] = std::move(saved.choice);
  }
  return own;
}
} // namespace AE::PEQ
#endif
