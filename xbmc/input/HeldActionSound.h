/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace KODI
{
namespace INPUT
{

/*!
 * \brief Hades: what a key can change that one sees in the menus
 *
 * The window or dialog on top, the control that has the focus in it, and, for a list, its selected
 * item (a held key moves a list only by moving its selection); for any other control, what it shows
 * (the value of a slider, the label of a spin control, a radio button's state).
 */
struct GuiFocusState
{
  int window = -1; //!< the window or dialog on top
  const void* control = nullptr; //!< the control that has the focus in it
  int controlId = -1; //!< its id
  int item = -1; //!< a list: its selected item
  std::string text; //!< any other control: what it shows

  bool operator==(const GuiFocusState&) const = default;
};

/*!
 * \brief Hades: whether a repeat of a held key plays its sound
 *
 * A held key repeats its action many times a second. A list still takes the repeats when it is at its
 * end, and while the hold has not yet added up to the next step, so Kodi played the click of every
 * repeat it took (CInputManager::ExecuteInputAction()) even when nothing moved. A repeat now plays it
 * only when it was taken and changed what one sees. The first press of a key is not a repeat and
 * keeps its sound, played before the action as in Kodi.
 */
inline bool HeldActionPlaysSound(bool handled,
                                 const GuiFocusState& before,
                                 const GuiFocusState& after)
{
  return handled && !(before == after);
}

//! The first row and the highlighted slot. A panel can move the slot within a row.
struct ListPosition
{
  int row;
  int slot;
  bool operator==(const ListPosition&) const = default;
};

/*!
 * A held direction can select several items before the next draw. Match the
 * click to the row nearest the highlight, once per displayed change. The
 * target is a bound, not a count of clicks to play later. A reversal can
 * cancel a step that never appeared. The first press has already sounded.
 */
class HeldListSound
{
public:
  void Arm(uint64_t previous, uint64_t ticket, int action, ListPosition from, ListPosition to)
  {
    if (!m_ticket || m_ticket != previous || m_target != from)
      m_last = from;
    m_ticket = ticket;
    m_target = to;
    m_action = action;
    m_drawn = false;
  }

  bool Pending() const { return m_ticket != 0; }
  void Cancel() { m_ticket = 0; }

  void Draw(ListPosition target, float pixels, float size)
  {
    if (target != m_target || !(size > 0) || !std::isfinite(size))
    {
      Cancel();
      return;
    }
    // Resolve a half-row toward the next step in either direction, including
    // the negative offsets of a wrapping list.
    const double position = static_cast<double>(pixels) / static_cast<double>(size);
    const double row = m_last.row + std::round(position - m_last.row);
    if (!std::isfinite(row))
    {
      Cancel();
      return;
    }
    // The previous press may still be scrolling toward its target.
    const int low = std::min(m_last.row, target.row);
    const int high = std::max(m_last.row, target.row);
    const double bounded = std::clamp(row, static_cast<double>(low), static_cast<double>(high));
    m_visible = {static_cast<int>(bounded), target.slot};
    m_drawn = true;
  }

  int Presented(uint64_t ticket)
  {
    if (!m_ticket || ticket != m_ticket || !m_drawn)
    {
      Cancel();
      return 0;
    }
    m_drawn = false;
    if (m_visible == m_target)
      Cancel();
    if (m_visible == m_last)
      return 0;
    m_last = m_visible;
    return m_action;
  }

private:
  uint64_t m_ticket{0};
  int m_action{0};
  ListPosition m_last{};
  ListPosition m_target{};
  ListPosition m_visible{};
  bool m_drawn{false};
};

} // namespace INPUT
} // namespace KODI
