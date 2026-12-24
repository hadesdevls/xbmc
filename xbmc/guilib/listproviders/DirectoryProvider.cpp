/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DirectoryProvider.h"

#include "ContextMenuManager.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/RepositoryUpdater.h"
#include "favourites/FavouritesService.h"
#include "filesystem/Directory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/PluginRequest.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/builtins/Builtins.h"
#include "interfaces/IAnnouncer.h"
#include "interfaces/generic/ScriptText.h"
#include "jobs/JobManager.h"
#include "music/MusicFileItemClassify.h"
#include "music/MusicThumbLoader.h"
#include "pictures/PictureThumbLoader.h"
#include "pvr/PVRManager.h"
#include "pvr/PVRThumbLoader.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ExecString.h"
#include "utils/PlayerUtils.h"
#include "utils/SortUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/guilib/GUIBuiltinsUtils.h"
#include "utils/guilib/GUIContentUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoThumbLoader.h"
#include "video/guilib/VideoGUIUtils.h"
#include "video/guilib/VideoPlayActionProcessor.h"
#include "video/guilib/VideoSelectActionProcessor.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>

using namespace XFILE;
using namespace KODI;
using namespace KODI::MESSAGING;
using namespace KODI::UTILS::GUILIB;
using namespace PVR;

namespace
{
// The manager can still be calling Announce when a skin drops a list. Keep the
// registered object alive, with a stable vtable, until RemoveAnnouncer returns.
class CDirectoryAnnouncer final : public ANNOUNCEMENT::IAnnouncer
{
public:
  using Topic = ISubscriberCallback::Topic;

  explicit CDirectoryAnnouncer(ISubscriberCallback& callback) : m_callback(callback) {}

  bool OnEventPublished(Topic topic = Topic::UNSPECIFIED)
  {
    return m_callback.OnEventPublished(topic);
  }

private:
  // IAnnouncer implementation
  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override
  {
    if (flag & ANNOUNCEMENT::VideoLibrary && OnEventPublished(Topic::VIDEO_LIBRARY))
      return;

    if (flag & ANNOUNCEMENT::AudioLibrary && OnEventPublished(Topic::AUDIO_LIBRARY))
      return;

    if (flag & ANNOUNCEMENT::Player)
    {
      if (message == "OnPlay" || message == "OnResume" || message == "OnStop")
        OnEventPublished(Topic::PLAYER);
    }
    else
    {
      // if we're in a database transaction, don't bother doing anything just yet
      if (data.isMember("transaction") && data["transaction"].asBoolean())
        return;

      // if there was a database update, we set the update state
      // to PENDING to fire off a new job in the next update
      if (message == "OnScanFinished" || message == "OnCleanFinished" || message == "OnUpdate" ||
          message == "OnRemove" || message == "OnRefresh")
        OnEventPublished();
    }
  }

  ISubscriberCallback& m_callback;
};
} // namespace

class CDirectoryProvider::CSubscriber
{
public:
  explicit CSubscriber(ISubscriberCallback& invalidate) : m_announcer(invalidate)
  {
    CServiceBroker::GetAnnouncementManager()->AddAnnouncer(
        &m_announcer, ANNOUNCEMENT::VideoLibrary | ANNOUNCEMENT::AudioLibrary |
                          ANNOUNCEMENT::Player | ANNOUNCEMENT::GUI);
  }
  CSubscriber(const CSubscriber&) = delete;
  CSubscriber& operator=(const CSubscriber&) = delete;
  virtual ~CSubscriber()
  {
    CServiceBroker::GetAnnouncementManager()->RemoveAnnouncer(&m_announcer);
  }

  virtual bool IsReadyToUse() const { return true; }

protected:
  void OnEventPublished() { m_announcer.OnEventPublished(); }

private:
  CDirectoryAnnouncer m_announcer;
};

namespace
{
class CAddonsSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CAddonsSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetAddonMgr().Events().Subscribe(
        this,
        [this](const ADDON::AddonEvent& event)
        {
          if (typeid(event) == typeid(ADDON::AddonEvents::Enabled) ||
              typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
              typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
              typeid(event) == typeid(ADDON::AddonEvents::UnInstalled) ||
              typeid(event) == typeid(ADDON::AddonEvents::MetadataChanged) ||
              typeid(event) == typeid(ADDON::AddonEvents::AutoUpdateStateChanged))
          {
            OnEventPublished();
          }
        });

