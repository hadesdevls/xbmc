/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/IJobCallback.h"
#include "jobs/Job.h"
#include "jobs/LambdaJob.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <chrono>
#include <memory>
#include <queue>
#include <vector>

class CJobManager;

/*!
 \ingroup jobs
 \brief Job Queue class to handle a queue of unique jobs to be processed sequentially

 Holds a queue of jobs to be processed sequentially, either first in,first out
 or last in, first out.  Jobs are unique, so queueing multiple copies of the same job
 (based on result of virtual CJob::Equals()) will not add additional jobs.

 Classes should subclass this class and override OnJobCallback should they require
 information from the job.

 A job belongs to the queue until it's given to the job manager, and to both from then on. The
 manager runs the very job that it's given, and isn't asked to take an equal one in its place, as
 that would leave the queue waiting for a job that nobody runs. Every job that AddJob() accepts
 ends in one call of OnJobComplete() or OnJobAbort(), unless it's cancelled.

 The lock of the queue may be held while taking the one of the job manager, never the other way
 round, and no job is destroyed with it held.

 \sa CJob and IJobCallback
 */
class CJobQueue : public IJobCallback
{
public:
  /*!
   \brief CJobQueue constructor
   \param lifo whether the queue should be processed last in first out or first in first out.  Defaults to false (first in first out)
   \param jobsAtOnce number of jobs at once to process.  Defaults to 1.
   \param priority priority of this queue.
   \sa CJob
   */
  explicit CJobQueue(bool lifo = false,
                     unsigned int jobsAtOnce = 1,
                     CJob::PRIORITY priority = CJob::PRIORITY_LOW);

  /*!
   \brief CJobQueue destructor
   Cancels any in-process jobs, and destroys the job queue. By then a class derived from this one
   is already gone: one that overrides a callback and can be destroyed while jobs run must call
   CloseQueue() in its own destructor.
   \sa CJob, CloseQueue()
   */
  ~CJobQueue() override;

  /*!
   \brief Add a job to the queue
   On completion of the job, destruction of the job queue or in case the job could not be added successfully, the CJob object will be destroyed.
   \param job a pointer to the job to add. The job should be subclassed from CJob.
   \return True if the job was added successfully, false otherwise.
   In case of failure, the passed CJob object will be deleted before returning from this method.
   \sa CJob
   */
  bool AddJob(CJob* job);

  /*!
   \brief Add a function f to this job queue
   */
  template<typename F>
  void Submit(F&& f)
  {
    AddJob(new CLambdaJob<F>(std::forward<F>(f)));
  }

  /*!
   \brief Cancel a job in the queue
   Cancels a job in the queue. Any job currently being processed may complete after this
   call has completed, but OnJobComplete will not be performed. If the job is only queued
   then it will be removed from the queue and deleted.
   \param job a pointer to the job to cancel. The job should be subclassed from CJob.
   \sa CJob
   */
  void CancelJob(const CJob* job);

  /*!
   \brief Cancel all jobs in the queue
   Removes all jobs from the queue. Any job currently being processed may complete after this
   call has completed, but OnJobComplete will not be performed.
   \sa CJob
   */
  void CancelJobs();

  /*!
   \brief Check whether the queue is processing a job
   */
  bool IsProcessing() const;

  /*!
   \brief Wait for every job added to this queue to finish

   Returns as soon as nothing is queued or in progress, so a queue that was already idle returns
   at once. Note that a queue whose priority is currently suspended will not drain: callers should
   treat a timeout as a reason to check, rather than as a reason to keep waiting.

   \param timeout how long to wait for
   \return true if the queue is now idle, false if it timed out first
   \sa IsProcessing
   */
  bool WaitForCompletion(std::chrono::milliseconds timeout);

  /*!
   \brief The callback used when a job completes.

   CJobQueue implementation will cleanup the internal processing queue and then queue the next
   job at the job manager, if any.

   \param jobID the unique id of the job (as retrieved from CJobManager::AddJob)
   \param success the result from the DoWork call
   \param job the job that has been processed.
   \sa CJobManager, IJobCallback and CJob
   */
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override;

  /*!
   \brief The callback used when a job will be aborted.

   CJobQueue implementation will cleanup the internal processing queue and then queue the next
   job at the job manager, if any.

   \param jobID the unique id of the job (as retrieved from CJobManager::AddJob)
   \param job the job that has been aborted.
   \sa CJobManager, IJobCallback and CJob
   */
  void OnJobAbort(unsigned int jobID, CJob* job) override;

protected:
  /*!
   \brief Cancel all jobs, and wait until no callback of this queue is being called
   No job is accepted any more, and no callback is called once this returns. The caller must hold
   no lock that the callbacks take.
   \sa CJobManager::RemoveCallback()
   */
  void CloseQueue();

  /*!
   \brief Returns if we still have jobs waiting to be processed
   NOTE: This function does not take into account the jobs that are currently processing
   */
  bool QueueEmpty() const;

private:
  using Jobs = std::vector<std::shared_ptr<CJob>>;

  struct JobFinder;

  struct CJobPointer
  {
    std::shared_ptr<CJob> job;
    unsigned int id{0}; //!< of the job manager, once it has the job
  };

  void OnJobNotify(const CJob* job);

  /*! \brief Give the job manager as many jobs as it may have at once
   Call with m_section held.
   \return the jobs that the job manager refused, that are no longer in the queue
   */
  [[nodiscard]] Jobs QueueNextJob();

  /*! \brief Tell that jobs were refused by the job manager
   Call without m_section held.
   */
  void AbortJobs(const Jobs& jobs);

  /*! \brief Tell the job manager that this queue doesn't wait for a job any more
   Call without m_section held, as it may destroy the job.
   */
  void CancelJob(const CJobPointer& job);

  /*! \brief Match the idle event to what the queue holds

   Call with m_section held, from anywhere either container changes: a job can leave the queue
   without finishing - cancelled, or refused by the job manager - and something waiting on the
   queue draining still needs to be told.

   \sa WaitForCompletion
   */
  void UpdateIdleState();

  using Queue = std::deque<CJobPointer>;
  using Processing = std::vector<CJobPointer>;
  Queue m_jobQueue;
  Processing m_processing;

  //! Set whenever nothing is queued or in progress
  CEvent m_idleEvent{true, true};

  unsigned int m_jobsAtOnce{1};
  CJob::PRIORITY m_priority{CJob::PRIORITY::PRIORITY_LOW};
  mutable CCriticalSection m_section;
  bool m_lifo{false};
  bool m_closed{false};
  std::weak_ptr<CJobManager> m_jobManager; //!< the one that was given the jobs
};
