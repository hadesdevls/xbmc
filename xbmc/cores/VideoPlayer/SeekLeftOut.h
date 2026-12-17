/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

/*!
 * \brief Hades: the last seek step that the player left out because the video of the seek before
 *        it was not in sync yet, made once it is
 *
 * Kodi leaves out an inaccurate seek (a step forward or back, a big step, a percentage) that comes
 * within 2 s of the seek before it while the video of that seek is not in sync yet
 * (CVideoPlayer::HandleMessages()): a second "-1 minute" pressed while the first one was still
 * getting its picture did nothing at all. The last such step is kept here, with its target as the
 * player reports its time and the ticket of its message (CSeekPending: meanwhile the time reported
 * is its target, and a step asked for after it goes from there), and it is made once the video is
 * in sync. It is thrown away if anything else comes first: another seek, a seek to a chapter, a
 * pause or another speed, a flush of the streams, another file, the player stopping, or the video
 * not getting in sync within MAX_WAIT_MS of it. One step at most, made once at most. The player's
 * thread only.
 */
class CSeekLeftOut
{
public:
  //! How long a step waits for the video to get in sync, in ms
  static constexpr double MAX_WAIT_MS = 5000;

  struct Step
  {
    double targetMs = 0; //!< where it goes, as the player reports its time
    bool backward = false;
    bool restore = true;
    int64_t offsetMs = 0; //!< the offset that its asker announced
    double keptAtMs = 0; //!< when it was left out, by the player's absolute clock
    std::shared_ptr<void> ticket; //!< of its message (CSeekPending)
  };

  enum class Due
  {
    NOTHING, //!< no step, or it waits
    MAKE, //!< the video is in sync: the step is made now
    TOO_LATE //!< it waited MAX_WAIT_MS: thrown away
  };

  //! A step left out, kept in place of any kept before it (whose ticket goes)
  void Keep(Step step) { m_step = std::move(step); }
  bool Kept() const { return m_step.has_value(); }
  //! The step kept, taken away (none if there is none)
  std::optional<Step> Take() { return std::exchange(m_step, std::nullopt); }
  //! What becomes of the step kept, with the video in sync or not, at nowMs (absolute clock)
  Due Check(bool videoInSync, double nowMs) const
  {
    if (!m_step)
      return Due::NOTHING;
    if (videoInSync)
      return Due::MAKE;
    if (nowMs - m_step->keptAtMs >= MAX_WAIT_MS)
      return Due::TOO_LATE;
    return Due::NOTHING;
  }

private:
  std::optional<Step> m_step;
};
