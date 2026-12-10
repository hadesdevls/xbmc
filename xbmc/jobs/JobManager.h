/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/Job.h"
#include "jobs/LambdaJob.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <algorithm>
#include <array>
#include <list>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

class IJobCallback;

/*!
 \ingroup jobs
 \brief Job Manager class for scheduling asynchronous jobs.

 Controls asynchronous job execution, by allowing clients to add and cancel jobs.
 Should be accessed via CServiceBroker::GetJobManager().  Jobs are allocated based
 on priority levels.  Lower priority jobs are executed only if there are sufficient
 spare worker threads free to allow for higher priority jobs that may arise.

 No job and no callback is called, and no job is destroyed, with the lock of the manager held, so
 that lock may be taken with any other held. Only the comparison of two jobs, CJob::Equals(), is
 called with it: it must take no lock.

 A job is started once no equal job is being worked on, so that work that was cancelled and asked
 for again never runs twice at once.

 \sa CJob and IJobCallback
 */
class CJobManager final
{
public:
  CJobManager() = default;

  /*!
   \brief What to do with a job that equals one already queued or in progress.
   \sa AddJob()
   */
  enum class Duplicates
  {
    MERGE, //!< the job that is there stands for both, and tells both callbacks
    KEEP, //!< the new job is run as well, once the other has been worked on
  };

  /*!
   \brief Returns whether the job manager is currently running.
   \return True if the job manager is running and able to process jobs, false if it has been stopped or not started.
   The method will return false after the job manager has been shut down or before it has been started.
   \sa CJob
   */
  bool IsRunning() const;

  /*!
   \brief Add a job to the threaded job manager.
   On completion or abort of the job or in case the job could not be added successfully, the CJob object will be destroyed.
   \param job a pointer to the job to add. The job should be subclassed from CJob
   \param callback a pointer to an IJobCallback instance to receive job progress and completion notices.
   \param priority the priority that this job should run at.
   \return On success, a unique identifier for this job, to be used with other interaction, 0 otherwise.
   In case of failure, the passed CJob object will be deleted before returning from this method.
   \sa CJob, IJobCallback, CancelJob()
   */
  unsigned int AddJob(CJob* job,
                      IJobCallback* callback,
                      CJob::PRIORITY priority = CJob::PRIORITY_LOW);

  /*!
   \brief Add a job that the caller holds too to the threaded job manager.
   \param job the job to add.
   \param callback a pointer to an IJobCallback instance to receive job progress and completion notices.
   \param priority the priority that this job should run at.
   \param duplicates what to do if an equal job is already queued or in progress. With
                     Duplicates::KEEP the notices are always about this very job.
   \return On success, a unique identifier for this job, to be used with other interaction, 0 otherwise.
   \sa CJob, IJobCallback, CancelJob()
   */
  unsigned int AddJob(std::shared_ptr<CJob> job,
                      IJobCallback* callback,
                      CJob::PRIORITY priority,
                      Duplicates duplicates);

  /*!
   \brief Add a function f to this job manager for asynchronous execution.
   \param f the function to add.
   \param priority the priority that this job should run at.
   \sa CJob, AddJob()
   */
  template<typename F>
  void Submit(F f, CJob::PRIORITY priority = CJob::PRIORITY_LOW)
  {
    AddJob(new CLambdaJob<F>(std::move(f)), nullptr, priority);
  }

  /*!
   \brief Add a function f to this job manager for asynchronous execution.
   \param f the function to add.
   \param callback a pointer to an IJobCallback instance to receive job progress and completion notices.
   \param priority the priority that this job should run at.
   \sa CJob, IJobCallback, AddJob()
   */
  template<typename F>
  void Submit(F f, IJobCallback* callback, CJob::PRIORITY priority = CJob::PRIORITY_LOW)
  {
    AddJob(new CLambdaJob<F>(std::move(f)), callback, priority);
  }

  /*!
   \brief Cancel a job with the given id, for everyone who asked for it.
   No callback is called for it once this returns, except one that was already being called.
   \param jobID the id of the job to cancel, retrieved previously from AddJob()
   \sa AddJob()
   */
  void CancelJob(unsigned int jobID);

  /*!
   \brief Stop waiting for a job with the given id.
   An equal job asked for by others is a single one for them all: it goes on for the others, and is
   cancelled if there are none. The callback isn't called for it once this returns, except if it was
   already being called.
   \param jobID the id of the job, retrieved previously from AddJob()
   \param callback the callback given to AddJob()
   \sa AddJob(), RemoveCallback()
   */
  void CancelJob(unsigned int jobID, const IJobCallback* callback);

