/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: why the thread of the video waited in vain for a buffer of the renderer
// (CVideoPlayerVideo::OutputPicture(), up to 500 ms). The picture is kept and given again
// (OUTPUT_AGAIN), so the wait itself loses no picture; what it says is what held the renderer's
// buffers. Every such warning of the reports of 1.2.2 and 1.2.3 read (107 of four people) came
// within a pause of the clock (a pause, or the player waiting for the audio or for data), a change
// of the display's mode (the start of a video), or a reset of the display: waits that Hades makes
// on purpose. Those are said as information, with their cause; only a wait that none of them
// explains stays a warning.
// A picture may last longer than the wait too: a slide of one, or the black under the colours of a
// colour meter (windowing/gbm/measure), an hour each. That is no wait in vain, and it is said once.

#include <cstdint>
#include <string>

namespace KODI::VIDEOPLAYER
{

struct BufferWaitFacts
{
  int64_t waitedMs = 0; //!< how long the thread of the video waited
  bool clockPaused = false; //!< the player's clock is paused (CDVDClock::IsPaused())
  bool configured = true; //!< the renderer is configured (false: being set up again)
  int64_t modeChangeForMs =
      -1; //!< a change of the display's mode under way for this long (-1: none)
  int64_t sinceModeChangeMs = -1; //!< ... the last one ended this long ago (-1: none)
  int64_t sincePassMs =
      -1; //!< the thread that presents began its last pass this long ago (-1: never)
  int64_t longPassMs =
      -1; //!< ... a pass of it that took this long ended within the wait (-1: none)
  int64_t nextInMs = -1; //!< the next picture is to be presented in this long (-1: not known)
  int queued = 0; //!< pictures queued to be presented
  int discard = 0; //!< ... and to be given back
};

enum class BufferWaitCause
{
  CLOCK_PAUSED,
  NOT_CONFIGURED,
  MODE_CHANGE,
  PRESENTER_HELD,
  LONG_PICTURE,
  UNEXPLAINED,
};

//! a pass of the thread that presents the pictures this long holds the buffers by itself (pictures
//! of 24 to 60 Hz are taken every 17 to 42 ms)
constexpr int64_t PRESENTER_HELD_MS = 200;

//! a picture that has this long left is one that lasts (one of 1 Hz has it at some of the waits)
constexpr int64_t LONG_PICTURE_MS = 200;

inline BufferWaitCause WhyNoBuffer(const BufferWaitFacts& f)
{
  if (f.clockPaused)
    return BufferWaitCause::CLOCK_PAUSED;
  if (!f.configured)
    return BufferWaitCause::NOT_CONFIGURED;
  if (f.modeChangeForMs >= 0 || (f.sinceModeChangeMs >= 0 && f.sinceModeChangeMs <= f.waitedMs))
    return BufferWaitCause::MODE_CHANGE;
  if (f.sincePassMs >= PRESENTER_HELD_MS || f.longPassMs >= PRESENTER_HELD_MS)
    return BufferWaitCause::PRESENTER_HELD;
  if (f.nextInMs >= LONG_PICTURE_MS)
    return BufferWaitCause::LONG_PICTURE;
  return BufferWaitCause::UNEXPLAINED;
}

//! the line for kodi.log (after the function's name)
inline std::string DescribeBufferWait(const BufferWaitFacts& f, BufferWaitCause cause)
{
  const std::string waited =
      "no buffer of the renderer came free in " + std::to_string(f.waitedMs) + " ms: ";
  const std::string kept = "; the picture waits and goes next (none is lost)";
  switch (cause)
  {
    case BufferWaitCause::CLOCK_PAUSED:
      return waited +
             "the clock is paused (a pause, or the player waits for the audio or for data)" + kept;
    case BufferWaitCause::NOT_CONFIGURED:
      return waited + "the renderer is being set up again (a reset of the display)" + kept;
    case BufferWaitCause::MODE_CHANGE:
      return waited +
             (f.modeChangeForMs >= 0 ? "the display's mode is being changed (for " +
                                           std::to_string(f.modeChangeForMs) + " ms)"
                                     : "the display's mode was changed " +
                                           std::to_string(f.sinceModeChangeMs) + " ms ago") +
             ", which holds the pictures meanwhile" + kept;
    case BufferWaitCause::PRESENTER_HELD:
      return waited + "the thread that presents the pictures was in one pass for " +
             std::to_string(f.longPassMs >= PRESENTER_HELD_MS ? f.longPassMs : f.sincePassMs) +
             " ms" + kept;
    case BufferWaitCause::LONG_PICTURE:
      return waited + "the picture on the screen lasts, the next one goes in " +
             std::to_string(f.nextInMs) + " ms" + kept;
    case BufferWaitCause::UNEXPLAINED:
      break;
  }
  return "timeout waiting for buffer: " + waited +
         "the clock runs and the thread that presents the pictures began a pass " +
         std::to_string(f.sincePassMs) + " ms ago (" + std::to_string(f.queued) + " queued, " +
         std::to_string(f.discard) + " to give back)" + kept;
}

} // namespace KODI::VIDEOPLAYER
