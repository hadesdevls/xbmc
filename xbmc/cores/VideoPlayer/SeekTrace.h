/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

//! Hades: the steady clock, in ns (as the render manager and the window system take it)
inline int64_t SeekTraceNowNs()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/*!
 * \brief Hades: one line in the log for each seek, with what it took
 *
 * Without debug logging Kodi said nothing of a seek, and the gaps that seeks leave were read as
 * stalls (a gap of 500 ms in the statistics of native Dolby Vision output, the time of a seek over
 * a network). The player tells of each seek it handled (Handled()): where the playback was, where
 * it was asked to go, where the stream got to, when the player began and when it was done (the
 * stream sought and its buffers flushed). The render manager tells of each frame that it chooses
 * for the screen (Shown()): the first one that was added after the seek was handled ends it, and
 * its line is written. Frames are told by the number they were added with: those added before the
 * player was done (before the decoders were flushed) are of before the seek. The render manager
 * calls it under its lock.
 */
class CSeekTrace
{
public:
  struct Seek
  {
    int64_t askedNs = 0; //!< steady clock: when the seek was asked for (its message was made)
    int64_t handledNs = 0; //!< ... when the player began to handle it
    int64_t doneNs = 0; //!< ... when the player had sought the stream and flushed its buffers
    double fromMs = 0; //!< the time of the playback when the player began
    double toMs = 0; //!< where the seek was asked to go
    double landedMs = NAN; //!< where the stream got to (NAN: the stream could not seek there)
    bool relative = false; //!< asked for as a step from the time of the playback
    bool paused = false; //!< the playback was paused
    bool audioResync = false; //!< the player requested a resync at a reported audio level of 0%
    int8_t resyncVideoLevel = -1; //!< Reported before the flush, or -1 if unavailable.
  };

  //! The player handled a seek; the frames added after number `added` are after it. Returns the
  //! line of the seek before it if no frame after that one reached the screen ("" otherwise).
  std::string Handled(const Seek& seek, uint64_t added)
  {
    std::string before;
    if (m_waiting)
      before = Line(m_seek, 0, "no frame after it went to the screen before the next seek");
    m_seek = seek;
    m_boundary = added;
    m_waiting = true;
    return before;
  }
  //! The frame added as number `serial` is chosen for the screen at nowNs: the line of the seek
  //! that it ends, if it is the first frame after one ("" otherwise); askedNs, when that seek was
  //! asked for
  std::string Shown(uint64_t serial, int64_t nowNs, int64_t* askedNs = nullptr)
  {
    if (!m_waiting || serial <= m_boundary)
      return {};
    m_waiting = false;
    if (askedNs)
      *askedNs = m_seek.askedNs;
    return Line(m_seek, nowNs, nullptr);
  }
  //! The playback of the file ends: the line of a seek still waiting for its first frame
  std::string Ended()
  {
    if (!m_waiting)
      return {};
    m_waiting = false;
    return Line(m_seek, 0, "no frame after it went to the screen before the playback ended");
  }
  bool Waiting() const { return m_waiting; }

  //! hh:mm:ss.mmm
  static std::string Time(double ms)
  {
    if (!std::isfinite(ms))
      return "?";
    const bool negative = ms < 0;
    long long t = std::llround(std::fabs(ms));
    char text[40];
    std::snprintf(text, sizeof(text), "%s%02lld:%02lld:%02lld.%03lld", negative ? "-" : "",
                  t / 3600000, t / 60000 % 60, t / 1000 % 60, t % 1000);
    return text;
  }

  static std::string Request(const Seek& seek)
  {
    std::string line = "Seek: from " + Time(seek.fromMs) + " to " + Time(seek.toMs);
    if (seek.audioResync)
    {
      line += " (audio resync at 0% queue level)";
      if (seek.resyncVideoLevel >= 0 && seek.resyncVideoLevel <= 100)
        line += " (video queue " + std::to_string(seek.resyncVideoLevel) + "% before flush)";
    }
    return line;
  }

  static std::string Line(const Seek& seek, int64_t shownNs, const char* noFrame)
  {
    const auto ms = [](int64_t from, int64_t to)
    { return static_cast<double>(to - from) / 1e6; };
    char text[160];
    std::string line = Request(seek);
    if (seek.relative)
    {
      std::snprintf(text, sizeof(text), " (a step of %+.1f s)", (seek.toMs - seek.fromMs) / 1000.0);
      line += text;
    }
    if (seek.paused)
      line += ", paused";
    std::snprintf(text, sizeof(text), ": the player began %.0f ms after it was asked for and ",
                  ms(seek.askedNs, seek.handledNs));
    line += text;
    if (std::isfinite(seek.landedMs))
      line += "had the stream at " + Time(seek.landedMs);
    else
      line += "found that the stream could not seek there (its end, or a stream that cannot seek)";
    std::snprintf(text, sizeof(text), " %.0f ms later; ", ms(seek.handledNs, seek.doneNs));
    line += text;
    if (noFrame)
      line += noFrame;
    else
    {
      std::snprintf(text, sizeof(text),
                    "the first frame after it went to the screen %.0f ms after it was asked for",
                    ms(seek.askedNs, shownNs));
      line += text;
    }
    return line;
  }

private:
  Seek m_seek;
  uint64_t m_boundary = 0;
  bool m_waiting = false;
};
