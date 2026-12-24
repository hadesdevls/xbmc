/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the chroma of a 4:2:0 picture that Kodi's GLES renderer draws itself (its YUV shaders,
// gles_yuv2rgb_chroma.frag), and the step-down of its filter where the GPU does not keep up.
//
// Kodi's YUV shaders read the chroma planes with the texture's bilinear filter at the place of each
// output pixel, and take every video's chroma samples as centred between the luma samples. Most video
// has them elsewhere: MPEG-2, H.264 and HEVC on the left (co-sited with the first luma sample of each
// pair), UHD Blu-ray top-left. Measured against 4:4:4 references made from the luma of 4K and 1080p
// masters (measured on 2026-11-20), with Kodi's own shaders on a software GPU: the samples taken
// where the video places them (SITED, as cheap as before) bring Delta E ITP down by 6 % (animation)
// to 21 % (film, PQ) on average; with Lanczos 3 over 6 x 6 samples, by 13 % to 26 %, and its 99th
// percentile by 18 % to 26 %; Spline16 over 4 x 4, 12 % to 25 %, with less than half the samples of
// Lanczos 3. The bridge draws its pictures with Lanczos 3 at the video's siting (libplacebo).
//
// No GL here: the policy is a plain class, so that the host tests build it alone
// (tools/regress/kodi-host, chroma).

#include "ClockFirst.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <utility>

namespace KODI
{
namespace CHROMA
{

//! How the YUV shaders take the chroma of a 4:2:0 picture, from the most faithful down. KODI is
//! Kodi's own way, which pictures of other formats keep; the renderer uses it only where
//! advancedsettings.xml asks for it (<video><chromastep>3</chromastep>).
enum class Filter
{
  LANCZOS3 = 0, //!< Lanczos 3 over 6 x 6 samples, where the video places them
  SPLINE16 = 1, //!< Spline16 over 4 x 4 samples, where the video places them
  SITED = 2, //!< the texture's bilinear filter, where the video places them
  KODI = 3, //!< the texture's bilinear filter, every video taken as centred
};

constexpr int FILTERS = 4;

//! Hades: a filter, and with LANCZOS3 whether the overshoot that it leaves beside an edge is taken out
//! (gles_yuv2rgb_chroma.frag, KODI_CHROMA_EDGES): there alone, not in the crests of a fine pattern
struct Drawn
{
  constexpr Drawn(Filter f, bool e = false) : filter(f), edges(e && f == Filter::LANCZOS3) {}
  bool operator==(const Drawn&) const = default;

