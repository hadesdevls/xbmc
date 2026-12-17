/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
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
 *
 * Hades: a GPU that cannot keep up at all misses its refresh with a large part of its frames: a
 * GT 1030 with a profile 7 film and its enhancement layer, 44 to 51 % of them, at about 10
 * frames a second, which the two runs of MISS_WINDOW took 48 s to see (its test ended at 46).
 * Where QUICK_LATE or more of QUICK_WINDOW frames missed their refresh in QUICK_RUNS such runs
 * in a row, frames ahead are called for at once (QuickRuns()). An RTX 4080 SUPER missed 11 of
 * 61 200 at most. The first START_ASIDE_MS of a native output, and of a refresh rate, are set
 * aside for the short runs (not for those of MISS_WINDOW): its first frames draw what the warm-up
 * left, and the GPU's clocks are still those of the menus. A GPU that cannot keep up at all still
 * misses its refresh after them.
 *
 * Hades: a GPU at the edge of its time misses its refresh now and then, but all along: the same
 * Quadro RTX 4000 in a laptop held to 35 W (P5, its power cap active), with a profile 8 film of 1 h 48
 * min at 23.976 Hz in 1.0, had 194 frames shown two periods long in 155 319 (1.25 in 1000; 166 of them
 * in the 602 of its 648 windows of 10 s without GUI elements), 0 to 3 in a run of 240, so that the rule
 * of MISS_LATE never called for frames ahead (issue #4). Each came with a frame that took more GPU time
 * than a refresh period: of its 152 windows without GUI elements with a frame shown late, 121 had a
 * frame of more than 41.7 ms of GPU time, and of the 450 without, 1. Frames ahead give a frame up to
 * two periods. So the runs
 * of MISS_WINDOW frames presented the way that waits are kept for SUSTAIN_RUNS of them (five minutes of
 * film), each marked where a frame of it missed its refresh and a frame of it (without GUI elements,
 * TimedWithoutGui()) took more than a refresh period of GPU time; SUSTAIN_HITS marked runs call for
 * frames ahead (SustainedRuns()). An RTX 4080 SUPER, in every log of it at hand (1.0: 1 142 windows
 * without GUI elements), had one window with both; its misses come without such frames.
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
   *        again (a GT 1030: 46 to 49 ms of 41.7 in 1.0 RC5; 29 to 33 ms in 1.0 RC8, half of its
   *        frames still late) still gets them. ALWAYS still asks for them.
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
      ForgetQuick();
      ForgetSustained();
      m_quickAsideMs = START_ASIDE_MS;
    }
    // (the frames of the time set aside after a seek, or after GUI elements went, count for
    // nothing)
    if (m_missAsideMs > 0.0)
    {
      m_missAsideMs -= periodMs;
      return Change::NONE;
    }
    // Hades: the short runs, for a GPU that cannot keep up at all (not the first frames of an
    // output or of a refresh rate)
    const bool quick = m_quickAsideMs <= 0.0;
    if (!quick)
      m_quickAsideMs -= periodMs;
    m_quickLate += quick && late ? 1 : 0;
    if (quick && ++m_quickFrames >= QUICK_WINDOW)
    {
      const unsigned int lateInRun = m_quickLate;
      m_quickFrames = 0;
      m_quickLate = 0;
      m_quickRuns = lateInRun >= QUICK_LATE ? m_quickRuns + 1 : 0;
      if (lateInRun >= QUICK_LATE)
      {
        m_quickLateBefore = m_quickLateLast;
        m_quickLateLast = lateInRun;
      }
      if (m_quickRuns >= QUICK_RUNS && !Needed(periodMs))
      {
        m_quickRuns = 0;
        m_missNeeded = true;
        m_missNeededPeriod = periodMs;
        m_quickCalled = true;
        m_sustainCalled = false;
        return Change::NEEDED;
      }
    }
    m_missLate += late ? 1 : 0;
    if (++m_missFrames < MISS_WINDOW)
      return Change::NONE;
    const unsigned int lateInRun = m_missLate;
    const unsigned int overrunsInRun = m_sustainOverruns;
    m_missFrames = 0;
    m_missLate = 0;
    m_sustainOverruns = 0;
    // Hades: the run in the last SUSTAIN_RUNS: whether a frame of it missed its refresh and a frame of
    // it took more GPU time than a refresh period (SustainedRuns())
    const bool hit = lateInRun >= 1 && overrunsInRun >= 1;
    m_sustainHits = ((m_sustainHits << 1) | (hit ? 1u : 0u)) & SUSTAIN_MASK;
    m_sustainLate[m_sustainAt] = lateInRun > 255 ? 255 : static_cast<unsigned char>(lateInRun);
    m_sustainAt = (m_sustainAt + 1) % SUSTAIN_RUNS;
    if (m_sustainSeen < SUSTAIN_RUNS)
      ++m_sustainSeen;
    // the last three runs, the newest in the lowest bit
    m_missRuns = ((m_missRuns << 1) | (lateInRun >= MISS_LATE ? 1u : 0u)) & 0x7u;
    if (lateInRun >= MISS_LATE)
    {
      m_missLateBefore = m_missLateLast;
      m_missLateLast = lateInRun;
    }
    if (Needed(periodMs))
      return Change::NONE;
    const unsigned int runs =
        (m_missRuns & 1u) + ((m_missRuns >> 1) & 1u) + ((m_missRuns >> 2) & 1u);
    if (lateInRun >= MISS_LATE && runs >= MISS_RUNS)
    {
      m_missRuns = 0;
      m_missNeeded = true;
      m_missNeededPeriod = periodMs;
      m_quickCalled = false;
      m_sustainCalled = false;
      return Change::NEEDED;
    }
    // Hades: ... or misses that a GPU at the edge of its time makes now and then, but all along
    // (SustainedRuns())
    if (SustainedHits() >= SUSTAIN_HITS)
    {
      m_sustainCalledHits = SustainedHits();
      m_sustainCalledLate = SustainedLate();
      m_sustainHits = 0;
      m_missNeeded = true;
      m_missNeededPeriod = periodMs;
      m_quickCalled = false;
      m_sustainCalled = true;
      return Change::NEEDED;
    }
    return Change::NONE;
  }

  /*!
   * \brief Hades: the GPU time of a frame of the video playing without GUI elements (as the frames
   *        that PresentedWaiting() is told of), for SustainedRuns(): whether it took more than a
   *        refresh period. Where frames are presented the way that waits, such a frame cannot come
   *        with its refresh.
   */
  void TimedWithoutGui(double ms, double periodMs)
  {
    if (!(ms > 0.0) || !(periodMs > 0.0) || !SamePeriod(periodMs, m_missPeriod) ||
        m_missAsideMs > 0.0)
      return;
    if (ms > SUSTAIN_OVER * periodMs && m_sustainOverruns < 65535)
      ++m_sustainOverruns;
  }

  //! Hades: SustainedRuns() called for it, the last time it was called for, with how many runs of
  //! the last SUSTAIN_RUNS, and how many frames of them missed their refresh, for the log
  bool SustainedRuns() const { return m_sustainCalled; }
  unsigned int SustainedCalledHits() const { return m_sustainCalledHits; }
  unsigned int SustainedCalledLate() const { return m_sustainCalledLate; }

  //! Hades: the frames that missed their refresh in the two runs that called for it last (newest
  //! second), for the log
  unsigned int MissedBefore() const { return m_missLateBefore; }
  unsigned int MissedLast() const { return m_missLateLast; }
  //! Hades: the short runs of QUICK_WINDOW frames called for it, the last time it was called
  //! for, and the frames that missed their refresh in the last two of them (newest second), for
  //! the log
  bool QuickRuns() const { return m_quickCalled; }
  unsigned int QuickMissedBefore() const { return m_quickLateBefore; }
  unsigned int QuickMissedLast() const { return m_quickLateLast; }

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
    ForgetQuick();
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
    ForgetQuick();
    ForgetSustained();
    m_quickAsideMs = START_ASIDE_MS;
    return gone;
  }

  //! Given up, in this native output or until Kodi starts again
  bool Off() const { return m_off || m_gone; }

