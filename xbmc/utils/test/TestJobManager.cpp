/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "jobs/IJobCallback.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "test/MtTestUtils.h"
#include "utils/XTimeUtils.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace ConditionPoll;

struct Flags
{
  std::atomic<bool> lingerAtWork{true};
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> wasCanceled{false};
};

class DummyJob : public CJob
{
  Flags* m_flags;
public:
  inline DummyJob(Flags* flags) : m_flags(flags)
  {
  }

  bool DoWork() override
  {
    m_flags->started = true;
    while (m_flags->lingerAtWork)
      std::this_thread::yield();

    if (ShouldCancel(0,0))
      m_flags->wasCanceled = true;

    m_flags->finished = true;
    return true;
  }
};

class ReallyDumbJob : public CJob
{
  Flags* m_flags;
public:
  inline ReallyDumbJob(Flags* flags) : m_flags(flags) {}

  bool DoWork() override
  {
    m_flags->finished = true;
    return true;
  }
};

class TestJobManager : public testing::Test
{
protected:
  TestJobManager() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestJobManager() override
  {
    /* Always cancel jobs test completion */
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestJobManager, AddJob)
{
  Flags* flags = new Flags();
  ReallyDumbJob* job = new ReallyDumbJob(flags);
  CServiceBroker::GetJobManager()->AddJob(job, nullptr);
  ASSERT_TRUE(poll([flags]() -> bool { return flags->finished; }));
  delete flags;
}

TEST_F(TestJobManager, CancelJob)
{
  unsigned int id;
  Flags* flags = new Flags();
  DummyJob* job = new DummyJob(flags);
  id = CServiceBroker::GetJobManager()->AddJob(job, nullptr);

  // wait for the worker thread to be entered
  ASSERT_TRUE(poll([flags]() -> bool { return flags->started; }));

  // cancel the job
  CServiceBroker::GetJobManager()->CancelJob(id);

  // let the worker thread continue
  flags->lingerAtWork = false;

  // make sure the job finished.
  ASSERT_TRUE(poll([flags]() -> bool { return flags->finished; }));

  // ... and that it was canceled.
  EXPECT_TRUE(flags->wasCanceled);
  delete flags;
}

namespace
{
struct JobControlPackage
{
  JobControlPackage()
  {
    // We're not ready to wait yet
    jobCreatedMutex.lock();
  }

  ~JobControlPackage()
  {
    jobCreatedMutex.unlock();
  }

  bool ready = false;
  XbmcThreads::ConditionVariable jobCreatedCond;
  CCriticalSection jobCreatedMutex;
};

class BroadcastingJob :
  public CJob
{
public:
  BroadcastingJob(JobControlPackage& package) : m_package(package) {}

  void FinishAndStopBlocking()
  {
    std::unique_lock lock(m_blockMutex);

    m_finish = true;
    m_block.notifyAll();
  }

  const char * GetType() const override
  {
    return "BroadcastingJob";
  }

  bool DoWork() override
  {
    {
      std::unique_lock lock(m_package.jobCreatedMutex);

      m_package.ready = true;
      m_package.jobCreatedCond.notifyAll();
    }

    std::unique_lock blockLock(m_blockMutex);

    // Block until we're told to go away
    while (!m_finish)
      m_block.wait(m_blockMutex);
    return true;
  }

private:

  JobControlPackage &m_package;

  XbmcThreads::ConditionVariable m_block;
  CCriticalSection m_blockMutex;
  bool m_finish = false;
};

BroadcastingJob *
WaitForJobToStartProcessing(CJob::PRIORITY priority, JobControlPackage &package)
{
  BroadcastingJob* job = new BroadcastingJob(package);
  CServiceBroker::GetJobManager()->AddJob(job, nullptr, priority);

  // We're now ready to wait, wait and then unblock once ready
  while (!package.ready)
    package.jobCreatedCond.wait(package.jobCreatedMutex);

  return job;
}
}

TEST_F(TestJobManager, PauseLowPriorityJob)
{
  JobControlPackage package;
  BroadcastingJob *job (WaitForJobToStartProcessing(CJob::PRIORITY_LOW_PAUSABLE, package));

  EXPECT_TRUE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));
  CServiceBroker::GetJobManager()->PauseJobs();
  EXPECT_FALSE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));
  CServiceBroker::GetJobManager()->UnPauseJobs();
  EXPECT_TRUE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));

  job->FinishAndStopBlocking();
}

