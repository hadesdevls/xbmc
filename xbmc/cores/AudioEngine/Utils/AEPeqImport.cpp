/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqImport.h"

#if defined(TARGET_LINUX)
#include "platform/posix/utils/FileHandle.h"

#include <climits>
#include <fstream>
#include <optional>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace AE::PEQ
{
namespace
{
#if defined(TARGET_LINUX)
using KODI::UTILS::POSIX::CFileHandle;

// Ask the kernel about the pinned mount before accessing any content on it.
// statfs can itself cause a server request. Allow mount changes for storage
// and removable drives, but never traverse network, automount or FUSE trees.
bool LocalMount(int fd, std::string& current)
{
  constexpr std::string_view key = "mnt_id:\t";
  std::ifstream descriptor("/proc/self/fdinfo/" + std::to_string(fd));
  std::string line;
  while (std::getline(descriptor, line))
  {
    if (!line.starts_with(key))
      continue;
    const std::string id = line.substr(key.size()) + " ";
    if (id == current)
      return true;
    std::ifstream mounts("/proc/self/mountinfo");
    while (std::getline(mounts, line))
    {
      if (!line.starts_with(id))
        continue;
      const size_t separator = line.find(" - ");
      if (separator == std::string::npos)
        return false;
      const size_t start = separator + 3;
      const auto type = line.substr(start, line.find(' ', start) - start);
      current = id;
      return type == "ext4" || type == "ext3" || type == "ext2" || type == "btrfs" ||
             type == "f2fs" || type == "jfs" || type == "xfs" || type == "vfat" ||
             type == "exfat" || type == "ntfs" || type == "ntfs3" || type == "hfsplus" ||
             type == "iso9660" || type == "udf" || type == "squashfs" || type == "tmpfs";
    }
    break;
  }
  return false;
}

// O_PATH does not open a device or wait for a FIFO writer. Inspect each
// component separately so a parent link cannot redirect the selection.
CFileHandle PinFile(const std::string& path, const std::atomic<bool>& stop, struct stat& info)
{
  if (stop || !path.starts_with('/') || path.size() >= PATH_MAX ||
      path.find('\0') != std::string::npos)
    return {};
  constexpr int flags = O_PATH | O_CLOEXEC | O_NOFOLLOW;
  CFileHandle handle(open("/", flags));
  std::string mount;
  if (!handle || !LocalMount(handle, mount))
    return {};
  size_t start = 1;
  while (!stop)
  {
    const auto slash = path.find('/', start);
    const auto part = path.substr(start, slash - start);
    if (part.empty() || part == "." || part == "..")
      return {};
    handle.attach(openat(handle, part.c_str(), flags));
    if (!handle || !LocalMount(handle, mount) || fstat(handle, &info) != 0)
      return {};
    if (slash == std::string::npos)
    {
      if (S_ISREG(info.st_mode) && info.st_size >= 0)
        return handle;
      return {};
    }
    if (!S_ISDIR(info.st_mode))
      return {};
    start = slash + 1;
  }
  return {};
}

// A prefix can be a perfectly valid profile. Require the complete file and
// probe one more byte.
std::optional<std::string> ReadText(const std::string& path, size_t length)
{
  std::ifstream input(path, std::ios::binary);
  std::string text(length + 1, '\0');
  input.read(text.data(), static_cast<std::streamsize>(text.size()));
  if (input.bad() || !input.eof() || input.gcount() != static_cast<std::streamsize>(length))
    return {};
  text.pop_back();
  return text;
}

bool Unchanged(const struct stat& before, const struct stat& after)
{
  return before.st_dev == after.st_dev && before.st_ino == after.st_ino &&
         before.st_size == after.st_size && before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
         before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
         before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
         before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
}
#endif
} // namespace

ImportResult Import(std::string text)
{
  auto read = Read(text);
  if (const auto* failure = std::get_if<Failure>(&read))
    return *failure;
  auto& profile = std::get<Profile>(read);
  const double loweredDb = MissingDb(profile);
  return Filters{std::move(text), std::move(profile), loweredDb};
}

#if defined(TARGET_LINUX)
std::variant<InputError, std::string> ReadLocal(const std::string& path,
                                                size_t maxBytes,
                                                const std::atomic<bool>& stop)
{
  struct stat before{};
  const auto file = PinFile(path, stop, before);
  if (stop)
    return InputError::CANCELLED;
  if (!file)
    return InputError::UNREADABLE;
  const auto length = static_cast<size_t>(before.st_size);
  if (length > maxBytes)
    return InputError::TOO_LARGE;

  // Only the kernel reference to this regular file can be opened for data.
  // Never reopen the user-supplied path between checking and reading it.
  const auto pinned = "/proc/self/fd/" + std::to_string(static_cast<int>(file));
  auto text = ReadText(pinned, length);

  // FAT timestamps can miss a same-size edit. Check the bytes a second time
  // and ensure the name still identifies the unchanged, pinned inode.
  const bool same = text && ReadText(pinned, length) == text;
  struct stat after{};
  const auto selected = PinFile(path, stop, after);
  if (stop)
    return InputError::CANCELLED;
  if (!same || !selected || !Unchanged(before, after))
    return InputError::UNREADABLE;
  return *std::move(text);
}

ImportResult LoadLocal(const std::string& path, const std::atomic<bool>& stop)
{
  auto read = ReadLocal(path, MAX_BYTES, stop);
  if (const auto* error = std::get_if<InputError>(&read))
    return *error;
  return Import(std::move(std::get<std::string>(read)));
}
#endif
} // namespace AE::PEQ
