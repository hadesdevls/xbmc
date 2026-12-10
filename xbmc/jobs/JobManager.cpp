/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JobManager.h"

#include "jobs/IJobCallback.h"
#include "threads/Thread.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

bool CJob::ShouldCancel(unsigned int progress, unsigned int total) const
{
  if (m_progressCallback)
    return m_progressCallback->OnJobProgress(progress, total, this);
  return false;
}

size_t CJob::GetPendingCallbackCount() const
{
  if (m_progressCallback)
    return m_progressCallback->GetPendingCallbackCount(this);
  return 0;
}

class CJobManager::CJobWorker : private CThread
{
public:
  explicit CJobWorker(CJobManager& manager) : CThread("JobWorker"), m_jobManager(manager)
  {
    Create(true); // start work immediately, and kill ourselves when we're done
  }

  ~CJobWorker() override
  {
    if (!IsAutoDelete())
      StopThread();
  }

  void Process() override
  {
    SetPriority(ThreadPriority::LOWEST);
    while (true)
    {
      // request an item from our manager (this call is blocking)
      CJob* job{m_jobManager.GetNextJob(this)};
      if (!job)
        break;

      bool success{false};
      try
      {
        success = job->DoWork();
      }
      catch (...)
      {
        CLog::LogF(LOGERROR, "Error processing job {}", job->GetType());
      }
      m_jobManager.OnJobComplete(success, job);
    }
  }

private:
  CJobManager& m_jobManager;
};

struct CJobManager::JobFinder
{
  explicit JobFinder(const CJob* job) : m_job(job) {}
  bool operator()(const CWorkItem& workItem) const { return workItem.GetJob() == m_job; }

  const CJob* m_job{nullptr};
};

bool CJobManager::IsRunning() const
{
  std::unique_lock lock(m_section);
  return m_running;
}

void CJobManager::Restart()
{
  std::unique_lock lock(m_section);

  if (m_running)
    throw std::logic_error("CJobManager already running");
  m_running = true;
}

void CJobManager::CancelJobs()
{
  std::unique_lock lock(m_section);
  m_running = false;

  // All are taken before any callback is called, as a callback of one may be what another waits for
  std::vector<Notifications::iterator> aborted;

  // clear any pending jobs
  for (auto& queue : m_jobQueue)
  {
    for (auto& wi : queue)
      aborted.emplace_back(m_notifications.insert(m_notifications.end(), {std::move(wi)}));
    queue.clear();
  }

  // cancel any callbacks on jobs still processing
  for (auto& wi : m_processing)
  {
    aborted.emplace_back(m_notifications.insert(m_notifications.end(), {wi}));
    wi.Cancel();
  }

  for (const auto& notification : aborted)
  {
    // the notification holds the job for as long as its callbacks are called
    Notify(lock, notification,
           [id = notification->item.GetId(), job = notification->item.GetJob()](
               IJobCallback* callback) { callback->OnJobAbort(id, job); });
  }

  // tell our workers to finish
  static constexpr auto TIME_TO_LOG{5s};
  const auto start{std::chrono::steady_clock::now()};
  bool logged{false};
  while (!m_workers.empty())
  {
    if (!logged && std::chrono::steady_clock::now() - start >= TIME_TO_LOG)
    {
      LogUnfinishedJobs();
      logged = true;
    }
    lock.unlock();
    m_jobEvent.Set();
    std::this_thread::yield(); // yield after setting the event to give the workers some time to die
    lock.lock();
  }

  if (logged)
    CLog::LogF(LOGINFO, "All jobs have ended");
}

void CJobManager::LogUnfinishedJobs() const
{
  for (const auto& wi : m_processing)
    CLog::LogF(LOGWARNING, "Still waiting for job {} ('{}')", wi.GetId(), wi.GetJob()->GetType());

  for (const auto& notification : m_notifications)
  {
    if (notification.active)
      CLog::LogF(LOGWARNING, "Still waiting for a callback of job {} ('{}')",
                 notification.item.GetId(), notification.item.GetJob()->GetType());
  }
}