  /*!
   \brief Forget a callback that is about to be destroyed.
   As CancelJob() for every job of the callback. It then waits until a call to it in progress on
   another thread, if any, has returned: nothing calls the callback once this returns, as long as
   its owner doesn't give it to AddJob() again.

   A callback must do this before anything that its functions use is destroyed, which for a class
   that others derive from means in the destructor of the most derived one. The caller must hold no
   lock that those functions take, nor one that a thread holds while it waits for them.
   \param callback the callback to forget
   \sa AddJob(), CancelJob()
   */
  void RemoveCallback(const IJobCallback* callback);

  /*!
   \brief Cancel all remaining jobs, preparing for shutdown
   Should be called prior to destroying any objects that may be being used as callbacks
   \sa CancelJob(), AddJob()
   */
  void CancelJobs();

  /*!
   \brief Re-start accepting jobs again
   Called after calling CancelJobs() to allow this manager to accept more jobs
   \throws std::logic_error if the manager was not previously cancelled
   \sa CancelJobs()
   */
  void Restart();

  /*!
   \brief Checks to see if any jobs of a specific type are currently processing.
   \param type Job type to search for
   \return Number of matching jobs
   */
  int IsProcessing(const std::string& type) const;

  /*!
   \brief Suspends queueing of jobs with priority PRIORITY_LOW_PAUSABLE until unpaused
   Useful to (for ex) stop queuing thumb jobs during video start/playback.
   Does not affect currently processing jobs, use IsProcessing to see if any need to be waited on
   \sa UnPauseJobs()
   */
  void PauseJobs();

  /*!
   \brief Resumes queueing of (previously paused) jobs with priority PRIORITY_LOW_PAUSABLE
   \sa PauseJobs()
   */
  void UnPauseJobs();

  /*! \brief Whether jobs of priority PRIORITY_LOW_PAUSABLE are currently suspended
   \sa PauseJobs, UnPauseJobs
   */
  bool ArePausableJobsPaused() const;

  /*! \brief Maximum jobs to run at once at PRIORITY_LOW_PAUSABLE

   \return the limit
   \sa CJobQueue
   */
  static unsigned int GetMaxPausableWorkers();

  /*! \brief Hades: maximum jobs to run at once at PRIORITY_FETCH

   As many as PRIORITY_NORMAL has, where this work was done before it had an allowance of its own:
   the same number of fetches at once.
   \return the limit
   */
  static unsigned int GetMaxFetchWorkers();

  /*!
   \brief Checks to see if any jobs with specific priority are currently processing.
   \param priority to search for
   \return true if processing jobs, else returns false
   */
  bool IsProcessing(const CJob::PRIORITY& priority) const;

  /*!
   \brief Callback from CJobWorker after a job has completed.
   Calls IJobCallback::OnJobComplete(), and then destroys job.
   \param job a pointer to the calling subclassed CJob instance.
   \param success the result from the DoWork call
   \sa IJobCallback, CJob
   */
  void OnJobComplete(bool success, CJob* job);

  /*!
   \brief Callback from CJob to report progress and check for cancellation.
   Checks for cancellation, and calls IJobCallback::OnJobProgress().
   \param progress amount of processing performed to date, out of total.
   \param total total amount of processing.
   \param job pointer to the calling subclassed CJob instance.
   \return true if the job has been cancelled, else returns false.
   \sa IJobCallback, CJob
   */
  bool OnJobProgress(unsigned int progress, unsigned int total, const CJob* job);

  /*!
   \brief Get the number of pending callbacks for a job during completion.
   \param job pointer to the job to check.
   \return number of callbacks still waiting to be notified, 0 if job is not in completion phase.
   \sa CJob::IsShared()
   */
  size_t GetPendingCallbackCount(const CJob* job) const;

private:
  CJobManager(const CJobManager&) = delete;
  CJobManager const& operator=(CJobManager const&) = delete;

  class CJobWorker;
  struct JobFinder;

  /*!
   \brief Get a new job to process. Blocks until a new job is available, or a timeout has occurred.
   \param worker the worker asking, removed from the workers when there is no job for it.
   \sa CJob
   */
  CJob* GetNextJob(const CJobWorker* worker);

  class CWorkItem
  {
  public:
    CWorkItem(std::shared_ptr<CJob> job,
              unsigned int id,
              CJob::PRIORITY priority,
              IJobCallback* callback)
      : m_job(std::move(job)),
        m_id(id),
        m_priority(priority)
    {
      AddCallback(callback);
    }

