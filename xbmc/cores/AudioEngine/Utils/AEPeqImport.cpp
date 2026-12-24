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

#include <fcntl.h>
#include <sys/stat.h>
#endif

#include <istream>
#include <string>

namespace AE::PEQ
{
namespace
{
using Text = std::variant<InputError, std::string>;

Text ReadText(std::istream& input, uint64_t length)
{
  if (length > MAX_BYTES)
    return InputError::TOO_LARGE;
  if (!input.good())
    return InputError::UNREADABLE;

  // A prefix can be a perfectly valid profile. Require the complete file
  // and probe one more byte, even when the reported size equals the limit.
  std::string text(static_cast<size_t>(length) + 1, '\0');
  try
  {
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
  }
  catch (const std::ios_base::failure&)
  {
    if (!input.eof() || input.bad())
      return InputError::UNREADABLE;
  }
  if (input.bad())
    return InputError::UNREADABLE;
  if (!input.eof())
    return InputError::EXTRA_DATA;
  if (input.gcount() != static_cast<std::streamsize>(length))
    return InputError::SHORT_READ;

  text.pop_back();
  return text;
}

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
CFileHandle PinFile(const std::string& path, std::stop_token stop, struct stat& info)
{
  if (stop.stop_requested() || !path.starts_with('/') || path.size() >= PATH_MAX ||
      path.find('\0') != std::string::npos)
    return {};
  constexpr int flags = O_PATH | O_CLOEXEC | O_NOFOLLOW;
  CFileHandle handle(open("/", flags));
  std::string mount;
  if (!handle || !LocalMount(handle, mount))
    return {};
  size_t start = 1;
  while (!stop.stop_requested())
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

Import::Import(Output output) : m_output(std::move(output))
{
}

Import::Candidate::Candidate(std::stop_token token, Preview view)
  : m_token(std::move(token)), m_view(std::make_shared<const Preview>(std::move(view)))
{
}

std::optional<Import::Result> Import::Claim() const
{
  if (m_cancel.stop_requested())
    return InputError::CANCELLED;
  if (m_started.test_and_set(std::memory_order_relaxed))
    return InputError::ALREADY_READ;
  return std::nullopt;
}

Import::Result Import::Load(std::istream& input, uint64_t length) const
{
  if (auto error = Claim())
    return *error;
  const auto text = ReadText(input, length);
  if (const auto* error = std::get_if<InputError>(&text))
    return *error;
  return MakePreview(std::get<std::string>(text));
}

#if defined(TARGET_LINUX)
Import::Result LoadLocal(const Import& request, const std::string& path)
{
  if (auto error = request.Claim())
    return *error;
  const auto stop = request.m_cancel.get_token();
  struct stat before{};
  const auto file = PinFile(path, stop, before);
  if (stop.stop_requested())
    return InputError::CANCELLED;
  if (!file)
    return InputError::UNREADABLE;
  const auto length = static_cast<uint64_t>(before.st_size);
  if (length > MAX_BYTES)
    return InputError::TOO_LARGE;

  // Only the kernel reference to this regular file can be opened for data.
  // Never reopen the user-supplied path between checking and reading it.
  const auto pinned = "/proc/self/fd/" + std::to_string(static_cast<int>(file));
  const auto read = [&]() {
    std::ifstream input(pinned, std::ios::binary);
    return ReadText(input, length);
  };
  const auto text = read();
  if (stop.stop_requested())
    return InputError::CANCELLED;
  if (const auto* error = std::get_if<InputError>(&text))
    return *error;

  // FAT timestamps can miss a same-size edit. Check the bytes a second time
  // and ensure the name still identifies the unchanged, pinned inode.
  const bool same = read() == text;
  struct stat after{};
  const auto selected = PinFile(path, stop, after);
  if (stop.stop_requested())
    return InputError::CANCELLED;
  if (!same || !selected || !Unchanged(before, after))
    return InputError::UNREADABLE;
  return request.MakePreview(std::get<std::string>(text));
}
#endif

Import::Result Import::MakePreview(std::string_view text) const
{
  const auto read = Read(text);
  if (const auto* failure = std::get_if<Failure>(&read))
    return *failure;
  const auto& file = std::get<Profile>(read);
  Preview view{{}, MissingDb(file), {}};
  auto paths = Prepare(file, view.loweredDb, m_output.layout, m_output.sampleRate);
  if (const auto* failure = std::get_if<Failure>(&paths))
    return *failure;
  view.paths = std::get<std::vector<Path>>(std::move(paths));
  for (const auto speaker : m_output.layout)
  {
    view.profile.channels.push_back(file.For(speaker));
    view.profile.channels.back().speaker = speaker;
  }
  if (m_cancel.stop_requested())
    return InputError::CANCELLED;
  return Candidate(m_cancel.get_token(), std::move(view));
}

void Selection::Bind(std::optional<Output> output)
{
  if (output && (output->account < 0 || !output->opening || !output->sampleRate ||
                 output->layout.empty()))
    output.reset();
  if (m_output == output)
    return;
  Cancel();
  m_output = std::move(output);
  m_current.reset();
  m_previous.reset();
  m_canUndo = false;
}

Selection::Ticket Selection::Begin()
{
  Cancel();
  if (!m_output)
    return {};
  m_pending.reset(new Import(*m_output));
  return m_pending;
}

bool Selection::Pending(const Ticket& ticket) const
{
  return ticket && ticket == m_pending;
}

void Selection::Cancel()
{
  if (m_pending)
  {
    m_pending->m_cancel.request_stop();
    m_pending.reset();
  }
}

bool Selection::Cancel(const Ticket& ticket)
{
  if (!Pending(ticket))
    return false;
  Cancel();
  return true;
}

bool Selection::Confirm(const Import::Candidate& candidate, const Accept& accept)
{
  if (!m_pending || !candidate.m_view || m_pending->m_cancel.get_token() != candidate.m_token)
    return false;
  if (accept)
  {
    Selection next;
    next.m_output = m_output;
    next.m_current = candidate.m_view;
    if (!accept(next))
      return false;
  }
  Cancel();
  m_previous = std::move(m_current);
  m_current = candidate.m_view;
  m_canUndo = true;
  return true;
}

bool Selection::Disable()
{
  Cancel();
  if (!m_current)
    return false;
  m_previous = std::move(m_current);
  m_canUndo = true;
  return true;
}

bool Selection::Undo(const Accept& accept)
{
  if (!m_canUndo)
  {
    Cancel();
    return false;
  }
  if (accept)
  {
    Selection next;
    next.m_output = m_output;
    next.m_current = m_previous;
    if (!accept(next))
      return false;
  }
  Cancel();
  m_current = std::move(m_previous);
  m_canUndo = false;
  return true;
}
} // namespace AE::PEQ
