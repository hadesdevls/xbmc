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

/*!
 * \brief Hades: the plane offset sequence that the subtitle stream follows, for each part of the
 *        player's time
 *
 * A 3D Blu-ray's playlist names the sequence of each subtitle stream for each of its play items
 * (its stereoscopic table), and the next play item may name another: the dependent view of its
 * clip carries sequences of its own. The player reads the next play item seconds before its
 * pictures are shown, and joins it without opening its streams again: what is shown until then is
 * of the play item before, and follows the sequence it named.
 */
class CSequenceHistory
{
public:
  CSequenceHistory() { m_history.Reset(-1); }

  //! Every picture from now on follows this sequence (-1: none)
  void Reset(int sequence) { m_history.Reset(sequence); }

  //! The pictures from the player's time from on follow this sequence (the first packet read of a
  //! play item)
  void Changed(double from, int sequence) { m_history.Changed(from, sequence); }

  //! The sequence that a picture of this time, in the player's time, follows (-1: none)
  int At(double pts) const { return static_cast<int>(m_history.At(pts)); }

private:
  CHistory m_history;
};

/*!
 * \brief Hades: the time of the title less the player's time, of the pictures from each time of the
 *        player on (DemuxPacket::titleShift of the video packets, with the offset the player took
 *        off them): the lines of a subtitle file are timed to the title
 *
 * A Blu-ray played from its menus keeps the clock of its clips (the disc's graphics are timed to
 * it), and the player's clock runs ahead of the title by the IN time of the play item it opened
 * with: a subtitle file asked for with the player's time showed its lines that much early. The
 * shift is the same through a playlist (the player keeps its time going across a join, as the title
 * does), and changes where the reading begins again: what is read first after that is of every
 * picture shown from then on.
 */
class CTitleShift
{
public:
  //! The reading begins anew (a seek, a flush): nothing read before is shown
  void Anew() { m_known = false; }

  //! A new file: no shift until its packets tell one (a file that is not a Blu-ray tells none)
  void Forget()
  {
    m_history.Reset(0.0);
    m_known = false;
    m_told = false;
  }

  //! A video packet of the player's time `dts`, whose title is `shift` later; under a
  //! millisecond is the rounding of the times
  void Note(double dts, double shift, double millisecond)
  {
    if (!m_known)
    {
      m_history.Reset(shift);
      m_known = true;
      m_told = true;
      m_last = shift;
      return;
    }
    if (shift - m_last < millisecond && m_last - shift < millisecond)
      return;
    m_history.Changed(dts, shift);
    m_last = shift;
  }

  //! The shift of a picture of this time, in the player's time: 0 where none was ever told (no
  //! input that knows its title's time)
  double At(double pts) const { return m_history.At(pts); }

  //! Whether a packet of this file told a shift (a Blu-ray): Forget() undoes it, Anew() does not
  bool Told() const { return m_told; }

private:
  CHistory m_history;
  bool m_known{false};
  bool m_told{false};
  double m_last{0.0};
};

} // namespace KODI::VIDEOPLAYER::PTS_OFFSET
