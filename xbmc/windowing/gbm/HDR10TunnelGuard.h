/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/ClockFirst.h"

#include <array>
#include <cstdint>

namespace KODI::WINDOWING::GBM::HDR10_TUNNEL
{

/*!
 * \brief Hades: whether HDR over the tunnel keeps up with its display, by what its frames cost
 *
 * The tunnel draws each picture with libplacebo into a 3840x2160 picture in 32-bit floats,
 * composites the
 * GUI over it and packs it, which costs what native Dolby Vision costs: on a small graphics
 * processor at
 * 3840x2160 and 50 or 60 Hz that may be more than the ordinary output, which is cheap. Where it
 * does not
 * keep up, the video must go back to the ordinary output, and not come back for that mode in this
 * session.
 *
 * Every frame gives the GPU time of its work (the timer queries of GL_EXT_disjoint_timer_query) and
 * the
 * period of the refresh. A frame is late when it takes more than BUDGET of the period (it must also
 * leave
 * room for the other work of the GPU and the flip). The first WARMUP frames are not counted (the
 * programs
 * are compiled, the first pictures are made); after them, a sliding window of the last WINDOW
 * frames
 * decides: with TRIP of them late, or with an average above the whole period, the tunnel does not
 * keep up.
 * A frame that could not be shown counts as late, with the period as its time. A verdict, once
 * given, stays
 * until Reset(). No GL here, so that a test runs it on the host with timings that it makes up.
 */
class CHdr10TunnelGuard
{
public:
  static constexpr unsigned WARMUP = 30;
  static constexpr unsigned WINDOW = 90; //!< 1.5 s at 60 Hz
  static constexpr unsigned TRIP = 36; //!< 40 % of the window
  static constexpr double BUDGET = 0.85; //!< of the refresh period

  struct Numbers
  {
    unsigned frames = 0; //!< counted since the warm-up
    unsigned late = 0; //!< of the window
    double avgMs = 0.0; //!< of the window
    double maxMs = 0.0;
    double periodMs = 0.0;
  };

  void Reset() { *this = CHdr10TunnelGuard(); }

  //! A frame of the tunnel that took gpuMs, in a refresh of periodMs. True from the frame that the
  //! window
  //! says cannot keep up on (a period that is not known, 0 or less, never says it).
  bool Frame(double gpuMs, double periodMs)
  {
    if (m_tripped)
      return true;
    if (!(periodMs > 0.0) || !(gpuMs >= 0.0))
      return false;
    if (m_seen < WARMUP)
    {
      ++m_seen;
      return false;
    }
    return Push(gpuMs, periodMs);
  }

  //! A frame of the tunnel that could not be shown
  bool Missed(double periodMs)
  {
    if (m_tripped)
      return true;
    if (!(periodMs > 0.0) || m_seen < WARMUP)
      return false;
    return Push(periodMs, periodMs);
  }

  bool Tripped() const { return m_tripped; }

  /*!
   * \brief Hades: it would give the tunnel up with this frame, and a higher clock of the GPU goes first where it may
   * help (GPUPOWER::CClockRaise): the window begins again. \return it does, HOLD_WINDOWS times in a row at most
   */
  bool Hold(bool mayHelp)
  {
    if (!m_tripped)
      return false;
    if (m_hold.Answered(mayHelp ? CLOCK_FIRST::Answer::YES : CLOCK_FIRST::Answer::NO) !=
        CLOCK_FIRST::CHold::Then::ANOTHER)
      return false;
    m_tripped = false;
    m_next = m_count = m_late = 0;
    m_sum = m_max = 0.0;
    return true;
  }
  //! ... a whole window ended with this frame, and it kept up
  bool Ended()
  {
    if (m_tripped || m_count < WINDOW || m_next % WINDOW != 0)
      return false;
    m_hold.Reset();
    return true;
  }
  //! A whole window of frames was counted, and they keep up
  bool KeepsUp() const { return m_count == WINDOW && !m_tripped; }
  const Numbers& Last() const { return m_numbers; }

private:
  bool Push(double ms, double period)
  {
    const unsigned slot = m_next % WINDOW;
    if (m_count == WINDOW)
    {
      m_late -= m_lateFlag[slot] ? 1 : 0;
      m_sum -= m_ms[slot];
    }
    else
      ++m_count;
    m_ms[slot] = ms;
    m_lateFlag[slot] = ms > BUDGET * period;
    m_late += m_lateFlag[slot] ? 1 : 0;
    m_sum += ms;
    ++m_next;
    m_max = ms > m_max ? ms : m_max;
    m_numbers.frames = m_next;
    m_numbers.late = m_late;
    m_numbers.avgMs = m_sum / m_count;
    m_numbers.maxMs = m_max;
    m_numbers.periodMs = period;
    if (m_count == WINDOW && (m_late >= TRIP || m_numbers.avgMs > period))
      m_tripped = true;
    return m_tripped;
  }

  unsigned m_seen = 0;
  unsigned m_next = 0;
  unsigned m_count = 0;
  unsigned m_late = 0;
  double m_sum = 0.0;
  double m_max = 0.0;
  bool m_tripped = false;
  std::array<double, WINDOW> m_ms{};
  std::array<bool, WINDOW> m_lateFlag{};
  Numbers m_numbers;
  CLOCK_FIRST::CHold m_hold;
};

/*!
 * \brief Hades (3.0): which pictures of the tunnel are packed as they are drawn
 *
 * dvbridge_render_plain_packed() makes the same bytes without the picture of floats between the two, 127 MB
 * written and read again for each. That picture is what the GUI and the subtitles are drawn over, and what a
 * refresh that shows the same picture again takes instead of drawing it. So a picture is packed as it is drawn
 * where:
 * - nothing is over it;
 * - each picture is on the screen for one refresh, as the one before it was: a picture that stays for more of them
 *   (24 a second at 60 Hz, a pause) costs the GPU less drawn once and taken again;
 * - the guard has counted a window of frames drawn the other way, which keep up: a graphics processor that is fast
 *   enough only while nothing is over the video would lose the tunnel, with a change of the output, the first time
 *   that the OSD or a subtitle came.
 */
class CHdr10TunnelAtOnce
{
public:
  //! A picture about to be drawn (serial: which one, 0 not known): whether it is packed as it is drawn
  bool Takes(unsigned int serial, bool alone, bool keepsUp)
  {
    if (serial && serial == m_serial)
    {
      m_once = false;
      return false;
    }
    const bool one = m_serial && m_once;
    m_serial = serial;
    m_once = true;
    return serial && one && alone && keepsUp;
  }

private:
  unsigned int m_serial = 0;
  bool m_once = false; //!< the picture of m_serial was drawn for one refresh
};

} // namespace KODI::WINDOWING::GBM::HDR10_TUNNEL
