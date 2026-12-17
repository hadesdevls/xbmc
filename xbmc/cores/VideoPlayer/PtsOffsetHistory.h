/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <deque>
#include <limits>

namespace KODI::VIDEOPLAYER::PTS_OFFSET
{

/*!
 * \brief Hades: the offset that the player took off the times of the demuxer (m_offset_pts) for each
 *        part of the player's time, so that something drawn now asks for the times of a picture with
 *        the offset that its packets were read with
 *
 * The player reads a few seconds ahead of what is shown. Where the times of the source jump (the
 * clips of a Blu-ray playlist, which each have their own clock; a transport stream that was cut), it
 * changes the offset when it reads the jump (CVideoPlayer::CheckContinuity()): what is shown until
 * the pictures read after the jump come up was read with the offset before. A question about such a
 * picture with the offset of now asks for a time the demuxer never gave: the plane offsets of a 3D
 * Blu-ray (COffsetMetadataStore) then had none for it, and its subtitles went flat, at the screen,
 * for the seconds between the reading of the jump and its showing.
 */
class CHistory
{
public:
  //! Every picture from now on was read with this offset (a new file, a seek: what was read before
  //! is not shown)
  void Reset(double offset)
  {
    m_changes.clear();
    m_changes.push_back({-std::numeric_limits<double>::infinity(), offset});
  }

  //! The pictures from the player's time from on were read with this offset (the first packet read
  //! after a jump, in the player's time)
  void Changed(double from, double offset)
  {
    // (a jump read again after a seek back replaces what came after it)
    while (m_changes.size() > 1 && m_changes.back().from >= from)
      m_changes.pop_back();
    if (m_changes.empty())
      m_changes.push_back({-std::numeric_limits<double>::infinity(), offset});
    else
      m_changes.push_back({from, offset});
    // (what is shown lags what is read by seconds: a few parts are enough)
    while (m_changes.size() > MAX_CHANGES)
    {
      m_changes.pop_front();
      m_changes.front().from = -std::numeric_limits<double>::infinity();
    }
  }

  //! The offset that a picture of this time, in the player's time, was read with
  double At(double pts) const
  {
    for (auto it = m_changes.rbegin(); it != m_changes.rend(); ++it)
    {
      if (pts >= it->from)
        return it->offset;
    }
    return m_changes.empty() ? 0.0 : m_changes.front().offset;
  }

  static constexpr std::size_t MAX_CHANGES{16};

private:
  struct Change
  {
    double from;
    double offset;
  };
  std::deque<Change> m_changes{{-std::numeric_limits<double>::infinity(), 0.0}};
};

} // namespace KODI::VIDEOPLAYER::PTS_OFFSET