    CServiceBroker::GetRepositoryUpdater().Events().Subscribe(
        this, [this](const ADDON::CRepositoryUpdater::RepositoryUpdated& /*event*/)
        { OnEventPublished(); });
  }
  ~CAddonsSubscriber() override
  {
    CServiceBroker::GetRepositoryUpdater().Events().Unsubscribe(this);
    CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
  }
};

class CPVRSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CPVRSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetPVRManager().Events().Subscribe(
        this,
        [this](const PVR::PVREvent& event)
        {
          if (event == PVR::PVREvent::ManagerStarted)
            m_pvrStarted.test_and_set();
          else if (event == PVR::PVREvent::ManagerStarting ||
                   event == PVR::PVREvent::ManagerStopping ||
                   event == PVR::PVREvent::ManagerStopped)
            m_pvrStarted.clear();

          if (!m_pvrStarted.test())
            return;

          using enum PVR::PVREvent;
          if (event == ManagerStarted || event == ManagerStopped ||
              event == RecordingsInvalidated || event == TimersInvalidated ||
              event == ChannelGroupsInvalidated || event == SavedSearchesInvalidated ||
              event == ClientsInvalidated || event == ClientsPrioritiesInvalidated)
          {
            OnEventPublished();
          }
        });

    if (CServiceBroker::GetPVRManager().IsStarted())
      m_pvrStarted.test_and_set();
  }
  ~CPVRSubscriber() override { CServiceBroker::GetPVRManager().Events().Unsubscribe(this); }

  bool IsReadyToUse() const override { return m_pvrStarted.test(); }

private:
  std::atomic_flag m_pvrStarted{};
};

class CFavouritesSubscriber : public CDirectoryProvider::CSubscriber
{
public:
  explicit CFavouritesSubscriber(ISubscriberCallback& invalidate)
    : CDirectoryProvider::CSubscriber(invalidate)
  {
    CServiceBroker::GetFavouritesService().Events().Subscribe(
        this,
        [this](const CFavouritesService::FavouritesUpdated& /*event*/) { OnEventPublished(); });
  }
  ~CFavouritesSubscriber() override
  {
    CServiceBroker::GetFavouritesService().Events().Unsubscribe(this);
  }
};

std::unique_ptr<CDirectoryProvider::CSubscriber> GetSubscriber(const std::string& url,
                                                               ISubscriberCallback& invalidate)
{
  if (URIUtils::IsProtocol(url, "addons"))
    return std::make_unique<CAddonsSubscriber>(invalidate);
  else if (URIUtils::IsProtocol(url, "pvr"))
    return std::make_unique<CPVRSubscriber>(invalidate);
  else if (URIUtils::IsProtocol(url, "favourites"))
    return std::make_unique<CFavouritesSubscriber>(invalidate);
  else
    return std::make_unique<CDirectoryProvider::CSubscriber>(invalidate);
}

class CDirectoryJob : public CJob
{
public:
  CDirectoryJob(const std::string& url,
                const std::string& target,
                SortDescription sort,
                int limit,
                CDirectoryProvider::BrowseMode browse,
                int parentID,
                std::shared_ptr<CPluginRequest> request)
    : m_url(url),
      m_targetKey(target),
      m_target(target),
      m_sort(sort),
      m_limit(limit),
      m_browse(browse),
      m_parentID(parentID),
      m_request(std::move(request))
  {
  }
  ~CDirectoryJob() override = default;

  const char* GetType() const override { return "directory"; }
  bool Equals(const CJob* job) const override
  {
    if (strcmp(job->GetType(), GetType()) == 0)
    {
      const auto* dirJob = dynamic_cast<const CDirectoryJob*>(job);
      // A repeated URL may now belong to another profile or another activation.
      if (dirJob && dirJob->m_request == m_request && dirJob->m_url == m_url &&
          dirJob->m_targetKey == m_targetKey &&
          dirJob->m_sort.sortBy == m_sort.sortBy && dirJob->m_sort.sortOrder == m_sort.sortOrder &&
          dirJob->m_sort.sortAttributes == m_sort.sortAttributes &&
          dirJob->m_sort.limitStart == m_sort.limitStart &&
          dirJob->m_sort.limitEnd == m_sort.limitEnd && dirJob->m_limit == m_limit &&
          dirJob->m_browse == m_browse && dirJob->m_parentID == m_parentID)
        return true;
    }
    return false;
  }