TEST_F(TestJobManager, IsProcessing)
{
  JobControlPackage package;
  BroadcastingJob *job (WaitForJobToStartProcessing(CJob::PRIORITY_LOW_PAUSABLE, package));

  EXPECT_EQ(0, CServiceBroker::GetJobManager()->IsProcessing(""));

  job->FinishAndStopBlocking();
}

namespace
{
/*! \brief Records how many of these run at once, holding each until released

 CJob::Equals() is false by default, so several of these are distinct jobs rather than one the
 manager collapses into the first.
 */
class CountingJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<int> running{0};
    std::atomic<int> peak{0};
    std::atomic<int> finished{0};
    std::atomic<bool> release{false};
  };

  explicit CountingJob(Shared& shared) : m_shared(shared) {}

  const char* GetType() const override { return "CountingJob"; }

  bool DoWork() override
  {
    const int running{++m_shared.running};
    for (int peak = m_shared.peak;
         running > peak && !m_shared.peak.compare_exchange_weak(peak, running);)
      ;

    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    --m_shared.running;
    ++m_shared.finished;
    return true;
  }

private:
  Shared& m_shared;
};

void AddCountingJobs(CountingJob::Shared& shared, unsigned int count, CJob::PRIORITY priority)
{
  for (unsigned int i = 0; i < count; ++i)
    CServiceBroker::GetJobManager()->AddJob(new CountingJob(shared), nullptr, priority);
}

/*! \brief Lets the jobs holding this finish, and waits until they have

 A failed assertion returns from the test at once, so without this the jobs would be left waiting
 to be released - which the fixture's CancelJobs() then waits on forever - and what they are
 waiting on would go out of scope underneath them.
 */
class Releaser
{
public:
  explicit Releaser(CountingJob::Shared& shared) : m_shared(shared) {}

  ~Releaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.running == 0; });
  }

  Releaser(const Releaser&) = delete;
  Releaser& operator=(const Releaser&) = delete;

private:
  CountingJob::Shared& m_shared;
};

/*! \brief One job that is let go of at once, taken back when this goes if it has not started

 Where a test fails, such a job may still wait behind the ones the test holds: it is taken out of
 the queue, or waited for if it had started, so that it never runs with what it counts on gone.
 */
class QuickJob
{
public:
  QuickJob(CountingJob::Shared& shared, CJob::PRIORITY priority)
  {
    shared.release = true;
    m_id = CServiceBroker::GetJobManager()->AddJob(new Job(shared, m_alive), nullptr, priority);
  }

  ~QuickJob()
  {
    CServiceBroker::GetJobManager()->CancelJob(m_id);
    poll([this]() { return m_alive == 0; });
  }

  QuickJob(const QuickJob&) = delete;
  QuickJob& operator=(const QuickJob&) = delete;

private:
  // (its last touch of the test's things is when it is destroyed, run or taken back)
  class Job : public CountingJob
  {
  public:
    Job(CountingJob::Shared& shared, std::atomic<int>& alive) : CountingJob(shared), m_alive(alive)
    {
      ++m_alive;
    }
    ~Job() override { --m_alive; }

  private:
    std::atomic<int>& m_alive;
  };

  std::atomic<int> m_alive{0};
  unsigned int m_id{0};
};
} // namespace

