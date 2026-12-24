/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

/*!
 * Hades: who used the remote control last, for what the windows alone do not say. A phone that may not change the
 * settings or the add-ons cannot open their windows (Windows.h); but an add-on can also be installed, turned off or set
 * up from a menu over any other window, and what comes with the system (LibreELEC's settings) asks with Kodi's own
 * dialogs. Those places ask here.
 */
namespace HADESWEB
{

class CInputLevel
{
public:
  //! The action that CApplication::OnAction() gets next is of a phone with this permission; the application thread
  static void Next(Level level) { m_next = static_cast<int>(level); }
  //! An action came, from a phone or from anything else: a remote control, a keyboard...
  static void Taken() { m_last = m_next.exchange(NOT_A_PHONE); }

  //! Whether who used the remote control last may install, remove, turn on or off and set up add-ons
  static bool MaySetUp() { return m_last == NOT_A_PHONE || m_last >= static_cast<int>(SETTINGS_AND_ADDONS); }
  //! ... and whether it was a phone: a permission to administer is only given with the remote control of the TV
  static bool FromPhone() { return m_last != NOT_A_PHONE; }

  //! A dialog of Kodi that an add-on of the system has open, for as long as it lives
  class CSystemAsks
  {
  public:
    explicit CSystemAsks(bool ofSystem) : m_ofSystem(ofSystem) { m_asks += m_ofSystem ? 1 : 0; }
    ~CSystemAsks() { m_asks -= m_ofSystem ? 1 : 0; }
    CSystemAsks(const CSystemAsks&) = delete;
    CSystemAsks& operator=(const CSystemAsks&) = delete;

  private:
    const bool m_ofSystem;
  };
  static bool SystemAsks() { return m_asks > 0; }

  //! A question that a phone asked for and that only who is at the TV answers, for as long as it lives
  class CTvAsks
  {
  public:
    CTvAsks() { ++m_tvAsks; }
    ~CTvAsks() { --m_tvAsks; }
    CTvAsks(const CTvAsks&) = delete;
    CTvAsks& operator=(const CTvAsks&) = delete;
  };
  static bool TvAsks() { return m_tvAsks > 0; }

  //! A window that an add-on made: whether that add-on came with the system
  static void Made(int window, bool ofSystem)
  {
    const std::lock_guard lock(m_mutex);
    std::erase(m_windows, window);
    if (ofSystem)
      m_windows.push_back(window);
  }
  static bool IsOfSystem(int window)
  {
    const std::lock_guard lock(m_mutex);
    return std::ranges::find(m_windows, window) != m_windows.end();
  }

private:
  static constexpr int NOT_A_PHONE = 0;

  inline static std::atomic<int> m_next{NOT_A_PHONE};
  inline static std::atomic<int> m_last{NOT_A_PHONE};
  inline static std::atomic<int> m_asks{0};
  inline static std::atomic<int> m_tvAsks{0};
  inline static std::mutex m_mutex;
  inline static std::vector<int> m_windows;
};

} // namespace HADESWEB
