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
#include <mutex>
#include <optional>

/*!
 * \brief Hades: the seeks asked for that the player has not handled yet
 *
 * A seek asked for from the thread that draws the interface and the video no longer waits there for
 * the player to handle it (CVideoPlayer::PutSeek()): that wait, of up to 500 ms, kept the interface
 * and the video from being drawn for as long as the player took to seek the stream, which over a
 * network takes longer than that. While such a seek is on its way, the time that the player reports
 * is its target, as it would be once the seek is handled, so that what the interface shows does
 * not go back to the time before it. The message of the seek holds a ticket (Ticket()): whatever
 * becomes of the message (handled, left out for a later seek, dropped when the player stops), the
 * seek is no longer on its way once the message is gone. Any thread.
 */
class CSeekPending : public std::enable_shared_from_this<CSeekPending>
{
public:
  //! A seek to targetMs (as the player reports its time) is asked for: the ticket that its message
  //! holds
  std::shared_ptr<void> Ticket(double targetMs)
  {
    uint64_t number;
    {
      std::lock_guard lock(m_mutex);
      number = ++m_asked;
      m_target = targetMs;
    }
    std::weak_ptr<CSeekPending> self = weak_from_this();
    return std::shared_ptr<void>(nullptr,
                                 [self, number](void*)
                                 {
                                   if (const auto pending = self.lock())
                                     pending->Done(number);
                                 });
  }
  //! The time to report: the target of the last seek asked for while one is on its way, timeMs
  //! otherwise
  double Time(double timeMs) const
  {
    std::lock_guard lock(m_mutex);
    return m_done < m_asked ? m_target : timeMs;
  }
  //! Hades: where a relative seek of deltaMs asked for now goes, as an absolute seek, while a
  //! seek is on its way: from that seek's target. The player takes a relative step from its clock,
  //! the time from before the seek on its way, and leaves that seek out for the newer one: the step
  //! would land from where the playback was (the bar dragged to 1:00:00, then +30 s: the old time
  //! plus 30 s). No value while nothing is on its way: the step is relative, as Kodi has it.
  std::optional<double> RelativeTarget(double deltaMs) const
  {
    std::lock_guard lock(m_mutex);
    if (m_done < m_asked)
      return m_target + deltaMs;
    return std::nullopt;
  }
  //! A seek is on its way
  bool Pending() const
  {
    std::lock_guard lock(m_mutex);
    return m_done < m_asked;
  }
  //! No seek is on its way any more (a new file, the player closing)
  void Clear()
  {
    std::lock_guard lock(m_mutex);
    m_done = m_asked;
  }

private:
  void Done(uint64_t number)
  {
    std::lock_guard lock(m_mutex);
    if (number > m_done)
      m_done = number;
  }

  mutable std::mutex m_mutex;
  uint64_t m_asked = 0; //!< seeks asked for
  uint64_t m_done = 0; //!< the last of them whose message is gone
  double m_target = 0; //!< the target of the last one asked for
};
