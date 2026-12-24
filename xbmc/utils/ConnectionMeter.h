/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>

namespace KODI::UTILS::CONNECTION
{

//! What the player knows of its source at one moment (CDataCacheCore::SSourceRead)
struct Sample
{
  double now = 0.0; //!< seconds of a steady clock
  int64_t film = 0; //!< the time of the video, ms
  bool counted = false; //!< the cache counts what it takes from the source (bytes, waitMs)
  uint64_t bytes = 0; //!< taken from the source since it was opened
  uint64_t waitMs = 0; //!< of it, the time that the cache waited for the source
  int64_t forward = -1; //!< bytes held ahead of the reader; < 0: not known
  int64_t left = -1; //!< bytes of the file after those; < 0: not known
  uint32_t filmRate = 0; //!< bytes a second that the video takes on average; 0: not known
  int queueMs = 0; //!< held in the queues of the player as well
  bool steady = false; //!< it plays at normal speed, not seeking nor filling its cache
  bool waiting = false; //!< the player waits for the source: after a seek, or out of data
  bool looked = true; //!< the player looked at its source since the sample before
  unsigned int seeks = 0;
};

enum class State
{
  UNKNOWN, //!< the source does not say, or not enough was measured
  PLENTY,
  TIGHT,
  SHORT,
  COMPLETE, //!< all that is left of the file is held already
  WAITING //!< the player waits for it, and nothing says that it gives too little
};

/*!
 * \brief How much arrives from the source of the video that plays, against what the video takes
 *
 * The rate at which a cache fills is not what a connection can give: a cache that is full, or held
 * to a few times the rate of the video, takes only what is played. What tells is how long the cache
 * waited for the source meanwhile (CFileCache counts it): where it waited most of the time, what
 * arrived is all that the source gave, and it is compared with the average rate of the video; where
 * it did not, the source gives more than was asked of it. Nothing is said of a source that does not
 * count (a file of this device, an HLS stream, an input stream add-on).
 */
class CMeter
{
public:
  static constexpr double WINDOW_S = 10.0;
  static constexpr double MIN_WINDOW_S = 3.0;
  static constexpr double GAP_S = 5.0; //!< samples further apart are not one window
  static constexpr double HOLD_S = 3.0; //!< a new state is told once it has held this long
  static constexpr double SETTLE_S = 5.0; //!< no least margin so soon after a start or a seek
  static constexpr double PLENTY = 1.25; //!< this many times what the video takes
  static constexpr double SILENT_S = 2.0; //!< the player itself is held by its source this long

  void Reset() { *this = CMeter(); }

  void Take(const Sample& s)
  {
    // (a seek that waits for its source holds the player too: what it saw last is not what is now)
    if (s.looked || s.now < m_lookedAt)
      m_lookedAt = s.now;
    const bool silent = s.now - m_lookedAt >= SILENT_S;
    if (silent)
      m_window.clear();
    if (!m_window.empty())
    {
      const Sample& last = m_window.back();
      // (another file, counters that went back, a gap)
      if (s.bytes < last.bytes || s.waitMs < last.waitMs || s.now < last.now ||
          s.now - last.now > GAP_S || s.counted != last.counted)
        m_window.clear();
    }
    if (!s.steady || m_window.empty() || s.seeks != m_window.back().seeks)
      m_settledAt = s.now + SETTLE_S;
    m_window.push_back(s);
    while (m_window.size() > 2 && s.now - m_window[1].now >= WINDOW_S)
      m_window.pop_front();

    m_arriving.reset();
    const Sample& first = m_window.front();
    const double elapsed = s.now - first.now;
    const bool measured = s.counted && elapsed >= MIN_WINDOW_S;
    bool limited = false;
    m_roomLeft = false;
    if (measured)
    {
      m_arriving = static_cast<double>(s.bytes - first.bytes) / elapsed;
      limited = static_cast<double>(s.waitMs - first.waitMs) >= elapsed * 800.0;
      if (limited)
        m_fastest = std::max(m_fastest.value_or(0.0), *m_arriving);
      m_roomLeft = !limited;
    }

    m_ahead.reset();
    if (s.forward >= 0 && s.filmRate > 0 && !silent)
    {
      m_ahead = static_cast<double>(s.forward) / s.filmRate + s.queueMs / 1000.0;
      if (s.steady && s.now >= m_settledAt && s.left != 0 &&
          (!m_least || *m_ahead < m_least->seconds))
        m_least = Least{*m_ahead, s.film};
    }

    State state = State::UNKNOWN;
    if (s.counted && s.left == 0)
      state = State::COMPLETE;
    else if (measured && s.filmRate > 0)
    {
      const double ratio = *m_arriving / s.filmRate;
      state = !limited || ratio >= PLENTY ? State::PLENTY
              : ratio >= 1.0              ? State::TIGHT
                                          : State::SHORT;
    }
    if (s.waiting && state != State::SHORT && state != State::COMPLETE)
      state = State::WAITING;
    if (state != m_candidate)
    {
      m_candidate = state;
      m_candidateSince = s.now;
    }
    const bool held = s.now - m_candidateSince >= HOLD_S;
    if (held || (state != State::WAITING &&
                 (m_state == State::UNKNOWN || m_state == State::WAITING ||
                  state == State::UNKNOWN || state == State::COMPLETE)))
      m_state = state;

    m_emptyIn.reset();
    if (m_state == State::SHORT && m_ahead && m_arriving && *m_arriving < s.filmRate)
      m_emptyIn = *m_ahead * s.filmRate / (s.filmRate - *m_arriving);
    // (what is left of the video may arrive before that)
    if (m_emptyIn && s.left >= 0 && *m_arriving > 0.0 && s.left / *m_arriving <= *m_emptyIn)
    {
      m_emptyIn.reset();
      m_state = State::TIGHT;
    }
  }

  State Now() const { return m_state; }
  //! bytes a second that arrive (the last seconds)
  std::optional<double> Arriving() const { return m_arriving; }
  //! ... and that is only what was asked for: the cache hardly waited for it, so the source gives more
  bool RoomLeft() const { return m_roomLeft; }
  //! ... the most that arrived while the cache waited for them: what the source gave at its best
  std::optional<double> Fastest() const { return m_fastest; }
  //! seconds of video held ahead, at its average rate
  std::optional<double> Ahead() const { return m_ahead; }
  //! seconds until nothing is held ahead, if all goes on so (SHORT only)
  std::optional<double> EmptyIn() const { return m_emptyIn; }
  struct Least
  {
    double seconds;
    int64_t film;
  };
  //! the least that was held ahead in steady playback, and when
  std::optional<Least> LeastAhead() const { return m_least; }

private:
  std::deque<Sample> m_window;
  std::optional<double> m_arriving;
  bool m_roomLeft = false;
  std::optional<double> m_fastest;
  std::optional<double> m_ahead;
  std::optional<double> m_emptyIn;
  std::optional<Least> m_least;
  State m_state = State::UNKNOWN;
  State m_candidate = State::UNKNOWN;
  double m_candidateSince = 0.0;
  double m_settledAt = 0.0;
  double m_lookedAt = 0.0;
};

} // namespace KODI::UTILS::CONNECTION