  bool DoWork() override
  {
    CFileItemList items;
    // A profile's row must never use the global directory cache.
    const bool listed =
        m_request ? CPluginDirectory(m_request).GetDirectory(CURL(m_url), items) &&
                        m_request->Wanted()
                  : CDirectory::GetDirectory(m_url, items, "", DIR_FLAG_DEFAULTS);
    if (m_request && !listed)
    {
      // What the row shows stays: an earlier answer is better than none.
      m_request->state = CPluginRequest::State::FAILED;
      return false;
    }
    const bool chosen = m_request && m_request->choose;
    if (chosen)
      m_request->choose(*m_request, items);
    if (listed)
    {
      // sort the items if necessary
      if (m_sort.sortBy != SortBy::NONE)
        items.Sort(m_sort);

      // limit must not exceed the number of items
      int limit = (m_limit == 0 || chosen) ? items.Size() : std::min(static_cast<int>(m_limit), items.Size());
      if (limit < items.Size())
        m_items.reserve(limit + 1);
      else
        m_items.reserve(limit);

      for (int i = 0; i < limit; i++)
      {
        if (m_request && !m_request->wanted)
          return false;
        auto item{std::make_shared<CGUIStaticItem>(*items[i])};
        if (m_request)
        {
          item->ClearProperty("node.target");
          item->ClearProperty("node.target_url");
          item->ClearProperty("node.type");
        }
        else if (item->HasProperty("node.visible"))
          item->SetVisibleCondition(item->GetProperty("node.visible").asString(), m_parentID);

        GetThumbLoader(item)->LoadItem(item.get());

        m_items.emplace_back(std::move(item));
      }

      if (!m_request && items.HasProperty("node.target"))
        m_target = items.GetProperty("node.target").asString();

      if ((chosen && !m_request->more.empty()) ||
          (m_browse == CDirectoryProvider::BrowseMode::ALWAYS && !items.IsEmpty()) ||
          (m_browse == CDirectoryProvider::BrowseMode::AUTO && limit < items.Size()))
      {
        // Add a special item to the end of the list, which can be used to open the
        // full listing containing all items in the given target window.
        if (!m_target.empty())
        {
          CFileItem item(m_url, true);
          // A plug-in route need not end in a slash. Keep the same path as the row.
          if (m_request)
            item.SetPath(m_url);
          item.SetLabel(
              chosen
                  ? m_request->more
                  : CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(22082)); // More...
          item.SetArt("icon", "DefaultFolder.png");
          item.SetProperty("node.target", m_target);
          item.SetProperty("node.type", "target_folder"); // make item identifiable, e.g. by skins

          m_items.emplace_back(std::make_shared<CGUIStaticItem>(item));
        }
        else
          CLog::LogF(LOGWARNING, "Cannot add 'More...' item to list. No target window given.");
      }
    }
    if (m_request)
    {
      // A copy for the owner: the container and its layouts keep changing the others.
      for (const auto& item : m_items)
        m_request->items.push_back(std::make_shared<CFileItem>(*item));
      m_request->state =
          m_items.empty() ? CPluginRequest::State::EMPTY : CPluginRequest::State::READY;
    }
    return true;
  }

  std::shared_ptr<CThumbLoader> GetThumbLoader(const std::shared_ptr<CGUIStaticItem>& item)
  {
    using enum InfoTagType;

    if (VIDEO::IsVideo(*item))
    {
      InitThumbLoader<CVideoThumbLoader>(VIDEO);
      return m_thumbloaders[InfoTagType::VIDEO];
    }
    if (MUSIC::IsAudio(*item))
    {
      InitThumbLoader<CMusicThumbLoader>(AUDIO);
      return m_thumbloaders[InfoTagType::AUDIO];
    }
    if (item->IsPicture())
    {
      InitThumbLoader<CPictureThumbLoader>(PICTURE);
      return m_thumbloaders[InfoTagType::PICTURE];
    }
    if (item->IsPVRChannelGroup())
    {
      InitThumbLoader<CPVRThumbLoader>(PVR);
      return m_thumbloaders[PVR];
    }
    InitThumbLoader<CProgramThumbLoader>(PROGRAM);
    return m_thumbloaders[PROGRAM];
  }

