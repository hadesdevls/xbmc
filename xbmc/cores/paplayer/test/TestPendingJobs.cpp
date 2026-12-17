/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/paplayer/PendingJobs.h"
#include "jobs/IJobCallback.h"
#include "jobs/JobManager.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

using namespace PAPLAYER;
using namespace std::chrono_literals;

namespace
{
// How PAPlayer counted up to 1.2.3: from the submission to OnJobComplete()
class CountedToComplete : public IJobCallback
{
public:
  void Submit(CJobManager& jobs, CJob::PRIORITY priority)
  {
    {
      std::unique_lock lock(m_lock);
      ++m_count;
    }
    jobs.Submit([]() {}, this, priority);
  }
  void OnJobComplete(unsigned int, bool, CJob*) override
  {
    std::unique_lock lock(m_lock);
    --m_count;
  }
  int Pending()
  {
    std::unique_lock lock(m_lock);
    return m_count;
  }

private:
  std::mutex m_lock;
  int m_count{0};
};

// (no job pending within that time; it does not wait past it)
bool WaitFor(CPendingJobs& pending, std::chrono::milliseconds most)
{
  const auto end = std::chrono::steady_clock::now() + most;
  while (pending.Pending() > 0 && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(5ms);
  return pending.Pending() == 0;
}
} // namespace

// A job that runs is pending until it has run
TEST(TestPendingJobs, AJobThatRuns)
{
  CJobManager jobs;
  CPendingJobs pending;
  std::atomic<bool> ran{false};
  jobs.Submit([&ran, token = pending.Begin()]() { ran = true; }, CJob::PRIORITY_NORMAL);
  EXPECT_TRUE(WaitFor(pending, 5s));
  EXPECT_TRUE(ran);
  jobs.CancelJobs();
}

// Refused (Kodi stops): not pending. Counted to OnJobComplete(), it stayed pending for good
TEST(TestPendingJobs, ARefusedJob)
{
  CJobManager jobs;
  jobs.CancelJobs();
  CPendingJobs pending;
  jobs.Submit([token = pending.Begin()]() {}, CJob::PRIORITY_NORMAL);
  EXPECT_EQ(0, pending.Pending());
  EXPECT_TRUE(WaitFor(pending, 1s));

  CountedToComplete before;
  before.Submit(jobs, CJob::PRIORITY_NORMAL);
  EXPECT_EQ(1, before.Pending()); // what CloseFile() waited for
}

// Cancelled before it ran (Kodi stops): not pending, and it never runs
TEST(TestPendingJobs, AJobCancelledInTheQueue)
{
  CJobManager jobs;
  jobs.PauseJobs(); // the jobs that can be paused wait in the queue
  CPendingJobs pending;
  std::atomic<bool> ran{false};
  jobs.Submit([&ran, token = pending.Begin()]() { ran = true; }, CJob::PRIORITY_LOW_PAUSABLE);
  CountedToComplete before;
  before.Submit(jobs, CJob::PRIORITY_LOW_PAUSABLE);
  EXPECT_EQ(1, pending.Pending());
  jobs.CancelJobs();
  EXPECT_TRUE(WaitFor(pending, 1s));
  EXPECT_FALSE(ran);
  EXPECT_EQ(1, before.Pending()); // what CloseFile() waited for
}

// Cancelled while it runs: pending until it has run, not only until it was cancelled
TEST(TestPendingJobs, AJobCancelledWhileItRuns)
{
  CJobManager jobs;
  CPendingJobs pending;
  std::mutex lock;
  std::condition_variable wake;
  bool started = false, go = false;
  std::atomic<bool> finished{false};
  jobs.Submit(
      [&, token = pending.Begin()]()
      {
        std::unique_lock l(lock);
        started = true;
        wake.notify_all();
        wake.wait(l, [&] { return go; });
        finished = true;
      },
      CJob::PRIORITY_NORMAL);
  {
    std::unique_lock l(lock);
    ASSERT_TRUE(wake.wait_for(l, 5s, [&] { return started; }));
  }
  auto cancel = std::async(std::launch::async, [&jobs] { jobs.CancelJobs(); });
  EXPECT_FALSE(WaitFor(pending, 300ms)); // still running
  {
    std::unique_lock l(lock);
    go = true;
    wake.notify_all();
  }
  pending.WaitForNone();
  EXPECT_TRUE(finished);
  cancel.wait();
}
