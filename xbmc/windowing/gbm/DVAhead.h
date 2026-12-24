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

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Whether the frames of native Dolby Vision output are presented a frame ahead
 *
 * A Dolby Vision frame used to be presented the way that waits: for the GPU to finish the
 * frame, and then for the commit that shows it, which returns with the flip. The frame after
 * it could only be drawn from then on, so the GPU had one refresh period for each frame, less
 * what the rest of the loop takes. Where a frame takes most of that (the reconstruction of a
 * 2160p picture with its enhancement layer on an integrated GPU: 30 to 37 ms of the 41.7 ms
 * of a film refresh) any frame that takes a little longer misses its refresh.
 *
 * Presented a frame ahead, a frame is handed to the kernel with the fence of its GPU work in
 * a commit that does not wait (the means that Kodi has for its ordinary frames), and the next
 * frame is drawn while that one waits for its refresh: a frame then has up to two periods.
 * The price is that a frame is chosen one period earlier, which the render manager is told
 * (CWinSystemGbmGLESContext::GetFrameLatencyAdjustment()), so that the GUI over the video is
 * one frame later. It is therefore done where the frames call for it, and not elsewhere,
 * unless it is asked for always.
 *
 * This class only decides. A frame that cannot be presented a frame ahead is presented the
 * way that waits, by the window system, and is told here: after a few of them that come
 * close together nothing is tried again in that native output, and after a few such
 * outputs, not until Kodi starts again.
 *
 * Hades: the frames of the seconds around a seek, and of the first second after GUI elements come
 * over the video or go, say little of the frames that follow (Seeked(), Changed()): an average of
 * them calls for frames ahead only where the frames cannot keep up at all, taking a refresh period
 * or more each, and never ends it. Without that, the second in which the GUI came called for frames
 * ahead and the next one no longer (the log of an RTX 4080 Laptop GPU: averages of 21 to 25 ms of
 * 41.7 in that second, with frames of up to 57 to 112 ms in it, against 13 to 16 ms in the seconds
 * after it with the GUI still there; six times in one session, each over in one or two seconds).
 *
 * Hades: what an average of the GPU time does not see is a frame that is light on average and late
 * again and again: the times of a Quadro RTX 4000 (issue #4, a profile 7 film with its enhancement
 * layer at 23.976 Hz) were 6 to 10 ms on average and up to 45 ms, and 229 of 16 571 frames
 * presented the way that waits without GUI elements missed their refresh (14 in 1000), none of them
 * a frame ahead. The frames presented the way that waits are therefore told here too, whether each
 * came in time (PresentedWaiting()): where they miss their refresh again and again, frames ahead
 * are called for as well. "Again and again" is MISS_LATE or more of MISS_WINDOW frames, in two of
 * the last three runs of MISS_WINDOW: in the logs of an RTX 4080 SUPER the most were 11 of 61 200
 * frames, and one run of 240 with 3, which a single run would have taken for it. What the misses
 * call for is kept like the rest: from one video to the next at that refresh rate, and an average
 * of light frames does not end it (they were light on average when they missed their refreshes). A
 * frame cannot tell whether it would have missed its refresh while frames are presented a frame
 * ahead, so nothing would bring it back if it ended, and every few seconds it would begin and end
 * again.
 */
class CDVAhead
{
public:
  enum class Mode
  {
    NEEDED, //!< where the frames take a large part of the refresh period
    ALWAYS, //!< wherever it can be done (advancedsettings.xml, video/dvaheadalways: to try it)
    NEVER,
  };

  enum class Change
  {
    NONE,
    NEEDED,
    NOT_NEEDED,
  };

  /*!
   * \brief The GPU time of a frame of a video that is playing
   * \return what the average of the last frames changed, to be logged
   */
  Change Measured(double ms, double periodMs)
  {
    if (!(ms > 0.0) || !(periodMs > 0.0))
      return Change::NONE;
    // Frames at another refresh rate are another matter: what was found says nothing of them.
    if (!SamePeriod(periodMs, m_windowPeriod))
    {
      m_windowPeriod = periodMs;
      m_count = 0;
      m_sum = 0.0;
    }
    // Hades: a frame of the time set aside makes its average one that decides for frames that
    // cannot keep up only
    if (m_asideMs > 0.0)
    {
      m_asideMs -= periodMs;
      m_windowAside = true;
    }
    m_sum += ms;
    if (++m_count < WINDOW)
      return Change::NONE;
    m_average = m_sum / m_count;
    m_count = 0;
    m_sum = 0.0;
    const bool aside = m_windowAside;
    m_windowAside = false;
    // Hades: (what the GPU time called for, and what refreshes missed called for: the one does not
    // end the other)
    const bool byTime = m_needed && SamePeriod(periodMs, m_neededPeriod);
    const bool byMisses = MissesCallForIt(periodMs);
    if (!m_missesOnly && !byTime && !byMisses && m_average >= (aside ? 1.0 : HEAVY) * periodMs)
    {
      m_needed = true;
      m_neededPeriod = periodMs;
      return Change::NEEDED;
    }
    if (byTime && !aside && m_average <= LIGHT * periodMs)
    {
      m_needed = false;
      return byMisses ? Change::NONE : Change::NOT_NEEDED;
    }
    return Change::NONE;
  }