TEST_F(TestJobManager, PausableJobsRunInParallelFromCold)
{
  // Nothing has run yet, so there are no workers waiting for these and one has to be made for
  // each of them
  const auto expected{static_cast<int>(CJobManager::GetMaxPausableWorkers())};

  CountingJob::Shared shared;
  AddCountingJobs(shared, expected * 2, CJob::PRIORITY_LOW_PAUSABLE);

  EXPECT_TRUE(poll([&shared, expected]() { return shared.peak == expected; }));

  shared.release = true;
  ASSERT_TRUE(poll([&shared, expected]() { return shared.finished == expected * 2; }));
  EXPECT_EQ(expected, shared.peak);
}

TEST_F(TestJobManager, PausableJobsQueuedWhilePausedRunOnUnPause)
{
  CServiceBroker::GetJobManager()->PauseJobs();

  CountingJob::Shared shared;
  shared.release = true;
  AddCountingJobs(shared, 1, CJob::PRIORITY_LOW_PAUSABLE);

  EXPECT_FALSE(poll(500, [&shared]() { return shared.finished > 0; }));

  CServiceBroker::GetJobManager()->UnPauseJobs();

  EXPECT_TRUE(poll([&shared]() { return shared.finished == 1; }));
}

TEST_F(TestJobManager, PausableJobsDoNotConsumeTheBudgetOfOtherPriorities)
{
  const auto pausableLimit{CJobManager::GetMaxPausableWorkers()};

  // One at a time, waiting for each to be running before asking for the next, so that reaching
  // the limit doesn't depend on how a burst of them is dispatched
  CountingJob::Shared pausable;
  const Releaser releaser{pausable};
  for (unsigned int i = 1; i <= pausableLimit; ++i)
  {
    AddCountingJobs(pausable, 1, CJob::PRIORITY_LOW_PAUSABLE);
    ASSERT_TRUE(poll([&pausable, i]() { return pausable.running == static_cast<int>(i); }));
  }

  // PRIORITY_LOW has the smallest allowance of those sharing one, so it is the first to be
  // starved were the jobs above counted against it
  CountingJob::Shared low;
  low.release = true;
  AddCountingJobs(low, 1, CJob::PRIORITY_LOW);
  EXPECT_TRUE(poll([&low]() { return low.finished == 1; }));

  EXPECT_EQ(static_cast<int>(pausableLimit), pausable.peak);

  pausable.release = true;
  ASSERT_TRUE(poll([&pausable, pausableLimit]()
                   { return pausable.finished == static_cast<int>(pausableLimit); }));
}

TEST_F(TestJobManager, FetchJobsRunInParallelFromCold)
{
  // As many at once as the limit, never more
  const auto expected{static_cast<int>(CJobManager::GetMaxFetchWorkers())};

  CountingJob::Shared shared;
  const Releaser releaser{shared};
  AddCountingJobs(shared, expected * 2, CJob::PRIORITY_FETCH);

  EXPECT_TRUE(poll([&shared, expected]() { return shared.peak == expected; }));
  // (a little longer, for one more to start were the limit not kept)
  EXPECT_FALSE(poll(500, [&shared, expected]() { return shared.peak > expected; }));

  shared.release = true;
  ASSERT_TRUE(poll([&shared, expected]() { return shared.finished == expected * 2; }));
  EXPECT_EQ(expected, shared.peak);
}