  template<class CThumbLoaderClass>
  void InitThumbLoader(InfoTagType type)
  {
    if (!m_thumbloaders.contains(type))
    {
      auto thumbLoader{std::make_shared<CThumbLoaderClass>()};
      thumbLoader->OnLoaderStart();
      m_thumbloaders.insert({type, std::move(thumbLoader)});
    }
  }

  const std::vector<CGUIStaticItemPtr>& GetItems() const { return m_items; }
  const std::string& GetTarget() const { return m_target; }
  std::vector<InfoTagType> GetItemTypes(std::vector<InfoTagType>& itemTypes) const
  {
    itemTypes.clear();
    for (const auto& [type, _] : m_thumbloaders)
      itemTypes.emplace_back(type);
    return itemTypes;
  }

private:
  std::string m_url;
  std::string m_targetKey;
  std::string m_target;
  SortDescription m_sort;
  unsigned int m_limit{10};
  CDirectoryProvider::BrowseMode m_browse{CDirectoryProvider::BrowseMode::AUTO};
  int m_parentID;
  const std::shared_ptr<CPluginRequest> m_request;
  std::vector<CGUIStaticItemPtr> m_items;
  std::map<InfoTagType, std::shared_ptr<CThumbLoader>> m_thumbloaders;
};
} // unnamed namespace

CDirectoryProvider::CDirectoryProvider(const TiXmlElement* element, int parentID)
  : IListProvider(parentID)
{
  assert(element);
  if (!element->NoChildren())
  {
    const char* target = element->Attribute("target");
    if (target)
      m_target.SetLabel(target, "", parentID);

    const char* sortMethod = element->Attribute("sortby");
    if (sortMethod)
      m_sortMethod.SetLabel(sortMethod, "", parentID);

    const char* sortOrder = element->Attribute("sortorder");
    if (sortOrder)
      m_sortOrder.SetLabel(sortOrder, "", parentID);

    const char* limit = element->Attribute("limit");
    if (limit)
      m_limit.SetLabel(limit, "", parentID);

    const char* browse = element->Attribute("browse");
    if (browse)
      m_browse.SetLabel(browse, "", parentID);

    m_url.SetLabel(element->FirstChild()->ValueStr(), "", parentID);
  }
}

CDirectoryProvider::CDirectoryProvider(std::string videoFolder,
                                       int parentID,
                                       std::shared_ptr<CPluginRequest> request,
                                       const std::vector<std::shared_ptr<const CFileItem>>& items)
  : IListProvider(parentID),
    m_videoFolder(std::move(videoFolder)),
    m_request(std::move(request)),
    m_ask(m_request != nullptr)
{
  if (items.empty())
    return;
  for (const auto& item : items)
    m_newItems.push_back(std::make_shared<CGUIStaticItem>(*item));
  m_hasNewItems = true;
  m_updateState = UpdateState::DONE;
}

CDirectoryProvider::CDirectoryProvider(const CDirectoryProvider& other)
  : CDirectoryProvider(other, std::unique_lock(other.m_section))
{
}

CDirectoryProvider::CDirectoryProvider(const CDirectoryProvider& other,
                                       const std::unique_lock<CCriticalSection>&)
  : IListProvider(other),
    m_updateState(UpdateState::INVALIDATED),
    m_url(other.m_url),
    m_target(other.m_target),
    m_sortMethod(other.m_sortMethod),
    m_sortOrder(other.m_sortOrder),
    m_limit(other.m_limit),
    m_browse(other.m_browse),
    m_videoFolder(other.m_videoFolder),
    m_currentUrl(m_videoFolder.empty() ? other.m_currentUrl : std::string{}),
    m_currentTargetLabel(other.m_currentTargetLabel),
    m_currentTarget(other.m_currentTarget),
    m_currentSort(other.m_currentSort),
    m_currentLimit(other.m_currentLimit),
    m_currentBrowse(other.m_currentBrowse)
{
}

CDirectoryProvider::~CDirectoryProvider()
{
  // After this a callback of a job that is still running finds that it's not for us, and neither
  // the timer nor an event can be calling us
  Reset();

  // Nothing is destroyed until that callback has returned
  if (const auto jobManager{CServiceBroker::GetJobManager()})
    jobManager->RemoveCallback(this);
}

