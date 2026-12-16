/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>

namespace PAPLAYER
{

/*!
 * \brief Hades: the jobs that PAPlayer gives the job manager, each counted for as long as it exists
 *
 * PAPlayer counted a job from its submission to OnJobComplete(), and CloseFile() waited for the count
 * to come back to 0. The job manager tells nothing of a job that it refuses (it no longer runs: Kodi
 * stops) and does not complete one that it cancels (CancelJobs(), as Kodi stops: OnJobAbort(), which
 * PAPlayer did not have), so the count stayed at 1 and CloseFile() waited for good. And a cancelled
 * job that is running goes on: a wait that ended at its OnJobAbort() would let the player go while
 * the job still used it.
 *
 * A token lives in the function of the job. The job manager frees a job when it refuses it, when it
 * cancels it before it ran, and when it has run: what is counted is what exists, and nothing that is
 * waited for runs after the wait.
 */
class CPendingJobs
{
public:
  //! A job begins: it is pending while the token, or a copy of it, exists
  std::shared_ptr<void> Begin()
  {
    std::unique_lock lock(m_lock);
    ++m_count;
    // (the deleter runs for the null that the token owns)
    return std::shared_ptr<void>(nullptr, [this](void*) { End(); });
  }

  //! Waits until no job is pending
  void WaitForNone()
  {
    std::unique_lock lock(m_lock);
    m_none.wait(lock, [this] { return m_count == 0; });
  }

  int Pending()
  {
    std::unique_lock lock(m_lock);
    return m_count;
  }

private:
  void End()
  {
    std::unique_lock lock(m_lock);
    --m_count;
    // under the lock: the one that waits may let this go as soon as it has it
    m_none.notify_all();
  }

  std::mutex m_lock;
  std::condition_variable m_none;
  int m_count{0};
};

} // namespace PAPLAYER