  Filter filter;
  bool edges;
};

inline const char* Name(Filter filter)
{
  switch (filter)
  {
    case Filter::LANCZOS3:
      return "Lanczos 3";
    case Filter::SPLINE16:
      return "Spline16";
    case Filter::SITED:
      return "bilinear";
    case Filter::KODI:
      return "bilinear, taken as centred (Kodi's own)";
  }
  return "?";
}

inline const char* Name(Drawn drawn)
{
  return drawn.edges ? "Lanczos 3 with clean edges" : Name(drawn.filter);
}

//! Where the chroma samples are from the centres of their texels, in texels of the chroma plane, as
//! the shaders take it (m_chromaShift): 0.25 on an axis where the samples are co-sited with the first
//! luma sample of their pair, 0 where they are centred, -0.25 at the bottom.
struct Shift
{
  float x = 0.25f;
  float y = 0.0f;
};

//! The shift of a chroma location as FFmpeg gives it (AVChromaLocation: 0 unspecified, 1 left,
//! 2 centre, 3 top-left, 4 top, 5 bottom-left, 6 bottom). An unspecified one is taken as left, the
//! siting of MPEG-2, H.264 and HEVC when the stream says nothing, as libplacebo takes it
//! (pl_chroma_location_offset()) for the pictures that the bridge draws.
inline Shift ShiftOf(int location)
{
  switch (location)
  {
    case 2:
      return {0.0f, 0.0f};
    case 3:
      return {0.25f, 0.25f};
    case 4:
      return {0.0f, 0.25f};
    case 5:
      return {0.25f, -0.25f};
    case 6:
      return {0.0f, -0.25f};
    default:
      return {0.25f, 0.0f};
  }
}

//! The name of a chroma location, for the log
inline const char* LocationName(int location)
{
  switch (location)
  {
    case 1:
      return "left";
    case 2:
      return "centre";
    case 3:
      return "top-left";
    case 4:
      return "top";
    case 5:
      return "bottom-left";
    case 6:
      return "bottom";
    default:
      return "not given, taken as left";
  }
}

/*!
 * \brief The step-down of the chroma filter of a video, by the GPU time of its pictures, or, where the GPU has no
 *        timer, by the refreshes that its pictures miss
 *
 * The renderer times each picture that it draws itself with a filter of more than one sample
 * (LANCZOS3, SPLINE16) and gives the time here with the refresh period. The first SKIP timed
 * pictures after the start of a video or a change of level are left out (the shaders are built,
 * the clocks of the GPU rise). The rest are counted in windows of WINDOW pictures of one refresh
 * period, as CDVStepDown counts the frames of native Dolby Vision that are presented the way that
 * waits: a picture over LOADED of the period leaves too little of it for the rest of the frame.
 * A window is behind when PART of its pictures, MIN_OVER at least, are over that mark; two
 * windows behind in a row, or one whose pictures take more than the whole period on average
 * (without its slowest picture: the GPU cannot keep up whatever comes), take the filter one level
 * down: LANCZOS3, SPLINE16, SITED. The first timed window after warm-up may end early if its
 * fastest times alone already exhaust a whole window's budget, even with the slowest omitted
 * and every remaining picture free. An early change does not move the start of the next measurement
 * up. A single spike cannot trigger it. Changing refresh rates drops the evidence of the previous
 * rate. SITED costs what Kodi's own sampling cost, and is the last
 * level. A level is not taken back up within a video (the frames would stutter at each trial),
 * and each video starts again from LANCZOS3 (what was found for the last one may not hold for this
 * one: its size, its rate and the refresh rate are its own). A forced level (advancedsettings.xml)
 * never changes.
 *
 * Hades: LANCZOS3 has a level above it, the same with its edges cleaned (Drawn::edges), where that is asked for
 * (WantEdges()): the first that a GPU which does not keep up loses.
 *
 * Hades: a GPU without a usable timer (no GL_EXT_disjoint_timer_query, or one whose timestamps have no bits:
 * GL_QUERY_COUNTER_BITS_EXT 0) cannot say how long its pictures take. Its pictures are then measured by the refreshes
 * that they miss (MISSED_REFRESHES), as Dolby Vision rebuilt is (CDVConvertStep: the flip of each commit that carries
 * one, by its out-fence, more than CFlipChain::LATE_PERIODS refresh periods after the one before; Presented()): a
 * window of WINDOW presentations is behind when PART of them, MIN_OVER at least, missed their refresh, and two windows
 * behind in a row take the filter one level down, as above. Without the GPU time the cause of a missed refresh is not
 * known (a decoder, the processor), so one window never decides alone. A GPU with a timer is measured by its GPU time
 * alone. Where neither can be read (no fence of the flips), nothing is
 * measured (NONE), and the log says so.
 *
 * Hades: a GPU of amdgpu can be late only because its clock is low. Who measures is told of each window
 * (AskBefore()), and where a higher clock may do, the level that would go down stays and another window is
 * measured, at most CLOCK_FIRST::HOLD_WINDOWS of them in a row. Nothing of that where nobody asks for it, nor on
 * another GPU: the level goes down with the picture that it goes down with otherwise.
 */
class CStepDown
{
public:
  static constexpr unsigned int SKIP = 48;
  static constexpr unsigned int WINDOW = 48;
  static constexpr double LOADED = 0.8; //!< CDVStepDown::LOADED_WAITING
  static constexpr double PART = 0.05; //!< CDVStepDown::LOST_PART
  static constexpr unsigned int MIN_OVER = 3;