std::unique_ptr<IListProvider> CDirectoryProvider::Clone()
{
  return std::make_unique<CDirectoryProvider>(*this);
}

void CDirectoryProvider::StartDirectoryJob()
{
  m_jobPending = false;
  m_lastJobStartedAt = std::chrono::system_clock::now();

  if (m_videoFolder.empty())
    CLog::Log(LOGDEBUG, "CDirectoryProvider[{}]: refreshing...", m_currentUrl);
  m_jobID = CServiceBroker::GetJobManager()->AddJob(
      new CDirectoryJob(m_currentUrl, m_currentTargetLabel, m_currentSort, m_currentLimit,
                        m_currentBrowse, GetParentId(), m_request),
      this);
}

bool CDirectoryProvider::Update(bool forceRefresh)
{
  // we never need to force refresh here
  bool changed = false;
  bool fireJob = false;

  // update the URL & limit and fire off a new job if needed
  if (m_videoFolder.empty())
  {
    fireJob |= UpdateURL();
    fireJob |= UpdateSort();
    fireJob |= UpdateLimit();
    fireJob |= UpdateBrowse();
    UpdateTarget();
  }

  // destroyed without the lock
  std::vector<CGUIStaticItemPtr> oldItems;
  std::vector<CGUIStaticItemPtr> conditionalItems;

  std::unique_lock lock(m_section);
  if (!m_videoFolder.empty() && m_currentUrl.empty())
  {
    if (m_ask && !m_request)
      m_request = std::make_shared<CPluginRequest>();
    m_currentUrl = m_videoFolder;
    m_currentTargetLabel = "videos";
    m_currentLimit = 15;
    // The full list of a search asks for its text again: the window that has the text opens it.
    if (m_request && m_request->text && m_request->text->HasText())
      m_currentBrowse = BrowseMode::NEVER;
    fireJob = m_request != nullptr;
  }
  fireJob &= !m_currentUrl.empty();

  if (m_hasNewItems)
  {
    oldItems = std::exchange(m_items, std::move(m_newItems));
    m_newItems.clear();
    m_hasNewItems = false;
    m_conditionalItems.clear();
    std::ranges::copy_if(m_items, std::back_inserter(m_conditionalItems),
                         [](const auto& item) { return item->HasVisibleCondition(); });
  }

  // A request is made once: the window that made it decides whether to make another.
  if (m_updateState == UpdateState::INVALIDATED)
    fireJob |= m_videoFolder.empty();
  else if (m_updateState == UpdateState::DONE)
    changed = true;

  m_updateState = UpdateState::OK;

  if (fireJob)
  {
    if (m_jobID)
    {
      // Ignore update request for now.
      // We will start another update job once the currently running has finished.
      m_jobPending = true;
      changed = false;
    }
    else
    {
      if (m_jobPending)
      {
        // Ignore the update request.
        // We already have scheduled another update job.
        changed = false;
      }
      else
      {
        // Start a new update job.
        StartDirectoryJob();
      }
    }
  }

  if (!changed)
  {
    conditionalItems = m_conditionalItems;
    lock.unlock();

    for (const auto& i : conditionalItems)
      changed |= i->UpdateVisibility(GetParentId());
  }
  return changed; //! @todo Also returned changed if properties are changed (if so, need to update scroll to letter).
}

void CDirectoryProvider::Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items)
{
  std::vector<std::shared_ptr<CGUIListItem>> fetched;
  {
    std::unique_lock lock(m_section);
    for (const auto& i : m_items)
    {
      if (i->IsVisible())
        fetched.push_back(i);
    }
  }
  // what the caller had is destroyed without the lock
  items.swap(fetched);
}

