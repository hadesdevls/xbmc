/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TimeUtils.h"

#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

#if defined(TARGET_DARWIN)
#include <mach/mach_time.h>
#include <CoreVideo/CVHostTime.h>
#elif defined(TARGET_WINDOWS)
#include <windows.h>
#else
#include <time.h>
#endif

namespace
{
auto startTime = std::chrono::steady_clock::now();
}

int64_t CurrentHostCounter(void)
{
#if defined(TARGET_DARWIN)
  return( (int64_t)CVGetCurrentHostTime() );
#elif defined(TARGET_WINDOWS)
  LARGE_INTEGER PerformanceCount;
  QueryPerformanceCounter(&PerformanceCount);
  return( (int64_t)PerformanceCount.QuadPart );
#else
  struct timespec now = {};
#if !defined(CLOCK_MONOTONIC_RAW) || defined(TARGET_ANDROID) || defined(TARGET_WASM)
  clock_gettime(CLOCK_MONOTONIC, &now);
#else
  clock_gettime(CLOCK_MONOTONIC_RAW, &now);
#endif
  return ((int64_t)now.tv_sec * 1000000000L) + now.tv_nsec;
#endif
}

int64_t CurrentHostFrequency(void)
{
#if defined(TARGET_DARWIN)
  return( (int64_t)CVGetHostClockFrequency() );
#elif defined(TARGET_WINDOWS)
  LARGE_INTEGER Frequency;
  QueryPerformanceFrequency(&Frequency);
  return( (int64_t)Frequency.QuadPart );
#else
  return( (int64_t)1000000000L );
#endif
}

namespace
{
// Workers only need a snapshot of the whole milliseconds. The render
// thread alone advances the clock and keeps its fractional part.
std::atomic<unsigned int> frameTime{0};

// the clock of the animations with the fractions of the refresh periods (frameTime is its whole ms),
// and the time of its last update
double exactFrameTime = 0.0;
double lastUpdateTime = 0.0;
} // namespace

double CTimeUtils::NextFrameTime(double last, double lastNow, double now, double period)
{
  // (no known refresh: the time itself)
  if (!(period > 0.0) || !std::isfinite(period))
    return std::max(last, now);
  if (now <= lastNow)
    return last;
  double next = last + std::round((now - lastNow) / period) * period;
  if (next < now - period)
    next += period;
  else if (next > now + period)
    next -= period;
  return std::max(last, next);
}

void CTimeUtils::UpdateFrameTime(bool flip)
{
  // Hades: the periods keep their fraction, and the steps follow the refreshes that passed. With
  // whole ms (16 at 60 Hz for 16.67 of each refresh), the clock fell behind by 0.67 ms a refresh
  // and made up for it with a double step (32 ms) every 24 refreshes: the animations moved by two
  // frames in one, 2.5 times a second.
  const double now =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime)
          .count();
  exactFrameTime = NextFrameTime(
      exactFrameTime, lastUpdateTime, now,
      1000.0 / static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()));
  lastUpdateTime = now;
  // (the whole ms wrap around after 49.7 days, as they did)
  frameTime.store(static_cast<unsigned int>(static_cast<uint64_t>(exactFrameTime)),
                  std::memory_order_relaxed);
}

unsigned int CTimeUtils::GetFrameTime()
{
  return frameTime.load(std::memory_order_relaxed);
}

CDateTime CTimeUtils::GetLocalTime(time_t time)
{
  CDateTime result;

  tm *local;
#ifdef HAVE_LOCALTIME_R
  tm res = {};
  local = localtime_r(&time, &res); // Conversion to local time
#else
  local = localtime(&time); // Conversion to local time
#endif
  /*
   * Microsoft implementation of localtime returns NULL if on or before epoch.
   * http://msdn.microsoft.com/en-us/library/bf12f0hc(VS.80).aspx
   */
  if (local)
    result = *local;
  else
    result = time; // Use the original time as close enough.

  return result;
}

std::string CTimeUtils::WithoutSeconds(const std::string& hhmmss)
{
  return hhmmss.substr(0, 5);
}
