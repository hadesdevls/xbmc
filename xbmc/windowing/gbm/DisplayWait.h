/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/gbm/DisplayModeMemory.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace KODI::WINDOWING::GBM::DISPLAY_WAIT
{

/*!
 * \brief Hades: the wait for a display that is slow to show its picture again after a change of mode
 *        (videoscreen.hadesdisplaywait, off by default)
 *
 * A projector takes seconds to show anything after the mode or the kind of signal changes (7 to 9 s in issue #57),
 * and a receiver in between adds its own: the first scene of a film goes by unseen. Kodi's own delay
 * (videoscreen.delayrefreshchange) pauses the video for it, but it is one for every display, of a tenth of a second at
 * a time, and nothing ends it. This one is of the display in use and of the connection it is on: a TV on the other
 * output, or the same projector on another one, does not wait. It is only for a video: once none is open it ends, and
 * OK or Play ends it at any time.
 *
 * Kept for all profiles in special://masterprofile/hades-display-waits.txt, lines of "connector: make /
 * model<TAB>seconds" (DISPLAY_MODES::CDisplayModeMemory). Pure: a test runs it on the host
 * (viewing/display_wait_test.cpp).
 */

//! The longest wait, that of Kodi's own delay: what waits for the display counts on no longer one (CDVStartSignal)
constexpr int MAX_SECONDS = 20;

//! Which display on which connection; empty where either is not known: nothing is kept, and nothing waits
inline std::string Key(const std::string& connector, const std::string& display)
{
  return connector.empty() || display.empty() ? std::string() : connector + ": " + display;
}

//! The seconds of a line of the file: 0 for anything that is not a number of them
inline int Seconds(const std::string& text)
{
  int seconds = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), seconds);
  return error == std::errc() && end == text.data() + text.size()
             ? std::clamp(seconds, 0, MAX_SECONDS)
             : 0;
}

inline int SecondsOf(const DISPLAY_MODES::CDisplayModeMemory& memory, const std::string& key)
{
  return Seconds(memory.Of(key).value_or(""));
}

//! When the display is back after a change. The thread that draws.
class CDisplayWait
{
public:
  //! The display is lost now (ms): back after Kodi's own delay and, for a video, after the wait of this display
  void Start(int64_t now, int64_t delay, int64_t wait)
  {
    m_back = now + std::max<int64_t>(delay, 0);
    m_backForVideo = now + std::clamp<int64_t>(wait, 0, MAX_SECONDS * 1000);
  }
  //! Whether it is only this display's wait that holds a video back
  bool Holds(int64_t now, bool video) const
  {
    return video && now >= m_back && now < m_backForVideo;
  }
  bool Over(int64_t now, bool video) const { return now >= m_back && !Holds(now, video); }
  //! The whole seconds left of it, for the notice
  int Left(int64_t now) const
  {
    return static_cast<int>((std::max(m_backForVideo, m_back) - now + 999) / 1000);
  }
  //! It ends now (OK); Kodi's own delay does not
  void End() { m_backForVideo = m_back; }

private:
  int64_t m_back{0};
  int64_t m_backForVideo{0};
};

/*!
 * \brief A change of the kind of signal with no change of mode: a film in HDR10 or Dolby Vision at the refresh rate of
 *        the menus. A projector goes black for it too, and Kodi tells nobody.
 *
 * Once for each video: the loss that the player is told of flushes its renderer, and nothing that comes of that may
 * start another wait.
 */
class CSignalChange
{
public:
  //! What the output carries, after each frame; whether it is another kind of signal than after the one before
  bool Changed(int signal)
  {
    const bool changed = m_signal && *m_signal != signal;
    m_signal = signal;
    return changed;
  }
  //! Whether this is the first change of this video
  bool FirstOf(unsigned int video) { return std::exchange(m_video, video) != video; }

private:
  std::optional<int> m_signal;
  std::optional<unsigned int> m_video;
};

} // namespace KODI::WINDOWING::GBM::DISPLAY_WAIT