unsigned int CJobManager::AddJob(CJob* job, IJobCallback* callback, CJob::PRIORITY priority)
{
  return AddJob(std::shared_ptr<CJob>(job), callback, priority, Duplicates::MERGE);
}

unsigned int CJobManager::AddJob(std::shared_ptr<CJob> job,
                                 IJobCallback* callback,
                                 CJob::PRIORITY priority,
                                 Duplicates duplicates)
{
  std::unique_lock lock(m_section);

  if (!m_running)
    return 0;

  if (duplicates == Duplicates::MERGE)
  {
    const auto isSame = [&job](const CWorkItem& wi)
    { return !wi.WasToldToStop() && wi.GetJob()->Equals(job.get()); };

    // Check if we have this job already in the queue - if so, add callback to existing job
    const auto it = std::ranges::find_if(m_jobQueue[priority], isSame);
    if (it != m_jobQueue[priority].end())
    {
      it->AddCallback(callback);
      return it->GetId();
    }

    // Check if an equal job is already processing - if so, add callback to it.
    // Note: Jobs that have moved to completion phase (removed from m_processing)
    // won't be found here, causing a new job to be created. This is intentional -
    // the completing job's results are about to be delivered to existing callbacks.
    // One that was cancelled, but has not been told yet, is as good as any other.
    const auto procIt = std::ranges::find_if(m_processing, isSame);
    if (procIt != m_processing.end())
    {
      procIt->AddCallback(callback);
      return procIt->GetId();
    }
  }

  // increment the job counter, ensuring 0 (invalid job) is never hit
  m_jobCounter++;
  if (m_jobCounter == 0)
    m_jobCounter++;

  // create a work item for this job
  const unsigned int id{m_jobCounter};
  m_jobQueue[priority].emplace_back(std::move(job), id, priority, callback);

  StartWorkers(priority);
  return id;
}

void CJobManager::CancelJob(unsigned int jobID)
{
  std::vector<CWorkItem> cancelled; // before the lock, as jobs aren't destroyed with it held
  std::unique_lock lock(m_section);

  const auto hasId = [jobID](const auto& wi) { return wi.GetId() == jobID; };

  // check whether we have this job in the queue
  for (auto& queue : m_jobQueue)
  {
    const auto i = std::ranges::find_if(queue, hasId);
    if (i != queue.end())
    {
      cancelled.emplace_back(std::move(*i));
      queue.erase(i);
      return;
    }
  }
  // or if we're processing it
  const auto it = std::ranges::find_if(m_processing, hasId);
  if (it != m_processing.end())
    it->Cancel(); // job is in progress, so only thing to do is to remove all callbacks

  // and those that are about to be called
  for (auto& notification : m_notifications)
  {
    if (notification.item.GetId() == jobID)
      notification.item.Cancel();
  }
}

void CJobManager::CancelJob(unsigned int jobID, const IJobCallback* callback)
{
  std::vector<CWorkItem> cancelled; // before the lock, as jobs aren't destroyed with it held
  std::unique_lock lock(m_section);

  const auto hasId = [jobID](const auto& wi) { return wi.GetId() == jobID; };

  for (auto& queue : m_jobQueue)
  {
    const auto i = std::ranges::find_if(queue, hasId);
    if (i != queue.end())
    {
      if (i->RemoveCallback(callback))
      {
        cancelled.emplace_back(std::move(*i));
        queue.erase(i);
      }
      return;
    }
  }

  const auto it = std::ranges::find_if(m_processing, hasId);
  if (it != m_processing.end())
    it->RemoveCallback(callback);

  for (auto& notification : m_notifications)
  {
    if (notification.item.GetId() == jobID)
      notification.item.RemoveCallback(callback);
  }
}

