/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \brief Hades: when the debug information on screen (CGUIWindowDebugInfo, shown with debug logging)
 *        takes its figures of the system again
 *
 * Built in every frame, the free memory (to the kB) changed the text in nearly every frame, and the
 * window marked the GUI dirty with it: the GUI was drawn again in every frame, over a Dolby Vision or
 * HDR picture too, where a GUI with nothing dirty is otherwise not drawn again (CDVGuiReuse), and
 * /proc/meminfo was read in every frame. That is when someone takes a log to measure the playback.
 * The figures are taken at most every PERIOD_MS now: they change no faster anyway (the load of the
 * processors is read again at most every 500 ms, CCPUInfo; Kodi's own every 3 s,
 * CPosixResourceCounter; the frame rate once a second, CSystemGUIInfo::UpdateFPS()). They are taken at
 * once the first time the window shows, and when what it shows changes (the log level up or down).
 * The rest of the window (the position of the mouse and the focused control of skin debugging) is
 * left as it was: it changes only when the user moves.
 *
 * This class only decides; a test builds it on the host.
 */
class CDebugInfoSample
{
public:
  static constexpr unsigned int PERIOD_MS = 500;

  //! Whether the figures are taken now, at \p now (the frame time, in ms), for a window that shows
  //! those of the system or not (\p system); a sample that is taken is the last one from then on
  bool Due(unsigned int now, bool system)
  {
    if (m_taken && system == m_system && now - m_at < PERIOD_MS)
      return false;
    m_taken = true;
    m_system = system;
    m_at = now;
    return true;
  }

  //! The window closed: the figures are taken at once when it shows again
  void Reset() { m_taken = false; }

private:
  bool m_taken{false};
  bool m_system{false};
  unsigned int m_at{0};
};
