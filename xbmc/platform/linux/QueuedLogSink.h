/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "LogQueue.h"

#include <memory>
#include <utility>

#include <spdlog/details/null_mutex.h>
#include <spdlog/sinks/base_sink.h>

/*!
 * \brief Hades: the file of the log, written by a thread of its own (CLogQueue)
 *
 * Each line is made here, by the thread that says it, with the time at which it said it. The
 * asynchronous loggers of spdlog keep their messages in the memory of the process, where a crash
 * takes them away, count them and not their size, and do not say in the log that some are missing.
 */
class CQueuedLogSink : public spdlog::sinks::base_sink<spdlog::details::null_mutex>
{
public:
  explicit CQueuedLogSink(std::unique_ptr<CLogQueue> queue) : m_queue(std::move(queue)) {}

protected:
  void sink_it_(const spdlog::details::log_msg& msg) override
  {
    if (const uint64_t missing = m_queue->TakeMissing(); missing > 0)
    {
      const std::string text =
          fmt::format("{} lines are missing here: the disk of the log took too long", missing);
      Queue({msg.time, {}, msg.logger_name, spdlog::level::warn, text});
    }
    Queue(msg);
  }

  // (nobody waits for the disk: the thread writes each line as soon as it can)
  void flush_() override {}

private:
  void Queue(const spdlog::details::log_msg& msg)
  {
    spdlog::memory_buf_t line;
    formatter_->format(msg, line);
    m_queue->Push({line.data(), line.size()});
  }

  std::unique_ptr<CLogQueue> m_queue;
};
