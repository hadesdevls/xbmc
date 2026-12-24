/*
 *  Copyright (C) 2015-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/IJobCallback.h"
#include "powermanagement/PowerState.h"
#include "settings/lib/ISettingCallback.h"
#include "threads/CriticalSection.h"
#include "threads/Timer.h"
#include "utils/EventStream.h"

#include <memory>
#include <vector>

class CDateTime;

namespace ADDON
{

class CAddonMgr;

class CRepository;
using RepositoryPtr = std::shared_ptr<CRepository>;

class CRepositoryUpdateJob;

class CRepositoryUpdater : private IJobCallback, public ISettingCallback, public CPowerState
{
public:
  explicit CRepositoryUpdater(CAddonMgr& addonMgr);
  ~CRepositoryUpdater() override;

  void Start();

  /**
   * Check a single repository for updates.
   */
  void CheckForUpdates(const ADDON::RepositoryPtr& repo, bool showProgress=false);

  /**
   * Check all repositories for updates.
   */
  bool CheckForUpdates(bool showProgress=false);

  /**
   * Wait for any pending/in-progress updates to complete.
   */
  void Await();

  enum class UpdateScheduleType
  {
    /*! Update should be scheduled as the first update after application start or setting change. */
    First,
    /*! Update should be scheduled as a regular update during application runtime. */
    Regular
  };

  /**
   * Schedule an automatic update to run based on settings and previous update
   * times. May be called when there are external changes this updater must know
   * about. Any previously scheduled update will be cancelled.
   */
  void ScheduleUpdate(UpdateScheduleType scheduleType);

  /**
   * Returns the time of the last check (oldest). Invalid time if never checked.
   */
  CDateTime LastUpdated() const;


  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  struct RepositoryUpdated { };

  CEventStream<RepositoryUpdated>& Events() { return m_events; }

private:
  CRepositoryUpdater(const CRepositoryUpdater&) = delete;
  CRepositoryUpdater(CRepositoryUpdater&&) = delete;
  CRepositoryUpdater& operator=(const CRepositoryUpdater&) = delete;
  CRepositoryUpdater& operator=(CRepositoryUpdater&&) = delete;

  void OnJobComplete(unsigned int jobID, bool success, CJob *job) override;
  void OnJobAbort(unsigned int jobID, CJob* job) override;

  /*!
   \brief Remove a job that ended from the jobs that are waited for.
   Call with m_criticalSection held.
   \return true if it was the last one
   */
  bool ForgetJob(const CJob* job);

  /*!
   \brief Called by the timer that was started as timer
   */
  void OnTimeout(unsigned int timer);

  CDateTime ClosestNextCheck() const;

  CCriticalSection m_criticalSection;
  //! Never started again, as it may be about to end: another one takes its place. The one that is
  //! replaced is waited for without m_criticalSection, which its callback takes.
  std::unique_ptr<CTimer> m_timer;
  unsigned int m_timerId{0}; //!< of m_timer
  bool m_closed{false};
  CEvent m_doneEvent{true, true}; //!< set while there is no job
  std::vector<CRepositoryUpdateJob*> m_jobs;
  CAddonMgr& m_addonMgr;

  CEventSource<RepositoryUpdated> m_events;
};
}