TEST_F(TestJobManager, FetchJobsRunAsManyAtOnceAsNormalOnes)
{
  // PRIORITY_NORMAL, where each fetch was done before it had an allowance of its own, and
  // PRIORITY_FETCH, each given more jobs than it may run and measured once no more start
  const auto peakOf = [](CJob::PRIORITY priority)
  {
    CountingJob::Shared shared;
    const Releaser releaser{shared};
    AddCountingJobs(shared, 16, priority);
    EXPECT_TRUE(poll([&shared]() { return shared.running > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const int peak{shared.peak};
    shared.release = true;
    EXPECT_TRUE(poll([&shared]() { return shared.finished == 16; }));
    return peak;
  };
  const int normal{peakOf(CJob::PRIORITY_NORMAL)};
  const int fetch{peakOf(CJob::PRIORITY_FETCH)};

  EXPECT_EQ(normal, fetch);
  EXPECT_EQ(static_cast<int>(CJobManager::GetMaxFetchWorkers()), fetch);
}

TEST_F(TestJobManager, FetchJobsAreNotPaused)
{
  CServiceBroker::GetJobManager()->PauseJobs();

  CountingJob::Shared shared;
  const QuickJob job{shared, CJob::PRIORITY_FETCH};

  EXPECT_TRUE(poll([&shared]() { return shared.finished == 1; }));

  CServiceBroker::GetJobManager()->UnPauseJobs();
}

TEST_F(TestJobManager, FetchJobsDoNotConsumeTheBudgetOfOtherPriorities)
{
  const auto fetchLimit{CJobManager::GetMaxFetchWorkers()};

  // Slow fetches, as many as may run, one at a time as in the test of the pausable ones
  CountingJob::Shared fetching;
  const Releaser releaser{fetching};
  for (unsigned int i = 1; i <= fetchLimit; ++i)
  {
    AddCountingJobs(fetching, 1, CJob::PRIORITY_FETCH);
    ASSERT_TRUE(poll([&fetching, i]() { return fetching.running == static_cast<int>(i); }));
  }

  // A quick job at each level that shares an allowance runs while every fetch is still waiting:
  // PRIORITY_LOW, the smallest of them, and PRIORITY_NORMAL, where the fetches were done before
  for (const auto priority : {CJob::PRIORITY_LOW, CJob::PRIORITY_NORMAL})
  {
    CountingJob::Shared quick;
    const QuickJob job{quick, priority};
    EXPECT_TRUE(poll([&quick]() { return quick.finished == 1; })) << "priority " << priority;
  }
  EXPECT_EQ(static_cast<int>(fetchLimit), fetching.running);

  fetching.release = true;
  ASSERT_TRUE(poll([&fetching, fetchLimit]()
                   { return fetching.finished == static_cast<int>(fetchLimit); }));
}

TEST_F(TestJobManager, OtherPrioritiesDoNotConsumeTheBudgetOfFetchJobs)
{
  // Slow jobs that fill the allowance of PRIORITY_NORMAL (as large as the one of the fetches), which
  // every level but the two with allowances of their own shares
  const auto normalLimit{static_cast<int>(CJobManager::GetMaxFetchWorkers())};
  CountingJob::Shared normal;
  const Releaser releaser{normal};
  for (int i = 1; i <= normalLimit; ++i)
  {
    AddCountingJobs(normal, 1, CJob::PRIORITY_NORMAL);
    ASSERT_TRUE(poll([&normal, i]() { return normal.running == i; }));
  }

  CountingJob::Shared fetch;
  const QuickJob job{fetch, CJob::PRIORITY_FETCH};
  EXPECT_TRUE(poll([&fetch]() { return fetch.finished == 1; }));

  normal.release = true;
  ASSERT_TRUE(poll([&normal, normalLimit]() { return normal.finished == normalLimit; }));
}

namespace
{
class BlockingCallback : public IJobCallback
{
public:
  ~BlockingCallback() override { Release(); }

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override { Block(); }

  void OnJobAbort(unsigned int jobID, CJob* job) override { Block(); }

  bool HasEntered() const { return m_entered; }

  void Release()
  {
    m_blocked = false;
    while (m_entered && !m_exited)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

private:
  void Block()
  {
    m_entered = true;
    while (m_blocked)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    m_exited = true;
  }

  std::atomic<bool> m_blocked{true};
  std::atomic<bool> m_entered{false};
  std::atomic<bool> m_exited{false};
};

unsigned int AddDumbJob(Flags& flags, IJobCallback* callback, CJob::PRIORITY priority)
{
  return CServiceBroker::GetJobManager()->AddJob(new ReallyDumbJob(&flags), callback, priority);
}
} // namespace

TEST_F(TestJobManager, BlockedCallbackDoesNotStallOtherJobs)
{
  BlockingCallback callback;
  Flags blockedFlags;
  AddDumbJob(blockedFlags, &callback, CJob::PRIORITY_NORMAL);
  ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_NORMAL);
  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));

  callback.Release();
}

TEST_F(TestJobManager, BlockedCallbackDoesNotStallDedicatedJobs)
{
  BlockingCallback callback;
  Flags blockedFlags;
  AddDumbJob(blockedFlags, &callback, CJob::PRIORITY_NORMAL);
  ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_DEDICATED);
  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));

  callback.Release();
}

