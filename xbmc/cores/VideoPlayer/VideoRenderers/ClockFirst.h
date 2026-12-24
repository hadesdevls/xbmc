/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
/*!
 * \brief What a picture has goes down where the graphics do not keep up. A GPU that is merely at a low clock could draw
 * it whole: the clock goes first, and what goes down waits for it (GPUPOWER::CGPUPowerProfile::Waits(), amdgpu alone)
 */
namespace CLOCK_FIRST
{

enum class Answer
{
  NO, //!< nothing is waited for: down now. On every GPU but one of amdgpu whose clock is low
  ASKED, //!< the clock is being read: asked again with the next picture
  YES, //!< a higher clock may do, and is being tried: another window is measured
};

//! The windows in a row that something is kept at most, whatever is answered (CClockRaise tries for 12 s, twice)
constexpr unsigned int HOLD_WINDOWS = 16;
//! The pictures that an answer is waited for
constexpr unsigned int ASKED_PICTURES = 48;

/*!
 * \brief The two limits of the wait, for one thing that can go down
 */
class CHold
{
public:
  enum class Then
  {
    DOWN, //!< it goes down
    AGAIN, //!< asked again with the next picture, with the same window
    ANOTHER, //!< it stays: another window is measured
  };

  //! It would go down now, and that was answered
  Then Answered(Answer answer)
  {
    if (answer == Answer::ASKED && m_asked < ASKED_PICTURES)
    {
      ++m_asked;
      return Then::AGAIN;
    }
    m_asked = 0;
    if (answer == Answer::YES && m_held < HOLD_WINDOWS)
    {
      ++m_held;
      return Then::ANOTHER;
    }
    m_held = 0;
    return Then::DOWN;
  }
  //! A window that kept up, or another thing to measure
  void Reset() { *this = CHold(); }
  //! Whether the answer to the last window is still waited for
  bool Asking() const { return m_asked > 0; }

private:
  unsigned int m_asked = 0;
  unsigned int m_held = 0;
};

} // namespace CLOCK_FIRST
} // namespace KODI
