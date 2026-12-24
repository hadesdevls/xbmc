/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfiles.h"

#include <cerrno>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/*!
 * \file
 * \brief Hades: the picture profiles in a file of their own, to take them to another device or keep them
 *        (the editor: Export, Import, Undo the last import; HadesProfilesKodi.cpp)
 *
 * The file is the text of the profiles (Serialize()) and a newline. A file to import comes from
 * elsewhere and is not trusted: it is read only where it is a regular file reached without a link, at
 * most MAX_TEXT bytes and a newline, and its profiles are those that Parse() reads whole, each value one
 * that its setting offers; else nothing of it is used. Before profiles are replaced by those of a file,
 * the ones there were are kept in one file (BACKUP_NAME, in the profile folder of Kodi, in /storage), which
 * Undo brings back; a file is never written over through a link, and an exported file never takes the
 * place of one that is there. Local paths only. Nothing of Kodi: the host tests use it as it is
 * (tools/regress/kodi-host, the stage profilesio).
 */
namespace KODI::SETTINGS::PROFILES::FILES
{

//! The copy of the profiles before the last import, in the profile folder (special://profile)
constexpr const char* BACKUP_NAME = "hades-picture-profiles-before-import.txt";

//! Why a file is not used
enum class Refusal
{
  NONE,
  TOO_LARGE, //!< more than MAX_TEXT bytes and a newline
  LINK, //!< a symbolic link
  NOT_REGULAR, //!< a folder, a device, a pipe, a socket, or a path that is not local
  UNREADABLE,
  NOT_PROFILES, //!< not read whole by Parse(), or a value that its setting does not offer
  EMPTY //!< no profiles (an import brings some)
};

struct Read
{
  Refusal refusal = Refusal::NONE;
  std::string why; //!< for kodi.log
  std::vector<Profile> profiles;
  std::string bytes; //!< the bytes read (where they were)
};

//! The text of a file of the profiles
inline std::string FileText(const std::vector<Profile>& profiles)
{
  return Serialize(profiles) + "\n";
}

//! The name of an exported file: hades-picture-profiles-YYYY-MM-DD.txt; then -2, -3... where one is there
inline std::string DefaultName(int year, int month, int day, int copy = 1)
{
  char date[32];
  std::snprintf(date, sizeof(date), "%04d-%02d-%02d", year, month, day);
  return "hades-picture-profiles-" + std::string(date) +
         (copy > 1 ? "-" + std::to_string(copy) : std::string()) + ".txt";
}

/*!
 * \brief The profiles of the bytes of a file: one final newline (LF or CR LF) is not part of the text
 * \param empty a file without profiles is read (the copy before an import, which may have none)
 */
inline Read FromBytes(std::string bytes, bool empty)
{
  Read r;
  r.bytes = std::move(bytes);
  std::string_view text = r.bytes;
  if (text.size() > MAX_TEXT + 2)
  {
    r.refusal = Refusal::TOO_LARGE;
    r.why = "larger than " + std::to_string(MAX_TEXT) + " bytes";
    return r;
  }
  if (text.ends_with("\r\n"))
    text.remove_suffix(2);
  else if (text.ends_with("\n"))
    text.remove_suffix(1);
  std::string why;
  std::optional<std::vector<Profile>> profiles = Parse(text, &why);
  if (!profiles)
  {
    r.refusal = text.size() > MAX_TEXT ? Refusal::TOO_LARGE : Refusal::NOT_PROFILES;
    r.why = why;
    return r;
  }
  if (profiles->empty() && !empty)
  {
    r.refusal = Refusal::EMPTY;
    r.why = "no profiles";
    return r;
  }
  r.profiles = std::move(*profiles);
  return r;
}

/*!
 * \brief A local file, read without following a link: a regular file of at most MAX_TEXT bytes and a
 *        newline, opened without blocking (a pipe or a device is never opened for reading)
 */
inline Read ReadLocal(const std::string& path, bool empty = false)
{
  Read r;
  const auto refuse = [&r](Refusal refusal, std::string why)
  {
    r.refusal = refusal;
    r.why = std::move(why);
    return r;
  };
  if (path.empty() || path.front() != '/')
    return refuse(Refusal::NOT_REGULAR, "not a local path");
  struct stat before{};
  if (lstat(path.c_str(), &before) != 0)
    return refuse(Refusal::UNREADABLE, "not found");
  if (S_ISLNK(before.st_mode))
    return refuse(Refusal::LINK, "a link");
  if (!S_ISREG(before.st_mode))
    return refuse(Refusal::NOT_REGULAR, "not a regular file");
  if (before.st_size > static_cast<off_t>(MAX_TEXT + 2))
    return refuse(Refusal::TOO_LARGE, "larger than " + std::to_string(MAX_TEXT) + " bytes");
  const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (fd < 0)
    return refuse(errno == ELOOP ? Refusal::LINK : Refusal::UNREADABLE, "not opened");
  struct stat now{};
  // (the same file that was looked at: not one put in its place since)
  if (fstat(fd, &now) != 0 || !S_ISREG(now.st_mode) || now.st_dev != before.st_dev ||
      now.st_ino != before.st_ino)
  {
    close(fd);
    return refuse(Refusal::NOT_REGULAR, "not the regular file looked at");
  }
  std::string bytes;
  char buffer[4096];
  while (true)
  {
    const ssize_t n = read(fd, buffer, sizeof(buffer));
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
    {
      close(fd);
      return refuse(Refusal::UNREADABLE, "not read");
    }
    if (n == 0)
      break;
    bytes.append(buffer, static_cast<size_t>(n));
    if (bytes.size() > MAX_TEXT + 2)
    {
      close(fd);
      return refuse(Refusal::TOO_LARGE, "larger than " + std::to_string(MAX_TEXT) + " bytes");
    }
  }
  close(fd);
  return FromBytes(std::move(bytes), empty);
}

namespace DETAIL
{
//! Writes all of the text to an open file, and to the disk
inline bool WriteAll(int fd, std::string_view text)
{
  while (!text.empty())
  {
    const ssize_t n = write(fd, text.data(), text.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    text.remove_prefix(static_cast<size_t>(n));
  }
  return fsync(fd) == 0;
}
} // namespace DETAIL

/*!
 * \brief A new local file with the text: never one that is there (nor through a link), and read back
 * \return false where it was not made, or does not read back the same (it is then removed)
 */
inline bool CreateLocal(const std::string& path,
                        std::string_view text,
                        bool* there = nullptr,
                        mode_t mode = 0644)
{
  if (there)
    *there = false;
  if (path.empty() || path.front() != '/')
    return false;
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY,
                      mode & 0644);
  if (fd < 0)
  {
    if (there)
      *there = errno == EEXIST;
    return false;
  }
  const bool written = DETAIL::WriteAll(fd, text);
  const bool closed = close(fd) == 0;
  const Read back = ReadLocal(path, true);
  if (written && closed && back.refusal == Refusal::NONE && back.bytes == text)
    return true;
  unlink(path.c_str());
  return false;
}

//! The answer to a question: only YES replaces anything (a dialog closed otherwise is CLOSED)
enum class Answer
{
  YES,
  NO,
  CLOSED
};

enum class Outcome
{
  REFUSED, //!< the file is not used (Read::refusal)
  DECLINED, //!< the answer was not yes: nothing changed
  DONE,
  FAILED //!< the operation failed (see restorationFailed for an incomplete rollback)
};

struct Result
{
  Outcome outcome = Outcome::FAILED;
  Read read;
  std::string path; //!< the file exported, or a recovery copy after an incomplete rollback
  bool notSaved = false; //!< FAILED where `save` said no (it says why itself)
  bool restorationFailed = false; //!< FAILED after the new profiles were saved but rollback failed
};

//! Whether a value is one that its setting offers (HadesProfilesKodi.cpp: ValidFor())
using Valid = std::function<bool(const std::string& setting, int value)>;

//! The profiles read, each value one that its setting offers; else NOT_PROFILES and which
inline void CheckValues(Read& r, const Valid& valid)
{
  if (r.refusal != Refusal::NONE)
    return;
  for (const Profile& p : r.profiles)
    for (const Set& s : p.sets)
      if (!valid(s.setting, s.value))
      {
        r.refusal = Refusal::NOT_PROFILES;
        r.why = "profile \"" + p.name + "\": " + s.setting + "=" + std::to_string(s.value) +
                " is not a value that the setting offers";
        r.profiles.clear();
        return;
      }
}

/*!
 * \brief Exports the profiles into a folder: a new file named for the day (-2, -3... where one is there)
 */
inline Result Export(const std::string& folder,
                     const std::vector<Profile>& profiles,
                     int year,
                     int month,
                     int day)
{
  Result result;
  if (profiles.empty() || folder.empty() || folder.front() != '/')
    return result;
  const std::string base = folder.back() == '/' ? folder : folder + "/";
  const std::string text = FileText(profiles);
  for (int copy = 1; copy <= 20; ++copy)
  {
    const std::string path = base + DefaultName(year, month, day, copy);
    bool there = false;
    if (CreateLocal(path, text, &there))
    {
      result.outcome = Outcome::DONE;
      result.path = path;
      return result;
    }
    if (!there)
      return result;
  }
  return result;
}

/*!
 * \brief Imports the profiles of a file in place of those there are (`current`, their text): read, asked
 *        (with the profiles read), kept for Undo, then saved
 * \param ask the question; only Answer::YES goes on
 * \param save the profiles kept in the settings; false: not kept
 * \param restore restore the exact setting on failure, including a noncanonical spelling of an
 *        empty list. Without a separate callback, save the previous profiles again.
 */
inline Result Import(const std::string& path,
                     const std::string& backup,
                     std::string current,
                     const Valid& valid,
                     const std::function<Answer(const std::vector<Profile>&)>& ask,
                     const std::function<bool(const std::vector<Profile>&)>& save,
                     const std::function<bool(const std::string&)>& restore = {})
{
  Result result;
  result.read = ReadLocal(path);
  CheckValues(result.read, valid);
  if (result.read.refusal != Refusal::NONE)
  {
    result.outcome = Outcome::REFUSED;
    return result;
  }
  if (ask(result.read.profiles) != Answer::YES)
  {
    result.outcome = Outcome::DECLINED;
    return result;
  }
  // the profiles there are, kept before anything is replaced: beside the copy, which takes its place
  // only once the profiles of the file are saved (a copy from an import before is kept until then)
  const auto previous = Parse(current);
  if (!previous || backup.empty() || backup.front() != '/')
    return result;
  struct stat existing{};
  mode_t mode = 0644;
  if (lstat(backup.c_str(), &existing) == 0)
  {
    if (!S_ISREG(existing.st_mode) && !S_ISLNK(existing.st_mode))
      return result;
    if (S_ISREG(existing.st_mode))
      mode &= existing.st_mode;
  }
  else if (errno != ENOENT)
    return result;

  // Never discard a recovery copy from a previous failure. A link in the old temporary
  // slot can be removed without touching its target. A directory must be left alone.
  const std::string text = current.empty() ? std::string() : current + "\n";
  std::string next;
  for (int copy = 1; copy <= 20; ++copy)
  {
    const std::string slot = backup + ".import" + (copy == 1 ? "" : "-" + std::to_string(copy));
    struct stat entry{};
    if (lstat(slot.c_str(), &entry) == 0)
    {
      if (S_ISREG(entry.st_mode))
        continue;
      if (!S_ISLNK(entry.st_mode) || unlink(slot.c_str()) != 0)
        return result;
    }
    else if (errno != ENOENT)
      return result;
    if (!CreateLocal(slot, text, nullptr, mode))
      return result;
    next = slot;
    break;
  }
  if (next.empty())
    return result;
  if (!save(result.read.profiles))
  {
    unlink(next.c_str());
    result.notSaved = true;
    return result;
  }
  // The previous Undo is still in place. Publish the new one only after the save succeeds.
  // If the file went away or cannot be installed, go back to the old setting. If even that
  // fails, keep the copy for recovery and let the caller reload the actual setting.
  const Read kept = ReadLocal(next, true);
  const bool available = kept.refusal == Refusal::NONE && kept.bytes == text;
  if (!available || rename(next.c_str(), backup.c_str()) != 0)
  {
    const bool restored = restore ? restore(current) : save(*previous);
    result.restorationFailed = !restored;
    if (available && restored)
      unlink(next.c_str());
    else if (available)
      result.path = next;
    return result;
  }
  result.outcome = Outcome::DONE;
  return result;
}

/*!
 * \brief Brings back the profiles kept before the last import (asked first), and lets the copy go
 * \param ask the question, with the profiles kept; only Answer::YES goes on
 */
inline Result Undo(const std::string& backup,
                   const Valid& valid,
                   const std::function<Answer(const std::vector<Profile>&)>& ask,
                   const std::function<bool(const std::vector<Profile>&)>& save)
{
  Result result;
  result.read = ReadLocal(backup, true);
  CheckValues(result.read, valid);
  if (result.read.refusal != Refusal::NONE)
  {
    result.outcome = Outcome::REFUSED;
    return result;
  }
  if (ask(result.read.profiles) != Answer::YES)
  {
    result.outcome = Outcome::DECLINED;
    return result;
  }
  if (!save(result.read.profiles))
  {
    result.notSaved = true;
    return result;
  }
  unlink(backup.c_str());
  result.outcome = Outcome::DONE;
  return result;
}

//! There is a copy to bring back (a regular file, not a link)
inline bool HasBackup(const std::string& backup)
{
  struct stat st{};
  return lstat(backup.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

} // namespace KODI::SETTINGS::PROFILES::FILES
