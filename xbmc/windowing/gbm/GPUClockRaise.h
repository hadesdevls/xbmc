/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace GPUPOWER
{

/*!
 * \brief How a second or two of a video went, from who measured it
 */
struct PaceReport
{
  enum class From
  {
    BRIDGE, //!< a window of the fidelity step-down (CDVStepDown): GPU times and missed refreshes
    RENDERER, //!< a second of the render queue (CPaceWindow): pictures skipped while others wait
    // ... and a window of what else goes down where the graphics do not keep up (CGPUPowerProfile::Waits()). What one
    // of them measures is never compared with what another did
    EXTRAS, //!< bands, sharpness and the colour set by hand (PICTURE_EXTRAS::CMeter)
    CHROMA, //!< the filter of the chroma (CHROMA::CStepDown)
    UPSCALER,
    GUI, //!< native Dolby Vision under menus (CDVGuiStep)
    GUI_LEVEL, //!< ... and its conversion there (CDVGuiLevel)
    TUNNEL, //!< HDR over the transport of Dolby Vision (CHdr10TunnelGuard)
  };
  From from{From::RENDERER};
  bool behind{false}; //!< the pictures did not keep up
  bool lowers{false}; //!< all but RENDERER: something of the picture would go down for it now
  bool lowered{false}; //!< BRIDGE: the pictures are drawn with the fidelity lowered already
  double late{0.0}; //!< the part of the pictures that were late or skipped
  double gpuMs{0.0}; //!< the GPU time of a picture; 0: not known
};

/*!
 * \brief A second of the render queue: how many of its pictures were skipped, and whether that was
 * for the drawing
 *
 * A picture is skipped when one after it is due already. That is the drawing being slow (the GPU,
 * or the upload) only while pictures wait to be drawn: with a slow decoder the queue is empty, and
 * a higher clock of the GPU would take power from the processor that is short of it.
 */
class CPaceWindow
{
public:
  static constexpr double WINDOW_S = 1.0;
  static constexpr double SETTLE_S = 2.0; //!< left out at the start of a video and after a seek
  static constexpr double GAP_S = 1.0; //!< nothing chosen for this long: paused, the window begins again
  static constexpr double BEHIND_PART = 0.1; //!< of the pictures skipped, and ...
  static constexpr double WAITING = 1.0; //!< ... this many waiting on average after each choice

  //! A new video, a seek, or another speed than that of the video
  void Restart()
  {
    m_settled = -1.0;
    m_start = -1.0;
  }

  /*!
   * \brief A picture was chosen to be drawn
   * \param now the time in seconds, by a clock that does not go back
   * \param skipped how many were skipped for it
   * \param waiting how many wait after it
   * \return what a second gave, when it ends with this picture
   */
  std::optional<PaceReport> Chosen(double now, int skipped, int waiting)
  {
    if (m_settled < 0.0 || now - m_last > GAP_S || now < m_last)
    {
      m_settled = now + SETTLE_S;
      m_start = -1.0;
    }
    m_last = now;
    if (now < m_settled)
      return std::nullopt;
    if (m_start < 0.0)
    {
      m_start = now;
      m_shown = m_skipped = m_waiting = 0;
      return std::nullopt;
    }
    ++m_shown;
    m_skipped += std::max(skipped, 0);
    m_waiting += std::max(waiting, 0);
    if (now - m_start < WINDOW_S)
      return std::nullopt;
    PaceReport report;
    report.from = PaceReport::From::RENDERER;
    report.late = static_cast<double>(m_skipped) / (m_shown + m_skipped);
    report.behind = report.late >= BEHIND_PART && m_waiting >= WAITING * m_shown;
    m_start = now;
    m_shown = m_skipped = m_waiting = 0;
    return report;
  }

private:
  double m_settled{-1.0};
  double m_last{0.0};
  double m_start{-1.0};
  int m_shown{0};
  int m_skipped{0};
  int m_waiting{0};
};

/*!
 * \brief Whether the clock of the GPU is raised for a video that does not keep up, and kept so
 *
 * The power management of a GPU raises its clock on sustained work. The work of a video is a burst
 * for each picture, and a GPU can stay near its lowest clock while its pictures are late: a Radeon
 * 780M at 800 of its 2700 MHz, with 22 ms of drawing for pictures of 20.9 ms. The same pictures at
 * a higher clock are better than fewer pictures, or than less faithful ones.
 *
 * So, once for each video: when it is measured that the pictures do not keep up (or that the
 * fidelity was lowered for that before) and that the clock is low, the clock is raised, given
 * SETTLE_MS, and what comes then is compared with what came before. It stays raised, until the video
 * ends, only where that is better: the pictures keep up, half of those that were late are not, or a
 * picture takes clearly less time. Where it is not, or more pictures are late than before (graphics
 * and processor share the power of an APU, and the decoder may be short of what the GPU took), it is
 * undone, and that video is left at that. A clock that is not low is not what holds the pictures
 * back: nothing is done, and nobody waits for it.
 *
 * While the clock can still be raised, or is being tried, MayHelp() says so: the fidelity is not
 * lowered meanwhile. It is never so for long: a try ends at TRY_MS whatever comes.
 *
 * This class only decides. Who has it reads the clock and sets and undoes it (CGPUPowerProfile).
 */
class CClockRaise
{
public:
  enum class Action
  {
    NOTHING,
    RAISE,
    KEEP, //!< it helped: raised until the video ends
    UNDO, //!< it did not
  };

  static constexpr double LOW_PART = 0.85; //!< a clock under this part of the highest is low
  static constexpr double SETTLE_MS = 1500.0;
  static constexpr int JUDGED = 2; //!< the reports that are compared with the one of before
  static constexpr double TRY_MS = 12000.0;
  static constexpr int TRIES = 2; //!< of a video, where the first ended without reports to judge by
  static constexpr int IN_A_ROW = 2; //!< RENDERER: seconds behind before the clock is raised
  static constexpr double FEWER = 0.5; //!< better: this part of the pictures that were late, or less
  static constexpr double FASTER = 0.8; //!< better: this part of the GPU time, or less
  static constexpr double MORE_LATE = 0.05; //!< worse: this much more of the pictures late

  //! A new video
  void Restart() { *this = CClockRaise(); }

  //! Whether a clock is known to be low
  static bool Low(std::optional<unsigned int> mhz, std::optional<unsigned int> highest)
  {
    return mhz && highest && *highest > 0 && *mhz < LOW_PART * *highest;
  }

  /*!
   * \brief The clock as last read, between two reports
   * \param mhz the average of the last readings; none: not known
   * \param highest that the GPU can have; none: not known
   */
  void Clock(std::optional<unsigned int> mhz, std::optional<unsigned int> highest)
  {
    m_low = Low(mhz, highest);
  }

  //! Whether the clock, raised, may make the pictures keep up: not known yet, or being found out
  bool MayHelp() const { return m_state == State::TRYING || (m_state == State::WATCHING && m_low); }
  //! Whether it helped in this video: raised again after a pause, without trying again
  bool Kept() const { return m_state == State::KEPT; }
  bool Trying() const { return m_state == State::TRYING; }

  //! What was measured of the video, at a time in milliseconds
  Action Report(const PaceReport& report, double now)
  {
    if (m_state == State::WATCHING)
    {
      const bool renderer = report.from == PaceReport::From::RENDERER;
      if (renderer)
        m_behind = report.behind ? m_behind + 1 : 0;
      const bool wanted = renderer ? m_behind >= IN_A_ROW : report.lowers || report.lowered;
      if (!wanted || !m_low)
        return Action::NOTHING;
      m_state = State::TRYING;
      m_before = report;
      m_since = now;
      m_count = -1;
      m_after = PaceReport();
      ++m_tries;
      return Action::RAISE;
    }
    if (m_state != State::TRYING || report.from != m_before.from || now - m_since < SETTLE_MS)
      return Action::NOTHING;
    // (the first report after that has pictures of before in it)
    if (++m_count == 0)
      return Action::NOTHING;
    m_after.behind = m_after.behind || report.behind;
    m_after.late += report.late / JUDGED;
    m_after.gpuMs += report.gpuMs / JUDGED;
    if (m_count < JUDGED)
      return Action::NOTHING;
    const bool worse = m_after.late > m_before.late + MORE_LATE;
    const bool better = (m_before.behind && !m_after.behind) ||
                        (m_before.behind && m_after.late <= FEWER * m_before.late) ||
                        (m_before.gpuMs > 0.0 && m_after.gpuMs > 0.0 &&
                         m_after.gpuMs <= FASTER * m_before.gpuMs);
    m_state = better && !worse ? State::KEPT : State::GIVEN_UP;
    return m_state == State::KEPT ? Action::KEEP : Action::UNDO;
  }

  //! Time goes by without a report: a try that nothing came to judge ends
  Action Tick(double now)
  {
    if (m_state != State::TRYING || now - m_since < TRY_MS)
      return Action::NOTHING;
    m_state = m_tries < TRIES ? State::WATCHING : State::GIVEN_UP;
    m_behind = 0;
    return Action::UNDO;
  }

  //! The clock could not be raised (the driver, or someone else's choice)
  void Refused() { m_state = State::GIVEN_UP; }

  //! The pictures stopped (paused) while it was tried: it is found out when they go on
  void Stopped()
  {
    if (m_state == State::TRYING)
    {
      m_state = State::WATCHING;
      --m_tries;
    }
    m_behind = 0;
    m_low = false;
  }

  //! What was measured before the clock was raised, and after (for the log)
  const PaceReport& Before() const { return m_before; }
  const PaceReport& After() const { return m_after; }

private:
  enum class State
  {
    WATCHING,
    TRYING,
    KEPT,
    GIVEN_UP,
  };
  State m_state{State::WATCHING};
  bool m_low{false};
  int m_behind{0}; //!< RENDERER: seconds behind in a row
  int m_tries{0};
  int m_count{0}; //!< the reports of the try judged so far
  double m_since{0.0};
  PaceReport m_before;
  PaceReport m_after;
};

} // namespace GPUPOWER
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