    void Cancel()
    {
      m_callbacks.clear();
      m_anonymous = false;
    }
    CJob* GetJob() const { return m_job.get(); }
    unsigned int GetId() const { return m_id; }
    const std::vector<IJobCallback*>& GetCallbacks() const { return m_callbacks; }
    void AddCallback(IJobCallback* callback)
    {
      if (!callback)
        m_anonymous = true;
      else if (std::ranges::find(m_callbacks, callback) == m_callbacks.end())
        m_callbacks.push_back(callback);
    }
    /*! \return whether the callback was the last one waiting for this job */
    bool RemoveCallback(const IJobCallback* callback)
    {
      return std::erase(m_callbacks, callback) > 0 && m_callbacks.empty() && !m_anonymous;
    }
    IJobCallback* PopCallback()
    {
      if (m_callbacks.empty())
        return nullptr;
      IJobCallback* callback = m_callbacks.back();
      m_callbacks.pop_back();
      return callback;
    }
    CJob::PRIORITY GetPriority() const { return m_priority; }

    //! A job that was told to stop may have left its work half done, so it stands for no other
    void SetToldToStop() { m_toldToStop = true; }
    bool WasToldToStop() const { return m_toldToStop; }

  private:
    std::shared_ptr<CJob> m_job;
    unsigned int m_id{0};
    std::vector<IJobCallback*> m_callbacks;
    bool m_anonymous{false}; //!< someone asked for this job without a callback
    bool m_toldToStop{false};
    CJob::PRIORITY m_priority{CJob::PRIORITY::PRIORITY_LOW};
  };

  //! Callbacks being told something of a job
  struct CNotification
  {
    CWorkItem item; //!< the job, and the callbacks still to be told
    bool completion{false}; //!< whether they are told that the job is complete
    const IJobCallback* active{nullptr}; //!< the callback being called
    std::thread::id thread{}; //!< where it is being called
  };
  using Notifications = std::list<CNotification>;

  /*! \brief Call a function for each callback of a notification, without the lock, and drop it
   \param lock the lock of m_section, held on entry and on return
   \param notification the notification
   \param call the function, that takes the callback
   */
  template<typename Call>
  void Notify(std::unique_lock<CCriticalSection>& lock,
              Notifications::iterator notification,
              Call call);

  /*! \brief Pop a job off the job queue and add to the processing queue ready to process
   \return the job to process, nullptr if no jobs are available
   */
  CJob* PopJob();

  /*! \brief Workers that are unavailable: running a job, or still in its callbacks.
   Must be called with m_section held.
   */
  size_t GetBusyCount() const;

  void StartWorkers(CJob::PRIORITY priority);
  void RemoveWorker(const CJobWorker* worker);

  /*! \brief Number of workers available to a priority
   Each level leaves headroom for the ones above it, so that a busy background never stops
   higher-priority work from starting. PRIORITY_LOW_PAUSABLE and PRIORITY_FETCH have allowances of
   their own, which no other level counts.
   */
  static unsigned int GetMaxWorkers(CJob::PRIORITY priority);

  /*! \brief How many jobs are waiting to be picked up
   Excludes those of a priority that is currently suspended, as nothing will take them.
   \return the count, across every priority
   */
  size_t CountQueuedJobs() const;

  /*! \brief Whether another job of this priority may start now
   \param priority priority of the job wanting to start
   \return true if there is room for it
   */
  bool CanStart(CJob::PRIORITY priority) const;

  unsigned int m_jobCounter{0};

  /*! \brief Log the jobs that CancelJobs() is waiting for
   Must be called with m_section held.
   */
  void LogUnfinishedJobs() const;

  using JobQueue = std::deque<CWorkItem>;
  using Processing = std::vector<CWorkItem>;
  using Workers = std::vector<CJobWorker*>;

  std::array<JobQueue, CJob::PRIORITY_DEDICATED + 1> m_jobQueue;
  bool m_pauseJobs{false};
  Processing m_processing;
  // Jobs out of m_processing whose callbacks are still running, by priority
  std::array<size_t, CJob::PRIORITY_DEDICATED + 1> m_completing{};
  Workers m_workers;

  mutable CCriticalSection m_section;
  CEvent m_jobEvent;
  bool m_running{true};

  Notifications m_notifications;
  XbmcThreads::ConditionVariable m_notified; //!< a callback of m_notifications has returned
};