private:
  static bool SamePeriod(double a, double b) { return std::fabs(a - b) <= 0.02 * b; }

  void ForgetQuick()
  {
    m_quickFrames = 0;
    m_quickLate = 0;
    m_quickRuns = 0;
  }

  //! Hades: the runs of SustainedRuns() (with the runs of MISS_WINDOW: a new refresh rate, the end of an
  //! output; a seek keeps them, as it keeps those)
  void ForgetSustained()
  {
    m_sustainOverruns = 0;
    m_sustainHits = 0;
    m_sustainLate.fill(0);
    m_sustainAt = 0;
    m_sustainSeen = 0;
  }
  //! Hades: of the last SUSTAIN_RUNS runs, those in which a frame missed its refresh and a frame took
  //! more GPU time than a refresh period, and the frames of the last runs that missed their refresh
  unsigned int SustainedHits() const
  {
    unsigned int n = 0;
    for (unsigned int bits = m_sustainHits; bits; bits >>= 1)
      n += bits & 1u;
    return n;
  }
  unsigned int SustainedLate() const
  {
    unsigned int n = 0;
    for (unsigned int i = 0; i < m_sustainSeen; ++i)
      n += m_sustainLate[i];
    return n;
  }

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
  //! Hades: frames presented the way that waits in a short run (a second of film), ...
  static constexpr unsigned int QUICK_WINDOW = 24;
  //! ... the ones of it that missed their refresh from which it counts (a quarter) ...
  static constexpr unsigned int QUICK_LATE = 6;
  //! ... and such runs in a row that call for frames ahead
  static constexpr unsigned int QUICK_RUNS = 2;
  //! ... after the first time of a native output or of a refresh rate, which they set aside (as
  //! much as a seek sets aside)
  static constexpr double START_ASIDE_MS = SEEK_ASIDE_MS;
  //! Hades: SustainedRuns(): the runs of MISS_WINDOW looked at (30: 7200 frames, five minutes of
  //! film), ...
  static constexpr unsigned int SUSTAIN_RUNS = 30;
  static constexpr unsigned int SUSTAIN_MASK = (1u << SUSTAIN_RUNS) - 1u;
  //! ... those of them in which a frame missed its refresh and a frame took more than SUSTAIN_OVER of
  //! a refresh period of GPU time, from which frames ahead are called for (replayed, issue #4's film calls
  //! for it after 42 runs at the median, seven minutes; an RTX 4080 Laptop GPU with three such runs in
  //! two and a half minutes, and a few more where its GUI was over the video, does not at 7, as no RTX
  //! 4080 SUPER or RTX 5090 log does)
  static constexpr unsigned int SUSTAIN_HITS = 7;
  static constexpr double SUSTAIN_OVER = 1.0;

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
  // Hades: the short runs (QuickRuns())
  unsigned int m_quickFrames = 0;
  unsigned int m_quickLate = 0;
  unsigned int m_quickRuns = 0; //!< in a row that counted
  unsigned int m_quickLateBefore = 0;
  unsigned int m_quickLateLast = 0;
  bool m_quickCalled = false;
  double m_quickAsideMs = START_ASIDE_MS; //!< of the start of an output or of a refresh rate
  // Hades: SustainedRuns()
  unsigned int m_sustainOverruns = 0; //!< frames of the run being counted over a period of GPU time
  unsigned int m_sustainHits = 0; //!< the last SUSTAIN_RUNS runs, the newest in the lowest bit
  std::array<unsigned char, SUSTAIN_RUNS>
      m_sustainLate{}; //!< ... the frames of each that were late
  unsigned int m_sustainAt = 0, m_sustainSeen = 0;
  bool m_sustainCalled = false;
  unsigned int m_sustainCalledHits = 0, m_sustainCalledLate = 0;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