TEST_F(TestJobManager, CallbacksCountTowardsTheConcurrencyLimit)
{
  const auto limit{CJobManager::GetMaxPausableWorkers()};

  std::vector<std::unique_ptr<Flags>> blockedFlags;
  std::vector<std::unique_ptr<BlockingCallback>> callbacks;
  for (unsigned int i = 0; i < limit; ++i)
  {
    auto& flags{*blockedFlags.emplace_back(std::make_unique<Flags>())};
    auto& callback{*callbacks.emplace_back(std::make_unique<BlockingCallback>())};
    AddDumbJob(flags, &callback, CJob::PRIORITY_LOW_PAUSABLE);
    ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));
  }

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_LOW_PAUSABLE);
  EXPECT_FALSE(poll(1000, [&flags]() { return flags.finished.load(); }));

  for (auto& callback : callbacks)
    callback->Release();

  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));
}

namespace
{
//! \brief What a KeyedJob did, shared by the jobs of a test
struct KeyedState
{
  std::atomic<bool> release{false};
  std::atomic<int> started{0};
  std::atomic<int> finished{0};
  std::atomic<int> destroyed{0};
  std::atomic<int> running{0};
  std::atomic<int> peak{0};
  std::atomic<bool> askCancel{false};
  std::atomic<int> toldToStop{0};
};

/*! \brief A job that equals those of the same key, and runs until it's released

 While KeyedState::askCancel is set it also ends when it's told to stop, but only after it's
 released, as a job that tidies up after itself.
 */
class KeyedJob : public CJob
{
public:
  KeyedJob(int key, KeyedState& state) : m_key(key), m_state(state) {}
  ~KeyedJob() override { ++m_state.destroyed; }

  const char* GetType() const override { return "KeyedJob"; }

  bool Equals(const CJob* job) const override
  {
    const auto* other{dynamic_cast<const KeyedJob*>(job)};
    return other && other->m_key == m_key;
  }

  bool DoWork() override
  {
    const int running{++m_state.running};
    if (running > m_state.peak)
      m_state.peak = running;
    ++m_state.started;

    bool told{false};
    while (!m_state.release)
    {
      if (!told && m_state.askCancel && ShouldCancel(0, 0))
      {
        told = true;
        ++m_state.toldToStop;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    --m_state.running;
    ++m_state.finished;
    return !told;
  }

private:
  const int m_key;
  KeyedState& m_state;
};

//! \brief Counts its calls, and runs a function of the test in each
class RecordingCallback : public IJobCallback
{
public:
  using Function = std::function<void(unsigned int, CJob*)>;

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    if (onComplete)
      onComplete(jobID, job);
    if (success)
      ++succeeded;
    ++completed;
  }

  void OnJobAbort(unsigned int jobID, CJob* job) override
  {
    if (onAbort)
      onAbort(jobID, job);
    ++aborted;
  }

  void OnJobProgress(unsigned int jobID, unsigned int, unsigned int, const CJob*) override
  {
    if (onProgress)
      onProgress(jobID, nullptr);
    ++progress;
  }

  Function onComplete;
  Function onAbort;
  Function onProgress;
  std::atomic<int> completed{0};
  std::atomic<int> succeeded{0};
  std::atomic<int> aborted{0};
  std::atomic<int> progress{0};
};

constexpr unsigned int NOT_YET{200};
} // namespace

TEST_F(TestJobManager, JobToldToStopStandsForNoOther)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  state.askCancel = true;
  RecordingCallback first;
  RecordingCallback second;

