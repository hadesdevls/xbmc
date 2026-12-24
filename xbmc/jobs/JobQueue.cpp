/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JobQueue.h"

#include "ServiceBroker.h"
#include "jobs/JobManager.h"

#include <algorithm>
#include <mutex>
#include <utility>

struct CJobQueue::JobFinder
{
  explicit JobFinder(const CJob* job) : m_job(job) {}
  bool operator()(const CJobPointer& jobPtr) const { return jobPtr.job.get() == m_job; }

  const CJob* m_job{nullptr};
};

CJobQueue::CJobQueue(bool lifo, unsigned int jobsAtOnce, CJob::PRIORITY priority)
  : m_jobsAtOnce(jobsAtOnce),
    m_priority(priority),
    m_lifo(lifo)
{
}

CJobQueue::~CJobQueue()
{
  CloseQueue();
}

void CJobQueue::CloseQueue()
{
  std::shared_ptr<CJobManager> jobManager;
  {
    std::unique_lock lock(m_section);
    m_closed = true;
    jobManager = m_jobManager.lock();
  }

  CancelJobs();

  if (jobManager)
    jobManager->RemoveCallback(this);
}

void CJobQueue::OnJobComplete(unsigned int jobID, bool success, CJob* job)
{
  OnJobNotify(job);
}

void CJobQueue::OnJobAbort(unsigned int jobID, CJob* job)
{
  OnJobNotify(job);
}

void CJobQueue::CancelJob(const CJob* job)
{
  CJobPointer cancelled;
  {
    std::unique_lock lock(m_section);
    const auto i = std::ranges::find_if(m_processing, JobFinder(job));
    if (i != m_processing.end())
    {
      cancelled = std::move(*i);
      m_processing.erase(i);
    }
    else
    {
      const auto j = std::ranges::find_if(m_jobQueue, JobFinder(job));
      if (j == m_jobQueue.end())
        return;
      cancelled = std::move(*j);
      m_jobQueue.erase(j);
    }
    UpdateIdleState();
  }
  CancelJob(cancelled);
}

void CJobQueue::CancelJob(const CJobPointer& job)
{
  if (job.id == 0)
    return;

  if (const std::shared_ptr<CJobManager> jobManager{CServiceBroker::GetJobManager()})
    jobManager->CancelJob(job.id, this);
}

bool CJobQueue::AddJob(CJob* job)
{
  CJobPointer newJob{std::shared_ptr<CJob>(job)};
  const auto jobMatcher = [job](const CJobPointer& jobPtr) { return jobPtr.job->Equals(job); };
  Jobs refused;
  {
    std::unique_lock lock(m_section);
    // check if we have this job already.  If so, we're done.
    if (m_closed || std::ranges::any_of(m_jobQueue, jobMatcher) ||
        std::ranges::any_of(m_processing, jobMatcher))
    {
      return false;
    }

    if (m_lifo)
      m_jobQueue.emplace_back(newJob);
    else
      m_jobQueue.emplace_front(newJob);

    refused = QueueNextJob();
  }

  // our caller is told of this one by what we return
  const bool added{std::erase(refused, newJob.job) == 0};
  AbortJobs(refused);
  return added;
}

void CJobQueue::AbortJobs(const Jobs& jobs)
{
  for (const auto& job : jobs)
    OnJobAbort(0, job.get());
}

void CJobQueue::OnJobNotify(const CJob* job)
{
  CJobPointer ended;
  Jobs refused;
  {
    std::unique_lock lock(m_section);

    // check if this job is in our processing list
    const auto it = std::ranges::find_if(m_processing, JobFinder(job));
    if (it != m_processing.end())
    {
      ended = std::move(*it);
      m_processing.erase(it);
    }

    // request a new job be queued
    refused = QueueNextJob();
  }
  AbortJobs(refused);
}

CJobQueue::Jobs CJobQueue::QueueNextJob()
{
  Jobs refused;
  if (!m_jobQueue.empty() && m_processing.size() < m_jobsAtOnce)
  {
    const std::shared_ptr<CJobManager> jobManager{CServiceBroker::GetJobManager()};
    m_jobManager = jobManager;

    while (!m_jobQueue.empty() && m_processing.size() < m_jobsAtOnce)
    {
      CJobPointer job{std::move(m_jobQueue.back())};
      m_jobQueue.pop_back();

      // jobs equal to one of this queue were turned down already, and only this very job says
      // when it ends
      if (jobManager)
        job.id = jobManager->AddJob(job.job, this, m_priority, CJobManager::Duplicates::KEEP);

      if (job.id > 0)
        m_processing.emplace_back(std::move(job));
      else
        refused.emplace_back(std::move(job.job));
    }
  }

  UpdateIdleState();
  return refused;
}

void CJobQueue::UpdateIdleState()
{
  if (m_jobQueue.empty() && m_processing.empty())
    m_idleEvent.Set();
  else
    m_idleEvent.Reset();
}

void CJobQueue::CancelJobs()
{
  Queue queued;
  Processing processing;
  {
    std::unique_lock lock(m_section);
    queued.swap(m_jobQueue);
    processing.swap(m_processing);
    UpdateIdleState();
  }

  for (const auto& job : processing)
    CancelJob(job);
}

bool CJobQueue::IsProcessing() const
{
  // What the queue holds is read under its own lock, the job manager asked outside it, so that
  // the two are never held at once
  const bool hasJobs{[this]
                     {
                       std::unique_lock lock(m_section);
                       return !m_processing.empty() || !m_jobQueue.empty();
                     }()};

  return hasJobs && CServiceBroker::GetJobManager()->IsRunning();
}

bool CJobQueue::WaitForCompletion(std::chrono::milliseconds timeout)
{
  return m_idleEvent.Wait(timeout);
}

bool CJobQueue::QueueEmpty() const
{
  std::unique_lock lock(m_section);
  return m_jobQueue.empty();
}