  //! The average that Measured() last decided with
  double Average() const { return m_average; }

  /*!
   * \brief Hades: only measured misses call for frames ahead (PresentedWaiting()), never the GPU
   *        time of the frames (Measured()), where frames ahead have not been tried on the driver:
   *        on nvidia-drm, its commits that do not wait, its out-fences and the buffer kept on the
   *        screen have never run in Hades' tests. An RTX 4080 SUPER at 50 or 60 Hz takes 7 to 18 ms
   *        of the 16.7 of a refresh for a frame with its enhancement layer, which the half of the
   *        period takes for frames ahead, while Dolby Vision at 60 Hz works there the way that
   *        waits (1.0 RC2: 601 frames in 10 s). A GPU whose frames miss their refreshes again and
   *        again (a GT 1030: 46 to 49 ms of 41.7) still gets them. ALWAYS still asks for them.
   */
  void SetMissesOnly(bool missesOnly) { m_missesOnly = missesOnly; }
  bool MissesOnly() const { return m_missesOnly; }

  /*!
   * \brief Hades: a frame presented the way that waits, of the video playing, without GUI elements
   *        and with nothing but the picture in its commit, and whether it came later than one and a
   *        half refresh periods: it missed its refresh
   * \return NEEDED when such frames now call for frames ahead (told once), else NONE
   */
  Change PresentedWaiting(bool late, double periodMs)
  {
    if (!(periodMs > 0.0))
      return Change::NONE;
    // Frames at another refresh rate are another matter, as in Measured()
    if (!SamePeriod(periodMs, m_missPeriod))
    {
      m_missPeriod = periodMs;
      m_missFrames = 0;
      m_missLate = 0;
      m_missRuns = 0;
    }
    // (the frames of the time set aside after a seek, or after GUI elements went, count for
    // nothing)
    if (m_missAsideMs > 0.0)
    {
      m_missAsideMs -= periodMs;
      return Change::NONE;
    }
    m_missLate += late ? 1 : 0;
    if (++m_missFrames < MISS_WINDOW)
      return Change::NONE;
    const unsigned int lateInRun = m_missLate;
    m_missFrames = 0;
    m_missLate = 0;
    // the last three runs, the newest in the lowest bit
    m_missRuns = ((m_missRuns << 1) | (lateInRun >= MISS_LATE ? 1u : 0u)) & 0x7u;
    if (lateInRun >= MISS_LATE)
    {
      m_missLateBefore = m_missLateLast;
      m_missLateLast = lateInRun;
    }
    if (lateInRun < MISS_LATE || Needed(periodMs))
      return Change::NONE;
    const unsigned int runs =
        (m_missRuns & 1u) + ((m_missRuns >> 1) & 1u) + ((m_missRuns >> 2) & 1u);
    if (runs < MISS_RUNS)
      return Change::NONE;
    m_missRuns = 0;
    m_missNeeded = true;
    m_missNeededPeriod = periodMs;
    return Change::NEEDED;
  }

  //! Hades: the frames that missed their refresh in the two runs that called for it last (newest
  //! second), for the log
  unsigned int MissedBefore() const { return m_missLateBefore; }
  unsigned int MissedLast() const { return m_missLateLast; }

  //! Hades: the video jumped (a seek, a change of stream): its frames are slow and late for that
  //! (the decoder starts again; the GPU's clocks go down while it waits, and the GUI comes with the
  //! seek). SEEK_ASIDE_MS of them are set aside, as the fidelity step-down sets them aside
  //! (CDVStepDown::Seeked()), and the average begins again.
  void Seeked()
  {
    m_count = 0;
    m_sum = 0.0;
    m_windowAside = false;
    m_asideMs = std::max(m_asideMs, SEEK_ASIDE_MS);
    // Hades: and the run of frames presented the way that waits begins again after that time
    m_missFrames = 0;
    m_missLate = 0;
    m_missAsideMs = std::max(m_missAsideMs, SEEK_ASIDE_MS);
  }

  //! Hades: GUI elements came over the video, or went: the first frames drawn the other way are
  //! slower than the ones after them (the GPU's clocks are still those of the lighter frames
  //! before, and the other way is used for the first time). The average begins again, and its
  //! first one is of the time set aside.
  void Changed()
  {
    m_count = 0;
    m_sum = 0.0;
    m_windowAside = true;
    // Hades: of the frames presented the way that waits, the first CHANGE_ASIDE_MS of them without
    // GUI elements after the change (the frames with them are not told at all). The run goes on: a
    // film with subtitles changes every few seconds, and its runs would never end.
    m_missAsideMs = std::max(m_missAsideMs, CHANGE_ASIDE_MS);
  }

  //! The frames at this refresh rate call for it, as far as they have been measured. Kept from
  //! one video to the next: the first frames of the next one then have it too.
  bool Needed(double periodMs) const
  {
    return (!m_missesOnly && m_needed && SamePeriod(periodMs, m_neededPeriod)) ||
           MissesCallForIt(periodMs);
  }

