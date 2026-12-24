/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

class CGUIDialogYesNo;
class CLibInputHandler;

namespace KODI::SETTINGS::PROFILES::PREVIEW
{
//! A single focused question. Observe the original key edges on the input
//! thread before Kodi maps or repeats them. No input history survives it.
//! This distinguishes ordinary Kodi actions from local input, not a user
//! from software that already controls the operating system.
class CProfileKey
{
  friend class ::CGUIDialogYesNo;
  friend class ::CLibInputHandler;

  static uint64_t Time()
  {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
  }

  //! Arm only after drawing the affirmative choice with focus. Give each
  //! interval of focus its own generation, even in the same question.
  void Arm()
  {
    std::unique_lock lock(mutex);
    if (armed)
      return;
    armed = this;
    started = Time();
    active.store(++serial, std::memory_order_release);
  }

  bool Take()
  {
    std::unique_lock lock(mutex);
    if (armed != this || !released)
      return false;
    const auto now = Time();
    const bool fresh = now >= released && now - released < 500000;
    Clear();
    return fresh;
  }

  void Disarm()
  {
    std::unique_lock lock(mutex);
    if (armed == this)
      Clear();
  }

  //! The input thread never dereferences a window or a profile.
  static uint64_t Watching() { return active.load(std::memory_order_acquire); }

  static void Edge(uint64_t id, const void* source, unsigned int key, bool down, uint64_t stamp)
  {
    std::unique_lock lock(mutex);
    if (!id || id != Watching() || !armed)
      return;
    auto& a = *armed;
    if (!source || !key || stamp <= a.started || stamp > Time() || a.released)
    {
      a.Clear();
      return;
    }
    if (down && !a.device)
    {
      a.device = source;
      a.code = key;
      a.pressed = stamp;
      return;
    }
    if (!down && a.device == source && a.code == key && stamp > a.pressed)
      a.released = stamp;
    else
      a.Clear();
  }

  static void Interrupt()
  {
    if (!Watching())
      return;
    std::unique_lock lock(mutex);
    if (armed)
      armed->Clear();
  }

  void Clear()
  {
    active.store(0, std::memory_order_release);
    armed = nullptr;
    device = nullptr;
    code = 0;
    started = pressed = released = 0;
  }

  static inline std::atomic<uint64_t> active{};
  static inline std::mutex mutex;
  static inline CProfileKey* armed{};
  static inline uint64_t serial{};
  const void* device{};
  unsigned int code{};
  uint64_t started{};
  uint64_t pressed{};
  uint64_t released{};

public:
  CProfileKey() = default;
  CProfileKey(const CProfileKey&) = delete;
  CProfileKey& operator=(const CProfileKey&) = delete;
  ~CProfileKey() { Disarm(); }
};
} // namespace KODI::SETTINGS::PROFILES::PREVIEW
