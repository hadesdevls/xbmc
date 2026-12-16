/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "jobs/JobQueue.h"
#include "test/MtTestUtils.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

using namespace ConditionPoll;
using namespace std::chrono_literals;

namespace
{
//! \brief Holds until released, so that a test can decide when the queue drains
class BlockingJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
    std::atomic<bool> release{false};
  };

  explicit BlockingJob(Shared& shared) : m_shared(shared) {}

  const char* GetType() const override { return "BlockingJob"; }

  bool DoWork() override
  {
    ++m_shared.started;
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    ++m_shared.finished;
    return true;
  }

private:
  Shared& m_shared;
};

/*! \brief Lets the jobs holding this finish, and waits until they have

 A failed assertion returns from the test at once, so without this the jobs would be left waiting
 to be released - which the queue's destructor then waits on forever - and what they are waiting
 on would go out of scope underneath them.
 */
class Releaser
{
public:
  explicit Releaser(BlockingJob::Shared& shared) : m_shared(shared) {}

  ~Releaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.finished == m_shared.started; });
  }

  Releaser(const Releaser&) = delete;
  Releaser& operator=(const Releaser&) = delete;

private:
  BlockingJob::Shared& m_shared;
};

//! \brief How long a drained queue should take to report itself idle
constexpr auto SETTLE{2000ms};

//! \brief Long enough to show a queue is not reporting itself idle, short enough not to drag
constexpr auto NOT_IDLE{300ms};
} // namespace

class TestJobQueue : public testing::Test
{
protected:
  TestJobQueue() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestJobQueue() override
  {
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestJobQueue, WaitForCompletionReturnsWhenNothingWasEverQueued)
{
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};

  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceJobsFinish)
{
  CJobQueue queue{false, 2, CJob::PRIORITY_LOW};

  BlockingJob::Shared shared;
  const Releaser releaser{shared};
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 2; }));

  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  shared.release = true;
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  EXPECT_EQ(2, shared.finished);
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceCancellingLeavesNothingQueued)
{
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};

  BlockingJob::Shared shared;
  const Releaser releaser{shared};
  auto* running = new BlockingJob(shared);
  auto* waiting = new BlockingJob(shared);

  ASSERT_TRUE(queue.AddJob(running));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  // One at a time, so this one is still held by the queue rather than handed to the manager
  ASSERT_TRUE(queue.AddJob(waiting));

  queue.CancelJob(waiting);
  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  // Nothing is left for the queue to report on, even though what it handed over is still going
  queue.CancelJob(running);
  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

namespace
{
/*! \brief A blocking job that equals those of the same key

 It's told that it's being compared, for a test to act while the queue has its lock.
 */
class KeyedJob : public BlockingJob
{
public:
  struct Extra
  {
    std::atomic<int> destroyed{0};
    std::atomic<int> running{0};
    std::atomic<int> peak{0};
    std::function<void()> onCompared;
  };

  KeyedJob(int key, Shared& shared, Extra& extra) : BlockingJob(shared), m_key(key), m_extra(extra)
  {
  }
  ~KeyedJob() override { ++m_extra.destroyed; }

  bool Equals(const CJob* job) const override
  {
    const bool equal{static_cast<const KeyedJob*>(job)->m_key == m_key};
    if (m_extra.onCompared)
      m_extra.onCompared();
    return equal;
  }

  bool DoWork() override
  {
    const int running{++m_extra.running};
    if (running > m_extra.peak)
      m_extra.peak = running;
    const bool success{BlockingJob::DoWork()};
    --m_extra.running;
    return success;
  }

private:
  const int m_key;
  Extra& m_extra;
};

//! \brief Counts what it's told of its jobs
class RecordingQueue : public CJobQueue
{
public:
  using CJobQueue::CJobQueue;
  ~RecordingQueue() override { CloseQueue(); }

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    if (onComplete)
      onComplete();
    ++completed;
    CJobQueue::OnJobComplete(jobID, success, job);
  }

  void OnJobAbort(unsigned int jobID, CJob* job) override
  {
    EXPECT_STREQ("BlockingJob", job->GetType());
    if (onAbort)
      onAbort();
    ++aborted;
    CJobQueue::OnJobAbort(jobID, job);
  }

  std::function<void()> onComplete;
  std::function<void()> onAbort;
  std::atomic<int> completed{0};
  std::atomic<int> aborted{0};
};
} // namespace

TEST_F(TestJobQueue, JobAskedForAgainAfterBeingCancelledIsRun)
{
  BlockingJob::Shared shared;
  KeyedJob::Extra extra;
  {
    RecordingQueue queue{false, 1, CJob::PRIORITY_LOW};
    auto* cancelled = new KeyedJob(1, shared, extra);
    ASSERT_TRUE(queue.AddJob(cancelled));
    ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));
    queue.CancelJob(cancelled);

    EXPECT_TRUE(queue.AddJob(new KeyedJob(1, shared, extra)));
    EXPECT_FALSE(queue.AddJob(new KeyedJob(1, shared, extra)));
    EXPECT_TRUE(queue.AddJob(new KeyedJob(2, shared, extra)));

    // the work of a job never runs twice at once
    EXPECT_FALSE(poll(300, [&shared]() { return shared.started > 1; }));

    shared.release = true;
    EXPECT_TRUE(poll([&queue]() { return queue.completed == 2; }));
    EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
    EXPECT_EQ(3, shared.finished);
    EXPECT_EQ(1, extra.peak);
  }
  EXPECT_TRUE(poll([&extra]() { return extra.destroyed == 4; }));
}