void CJobManager::RemoveCallback(const IJobCallback* callback)
{
  std::vector<CWorkItem> cancelled; // before the lock, as jobs aren't destroyed with it held
  std::unique_lock lock(m_section);

  while (true)
  {
    for (auto& queue : m_jobQueue)
    {
      for (auto it = queue.begin(); it != queue.end();)
      {
        if (it->RemoveCallback(callback))
        {
          cancelled.emplace_back(std::move(*it));
          it = queue.erase(it);
        }
        else
          ++it;
      }
    }

    for (auto& wi : m_processing)
      wi.RemoveCallback(callback);

    for (auto& notification : m_notifications)
      notification.item.RemoveCallback(callback);

    // A callback that forgets itself is on this thread. Any other may add a job of its own before
    // it returns.
    if (std::ranges::none_of(m_notifications,
                             [callback](const CNotification& notification)
                             {
                               return notification.active == callback &&
                                      notification.thread != std::this_thread::get_id();
                             }))
      return;

    m_notified.wait(lock);
  }
}

template<typename Call>
void CJobManager::Notify(std::unique_lock<CCriticalSection>& lock,
                         Notifications::iterator notification,
                         Call call)
{
  while (IJobCallback* callback = notification->item.PopCallback())
  {
    notification->active = callback;
    notification->thread = std::this_thread::get_id();
    lock.unlock(); // leave section prior to call
    try
    {
      call(callback);
    }
    catch (...)
    {
      CLog::LogF(LOGERROR, "Error processing job {}", notification->item.GetJob()->GetType());
    }
    lock.lock();
    notification->active = nullptr;
    m_notified.notifyAll();
  }

  // this may be the last to hold the job, which isn't destroyed with the lock held
  Notifications done;
  done.splice(done.end(), m_notifications, notification);
  lock.unlock();
  done.clear();
  lock.lock();
}

void CJobManager::StartWorkers(CJob::PRIORITY priority)
{
  std::unique_lock lock(m_section);

  // check how many free threads we have
  if (!CanStart(priority))
    return;

  // Workers neither running a job nor in its callbacks (ie waiting for one, or between jobs and
  // about to ask for the next)
  const size_t busy{GetBusyCount()};
  const size_t free{m_workers.size() > busy ? m_workers.size() - busy : 0};

  // Each job already waiting has a claim on those ahead of this one
  const size_t wanted{std::min<size_t>(CountQueuedJobs(), GetMaxWorkers(priority))};

  // Do we have any sleeping threads?
  if (free >= wanted)
  {
    m_jobEvent.Set();
    return;
  }

  // Everyone is busy - we need more workers
  m_workers.emplace_back(new CJobWorker(*this));
}

size_t CJobManager::CountQueuedJobs() const
{
  size_t queued{0};
  for (unsigned int priority = CJob::PRIORITY_LOW_PAUSABLE; priority <= CJob::PRIORITY_DEDICATED;
       ++priority)
  {
    // Nothing takes these until playback stops, so a worker made for one would only sit waiting
    if (priority == CJob::PRIORITY_LOW_PAUSABLE && m_pauseJobs)
      continue;

    queued += m_jobQueue[priority].size();
  }
  return queued;
}

CJob* CJobManager::PopJob()
{
  std::unique_lock lock(m_section);
  for (int priority = CJob::PRIORITY_DEDICATED; priority >= CJob::PRIORITY_LOW_PAUSABLE; --priority)
  {
    // Check whether we're pausing pausable jobs
    if (priority == CJob::PRIORITY_LOW_PAUSABLE && m_pauseJobs)
      continue;

    auto& queue{m_jobQueue[priority]};
    if (!queue.empty() && CanStart(CJob::PRIORITY(priority)))
    {
      // the first whose work isn't being done already, by an equal job that was cancelled or that
      // someone else asked for
      const auto it{std::ranges::find_if(
          queue,
          [this](const CWorkItem& queued)
          {
            return std::ranges::none_of(m_processing, [&queued](const CWorkItem& processing)
                                        { return processing.GetJob()->Equals(queued.GetJob()); });
          })};
      if (it == queue.end())
        continue;

      // add to the processing vector and take it off the queue
      CJob* job{m_processing.emplace_back(std::move(*it)).GetJob()};
      queue.erase(it);
      job->SetProgressCallback(this);
      return job;
    }
  }
  return nullptr;
}

