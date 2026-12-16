/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstdint>

/*!
 * \brief Hades: a modal dialog that does not finish closing (CGUIWindowManager::HandleAction())
 *
 * While the topmost modal dialog plays its closing animation, Kodi discards every action (keys of
 * a keyboard or a remote, the mouse, and the built-in functions that keymaps ask for), so that
 * nothing reaches a dialog that is going away. Only CGUIWindow::AfterRender() finishes the closing,
 * once the animation has ended, and it runs only on a pass of the loop that draws the interface
 * (CApplication::Render()); the animation only moves on in a pass that processes it
 * (CGUIWindowManager::Process()). While the interface is not processed (the display put to sleep:
 * DPMS) or not drawn (while a video plays on a plane of its own and nothing in the interface
 * changed: CApplication::FrameMove()), nothing finishes it. Issue #11 (RTX 3050, LG TV) had Kodi
 * discard action 122, a built-in function, about seven times a second for at least ten minutes,
 * starting just after the shutdown menu had been opened: for as long as that lasts, nothing that
 * the user presses reaches Kodi.
 *
 * The longest closing animation of Estuary takes 400 ms, delay included. When the dialog that made Kodi discard an
 * action is still closing STUCK after the first action that it made Kodi discard, it is closed at
 * once, as AfterRender() would have closed it, and the action goes on as it would have gone after
 * that. The log says how many times the interface was processed and drawn meanwhile, which tells
 * why the closing did not end. Only the application thread uses it.
 *
 * This class only counts and decides; a test builds it on the host.
 */
class CClosingWatch
{
public:
  using Clock = std::chrono::steady_clock;

  //! how long a dialog may go on closing while it makes Kodi discard actions
  static constexpr std::chrono::milliseconds STUCK{3000};
  //! no dialog is watched
  static constexpr int NONE = -1;

  struct Verdict
  {
    bool close = false; //!< close the dialog now
    long long ms = 0; //!< since the first action that it made Kodi discard
    unsigned int ignored = 0; //!< actions that it made Kodi discard, this one included
    uint64_t processed = 0; //!< passes of the loop that processed the interface meanwhile
    uint64_t drawn = 0; //!< passes of the loop that drew the interface meanwhile

    //! why the closing did not end, for the log
    const char* Why() const
    {
      if (drawn > 0)
        return "the interface was drawn, so its closing animation did not end";
      if (processed > 0)
        return "the interface was processed but not drawn, which is what finishes a closing";
      return "the interface was not processed (the display asleep, or no pass of the loop)";
    }
  };

  //! a pass of the loop processed the interface (CGUIWindowManager::Process())
  void Processed() { ++m_processed; }
  //! a pass of the loop drew the interface, and finished the closings that had ended
  //! (CGUIWindowManager::AfterRender())
  void Drawn() { ++m_drawn; }

  //! the dialog that is watched, or NONE
  int Watched() const { return m_id; }

  //! the dialog id is not closing (it closed, or it opened again): it is no longer watched
  void NotClosing(int id)
  {
    if (id == m_id)
      Reset();
  }

  //! Kodi discards an action because the dialog id is closing
  Verdict Ignored(int id, Clock::time_point now)
  {
    if (id != m_id)
    {
      m_id = id;
      m_since = now;
      m_ignored = 1;
      m_processedAt = m_processed;
      m_drawnAt = m_drawn;
      return {};
    }
    ++m_ignored;
    const auto closing = now - m_since;
    if (closing < STUCK)
      return {};
    Verdict verdict;
    verdict.close = true;
    verdict.ms = std::chrono::duration_cast<std::chrono::milliseconds>(closing).count();
    verdict.ignored = m_ignored;
    verdict.processed = m_processed - m_processedAt;
    verdict.drawn = m_drawn - m_drawnAt;
    Reset();
    return verdict;
  }

  void Reset()
  {
    m_id = NONE;
    m_ignored = 0;
  }

private:
  int m_id = NONE;
  Clock::time_point m_since;
  unsigned int m_ignored = 0;
  uint64_t m_processed = 0;
  uint64_t m_drawn = 0;
  uint64_t m_processedAt = 0;
  uint64_t m_drawnAt = 0;
};