  //! How the pictures of a video are measured
  enum class Measure
  {
    GPU_TIME, //!< the GPU time of each picture (GL_EXT_disjoint_timer_query)
    MISSED_REFRESHES, //!< the refreshes that the commits of its pictures miss (the GPU has no usable timer)
    NONE, //!< neither can be read: no step-down
  };

  //! What a window found, for the log
  struct Window
  {
    unsigned int frames = 0;
    unsigned int over = 0; //!< pictures over LOADED of the period
    unsigned int lost = 0; //!< MISSED_REFRESHES: presentations that missed their refresh
    double averageMs = 0; //!< without the slowest picture
    double maxMs = 0;
    double periodMs = 0;
    bool behind = false;
  };

  //! Told of each window that ends, and whether the level would go down with it: what is waited for before it does
  //! (kept from one video to the next)
  using Ask = std::function<CLOCK_FIRST::Answer(const Window& window, bool down)>;
  void AskBefore(Ask ask) { m_ask = std::move(ask); }

  //! A new video: from the most faithful level, or from the level that advancedsettings.xml forces
  //! (0 to 3; any other value: none), measured as measure says
  void Start(int forced = -1, Measure measure = Measure::GPU_TIME)
  {
    m_measure = measure;
    m_forced = forced >= 0 && forced < FILTERS;
    m_filter = m_forced ? static_cast<Filter>(forced) : Filter::LANCZOS3;
    m_edgesOut = false;
    m_windows = 0;
    m_last = {};
    m_hold.Reset();
    Restart();
  }

  Filter Current() const { return m_filter; }
  //! Whether the edges are to be cleaned where the filter is LANCZOS3 (kept from one video to the next)
  void WantEdges(bool wanted) { m_edgesWanted = wanted; }
  bool Edges() const { return m_edgesWanted && !m_edgesOut && m_filter == Filter::LANCZOS3; }
  Drawn Level() const { return {m_filter, Edges()}; }
  //! The level as a number, for what comes back after it may have changed (CFlipChain)
  int Tag() const { return static_cast<int>(m_filter) + (Edges() ? FILTERS : 0); }
  bool Forced() const { return m_forced; }
  Measure HowMeasured() const { return m_measure; }
  //! Whether the pictures are measured at this level, one way or the other: it can still go down
  bool Measuring() const
  {
    return !m_forced && (m_filter == Filter::LANCZOS3 || m_filter == Filter::SPLINE16) &&
           m_measure != Measure::NONE;
  }
  //! Whether the pictures are timed at this level (by their GPU time): it can still go down
  bool Timing() const { return Measuring() && m_measure == Measure::GPU_TIME; }
  //! Whether the refreshes of the pictures are counted at this level (no timer): it can still go down
  bool CountingRefreshes() const { return Measuring() && m_measure == Measure::MISSED_REFRESHES; }
  //! Windows measured since the start of the video
  unsigned int Windows() const { return m_windows; }
  const Window& Last() const { return m_last; }

