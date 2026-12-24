/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LogQueue.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <semaphore>
#include <system_error>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace
{
constexpr std::array<char, 8> MAGIC{'H', 'a', 'd', 'e', 's', 'L', 'Q', '1'};
constexpr size_t CHUNK = 64 * 1024; //!< of one write, at most
constexpr auto LAST_WAIT = 5s; //!< for the disk, when Kodi ends
constexpr auto RETRY = 1s; //!< after a write that failed (a full disk)

ssize_t WriteFile(int file, const void* data, size_t size)
{
  ssize_t done;
  do
    done = ::write(file, data, size);
  while (done < 0 && errno == EINTR);
  return done;
}

class CFile
{
public:
  explicit CFile(int fd) : m_fd(fd) {}
  ~CFile()
  {
    if (m_fd >= 0)
      close(m_fd);
  }
  CFile(const CFile&) = delete;
  CFile& operator=(const CFile&) = delete;
  explicit operator bool() const { return m_fd >= 0; }
  int Get() const { return m_fd; }

private:
  int m_fd;
};

//! Ours, a real file, and nobody else's name for it
bool IsOwn(int fd, struct stat& info)
{
  return fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() &&
         info.st_nlink == 1;
}

off_t SizeOf(int fd)
{
  struct stat info{};
  return fstat(fd, &info) == 0 ? info.st_size : 0;
}
} // unnamed namespace

//! What the memory holds: positions that only go up, and the lines, in a ring
struct CLogQueue::Shared
{
  std::array<char, 8> magic;
  uint64_t start; //!< the size of the log before its first line from here
  std::atomic<uint64_t> said; //!< up to here, there are lines
  std::atomic<uint64_t> written; //!< up to here, they are in the file
  std::atomic<uint64_t> missing; //!< lines that did not fit, and the log does not say it yet
  char lines[SIZE];

  static_assert(std::atomic<uint64_t>::is_always_lock_free);
};

//! Of the queue and of its thread, which a disk that does not answer can keep for longer
struct CLogQueue::State
{
  ~State()
  {
    if (shared)
      munmap(shared, sizeof(Shared));
    if (memory >= 0)
      close(memory);
    if (file >= 0)
      close(file);
  }

  void Run()
  {
    for (;;)
    {
      const uint64_t written = shared->written.load(std::memory_order_relaxed);
      const uint64_t said = shared->said.load();
      if (written == said)
      {
        if (stop)
          break;
        // (whoever says something after this wakes it up, and before this it is seen here)
        asleep = true;
        if (shared->said.load() == said && !stop)
          wake.acquire();
        asleep = false;
        continue;
      }
      const size_t at = written % SIZE;
      const size_t size = std::min({static_cast<size_t>(said - written), SIZE - at, CHUNK});
      const ssize_t done = write(file, shared->lines + at, size);
      if (done > 0)
        shared->written.store(written + done);
      else if (stop)
        break; // (there is no time to wait: Finish())
      else
        [[maybe_unused]] const bool woken = retry.try_acquire_for(RETRY);
    }
    ended.release();
  }

  Shared* shared{nullptr};
  int memory{-1}; //!< locked for as long as this process has it
  int file{-1};
  Write write;
  std::string name; //!< of the memory
  pid_t process{getpid()};
  std::atomic<bool> stop{false};
  std::atomic<bool> asleep{false};
  std::counting_semaphore<> wake{0};
  std::counting_semaphore<> retry{0};
  std::counting_semaphore<> ended{0};
  std::thread thread;
};

