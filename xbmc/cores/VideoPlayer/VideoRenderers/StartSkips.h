/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

/*!
 * \file
 * \brief Hades: the pictures that the renderer leaves out before the first picture of a video is
 *        shown, counted apart from those it skips while the video plays
 *
 * VideoPlayer starts its clock when the first picture of a video is ready (CVideoPlayerVideo: "in
 * step with the clock ... after its first picture was ready"), and the renderer shows that picture
 * at the first refresh after it is set up. After a change of display mode (native Dolby Vision
 * takes its transport, a new refresh rate) the output shows its first frame 20 to 300 ms after the
 * clock started: the pictures that came due meanwhile are late before any frame was shown, and
 * PrepareNextRender() leaves out all but the latest of them ("skip late frames"), as it does for a
 * picture that is late while the video plays. The player information counted them as skipped ("1"
 * right after the start of every video on an RTX 4080 SUPER with an LG C5: the first frame went out
 * 126 ms after the clock started, three pictures at 23.976 Hz), and kodi.log did not say them.
 *
 * What is done with them does not change: the clock is not held for the output (the sound and the
 * first frame of Dolby Vision follow it as before), and the picture shown is the one that is due.
 * They are only counted apart, and said once a video in kodi.log with how late the first picture
 * shown was. Pure: a host test runs it (start_skips_test.cpp).
 *
 * Hades 1.2.3: the same where the stream is set up again while the video plays (CRenderManager::
 * Configure() after a picture of it was shown: its output chosen again for the video, its pictures
 * of another format): the renderer shows no picture until it is set up, and the clock, which follows
 * the sound that plays on, does not wait for it (the owner's Hokum, its output switched while it
 * played: seven pictures "skipped"). Start(true): counted apart, and said as of the stream set up
 * again.
 */
namespace KODI::RENDERQUEUE
{

class CStartSkips
{
public:
  //! a video starts (CRenderManager::PreInit()), or its stream is set up again (again)
  void Start(bool again = false)
  {
    m_shown = false;
    m_skipped = 0;
    m_again = again;
  }

  /*!
   * \brief A picture is left out as late
   * \return true where no picture of the video has been shown yet: it is counted here, not as a
   *         picture skipped while the video plays
   */
  bool Skipped()
  {
    if (m_shown)
      return false;
    ++m_skipped;
    return true;
  }

  /*!
   * \brief A picture is chosen to be shown
   * \param lateUs how late it is by the clock, in microseconds (DVD_TIME_BASE)
   * \return for the first picture of the video where pictures were left out before it, the line of
   *         kodi.log; empty otherwise
   */
  std::string Shown(double lateUs)
  {
    if (m_shown)
      return "";
    m_shown = true;
    if (m_skipped == 0)
      return "";
    const long lateMs = std::lround(std::max(lateUs, 0.0) / 1000.0);
    if (m_again)
      return std::to_string(m_skipped) + (m_skipped == 1 ? " picture" : " pictures") +
             " of the stream set up again while the video played (its output chosen again, or "
             "pictures of another format) came due before the output showed its first frame (it "
             "showed the one then due, " + std::to_string(lateMs) +
             " ms after its time by the clock, which follows the sound that played on) and " +
             (m_skipped == 1 ? "was" : "were") +
             " left out; not counted as skipped in the player information";
    return std::to_string(m_skipped) + (m_skipped == 1 ? " picture" : " pictures") +
           " of the start came due before the output showed its first frame (it showed the one "
           "then due, " + std::to_string(lateMs) +
           " ms after its time by the clock, which runs from the first picture ready: a change of "
           "mode, the renderer set up for it) and " +
           (m_skipped == 1 ? "was" : "were") +
           " left out; not counted as skipped in the player information";
  }