  /*!
   * \brief A timed picture
   * \param ms its GPU time
   * \param periodMs the refresh period of the display
   * \return true when the level changed with it (Current() is the new one, Last() the window that
   *         decided it); false otherwise, also when a window ended (Windows() counts it)
   */
  bool Timed(double ms, double periodMs)
  {
    if (!Timing() || !(ms >= 0) || !(periodMs > 0) ||
        std::max(ms, periodMs) > std::numeric_limits<double>::max())
      return false;
    if (m_hold.Asking() && periodMs == m_last.periodMs)
      return Ended(true);
    if (m_skip > 0)
    {
      --m_skip;
      return false;
    }
    if (periodMs != m_periodMs)
    {
      m_behindBefore = false;
      m_frames = 0; // (another refresh rate: a window of its own)
    }
    if (m_frames == 0)
    {
      m_startMinMs = m_periodMs == 0.0 ? ms : 0.0;
      m_periodMs = periodMs;
      m_sumMs = m_maxMs = 0;
      m_over = 0;
    }
    ++m_frames;
    m_sumMs += ms;
    m_maxMs = std::max(m_maxMs, ms);
    m_over += ms > LOADED * periodMs ? 1 : 0;
    if (m_frames < WINDOW)
    {
      // During the first window only, wait for at least a quarter of the window and
      // charge every measured picture at the *fastest* time seen. If even this lower
      // bound exceeds the budget, finishing the window cannot save this level.
      if (m_over != m_frames || m_startMinMs <= periodMs)
        return false;
      m_startMinMs = std::min(m_startMinMs, ms);
      // Allow for rounding in the full sum and the subtraction of its largest
      // term. A tie must not be decided by rounding the shorter expression up.
      constexpr double margin = 1.0 + 2 * WINDOW * std::numeric_limits<double>::epsilon();
      if (m_frames < WINDOW / 4 ||
          (m_frames - 1) * m_startMinMs <= margin * (WINDOW - 1) * periodMs)
        return false;
    }

    Window w;
    w.frames = m_frames;
    w.over = m_over;
    w.averageMs = (m_sumMs - m_maxMs) / (m_frames - 1);
    w.maxMs = m_maxMs;
    w.periodMs = m_periodMs;
    const unsigned int part = static_cast<unsigned int>(PART * m_frames + 0.999);
    w.behind = m_over >= std::max(MIN_OVER, part);
    const bool cannot = w.averageMs > m_periodMs;
    m_last = w;
    m_frames = 0;
    ++m_windows;
    const bool down = cannot || (w.behind && m_behindBefore);
    m_behindBefore = w.behind;
    return Ended(down);
  }

  /*!
   * \brief Hades: a picture presented, where the GPU has no timer (MISSED_REFRESHES): whether its commit missed its
   *        refresh (CFlipChain)
   * \param periodMs the refresh period of the display
   * \return true when the level changed with it, as Timed()
   */
  bool Presented(bool late, double periodMs)
  {
    if (!CountingRefreshes() || !(periodMs > 0))
      return false;
    if (!std::isfinite(periodMs))
      return false;
    if (m_hold.Asking() && periodMs == m_last.periodMs)
      return Ended(true);
    if (m_skip > 0)
    {
      --m_skip;
      return false;
    }
    if (periodMs != m_periodMs)
    {
      m_behindBefore = false;
      m_frames = 0; // (another refresh rate: a window of its own)
    }
    if (m_frames == 0)
    {
      m_periodMs = periodMs;
      m_lost = 0;
    }
    ++m_frames;
    m_lost += late ? 1 : 0;
    if (m_frames < WINDOW)
      return false;

    Window w;
    w.frames = m_frames;
    w.lost = m_lost;
    w.periodMs = m_periodMs;
    const unsigned int part = static_cast<unsigned int>(PART * m_frames + 0.999);
    w.behind = m_lost >= std::max(MIN_OVER, part);
    m_last = w;
    m_frames = 0;
    ++m_windows;
    // (the cause of a missed refresh is not known without the GPU time: never one window alone)
    const bool down = w.behind && m_behindBefore;
    m_behindBefore = w.behind;
    return Ended(down);
  }

private:
  //! A window ended (m_last), and the level goes down with it or not, unless a higher clock goes first. \return it did
  bool Ended(bool down)
  {
    const CLOCK_FIRST::Answer answer = m_ask ? m_ask(m_last, down) : CLOCK_FIRST::Answer::NO;
    if (!down)
    {
      if (!m_last.behind)
        m_hold.Reset();
      return false;
    }
    if (m_hold.Answered(answer) != CLOCK_FIRST::CHold::Then::DOWN)
      return false;
    Down();
    Restart();
    // Finish the original window before counting the next level's warm-up.
    // A long burst at startup must not be charged to both levels.
    m_skip += WINDOW - m_last.frames;
    return true;
  }

