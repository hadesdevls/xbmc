/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <sys/types.h>

/*!
 * \brief Hades: the lines of the log on their way to its file, so that whoever says something in
 *        the log never waits for the disk
 *
 * A write to a file can wait for the disk even if it only goes to the cache of the kernel: the time
 * of the file goes into the journal of ext4, and while the journal is being written, on a slow USB
 * drive with other work, that took 0.7 s. In the thread of the sound that is a dropout (issue #75).
 *
 * The lines go to memory, in the order in which they are said, and a thread of its own writes them.
 * That memory belongs to a file in /dev/shm and not to the process. If Kodi crashes or is killed,
 * the lines that were still there stay, and Finish() puts them at the end of the log: as soon as
 * Kodi is gone (kodi-log-finish, LibreELEC), or when it starts again. Only the lines that a power
 * cut catches there are lost, like those that the kernel had not written to the disk yet.
 *
 * The memory is limited. If the disk stops for so long that it fills up, the lines that do not fit
 * are counted, and the log says how many are missing, and where.
 *
 * It uses nothing else of Kodi, as kodi-log-finish is made of it too.
 */
class CLogQueue
{
public:
  static constexpr size_t SIZE = 4 * 1024 * 1024; //!< some 28000 lines
  using Write = std::function<ssize_t(int file, const void* data, size_t size)>;

  /*!
   * \brief For a file that is there or can be made, whose previous queue is finished (Finish())
   * \param write how the thread writes, for the tests
   * \return null when there cannot be one: whoever writes the log has to write to the file
   */
  static std::unique_ptr<CLogQueue> Create(const std::string& file, Write write = {});

  //! Waits until everything is in the file, but no longer than a few seconds: what a disk that does
  //! not answer leaves in memory is for Finish()
  ~CLogQueue();

  CLogQueue(const CLogQueue&) = delete;
  CLogQueue& operator=(const CLogQueue&) = delete;

  /*!
   * \brief One line, with its line break. One thread at a time (the mutex of the log). It never
   *        waits for the disk.
   */
  void Push(std::string_view line);

  /*!
   * \brief How many lines did not fit, once there is room again
   *
   * The caller says so in the log with the next Push(), and until then nothing else goes in: the
   * place of the note is the place of the lines.
   */
  uint64_t TakeMissing();

  /*!
   * \brief The lines that a Kodi that is gone left in memory for this file go to its end
   *
   * Those that it had already written, but had not noted down, are not repeated.
   * \return whether there were any
   */
  static bool Finish(const std::string& file);

  //! Where the lines of a log file wait
  static std::string MemoryFile(const std::string& file);

private:
  struct Shared;
  struct State;
  explicit CLogQueue(std::shared_ptr<State> state) : m_state(std::move(state)) {}
  std::shared_ptr<State> m_state;
};