void CDirectoryProvider::Reset()
{
  // destroyed without the lock
  std::unique_ptr<CTimer> timer;
  std::vector<CGUIStaticItemPtr> items;
  std::vector<CGUIStaticItemPtr> conditionalItems;
  std::vector<CGUIStaticItemPtr> newItems;
  unsigned int jobID;
  {
    std::unique_lock lock(m_section);
    if (m_request)
    {
      m_request->wanted = false;
      if (m_request->text)
        m_request->text->Leave();
      m_request.reset();
    }
    m_ask = true;
    jobID = std::exchange(m_jobID, 0);
    m_jobPending = false;
    m_lastJobStartedAt = {};
    timer.swap(m_nextJobTimer);
    items.swap(m_items);
    conditionalItems.swap(m_conditionalItems);
    newItems.swap(m_newItems);
    m_hasNewItems = false;
    m_currentTarget.clear();
    m_currentUrl.clear();
    m_itemTypes.clear();
    m_currentSort.sortBy = SortBy::NONE;
    m_currentSort.sortOrder = SortOrder::ASCENDING;
    m_currentLimit = 0;
    m_currentBrowse = BrowseMode::AUTO;
    m_updateState = UpdateState::OK;
  }

  if (jobID)
    CServiceBroker::GetJobManager()->CancelJob(jobID, this);

  // destroyed without the lock
  std::unique_ptr<CSubscriber> subscriber;
  std::unique_lock subscriptionLock(m_subscriptionSection);
  subscriber.swap(m_subscriber);
}

void CDirectoryProvider::FreeResources(bool immediately)
{
  std::vector<CGUIStaticItemPtr> items;
  {
    std::unique_lock lock(m_section);
    items = m_items;
  }
  for (const auto& item : items)
    item->FreeMemory(immediately);
}

void CDirectoryProvider::OnJobComplete(unsigned int jobID, bool success, CJob* job)
{
  // destroyed without the lock
  std::unique_ptr<CTimer> timer;
  std::vector<CGUIStaticItemPtr> items;

  if (success)
  {
    if (job->GetPendingCallbackCount() > 1)
    {
      // Deep copy items since other callbacks will also receive this job's results,
      // and each container needs independent visibility state and layout
      const auto& sourceItems = static_cast<CDirectoryJob*>(job)->GetItems();
      items.reserve(sourceItems.size());
      for (const auto& item : sourceItems)
        items.emplace_back(std::make_shared<CGUIStaticItem>(*item));
    }
    else
    {
      items = static_cast<CDirectoryJob*>(job)->GetItems();
    }
  }

  std::unique_lock lock(m_section);
  if (jobID != m_jobID)
    return; // reset meanwhile

  if (success)
  {
    // Those that this replaces, if any, were never given to a container
    items.swap(m_newItems);
    m_hasNewItems = true;

    m_currentTarget = static_cast<CDirectoryJob*>(job)->GetTarget();
    static_cast<CDirectoryJob*>(job)->GetItemTypes(m_itemTypes);
    if (m_updateState == UpdateState::OK)
      m_updateState = UpdateState::DONE;
  }
  m_jobID = 0;

  if (m_jobPending)
  {
    // Handle delayed update request(s).

    using namespace std::chrono_literals;
    static constexpr auto JOB_RATE_LIMIT = 1s;
    const auto now{std::chrono::system_clock::now()};
    const auto nextJobAllowedAt{m_lastJobStartedAt + JOB_RATE_LIMIT};

    if (now >= nextJobAllowedAt)
    {
      // Finished job ended after job schedule timeslice was over. Start a new update job now.
      StartDirectoryJob();
    }
    else
    {
      // Finished job ended before job schedule timeslice was over. Start a new update job delayed.
      // The timer that started the finished job, if any, may still be about to end.
      timer = std::exchange(m_nextJobTimer, std::make_unique<CTimer>([this] { OnTimeout(); }));
      m_nextJobTimer->Start(std::chrono::ceil<std::chrono::milliseconds>(nextJobAllowedAt - now));
    }
  }
}

void CDirectoryProvider::OnTimeout()
{
  std::unique_lock lock(m_section);

  if (m_jobPending)
  {
    // Start a new update job.
    StartDirectoryJob();
  }
}

bool CDirectoryProvider::OnEventPublished(Topic topic /*= Topic::UNSPECIFIED*/)
{
  std::unique_lock lock(m_section);

  // The items tell what a list is about. An empty list of the library has none to tell it, and what
  // has changed may be its first item, as the first film left half way is for "In progress".
  if ((topic == Topic::VIDEO_LIBRARY || topic == Topic::AUDIO_LIBRARY) && m_itemTypes.empty() &&
      URIUtils::IsLibraryContent(m_currentUrl))
    return false;

  switch (topic)
  {
    case Topic::UNSPECIFIED:
      // Always invalidate.
      break;
    case Topic::PLAYER:
      // We don't need to do anything if there is no matching sort method.
      if (m_currentSort.sortBy != SortBy::NONE && m_currentSort.sortBy != SortBy::LAST_PLAYED &&
          m_currentSort.sortBy != SortBy::DATE_ADDED && m_currentSort.sortBy != SortBy::PLAYCOUNT &&
          m_currentSort.sortBy != SortBy::LAST_USED)
        return false;
      break;
    case Topic::VIDEO_LIBRARY:
      // We don't need to do anything if there are no fitting items.
      return std::ranges::find(m_itemTypes, InfoTagType::VIDEO) == m_itemTypes.cend();
    case Topic::AUDIO_LIBRARY:
      // We don't need to do anything if there are no fitting items.
      return std::ranges::find(m_itemTypes, InfoTagType::AUDIO) == m_itemTypes.cend();
  }
  m_updateState = UpdateState::INVALIDATED;
  return true;
}