void CJobManager::PauseJobs()
{
  std::unique_lock lock(m_section);
  m_pauseJobs = true;
}

bool CJobManager::ArePausableJobsPaused() const
{
  std::unique_lock lock(m_section);
  return m_pauseJobs;
}

void CJobManager::UnPauseJobs()
{
  std::unique_lock lock(m_section);
  m_pauseJobs = false;

  // Hades: not where nothing is queued. CApplication::ProcessSlow() calls this every 500 ms while
  // no video plays, and with an empty queue StartWorkers() only set m_jobEvent: every idle worker
  // woke twice a second for nothing, and none of them ever reached the 30 s without a job that
  // ends it (GetNextJob()).
  if (CountQueuedJobs() == 0)
    return;

  // Nothing was made to run what was queued while paused, so it would sit until something else
  // was asked for
  StartWorkers(CJob::PRIORITY_LOW_PAUSABLE);
}

bool CJobManager::IsProcessing(const CJob::PRIORITY& priority) const
{
  std::unique_lock lock(m_section);

  if (m_pauseJobs && priority == CJob::PRIORITY::PRIORITY_LOW_PAUSABLE)
    return false;

  return std::ranges::any_of(m_processing,
                             [priority](const auto& wi) { return wi.GetPriority() == priority; });
}

int CJobManager::IsProcessing(const std::string& type) const
{
  std::unique_lock lock(m_section);

  return static_cast<int>(std::ranges::count_if(
      m_processing,
      [this, &type](const auto& wi)
      {
        return (!m_pauseJobs || wi.GetPriority() != CJob::PRIORITY::PRIORITY_LOW_PAUSABLE) &&
               (std::string(wi.GetJob()->GetType()) == type);
      }));
}

CJob* CJobManager::GetNextJob(const CJobWorker* worker)
{
  std::unique_lock lock(m_section);
  while (m_running)
  {
    // grab a job off the queue if we have one
    CJob* job = PopJob();
    if (job)
      return job;
    // no jobs are left - sleep for 30 seconds to allow new jobs to come in
    lock.unlock();
    bool newJob = m_jobEvent.Wait(30000ms);
    lock.lock();
    if (!newJob)
      break;
  }
  // ensure no jobs have come in during the period after
  // timeout and before we held the lock
  CJob* job{PopJob()};

  // Under the same lock, so that StartWorkers() never counts an exiting worker as free
  if (!job)
    RemoveWorker(worker);
  return job;
}

bool CJobManager::OnJobProgress(unsigned int progress, unsigned int total, const CJob* job)
{
  std::unique_lock lock(m_section);
  // find the job in the processing queue, and check whether it's cancelled (no callbacks)
  const auto i = std::ranges::find_if(m_processing, JobFinder(job));
  if (i == m_processing.end())
    return true; // couldn't find the job

  if (i->GetCallbacks().empty())
  {
    i->SetToldToStop();
    return true;
  }

  Notify(lock, m_notifications.insert(m_notifications.end(), {*i}),
         [id = i->GetId(), progress, total, job](IJobCallback* callback)
         { callback->OnJobProgress(id, progress, total, job); });
  return false;
}

void CJobManager::OnJobComplete(bool success, CJob* job)
{
  std::unique_lock lock(m_section);
  const auto i = std::ranges::find_if(m_processing, JobFinder(job));
  if (i == m_processing.end())
    return;

  // Move work item out of m_processing to avoid iterator invalidation
  // when another thread modifies m_processing during callback execution
  const auto notification{
      m_notifications.insert(m_notifications.end(), {std::move(*i), /*completion=*/true})};
  m_processing.erase(i);

  const unsigned int id{notification->item.GetId()};
  const CJob::PRIORITY priority{notification->item.GetPriority()};
  ++m_completing[priority];

  // An equal job may have been waiting for the work of this one to be over. This worker can't say
  // when it's going to be free to take it.
  for (unsigned int queuePriority = CJob::PRIORITY_LOW_PAUSABLE;
       queuePriority <= CJob::PRIORITY_DEDICATED; ++queuePriority)
  {
    if (std::ranges::any_of(m_jobQueue[queuePriority],
                            [job](const CWorkItem& wi) { return job->Equals(wi.GetJob()); }))
      StartWorkers(CJob::PRIORITY(queuePriority));
  }

  Notify(lock, notification,
         [id, success, job](IJobCallback* callback) { callback->OnJobComplete(id, success, job); });

  --m_completing[priority];
}