  //! Hades: ... because frames presented the way that waits missed their refreshes
  bool MissesCallForIt(double periodMs) const
  {
    return m_missNeeded && SamePeriod(periodMs, m_missNeededPeriod);
  }

  //! Whether the next frame is to be presented a frame ahead
  bool Wanted(Mode mode, double periodMs) const
  {
    if (mode == Mode::NEVER || m_off || m_gone || !(periodMs > 0.0))
      return false;
    return mode == Mode::ALWAYS || Needed(periodMs);
  }

  /*!
   * \brief A frame could not be presented a frame ahead
   * \param forGood for a reason that does not pass (the output has too few buffers)
   * \return this was the last time: it is not tried again in this native output, or with
   *         forGood until Kodi starts again
   */
  bool Failed(bool forGood = false)
  {
    if (m_gone)
      return false;
    if (forGood)
    {
      m_gone = true;
      return true;
    }
    m_since = 0;
    if (m_off || ++m_failures < FAILURES)
      return false;
    m_off = true;
    return true;
  }

  //! A frame was presented a frame ahead
  void Presented()
  {
    m_presented = true;
    // A minute of them: the failures before it are forgotten. What gives it up is three
    // that come close together, not three in a film.
    if (m_failures > 0 && ++m_since >= WORKED)
    {
      m_failures = 0;
      m_since = 0;
    }
  }

  /*!
   * \brief The native output ended: the next one tries again
   * \return ... unless too many in a row gave it up: not until Kodi starts again
   */
  bool Ended()
  {
    bool gone = false;
    if (m_off && !m_gone)
      gone = m_gone = ++m_outputsOff >= OUTPUTS;
    else if (m_presented)
      m_outputsOff = 0; // one that had it to its end
    m_off = false;
    m_failures = 0;
    m_since = 0;
    m_presented = false;
    m_count = 0;
    m_sum = 0.0;
    m_asideMs = 0.0;
    m_windowAside = false;
    // Hades: the runs of frames presented the way that waits, as the average (what they called
    // for is kept)
    m_missFrames = 0;
    m_missLate = 0;
    m_missRuns = 0;
    m_missAsideMs = 0.0;
    return gone;
  }

  //! Given up, in this native output or until Kodi starts again
  bool Off() const { return m_off || m_gone; }

private:
  static bool SamePeriod(double a, double b) { return std::fabs(a - b) <= 0.02 * b; }

  static constexpr unsigned int WINDOW = 24; //!< frames of an average (a second of film)
  //! part of the refresh period from which the frames call for it: with half the period left,
  //! a frame that takes half as long again is still in time without it
  static constexpr double HEAVY = 0.5;
  static constexpr double LIGHT = 0.35; //!< ... and under which they no longer do
  static constexpr unsigned int FAILURES = 3; //!< frames that give it up for a native output
  static constexpr unsigned int WORKED = 1440; //!< frames (a minute of film) that forget them
  static constexpr unsigned int OUTPUTS = 3; //!< such outputs in a row that give it up for good
  //! Hades: the time of the video set aside after a seek (as CDVStepDown::SETTLE_MS)
  static constexpr double SEEK_ASIDE_MS = 2000.0;

public:
  //! Hades: frames presented the way that waits in a run (ten seconds of film), ...
  static constexpr unsigned int MISS_WINDOW = 240;
  //! ... the ones of a run that missed their refresh from which the run counts (1.25 %) ...
  static constexpr unsigned int MISS_LATE = 3;
  //! ... and the runs of the last three that call for frames ahead
  static constexpr unsigned int MISS_RUNS = 2;
  //! ... where the first second after GUI elements came or went is set aside (the GPU's clocks)
  static constexpr double CHANGE_ASIDE_MS = 1000.0;

private:

  unsigned int m_count = 0;
  double m_sum = 0.0;
  double m_windowPeriod = 0.0;
  double m_average = 0.0;
  bool m_missesOnly = false; //!< Hades: SetMissesOnly()
  bool m_needed = false;
  double m_neededPeriod = 0.0;
  unsigned int m_failures = 0;
  unsigned int m_since = 0; //!< frames presented a frame ahead since the last failure
  bool m_presented = false;
  unsigned int m_outputsOff = 0;
  bool m_off = false;
  bool m_gone = false;
  double m_asideMs = 0.0; //!< Hades: of the video still set aside after a seek
  bool m_windowAside = false; //!< Hades: the average being taken has frames set aside
  // Hades: frames presented the way that waits (PresentedWaiting())
  double m_missPeriod = 0.0;
  unsigned int m_missFrames = 0; //!< of the run being counted
  unsigned int m_missLate = 0; //!< ... that missed their refresh
  unsigned int m_missRuns = 0; //!< the last three runs: 1 for one that counts
  double m_missAsideMs = 0.0;
  bool m_missNeeded = false;
  double m_missNeededPeriod = 0.0;
  unsigned int m_missLateBefore = 0;
  unsigned int m_missLateLast = 0;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