  const unsigned int cancelled{manager->AddJob(new KeyedJob(1, state), &first)};
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  manager->CancelJob(cancelled);
  ASSERT_TRUE(poll([&state]() { return state.toldToStop == 1; }));

  // It's another job, that waits for the work of the one that is stopping to be over
  const unsigned int added{manager->AddJob(new KeyedJob(1, state), &second)};
  EXPECT_NE(cancelled, added);
  EXPECT_FALSE(poll(NOT_YET, [&state]() { return state.started > 1; }));

  state.release = true;
  EXPECT_TRUE(poll([&second]() { return second.completed == 1; }));
  EXPECT_EQ(1, second.succeeded);
  EXPECT_EQ(0, first.completed);
  EXPECT_EQ(1, state.peak);
  EXPECT_TRUE(poll([&state]() { return state.destroyed == 2; }));
}

TEST_F(TestJobManager, CancelledJobNotToldToStopStandsForAnEqualOne)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  RecordingCallback first;
  RecordingCallback second;

  const unsigned int cancelled{manager->AddJob(new KeyedJob(1, state), &first)};
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  manager->CancelJob(cancelled);

  EXPECT_EQ(cancelled, manager->AddJob(new KeyedJob(1, state), &second));
  EXPECT_EQ(1, state.destroyed);

  state.release = true;
  EXPECT_TRUE(poll([&second]() { return second.completed == 1; }));
  EXPECT_EQ(1, second.succeeded);
  EXPECT_EQ(0, first.completed);
  EXPECT_EQ(1, state.started);
}

TEST_F(TestJobManager, EqualJobThatWaitedStartsWithOtherWorkersBusy)
{
  // The worker of the first may be kept by its callback
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  BlockingCallback blocking;
  RecordingCallback second;

  manager->AddJob(std::make_shared<KeyedJob>(1, state), &blocking, CJob::PRIORITY_NORMAL,
                  CJobManager::Duplicates::KEEP);
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  manager->AddJob(std::make_shared<KeyedJob>(1, state), &second, CJob::PRIORITY_NORMAL,
                  CJobManager::Duplicates::KEEP);
  EXPECT_FALSE(poll(NOT_YET, [&state]() { return state.started > 1; }));

  state.release = true;
  EXPECT_TRUE(poll([&second]() { return second.completed == 1; }));
  EXPECT_TRUE(poll([&blocking]() { return blocking.HasEntered(); }));
  EXPECT_EQ(1, state.peak);
  blocking.Release();
}

TEST_F(TestJobManager, SharedJobGoesOnForTheOthers)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  RecordingCallback leaves;
  RecordingCallback stays;

  // in progress
  const unsigned int id{manager->AddJob(new KeyedJob(1, state), &leaves)};
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  ASSERT_EQ(id, manager->AddJob(new KeyedJob(1, state), &stays));
  manager->CancelJob(id, &leaves);
  state.release = true;
  EXPECT_TRUE(poll([&stays]() { return stays.completed == 1; }));
  EXPECT_EQ(0, leaves.completed);

  // queued
  manager->PauseJobs();
  const unsigned int queued{
      manager->AddJob(new KeyedJob(2, state), &leaves, CJob::PRIORITY_LOW_PAUSABLE)};
  ASSERT_EQ(queued, manager->AddJob(new KeyedJob(2, state), &stays, CJob::PRIORITY_LOW_PAUSABLE));
  const int destroyed{state.destroyed};
  manager->CancelJob(queued, &leaves);
  EXPECT_EQ(destroyed, state.destroyed);
  manager->UnPauseJobs();
  EXPECT_TRUE(poll([&stays]() { return stays.completed == 2; }));
  EXPECT_EQ(0, leaves.completed);

  // and it's cancelled once nobody is left
  manager->PauseJobs();
  const unsigned int dropped{
      manager->AddJob(new KeyedJob(3, state), &leaves, CJob::PRIORITY_LOW_PAUSABLE)};
  const int before{state.destroyed};
  manager->CancelJob(dropped, &leaves);
  EXPECT_EQ(before + 1, state.destroyed);
  manager->UnPauseJobs();
}

