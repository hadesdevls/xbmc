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

namespace KODI::WINDOWING
{

/*!
 * \brief Hades: the player sets the mode of the display for its video, now
 *
 * VideoPlayer asks for the mode of a video that it opens from its own thread, before its video
 * stream is open (CVideoPlayer::OpenVideoStream(): CGraphicContext::SetVideoResolution(), which the
 * thread of the interface carries out, TMSG_SETVIDEORESOLUTION), and CRenderManager sets it again
 * on the thread of the interface during playback (UpdateResolution()). The change of mode is told
 * to every window inside that call (GUI_MSG_WINDOW_RESIZE), and a window that would take the mode
 * for something else asks here whether the player is the one that set it: the settings window
 * saves a mode as the resolution of the interface only where it is not the player's
 * (CSettingsWindowResize). Each such call of the player is made under a CScope; any thread asks.
 */
class CVideoModeChange
{
public:
  //! The player sets the mode of its video while this lives
  class CScope
  {
  public:
    CScope()
    {
      if (Count().fetch_add(1, std::memory_order_acq_rel) == 0)
        Began().store(SteadyMs(), std::memory_order_release);
    }
    ~CScope()
    {
      if (Count().fetch_sub(1, std::memory_order_acq_rel) == 1)
        Ended().store(SteadyMs(), std::memory_order_release);
    }
    CScope(const CScope&) = delete;
    CScope& operator=(const CScope&) = delete;
  };

  //! Whether the player sets the mode of its video now (any thread)
  static bool Now() { return Count().load(std::memory_order_acquire) > 0; }
  //! Hades: how long the change of mode under way has taken (-1: none under way), and how long ago
  //! the last one ended (-1: none yet), in milliseconds (a wait of the thread of the video for a
  //! buffer that the change of mode held: cores/VideoPlayer/BufferWait.h)
  static int64_t UnderWayMs()
  {
    return Now() ? SteadyMs() - Began().load(std::memory_order_acquire) : -1;
  }
  static int64_t SinceEndedMs()
  {
    const int64_t ended = Ended().load(std::memory_order_acquire);
    return ended > 0 ? SteadyMs() - ended : -1;
  }

private:
  static int64_t SteadyMs()
  {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  static std::atomic<int64_t>& Began()
  {
    static std::atomic<int64_t> at{0};
    return at;
  }
  static std::atomic<int64_t>& Ended()
  {
    static std::atomic<int64_t> at{0};
    return at;
  }
  static std::atomic<int>& Count()
  {
    static std::atomic<int> count{0};
    return count;
  }
};

} // namespace KODI::WINDOWING