  void Down()
  {
    if (Edges())
      m_edgesOut = true;
    else
      m_filter = m_filter == Filter::LANCZOS3 ? Filter::SPLINE16 : Filter::SITED;
  }

  void Restart()
  {
    m_skip = SKIP;
    m_periodMs = 0;
    m_frames = 0;
    m_behindBefore = false;
  }

  Filter m_filter = Filter::LANCZOS3;
  Measure m_measure = Measure::GPU_TIME;
  bool m_forced = false;
  bool m_edgesWanted = false;
  bool m_edgesOut = false;
  unsigned int m_lost = 0;
  unsigned int m_skip = SKIP;
  unsigned int m_frames = 0;
  unsigned int m_over = 0;
  double m_startMinMs = 0;
  double m_sumMs = 0;
  double m_maxMs = 0;
  double m_periodMs = 0;
  bool m_behindBefore = false;
  unsigned int m_windows = 0;
  Window m_last;
  Ask m_ask;
  CLOCK_FIRST::CHold m_hold;
};

/*!
 * \brief Hades: whether the pictures that Kodi's renderer drew came with their refresh, by the flips of the commits
 *        that carried them (the measure of CStepDown where the GPU has no timer)
 *
 * The window system reads when the commit of a frame flipped from its out-fence, in the pass after it
 * (CWinSystemGbmGLESContext::PresentRender()), as it does for Dolby Vision rebuilt (CDVConvertStep::Flipped()): a flip
 * more than LATE_PERIODS refresh periods after the flip of the commit before missed a refresh. A commit that carries a
 * picture is told with a tag (the level of its chroma, so that what comes back after a change of level is not taken
 * for the new one); the flips are read while a commit carries one, or the one before did, and the chain of flips ends
 * where the pictures end, so that the first picture after a pause is timed from a flip of its own run. Pure logic: a
 * host test runs it (tools/regress of LibreELEC, kodi-host: chroma_step_test.cpp).
 */
class CFlipChain
{
public:
  //! CDVConvertStep::LATE_PERIODS
  static constexpr double LATE_PERIODS = 1.5;

  //! A picture whose flip is known: its tag, and whether it missed its refresh (tag -1: nothing known of one)
  struct Outcome
  {
    int tag = -1;
    bool late = false;
  };

  //! Whether the flip of the commit before is wanted (carries: the commit of this pass has a picture)
  bool WantsFlips(bool carries) const { return m_committed >= 0 || carries; }

  //! The commit of this pass carries a picture of that tag (-1: none)
  void Committed(int tag) { m_committed = tag; }

  /*!
   * \brief The flip of the commit before came at flipNs (steady clock; 0: not known)
   * \param carries the commit of this pass has a picture (whose flip is then timed from this one)
   */
  Outcome Flipped(int64_t flipNs, double periodMs, bool carries)
  {
    const int tag = std::exchange(m_committed, -1);
    Outcome outcome;
    if (flipNs <= 0 || !(periodMs > 0))
    {
      m_lastFlipNs = 0;
      return outcome;
    }
    if (tag >= 0 && m_lastFlipNs > 0)
    {
      outcome.tag = tag;
      outcome.late = static_cast<double>(flipNs - m_lastFlipNs) > LATE_PERIODS * periodMs * 1e6;
    }
    m_lastFlipNs = carries ? flipNs : 0;
    return outcome;
  }

private:
  int m_committed = -1;
  int64_t m_lastFlipNs = 0;
};

} // namespace CHROMA
} // namespace KODI