size_t CJobManager::GetPendingCallbackCount(const CJob* job) const
{
  std::unique_lock lock(m_section);

  // The last callback (count == 1) doesn't need to copy since it's the sole owner.
  const auto it = std::ranges::find_if(
      m_notifications, [job](const CNotification& notification)
      { return notification.completion && notification.item.GetJob() == job; });
  if (it == m_notifications.end())
    return 0;
  return it->item.GetCallbacks().size() + (it->active ? 1 : 0);
}

void CJobManager::RemoveWorker(const CJobWorker* worker)
{
  std::unique_lock lock(m_section);
  // remove our worker
  const auto i = std::ranges::find(m_workers, worker);
  if (i != m_workers.cend())
    m_workers.erase(i); // workers auto-delete
}

unsigned int CJobManager::GetMaxWorkers(CJob::PRIORITY priority)
{
  if (priority == CJob::PRIORITY_DEDICATED)
    return 10000; // A large number..
  if (priority == CJob::PRIORITY_LOW_PAUSABLE)
    return GetMaxPausableWorkers();
  if (priority == CJob::PRIORITY_FETCH)
    return GetMaxFetchWorkers();

  static const unsigned int max_workers = 5;
  return max_workers - (CJob::PRIORITY_HIGH - priority);
}

unsigned int CJobManager::GetMaxPausableWorkers()
{
  // PRIORITY_LOW_PAUSABLE work waits on a source rather than on a core
  constexpr unsigned int SOURCE_REQUEST_LIMIT{4};
  constexpr unsigned int SMALL_DEVICE_LIMIT{2};

  // hardware_concurrency() rather than CCPUInfo, to keep the job manager free of the service
  // broker. It reports 0 when it cannot tell, which counts as "not many".
  return std::thread::hardware_concurrency() >= 4 ? SOURCE_REQUEST_LIMIT : SMALL_DEVICE_LIMIT;
}

unsigned int CJobManager::GetMaxFetchWorkers()
{
  return GetMaxWorkers(CJob::PRIORITY_NORMAL);
}

bool CJobManager::CanStart(CJob::PRIORITY priority) const
{
  // PRIORITY_LOW_PAUSABLE is background work that spends its time waiting on a source rather than
  // on a core. Currently only used for texture cache.
  // Hades: and so is PRIORITY_FETCH, for what is on screen (an image of the GUI that is not cached
  // yet). Each is counted against its own allowance alone, running or in its callbacks.
  size_t pausable{m_completing[CJob::PRIORITY_LOW_PAUSABLE]};
  size_t fetching{m_completing[CJob::PRIORITY_FETCH]};
  for (const CWorkItem& item : m_processing)
  {
    if (item.GetPriority() == CJob::PRIORITY_LOW_PAUSABLE)
      ++pausable;
    else if (item.GetPriority() == CJob::PRIORITY_FETCH)
      ++fetching;
  }

  if (priority == CJob::PRIORITY_LOW_PAUSABLE)
    return pausable < GetMaxWorkers(priority);
  if (priority == CJob::PRIORITY_FETCH)
    return fetching < GetMaxWorkers(priority);

  return GetBusyCount() - pausable - fetching < GetMaxWorkers(priority);
}

size_t CJobManager::GetBusyCount() const
{
  return std::accumulate(m_completing.begin(), m_completing.end(), m_processing.size());
}