std::string CDirectoryProvider::GetTarget(const CFileItem& item) const
{
  std::string target = item.GetProperty("node.target").asString();

  if (target.empty())
  {
    std::unique_lock lock(m_section);
    target = m_currentTarget;
  }
  if (target.empty())
    target = m_target.GetLabel(GetParentId(), false);

  return target;
}

namespace
{
// A row supplies data, not a skin label. GUI_MSG_EXECUTE would expand even
// a quoted plug-in URL before the built-in receives its arguments.
bool ExecuteVideoRowAction(const CExecString& exec, const std::shared_ptr<CFileItem>& item)
{
  const auto& action = exec.GetFunction();
  if (action != "activatewindow" && action != "playmedia" && action != "showpicture")
    return false;

  CBuiltins::GetInstance().Execute(exec.GetExecString(), item);
  return true;
}
} // namespace

bool CDirectoryProvider::OnClick(const std::shared_ptr<CGUIListItem>& item)
{
  std::shared_ptr<CFileItem> targetItem{std::static_pointer_cast<CFileItem>(item)};

  const bool literal = !m_videoFolder.empty() && targetItem->IsPlugin();
  if (targetItem->IsFavourite())
  {
    targetItem = CServiceBroker::GetFavouritesService().ResolveFavourite(*targetItem);
    if (!targetItem)
      return false;
  }

  const CExecString exec{*targetItem, literal ? "videos" : GetTarget(*targetItem)};
  const bool isPlayMedia{exec.GetFunction() == "playmedia"};

  // video select action setting is for files only, except exec func is playmedia...
  if (targetItem->HasVideoInfoTag() && (!targetItem->IsFolder() || isPlayMedia))
  {
    const std::string targetWindow{GetTarget(*targetItem)};
    if (!targetWindow.empty())
      targetItem->SetProperty("targetwindow", targetWindow);

    KODI::VIDEO::GUILIB::CVideoSelectActionProcessor proc{targetItem};
    if (proc.ProcessDefaultAction())
      return true;
  }

  if (literal)
    return ExecuteVideoRowAction(exec, targetItem);

  // exec the execute string for the original (!) item
  CFileItem fileItem{*std::static_pointer_cast<CFileItem>(item)};

  if (fileItem.HasProperty("node.target_url"))
    fileItem.SetPath(fileItem.GetProperty("node.target_url").asString());

  return CGUIBuiltinsUtils::ExecuteAction({fileItem, GetTarget(fileItem)}, targetItem);
}

bool CDirectoryProvider::OnPlay(const std::shared_ptr<CGUIListItem>& item)
{
  std::shared_ptr<CFileItem> targetItem{std::static_pointer_cast<CFileItem>(item)};

  const bool literal = !m_videoFolder.empty() && targetItem->IsPlugin();
  if (targetItem->IsFavourite())
  {
    targetItem = CServiceBroker::GetFavouritesService().ResolveFavourite(*targetItem);
    if (!targetItem)
      return false;
  }

  // video play action setting is for files and folders...
  if (targetItem->HasVideoInfoTag() ||
      (targetItem->IsFolder() && VIDEO::UTILS::IsItemPlayable(*targetItem)))
  {
    KODI::VIDEO::GUILIB::CVideoPlayActionProcessor proc{targetItem};
    if (proc.ProcessDefaultAction())
      return true;
  }

  if (CPlayerUtils::IsItemPlayable(*targetItem))
  {
    const CExecString exec{*targetItem, literal ? "videos" : GetTarget(*targetItem)};
    if (exec.GetFunction() == "playmedia")
    {
      if (literal)
        return ExecuteVideoRowAction(exec, targetItem);

      // exec as is
      return CGUIBuiltinsUtils::ExecuteAction(exec, targetItem);
    }
    else
    {
      if (literal)
        return ExecuteVideoRowAction({"PlayMedia", *targetItem, ""}, targetItem);

      // build a playmedia execute string for given target and exec this
      return CGUIBuiltinsUtils::ExecutePlayMediaAskResume(targetItem);
    }
  }
  return true;
}