TEST_F(TestJobManager, JobAskedForWithoutACallbackGoesOn)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  state.release = true;
  RecordingCallback leaves;

  manager->PauseJobs();
  const unsigned int id{
      manager->AddJob(new KeyedJob(1, state), nullptr, CJob::PRIORITY_LOW_PAUSABLE)};
  ASSERT_EQ(id, manager->AddJob(new KeyedJob(1, state), &leaves, CJob::PRIORITY_LOW_PAUSABLE));
  manager->CancelJob(id, &leaves);
  manager->UnPauseJobs();
  EXPECT_TRUE(poll([&state]() { return state.finished == 1; }));
}

TEST_F(TestJobManager, CancelJobLeavesNoCallbackToCall)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  RecordingCallback callbacks[2];
  std::atomic<int> entered{0};
  std::atomic<bool> release{false};
  for (auto& callback : callbacks)
  {
    callback.onComplete = [&entered, &release](unsigned int, CJob*)
    {
      ++entered;
      while (!release)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
  }

  const unsigned int id{manager->AddJob(new KeyedJob(1, state), &callbacks[0])};
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  ASSERT_EQ(id, manager->AddJob(new KeyedJob(1, state), &callbacks[1]));
  state.release = true;
  ASSERT_TRUE(poll([&entered]() { return entered == 1; }));

  manager->CancelJob(id);
  release = true;
  EXPECT_TRUE(poll([&state]() { return state.destroyed == 2; }));
  EXPECT_EQ(1, entered);
}

TEST_F(TestJobManager, RemoveCallbackWaitsForTheCallInProgress)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  const auto block = [&entered, &release](unsigned int, CJob*)
  {
    entered = true;
    while (!release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };

  for (const bool inProgress : {false, true})
  {
    entered = release = state.release = false;
    state.askCancel = inProgress;
    RecordingCallback callback;
    (inProgress ? callback.onProgress : callback.onComplete) = block;
    manager->AddJob(new KeyedJob(1, state), &callback);
    state.release = !inProgress;
    ASSERT_TRUE(poll([&entered]() { return entered.load(); }));

    auto removed{std::async(std::launch::async,
                            [&manager, &callback]() { manager->RemoveCallback(&callback); })};
    EXPECT_EQ(std::future_status::timeout, removed.wait_for(std::chrono::milliseconds(NOT_YET)));
    release = true;
    removed.get();

    const int calls{callback.progress + callback.completed};
    EXPECT_EQ(1, calls);
    state.release = true;
    EXPECT_TRUE(poll([&state]() { return state.destroyed == state.started; }));
    EXPECT_EQ(calls, callback.progress + callback.completed);
  }
}

TEST_F(TestJobManager, RemoveCallbackForgetsWhatTheCallInProgressAdds)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  state.release = true;
  RecordingCallback callback;
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};
  callback.onComplete = [&](unsigned int, CJob*)
  {
    entered = true;
    while (!release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    manager->AddJob(new KeyedJob(2, state), &callback, CJob::PRIORITY_LOW_PAUSABLE);
  };

  manager->PauseJobs();
  manager->AddJob(new KeyedJob(1, state), &callback);
  ASSERT_TRUE(poll([&entered]() { return entered.load(); }));
  auto removed{std::async(std::launch::async,
                          [&manager, &callback]() { manager->RemoveCallback(&callback); })};
  EXPECT_EQ(std::future_status::timeout, removed.wait_for(std::chrono::milliseconds(NOT_YET)));
  release = true;
  removed.get();

  EXPECT_TRUE(poll([&state]() { return state.destroyed == 2; }));
  manager->UnPauseJobs();
  EXPECT_EQ(1, state.started);
  EXPECT_EQ(1, callback.completed);
}