std::string CLogQueue::MemoryFile(const std::string& file)
{
  // The same for every way to write the path of the folder
  const size_t slash = file.rfind('/');
  std::string path = file;
  const std::string in = slash == std::string::npos ? "." : file.substr(0, slash + 1);
  if (char* const folder = realpath(in.c_str(), nullptr))
  {
    path = std::string(folder) + '/' + file.substr(slash + 1);
    free(folder);
  }
  uint64_t sum = 0xcbf29ce484222325; // FNV-1a
  for (const char c : path)
    sum = (sum ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  std::array<char, 64> name;
  std::snprintf(name.data(), name.size(), "/dev/shm/kodi-log-%u-%016llx",
                static_cast<unsigned int>(geteuid()), static_cast<unsigned long long>(sum));
  return name.data();
}

std::unique_ptr<CLogQueue> CLogQueue::Create(const std::string& file, Write write)
{
  auto state = std::make_shared<State>();
  state->write = write ? std::move(write) : Write(WriteFile);
  state->file = open(file.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666);
  if (state->file < 0)
    return {};

  state->name = MemoryFile(file);
  state->memory =
      open(state->name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (state->memory < 0)
    return {}; // (another Kodi writes the same log, or there is no /dev/shm)
  // All of it now: a page that is not there when a line needs it would end Kodi
  void* memory = MAP_FAILED;
  if (flock(state->memory, LOCK_EX | LOCK_NB) == 0 &&
      posix_fallocate(state->memory, 0, sizeof(Shared)) == 0)
    memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED, state->memory, 0);
  if (memory == MAP_FAILED)
  {
    unlink(state->name.c_str());
    return {};
  }
  // (and it does not go to a swap file, which is on the disk)
  mlock(memory, sizeof(Shared));
  state->shared = static_cast<Shared*>(memory);
  state->shared->start = SizeOf(state->file);
  state->shared->magic = MAGIC;

  try
  {
    state->thread = std::thread([state] { state->Run(); });
  }
  catch (const std::system_error&)
  {
    unlink(state->name.c_str());
    return {};
  }
  pthread_setname_np(state->thread.native_handle(), "LogWriter");
  return std::unique_ptr<CLogQueue>(new CLogQueue(std::move(state)));
}

CLogQueue::~CLogQueue()
{
  State& state = *m_state;
  if (state.process != getpid())
  {
    // (a child has no thread, and the lines are its parent's)
    state.thread.detach();
    return;
  }
  state.stop = true;
  state.wake.release();
  state.retry.release();
  if (!state.ended.try_acquire_for(LAST_WAIT))
  {
    state.thread.detach();
    return;
  }
  state.thread.join();
  const Shared& shared = *state.shared;
  if (shared.written == shared.said && shared.missing == 0)
    unlink(state.name.c_str());
}

void CLogQueue::Push(std::string_view line)
{
  State& state = *m_state;
  Shared& shared = *state.shared;
  if (state.process != getpid())
  {
    // A child between fork() and exec(). The queue is of its parent, who is writing in it.
    [[maybe_unused]] const ssize_t done = WriteFile(state.file, line.data(), line.size());
    return;
  }

  // What is longer than half of the memory is cut: it would push out all the other lines
  constexpr std::string_view CUT = " [cut here]\n";
  const bool cut = line.size() > SIZE / 2;
  if (cut)
    line = line.substr(0, SIZE / 2 - CUT.size());

  const uint64_t said = shared.said.load(std::memory_order_relaxed);
  const size_t room = SIZE - static_cast<size_t>(said - shared.written.load());
  if (shared.missing > 0 || room < line.size() + (cut ? CUT.size() : 0))
  {
    ++shared.missing;
    return;
  }
  uint64_t to = said;
  const auto put = [&shared, &to](std::string_view text)
  {
    const size_t at = to % SIZE;
    const size_t first = std::min(text.size(), SIZE - at);
    std::memcpy(shared.lines + at, text.data(), first);
    std::memcpy(shared.lines, text.data() + first, text.size() - first);
    to += text.size();
  };
  put(line);
  if (cut)
    put(CUT);
  shared.said.store(to);
  if (state.asleep.exchange(false))
    state.wake.release();
}

uint64_t CLogQueue::TakeMissing()
{
  Shared& shared = *m_state->shared;
  if (shared.missing == 0 || m_state->process != getpid())
    return 0;
  // (a quarter of the memory: enough to say it once and not after each line)
  if (shared.said - shared.written > SIZE / 4 * 3)
    return 0;
  return shared.missing.exchange(0);
}

bool CLogQueue::Finish(const std::string& file)
{
  const std::string name = MemoryFile(file);
  const CFile memory(open(name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC));
  if (!memory)
    return false;
  struct stat info{};
  if (!IsOwn(memory.Get(), info) || flock(memory.Get(), LOCK_EX | LOCK_NB) != 0)
    return false; // (its Kodi is still there)
  // Whatever it holds, nobody else will want it
  unlink(name.c_str());
  if (info.st_size != static_cast<off_t>(sizeof(Shared)))
    return false;
  void* const mapped = mmap(nullptr, sizeof(Shared), PROT_READ, MAP_SHARED, memory.Get(), 0);
  if (mapped == MAP_FAILED)
    return false;
  const Shared& shared = *static_cast<const Shared*>(mapped);
  std::string lines;
  const uint64_t said = shared.said, written = shared.written, start = shared.start;
  const uint64_t missing = shared.missing;
  if (shared.magic == MAGIC && said >= written && said - written <= SIZE)
    for (uint64_t at = written; at != said;)
    {
      const size_t size = std::min(static_cast<size_t>(said - at), SIZE - at % SIZE);
      lines.append(shared.lines + at % SIZE, size);
      at += size;
    }
  munmap(mapped, sizeof(Shared));
  if (missing > 0 && missing < UINT32_MAX)
    lines += std::string(51, ' ') + std::to_string(missing) + " lines are missing here\n";
  if (lines.empty())
    return false;

  const CFile log(open(file.c_str(), O_RDWR | O_APPEND | O_CLOEXEC));
  if (!log)
    return false;
  // The write that was under way when it ended can have left more in the file than was noted
  std::string_view rest = lines;
  const off_t size = SizeOf(log.Get());
  const off_t noted = static_cast<off_t>(start + written);
  if (size > noted && static_cast<uint64_t>(size - noted) <= rest.size())
  {
    std::string there(size - noted, '\0');
    if (pread(log.Get(), there.data(), there.size(), noted) == static_cast<ssize_t>(there.size()) &&
        rest.starts_with(there))
      rest.remove_prefix(there.size());
  }
  while (!rest.empty())
  {
    const ssize_t done = WriteFile(log.Get(), rest.data(), rest.size());
    if (done <= 0)
      break;
    rest.remove_prefix(done);
  }
  return true;
}
