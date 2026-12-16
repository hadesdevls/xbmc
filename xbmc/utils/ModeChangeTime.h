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

/*!
 * \brief Hades: how long the commits that changed the display mode took, for the report of a slow
 *        pass of the GUI
 *
 * A pass that changes the mode (the start or the end of a video at another refresh rate) waits in
 * the kernel's commit for the output to be set up again, and the TV with it: on amdgpu 0.4 to 0.8 s.
 * The report of the pass said only "render 686 ms", which read as a slow interface. The commit tells
 * how long it took (Add()), and the report of the pass takes what was told since the pass before it
 * (Take()). Any thread.
 */
class CModeChangeTime
{
public:
  static void Add(std::chrono::steady_clock::time_point start)
  {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    if (ns > 0)
      Ns().fetch_add(ns, std::memory_order_relaxed);
  }
  //! The ms told since the last call
  static long long TakeMs() { return Ns().exchange(0, std::memory_order_relaxed) / 1000000; }

private:
  static std::atomic<int64_t>& Ns()
  {
    static std::atomic<int64_t> ns{0};
    return ns;
  }
};