  //! the pictures left out before the first one was shown, of this video
  int Count() const { return m_skipped; }
  bool FirstShown() const { return m_shown; }

private:
  bool m_shown = false;
  int m_skipped = 0;
  bool m_again = false;
};

/*!
 * \brief Hades: each choice of a picture that skipped pictures while the video plays (counted in
 *        the player information), told in kodi.log with what came before it
 *
 * A picture is skipped when the one after it is due as well (late by nearly a period or more, the
 * renderer's rule). That has two causes, which kodi.log tells apart: the output showed no new
 * picture for longer than a refresh and a half before this choice (a pass of the interface, a
 * change of mode, a seek, the render thread held up: the time since the picture before was chosen
 * says it), or the pictures were already late when they came (the decoder, the player). A third since
 * 3.0.1: the clock itself was moved ahead between the two choices, to follow its sound
 * (CDVDClock::ErrorAdjust()), and the pictures were in time. Up to 1.2.3 the
 * player information counted them without a word in kodi.log. MOST lines a video, then one that
 * says the rest are counted only.
 */
class CSkipsTold
{
public:
  using Clock = std::chrono::steady_clock;
  static constexpr int MOST = 10;

  //! a video starts (CRenderManager::PreInit())
  void Start()
  {
    m_told = 0;
    m_chosen = {};
    m_first = {};
    m_clock = 0.0;
  }

  /*!
   * \brief A picture was chosen to be shown
   * \param now when
   * \param skipped the pictures this choice counted as skipped (0: none)
   * \param lateUs how late the picture chosen is by the clock (DVD_TIME_BASE)
   * \param periodMs the refresh period
   * \param pictureMs the time between two pictures of the video, where it is longer
   * \param total the pictures counted as skipped in this video, these included
   * \param clockUs the player's clock at this choice (DVD_TIME_BASE)
   * \param speed how fast that clock runs (1: as the video is)
   * \return the line of kodi.log, empty where nothing is told
   */
  std::string Chosen(Clock::time_point now,
                     int skipped,
                     double lateUs,
                     double periodMs,
                     double pictureMs,
                     int total,
                     double clockUs,
                     double speed)
  {
    const Clock::time_point before = m_chosen;
    m_chosen = now;
    const double clockMs = (clockUs - std::exchange(m_clock, clockUs)) / 1000.0;
    if (m_first == Clock::time_point{})
      m_first = now;
    if (skipped <= 0 || m_told > MOST)
      return "";
    if (m_told++ == MOST)
      return "further pictures skipped in this video are counted only (" + std::to_string(MOST) +
             " choices told)";
    const double sinceMs =
        before == Clock::time_point{}
            ? -1.0
            : std::chrono::duration<double, std::milli>(now - before).count();
    const double sinceFirstS = std::chrono::duration<double>(now - m_first).count();
    const double lateMs = std::max(lateUs, 0.0) / 1000.0;
    const bool stalled = sinceMs >= 0 && periodMs > 0 && sinceMs > 1.5 * std::max(periodMs, pictureMs);
    // (half a period: the clock is moved by whole pictures, and runs a little unevenly otherwise)
    const double movedMs = clockMs - sinceMs * speed;
    char moved[160];
    std::snprintf(moved, sizeof(moved),
                  "the clock was moved %.1f ms ahead meanwhile, to follow its sound; the pictures "
                  "came in time",
                  movedMs);
    char text[640];
    std::snprintf(
        text, sizeof(text),
        "%d picture%s skipped as late while the video plays (%d in this video, %.1f s after its "
        "first picture was shown): the one shown instead was %.1f ms after its time by the clock, "
        "and the picture before it was chosen %.1f ms earlier (%.1f refresh periods): %s",
        skipped, skipped == 1 ? "" : "s", total, sinceFirstS, lateMs, std::max(sinceMs, 0.0),
        periodMs > 0 ? std::max(sinceMs, 0.0) / periodMs : 0.0,
        stalled ? "the output showed no new picture meanwhile (a pass of the interface, a change "
                  "of mode, a seek, the render thread held up)"
        : sinceMs >= 0 && periodMs > 0 && movedMs > 0.5 * periodMs
            ? moved
                : "the pictures were late when they came (the decoder, the player)");
    return text;
  }

private:
  int m_told = 0;
  Clock::time_point m_chosen{};
  Clock::time_point m_first{};
  double m_clock = 0.0;
};

} // namespace KODI::RENDERQUEUE
