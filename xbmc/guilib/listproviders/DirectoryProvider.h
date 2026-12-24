/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IListProvider.h"
#include "guilib/GUIStaticItem.h"
#include "jobs/IJobCallback.h"
#include "threads/CriticalSection.h"
#include "threads/Timer.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class CFileItem;
class TiXmlElement;
class CVariant;
struct CPluginRequest;

enum class InfoTagType
{
  VIDEO,
  AUDIO,
  PICTURE,
  PROGRAM,
  PVR,
};

class ISubscriberCallback
{
public:
  enum class Topic
  {
    UNSPECIFIED,
    VIDEO_LIBRARY,
    AUDIO_LIBRARY,
    PLAYER,
  };
  virtual ~ISubscriberCallback() = default;
  virtual bool OnEventPublished(Topic topic = Topic::UNSPECIFIED) = 0;
};

/*!
 \ingroup listproviders
 \brief A list provider that gets its items from a directory, in a job.

 The job and the timer call back on threads of their own, where nothing may wait for the GUI: the
 thread that calls this provider holds the lock of the graphics context as it takes m_section, and
 waits for those callbacks to return when the provider is destroyed. So the lock of the graphics
 context must not be taken with m_section held, nor by those callbacks at all. That leaves for the
 caller of Update():
 - to evaluate the info labels, which take that lock and aren't safe to evaluate from several
   threads. What else needs them uses the values of the last update.
 - to evaluate the visible conditions of the items.
 - to destroy or free the items that a container may have had, as their layouts take it too. The
   items of a finished job are set aside until the next update.
 */
class CDirectoryProvider final : public IListProvider,
                                 public IJobCallback,
                                 public ISubscriberCallback,
                                 private ITimerCallback
{
public:
  enum class BrowseMode
  {
    NEVER,
    AUTO, // add browse item if list is longer than given limit
    ALWAYS
  };

  CDirectoryProvider(const TiXmlElement* element, int parentID);
  /*! \brief Literal plug-in directory for a user-selected row, never a skin expression.
   \param request asks the plug-in, and tells its owner how that goes. None shows only \p items.
   \param items an earlier answer, shown until the plug-in gives another
   */
  CDirectoryProvider(std::string videoFolder,
                     int parentID,
                     std::shared_ptr<CPluginRequest> request,
                     const std::vector<std::shared_ptr<const CFileItem>>& items);
  explicit CDirectoryProvider(const CDirectoryProvider& other);
  ~CDirectoryProvider() override;

  // Implementation of IListProvider
  std::unique_ptr<IListProvider> Clone() override;
  bool Update(bool forceRefresh) override;
  void Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items) override;
  void Reset() override;
  bool OnClick(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnPlay(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnInfo(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnContextMenu(const std::shared_ptr<CGUIListItem>& item) override;
  bool IsUpdating() const override;
  void FreeResources(bool immediately) override;

  // callback from directory job
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override;

  // ISubscriberCallback implementation
  bool OnEventPublished(Topic topic = Topic::UNSPECIFIED) override;

  // Implementation detail.
  class CSubscriber;

private:
  enum class UpdateState
  {
    OK,
    INVALIDATED,
    DONE
  };

  CDirectoryProvider(const CDirectoryProvider& other, const std::unique_lock<CCriticalSection>&);

  /*! \brief Start a job to get the items, with the values of the last update.
   Must be called with m_section held.
   */
  void StartDirectoryJob();

  // ITimerCallback implementation
  void OnTimeout() override;

  UpdateState m_updateState{UpdateState::OK};
  unsigned int m_jobID = 0;
  bool m_jobPending{false};
  std::chrono::time_point<std::chrono::system_clock> m_lastJobStartedAt;
  //! Runs while the next job is due later. It's never started again, as it may not have ended yet.
  std::unique_ptr<CTimer> m_nextJobTimer;

  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_url;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_target;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_sortMethod;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_sortOrder;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_limit;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_browse;
  const std::string m_videoFolder;
  std::shared_ptr<CPluginRequest> m_request;
  bool m_ask{true}; ///< \brief whether to list m_videoFolder, or only show the items given
  std::string m_currentUrl;
  std::string m_currentTargetLabel; ///< \brief value of m_target
  std::string m_currentTarget; ///< \brief node.target property on the list as a whole
  SortDescription m_currentSort;
  unsigned int m_currentLimit{0};
  BrowseMode m_currentBrowse{BrowseMode::AUTO};
  std::vector<CGUIStaticItemPtr> m_items;
  std::vector<CGUIStaticItemPtr> m_conditionalItems; ///< \brief those of m_items with a condition
  std::vector<CGUIStaticItemPtr> m_newItems; ///< \brief of the last job, until the next update
  bool m_hasNewItems{false};
  std::vector<InfoTagType> m_itemTypes;
  mutable CCriticalSection m_section;

  bool UpdateURL();
  bool UpdateLimit();
  bool UpdateSort();
  bool UpdateBrowse();
  void UpdateTarget();

  std::string GetTarget(const CFileItem& item) const;

  mutable CCriticalSection m_subscriptionSection;
  std::unique_ptr<CSubscriber> m_subscriber;
};