bool CDirectoryProvider::OnInfo(const std::shared_ptr<CGUIListItem>& item)
{
  const auto fileItem{std::static_pointer_cast<CFileItem>(item)};
  const auto targetItem{fileItem->IsFavourite()
                            ? CServiceBroker::GetFavouritesService().ResolveFavourite(*fileItem)
                            : fileItem};

  return CGUIContentUtils::ShowInfoForItem(*targetItem);
}

bool CDirectoryProvider::OnContextMenu(const std::shared_ptr<CGUIListItem>& item)
{
  const auto fileItem{std::static_pointer_cast<CFileItem>(item)};
  const std::string target{GetTarget(*fileItem)};
  if (!target.empty())
    fileItem->SetProperty("targetwindow", target);

  return CONTEXTMENU::ShowFor(fileItem, CContextMenuManager::MAIN);
}

bool CDirectoryProvider::IsUpdating() const
{
  {
    std::unique_lock lock(m_section);
    if (m_jobID || m_jobPending || m_updateState == UpdateState::DONE ||
        m_updateState == UpdateState::INVALIDATED)
      return true;
  }

  std::unique_lock subscriptionLock(m_subscriptionSection);
  return m_subscriber && !m_subscriber->IsReadyToUse();
}

bool CDirectoryProvider::UpdateURL()
{
  const std::string value{m_url.GetLabel(GetParentId(), false)};
  {
    std::unique_lock lock(m_section);
    if (value == m_currentUrl)
      return false;

    m_currentUrl = value;
  }

  // the one before is destroyed without the lock
  std::unique_ptr<CSubscriber> subscriber{GetSubscriber(value, *this)};
  std::unique_lock subscriptionLock(m_subscriptionSection);
  subscriber.swap(m_subscriber);
  return true;
}

void CDirectoryProvider::UpdateTarget()
{
  const std::string value{m_target.GetLabel(GetParentId(), false)};

  std::unique_lock lock(m_section);
  m_currentTargetLabel = value;
}

bool CDirectoryProvider::UpdateLimit()
{
  const unsigned int value = m_limit.GetIntValue(GetParentId());

  std::unique_lock lock(m_section);
  if (value == m_currentLimit)
    return false;

  m_currentLimit = value;
  return true;
}

bool CDirectoryProvider::UpdateBrowse()
{
  const std::string stringValue{m_browse.GetLabel(GetParentId(), false)};

  std::unique_lock lock(m_section);
  BrowseMode value{m_currentBrowse};
  if (StringUtils::EqualsNoCase(stringValue, "always"))
    value = BrowseMode::ALWAYS;
  else if (StringUtils::EqualsNoCase(stringValue, "auto"))
    value = BrowseMode::AUTO;
  else if (StringUtils::EqualsNoCase(stringValue, "never"))
    value = BrowseMode::NEVER;

  if (value == m_currentBrowse)
    return false;

  m_currentBrowse = value;
  return true;
}

bool CDirectoryProvider::UpdateSort()
{
  const SortBy sortMethod(
      SortUtils::SortMethodFromString(m_sortMethod.GetLabel(GetParentId(), false)));
  SortOrder sortOrder(SortUtils::SortOrderFromString(m_sortOrder.GetLabel(GetParentId(), false)));
  if (sortOrder == SortOrder::NONE)
    sortOrder = SortOrder::ASCENDING;

  std::unique_lock lock(m_section);
  if (sortMethod == m_currentSort.sortBy && sortOrder == m_currentSort.sortOrder)
    return false;

  m_currentSort.sortBy = sortMethod;
  m_currentSort.sortOrder = sortOrder;
  m_currentSort.sortAttributes = SortAttributeIgnoreFolders;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING))
    m_currentSort.sortAttributes =
        static_cast<SortAttribute>(m_currentSort.sortAttributes | SortAttributeIgnoreArticle);

  return true;
}