TEST_F(TestJobQueue, CancelJobsAndTheSameJobsAgain)
{
  BlockingJob::Shared shared;
  KeyedJob::Extra extra;
  RecordingQueue queue{false, 2, CJob::PRIORITY_LOW};
  for (int round = 0; round < 3; ++round)
  {
    for (int key = 0; key < 4; ++key)
      EXPECT_TRUE(queue.AddJob(new KeyedJob(key, shared, extra)));
    ASSERT_TRUE(poll([&shared]() { return shared.started >= 2; }));
    queue.CancelJobs();
    EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
  }
  for (int key = 0; key < 4; ++key)
    EXPECT_TRUE(queue.AddJob(new KeyedJob(key, shared, extra)));
  shared.release = true;
  EXPECT_TRUE(poll([&queue]() { return queue.completed == 4; }));
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  EXPECT_TRUE(poll([&extra]() { return extra.destroyed == 16; }));
}

TEST_F(TestJobQueue, AddJobSaysThatTheJobWasRefused)
{
  BlockingJob::Shared shared;
  KeyedJob::Extra extra;
  RecordingQueue queue{false, 1, CJob::PRIORITY_LOW};

  CServiceBroker::GetJobManager()->CancelJobs();
  EXPECT_FALSE(queue.AddJob(new KeyedJob(1, shared, extra)));
  EXPECT_EQ(1, extra.destroyed);
  EXPECT_EQ(0, queue.aborted);
  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
  CServiceBroker::GetJobManager()->Restart();
}

TEST_F(TestJobQueue, EveryAcceptedJobIsToldOf)
{
  BlockingJob::Shared shared;
  KeyedJob::Extra extra;
  RecordingQueue queue{false, 1, CJob::PRIORITY_LOW};
  for (int key = 0; key < 4; ++key)
    ASSERT_TRUE(queue.AddJob(new KeyedJob(key, shared, extra)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  // the one in progress, and those that only the queue holds
  queue.onAbort = [&shared]() { shared.release = true; };
  CServiceBroker::GetJobManager()->CancelJobs();
  EXPECT_EQ(4, queue.aborted);
  EXPECT_EQ(0, queue.completed);
  EXPECT_EQ(4, extra.destroyed);
  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
  CServiceBroker::GetJobManager()->Restart();
}

TEST_F(TestJobQueue, QueueAndManagerLocksAreTakenInOneOrder)
{
  for (const bool inProgress : {false, true})
  {
    BlockingJob::Shared shared;
    KeyedJob::Extra extra;
    RecordingQueue queue{false, 2, inProgress ? CJob::PRIORITY_LOW : CJob::PRIORITY_LOW_PAUSABLE};
    const auto manager{CServiceBroker::GetJobManager()};

    if (!inProgress)
      manager->PauseJobs();
    ASSERT_TRUE(queue.AddJob(new KeyedJob(1, shared, extra)));
    if (inProgress)
    {
      ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));
    }

    // Another job is being added, with the lock of the queue and about to take the manager's,
    // when the queue is told that its job is aborted
    std::atomic<bool> adding{false};
    std::atomic<bool> aborting{false};
    queue.onAbort = [&]()
    {
      aborting = true;
      shared.release = true;
    };
    std::thread add;
    extra.onCompared = [&]()
    {
      if (adding.exchange(true))
        return;
      poll(2000, [&aborting]() { return aborting.load(); });
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    };
    add = std::thread([&]() { queue.AddJob(new KeyedJob(2, shared, extra)); });
    EXPECT_TRUE(poll([&adding]() { return adding.load(); }));

    manager->CancelJobs();
    add.join();
    EXPECT_TRUE(aborting);
    EXPECT_EQ(2, extra.destroyed);
    EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
    manager->UnPauseJobs();
    manager->Restart();
  }
}

TEST_F(TestJobQueue, QueueIsDestroyedOnceItsCallbackHasReturned)
{
  BlockingJob::Shared shared;
  shared.release = true;
  KeyedJob::Extra extra;
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  std::atomic<bool> destroyed{false};

  auto queue{std::make_unique<RecordingQueue>(false, 1, CJob::PRIORITY_LOW)};
  queue->onComplete = [&]()
  {
    entered = true;
    while (!release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  ASSERT_TRUE(queue->AddJob(new KeyedJob(1, shared, extra)));
  ASSERT_TRUE(queue->AddJob(new KeyedJob(2, shared, extra)));
  ASSERT_TRUE(poll([&entered]() { return entered.load(); }));

  std::thread destroy(
      [&]()
      {
        queue.reset();
        destroyed = true;
      });
  EXPECT_FALSE(poll(300, [&destroyed]() { return destroyed.load(); }));
  release = true;
  destroy.join();

  EXPECT_TRUE(poll([&extra]() { return extra.destroyed == 2; }));
  EXPECT_EQ(1, shared.started);
}

TEST_F(TestJobQueue, QueueOutlivesTheManager)
{
  BlockingJob::Shared shared;
  KeyedJob::Extra extra;
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};
  shared.release = true;
  ASSERT_TRUE(queue.AddJob(new KeyedJob(1, shared, extra)));
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));

  const auto manager{CServiceBroker::GetJobManager()};
  manager->CancelJobs();
  CServiceBroker::UnregisterJobManager();
  EXPECT_FALSE(queue.AddJob(new KeyedJob(2, shared, extra)));
  EXPECT_EQ(2, extra.destroyed);

  CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
}