TEST_F(TestJobManager, CallbackMayRemoveItself)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  state.release = true;
  auto callback{std::make_unique<RecordingCallback>()};
  std::atomic<bool> gone{false};
  callback->onComplete = [&](unsigned int, CJob*) { manager->RemoveCallback(callback.get()); };
  manager->AddJob(new KeyedJob(1, state), callback.get());
  ASSERT_TRUE(poll([&callback]() { return callback->completed == 1; }));
  manager->RemoveCallback(callback.get());
  callback.reset();
  EXPECT_TRUE(poll([&state]() { return state.destroyed == 1; }));
}

TEST_F(TestJobManager, AbortIsToldWithoutTheLockOfTheManager)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  RecordingCallback running;
  RecordingCallback queued;

  // what another thread does meanwhile must not have to wait for the callback
  const auto askElsewhere = [&manager](unsigned int, CJob* job)
  {
    EXPECT_STREQ("KeyedJob", job->GetType());
    std::thread([&manager]() { EXPECT_FALSE(manager->IsRunning()); }).join();
  };
  queued.onAbort = askElsewhere;
  running.onAbort = [&](unsigned int id, CJob* job)
  {
    askElsewhere(id, job);
    // the job may end now, but isn't destroyed under the callback
    state.release = true;
    EXPECT_TRUE(poll([&state]() { return state.finished == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(NOT_YET));
    EXPECT_STREQ("KeyedJob", job->GetType());
    EXPECT_EQ(0, state.destroyed - queued.aborted);
  };

  manager->AddJob(new KeyedJob(1, state), &running);
  ASSERT_TRUE(poll([&state]() { return state.started == 1; }));
  manager->PauseJobs();
  manager->AddJob(new KeyedJob(2, state), &queued, CJob::PRIORITY_LOW_PAUSABLE);

  manager->CancelJobs();
  manager->UnPauseJobs();
  EXPECT_EQ(1, running.aborted);
  EXPECT_EQ(0, running.completed);
  EXPECT_EQ(1, queued.aborted);
  EXPECT_EQ(2, state.destroyed);
  EXPECT_EQ(1, state.started);
  manager->Restart();
}

TEST_F(TestJobManager, CallbackRemovedWhileOthersAreToldOfAnAbortIsNotCalled)
{
  const auto manager{CServiceBroker::GetJobManager()};
  KeyedState state;
  RecordingCallback first;
  auto second{std::make_unique<RecordingCallback>()};

  manager->PauseJobs();
  manager->AddJob(new KeyedJob(1, state), &first, CJob::PRIORITY_LOW_PAUSABLE);
  manager->AddJob(new KeyedJob(2, state), second.get(), CJob::PRIORITY_LOW_PAUSABLE);
  first.onAbort = [&](unsigned int, CJob*)
  {
    std::thread(
        [&]()
        {
          manager->RemoveCallback(second.get());
          EXPECT_EQ(0, second->aborted);
          second.reset();
        })
        .join();
  };

  manager->CancelJobs();
  manager->UnPauseJobs();
  EXPECT_EQ(1, first.aborted);
  EXPECT_EQ(2, state.destroyed);
  manager->Restart();
}

TEST_F(TestJobManager, CancelJobsWithJobsThatAddOthers)
{
  const auto manager{CServiceBroker::GetJobManager()};
  for (int round = 0; round < 20; ++round)
  {
    KeyedState state;
    state.release = true;
    RecordingCallback callback;
    std::atomic<int> key{0};
    std::atomic<int> accepted{0};
    const auto addAnother = [&](unsigned int, CJob*)
    {
      if (manager->AddJob(new KeyedJob(++key, state), &callback) != 0)
        ++accepted;
    };
    callback.onComplete = addAnother;
    callback.onAbort = addAnother;
    for (int i = 0; i < 4; ++i)
      addAnother(0, nullptr);

    ASSERT_TRUE(poll([&state]() { return state.finished > 20; }));
    manager->CancelJobs();

    // each was told of exactly once, and nothing is left
    EXPECT_EQ(accepted, callback.completed + callback.aborted);
    EXPECT_EQ(key, state.destroyed);
    manager->Restart();
  }
}
