/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cstdint>

/*!
 * \brief (Hades) The chapter that the last "next chapter" or "previous chapter" asked for, until the
 * player is there
 *
 * The chapter that plays (CVideoPlayer::GetChapter()) is the one of the player's state, which a
 * seek to a chapter changes only once it is done and the state is read again. Two presses of
 * "next chapter" in that time both went from the chapter that played, and asked for the same one:
 * the second press did nothing. A step goes from the chapter asked for while there is one, and the
 * player forgets it when it is there, when the seek to it fails, when it lands elsewhere for a
 * while (a cut of the EDL skipped it) or when another seek comes.
 *
 * Asked() is called where a step is queued (any thread), the others on the player's thread.
 */
class CChapterTarget
{
public:
  //! How long a chapter that the seek landed on and the state does not say is kept (ms)
  static constexpr int64_t KEPT_AFTER_LANDING_MS = 2000;

  //! The chapter that a step goes from: the one asked for, else the one that plays
  int From(int playing) const
  {
    const int asked = m_asked.load();
    return asked > 0 ? asked : playing;
  }
  //! A step to this chapter is queued
  void Asked(int chapter)
  {
    m_landedAt.store(-1);
    m_asked.store(chapter > 0 ? chapter : 0);
  }
  //! The player took the seek to a chapter: where it landed (0: it failed), at nowMs
  void Landed(int asked, int landed, int64_t nowMs)
  {
    int expected = asked;
    if (m_asked.compare_exchange_strong(expected, landed > 0 ? landed : 0))
      m_landedAt.store(landed > 0 ? nowMs : -1);
  }
  //! The state says this chapter plays, at nowMs: the one asked for is forgotten once it is there,
  //! or once it was landed on and the state still says another a while later
  void Reached(int playing, int64_t nowMs)
  {
    const int asked = m_asked.load();
    if (asked <= 0)
      return;
    const int64_t landedAt = m_landedAt.load();
    if (asked == playing || (landedAt >= 0 && nowMs - landedAt > KEPT_AFTER_LANDING_MS))
    {
      int expected = asked;
      m_asked.compare_exchange_strong(expected, 0);
    }
  }
  //! Another seek, or another file
  void Forget()
  {
    m_asked.store(0);
    m_landedAt.store(-1);
  }

private:
  std::atomic<int> m_asked{0};
  std::atomic<int64_t> m_landedAt{-1};
};
