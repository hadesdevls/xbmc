/*
 *  Copyright (C) 2011-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonInstaller.h"

#include "FileItem.h"
#include "FilesystemInstaller.h"
#include "GUIPassword.h"
#include "GUIUserMessages.h" // for callback
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonDependencies.h"
#include "addons/AddonInstallTransaction.h"
#include "addons/AddonManager.h"
#include "addons/AddonRepos.h"
#include "addons/PackageCacheMark.h"
#include "addons/Repository.h"
#include "addons/RepositoryUpdater.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "events/AddonManagementEvent.h"
#include "events/EventLog.h"
#include "events/NotificationEvent.h"
#include "favourites/FavouritesService.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h" // for callback
#include "jobs/JobManager.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "network/hadesweb/HadesWeb.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FileOperationJob.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <ranges>
#include <utility>
#include <vector>

#include <fmt/format.h>

using namespace XFILE;
using namespace ADDON;
using namespace KODI::MESSAGING;

using namespace std::chrono_literals;

using KODI::MESSAGING::HELPERS::DialogResponse;
using KODI::UTILITY::TypedDigest;

namespace
{
//! The add-ons that an installation brings with the one asked for: no other one installs them too.
class CReservation
{
public:
  explicit CReservation(const std::string& addonId) : m_addonId(addonId) {}
  ~CReservation() { Release(); }
  CReservation(const CReservation&) = delete;
  CReservation& operator=(const CReservation&) = delete;

  CAddonInstaller::Reservation Take(const std::vector<std::string>& ids)
  {
    const auto result = CAddonInstaller::GetInstance().ReserveDependencies(m_addonId, ids);
    if (result == CAddonInstaller::Reservation::DONE)
      m_ids = ids;
    return result;
  }
  void Release()
  {
    if (!m_ids.empty())
      CAddonInstaller::GetInstance().ReleaseDependencies(m_ids);
    m_ids.clear();
  }
  const std::vector<std::string>& Get() const { return m_ids; }

private:
  const std::string m_addonId;
  std::vector<std::string> m_ids;
};

class CAddonInstallJob : public CFileOperationJob
{
public:
  CAddonInstallJob(const ADDON::AddonPtr& addon,
                   const ADDON::RepositoryPtr& repo,
                   AutoUpdateJob isAutoUpdate);

  bool DoWork() override;

  static constexpr const char* TYPE_DOWNLOAD = "DOWNLOAD";
  static constexpr const char* TYPE_INSTALL = "INSTALL";
  /*!
   * \brief Returns the current processing type in the installation job
   *
   * \return The current processing type as string, can be \ref TYPE_DOWNLOAD or
   *         \ref TYPE_INSTALL
   */
  const char* GetType() const override { return m_currentType; }

  /*! \brief Find the add-on and its repository for the given add-on ID
   *  \param addonID ID of the add-on to find
   *  \param[out] repo the repository to use
   *  \param[out] addon Add-on with the given add-on ID
   *  \return True if the add-on and its repository were found, false otherwise.
   */
  static bool GetAddon(const std::string& addonID,
                       ADDON::RepositoryPtr& repo,
                       ADDON::AddonPtr& addon);

  bool Equals(const CJob* job) const override;

  void SetAllowCheckForUpdates(AllowCheckForUpdates allowCheckForUpdates)
  {
    m_allowCheckForUpdates = allowCheckForUpdates;
  };

private:
  /*! \brief Find what is to be installed with this add-on, and keep others from installing it */
  bool FindDependencies(CAddonDependencies& dependencies, CReservation& reservation);

  /*! \brief Whether this very add-on is there already */
  bool IsInstalled() const;

  /*! \brief Get the package of one add-on into the cache, and check it
   *  \param[out] package the package or folder to install it from
   */
  bool FetchPackage(const ADDON::AddonPtr& addon,
                    const ADDON::RepositoryPtr& repo,
                    std::string& package);

  /*! \brief What there is to do for an add-on once it has been installed */
  void AfterInstall(const ADDON::AddonPtr& addon,
                    const ADDON::RepositoryPtr& repo,
                    bool isUpdate,
                    DependencyJob dependency);

  bool DownloadPackage(const ADDON::AddonPtr& addon,
                       const std::string& path,
                       const std::string& dest);

  /*! \brief The repository that what this add-on needs may come from, besides the official ones */
  std::string GetParentRepoId() const;

  bool DoFileOperation(FileAction action,
                       CFileItemList& items,
                       const std::string& file,
                       bool useSameJob = true);

  /*! \brief Queue a notification for addon installation/update failure
   \param addonID - addon id
   \param fileName - filename which is shown in case the addon id is unknown
   \param message - error message to be displayed
   */
  void ReportInstallError(const std::string& addonID,
                          const std::string& fileName,
                          const std::string& message = "");

  /*! \brief Tell why the installation has failed: this add-on, or the one that it needs */
  void ReportPackageError(const ADDON::AddonPtr& addon, const std::string& fileName);

  ADDON::AddonPtr m_addon;
  ADDON::RepositoryPtr m_repo;
  AutoUpdateJob m_isAutoUpdate;
  AllowCheckForUpdates m_allowCheckForUpdates = AllowCheckForUpdates::CHOICE_YES;
  const char* m_currentType = TYPE_DOWNLOAD;
  bool m_gaveWay = false; //!< to an installation that brings this add-on
};

class CAddonUnInstallJob : public CFileOperationJob
{
public:
  CAddonUnInstallJob(const ADDON::AddonPtr& addon, bool removeData);

  bool DoWork() override;
  void SetRecurseOrphaned(RecurseOrphaned recurseOrphaned) { m_recurseOrphaned = recurseOrphaned; };

private:
  void ClearFavourites();

  ADDON::AddonPtr m_addon;
  bool m_removeData;
  RecurseOrphaned m_recurseOrphaned = RecurseOrphaned::CHOICE_YES;
};

int64_t EnumeratePackageFolder(
    std::map<std::string, std::unique_ptr<CFileItemList>, std::less<>>& result)
{
  CFileItemList items;
  CDirectory::GetDirectory("special://home/addons/packages/", items, ".zip", DIR_FLAG_NO_FILE_DIRS);
  int64_t size = 0;
  for (const auto& i : items)
  {
    if (i->IsFolder())
      continue;

    size += i->GetSize();
    std::string pack;
    std::string dummy;
    CAddonVersion::SplitFileName(pack, dummy, i->GetLabel());
    result.try_emplace(pack, std::make_unique<CFileItemList>());
    result[pack]->Add(std::make_shared<CFileItem>(*i));
  }

  return size;
}

void PrunePackageCache()
{
  std::map<std::string, std::unique_ptr<CFileItemList>, std::less<>> packs;
  int64_t size = EnumeratePackageFolder(packs);
  const auto limit =
      static_cast<int64_t>(
          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_addonPackageFolderSize) *
      1024 * 1024;
  if (size < limit)
    return;

  // Prune packages
  // 1. Remove the largest packages, leaving at least 2 for each add-on
  CFileItemList items;
  CAddonDatabase db;
  db.Open();
  for (const auto& [_, files] : packs)
  {
    files->Sort(SortBy::LABEL, SortOrder::DESCENDING);
    for (int j = 2; j < files->Size(); j++)
      items.Add(std::make_shared<CFileItem>(*files->Get(j)));
  }

  items.Sort(SortBy::SIZE, SortOrder::DESCENDING);
  int i = 0;
  while (size > limit && i < items.Size())
  {
    size -= items[i]->GetSize();
    db.RemovePackage(items[i]->GetPath());
    CFileUtils::DeleteItem(items[i]);
    i++;
  }

  if (size > limit)
  {
    // 2. Remove the oldest packages (leaving least 1 for each add-on)
    items.Clear();
    for (const auto& [_, files] : packs)
    {
      if (files->Size() > 1)
        items.Add(std::make_shared<CFileItem>(*files->Get(1)));
    }

    items.Sort(SortBy::DATE, SortOrder::ASCENDING);
    i = 0;
    while (size > limit && i < items.Size())
    {
      size -= items[i]->GetSize();
      db.RemovePackage(items[i]->GetPath());
      CFileUtils::DeleteItem(items[i]);
      i++;
    }
  }
}
} // unnamed namespace

CAddonInstaller::CAddonInstaller() : m_idle(true)
{ }

CAddonInstaller::~CAddonInstaller() = default;

CAddonInstaller &CAddonInstaller::GetInstance()
{
  static CAddonInstaller addonInstaller;
  return addonInstaller;
}

void CAddonInstaller::OnJobComplete(unsigned int jobID, bool success, CJob* job)
{
  std::unique_lock lock(m_critSection);
  const auto i =
      std::ranges::find_if(m_downloadJobs, [jobID](const std::pair<std::string, CDownloadJob>& p)
                           { return p.second.jobID == jobID; });
  if (i != m_downloadJobs.end())
    RemoveJob(i);
  if (m_downloadJobs.empty())
    m_idle.Set();
  lock.unlock();
  PrunePackageCache();

  CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CAddonInstaller::OnJobProgress(unsigned int jobID, unsigned int progress, unsigned int total, const CJob *job)
{
  std::unique_lock lock(m_critSection);
  const auto i =
      std::ranges::find_if(m_downloadJobs, [jobID](const std::pair<std::string, CDownloadJob>& p)
                           { return p.second.jobID == jobID; });
  if (i != m_downloadJobs.end())
  {
    // update job progress
    i->second.progress = 100 / total * progress;
    i->second.downloadFinshed = std::string(job->GetType()) == CAddonInstallJob::TYPE_INSTALL;
    CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM);
    msg.SetStringParam(i->first);
    lock.unlock();
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  }
}

bool CAddonInstaller::IsDownloading() const
{
  std::unique_lock lock(m_critSection);
  return !m_downloadJobs.empty();
}

void CAddonInstaller::GetInstallList(VECADDONS &addons) const
{
  std::unique_lock lock(m_critSection);
  std::vector<std::string> addonIDs;
  for (const auto& [addonID, job] : m_downloadJobs)
  {
    if (job.jobID)
      addonIDs.emplace_back(addonID);
  }
  lock.unlock();

  auto& addonMgr = CServiceBroker::GetAddonMgr();
  for (const auto& addonId : addonIDs)
  {
    AddonPtr addon;
    if (addonMgr.FindInstallableById(addonId, addon))
      addons.emplace_back(std::move(addon));
  }
}

bool CAddonInstaller::GetProgress(const std::string& addonID, unsigned int& percent, bool& downloadFinshed) const
{
  std::unique_lock lock(m_critSection);
  JobMap::const_iterator i = m_downloadJobs.find(addonID);
  if (i != m_downloadJobs.end())
  {
    percent = i->second.progress;
    downloadFinshed = i->second.downloadFinshed;
    return true;
  }
  return false;
}

bool CAddonInstaller::Cancel(const std::string &addonID)
{
  std::unique_lock lock(m_critSection);
  JobMap::iterator i = m_downloadJobs.find(addonID);
  // One without a job of its own is installed by another one, and is in the list until that ends
  if (i != m_downloadJobs.end() && i->second.jobID)
  {
    CServiceBroker::GetJobManager()->CancelJob(i->second.jobID);
    RemoveJob(i);
    if (m_downloadJobs.empty())
      m_idle.Set();
    return true;
  }

  return false;
}

bool CAddonInstaller::InstallModal(const std::string& addonID,
                                   ADDON::AddonPtr& addon,
                                   InstallModalPrompt promptForInstall)
{
  if (!g_passwordManager.CheckMenuLock(WINDOW_ADDON_BROWSER))
    return false;

  // we assume that addons that are enabled don't get to this routine (i.e. that GetAddon() has been called)
  if (CServiceBroker::GetAddonMgr().GetAddon(addonID, addon, OnlyEnabled::CHOICE_NO))
    return false; // addon is installed but disabled, and the user has specifically activated something that needs
                  // the addon - should we enable it?

  // check we have it available
  if (!CServiceBroker::GetAddonMgr().FindInstallableById(addonID, addon))
    return false;

  // Hades: a phone that controls Kodi from its browser may be allowed to use the add-ons only
  if (!CHadesWeb::MaySetUp())
    return false;

  // if specified ask the user if he wants it installed
  if (promptForInstall == InstallModalPrompt::CHOICE_YES)
  {
    if (HELPERS::ShowYesNoDialogLines(CVariant{24076}, CVariant{24100}, CVariant{addon->Name()},
                                      CVariant{24101}) != DialogResponse::CHOICE_YES ||
        !CHadesWeb::MaySetUp())
    {
      return false;
    }
  }

  if (!InstallOrUpdate(addonID, BackgroundJob::CHOICE_NO, ModalJob::CHOICE_YES))
    return false;

  return CServiceBroker::GetAddonMgr().GetAddon(addonID, addon, OnlyEnabled::CHOICE_YES);
}


bool CAddonInstaller::InstallOrUpdate(const std::string& addonID,
                                      BackgroundJob background,
                                      ModalJob modal)
{
  AddonPtr addon;
  RepositoryPtr repo;
  if (!CAddonInstallJob::GetAddon(addonID, repo, addon))
    return false;

  return DoInstall(addon, repo, background, modal, AutoUpdateJob::CHOICE_NO,
                   AllowCheckForUpdates::CHOICE_YES);
}

bool CAddonInstaller::RemoveDependency(const std::shared_ptr<IAddon>& dependsId) const
{
  const bool removeData = CDirectory::Exists(dependsId->Profile());
  CAddonUnInstallJob removeDependencyJob(dependsId, removeData);
  removeDependencyJob.SetRecurseOrphaned(RecurseOrphaned::CHOICE_NO);

  return removeDependencyJob.DoWork();
}

std::vector<std::string> CAddonInstaller::RemoveOrphanedDepsRecursively() const
{
  std::vector<std::string> removedItems;

  // Those that need each other go one after another. One that can't be removed is still there, and
  // is not waited for: it ends with the pass that removes none.
  bool removed = true;
  while (removed)
  {
    removed = false;
    for (const auto& dep : CServiceBroker::GetAddonMgr().GetOrphanedDependencies())
    {
      if (RemoveDependency(dep))
      {
        removedItems.emplace_back(dep->Name()); // successfully removed
        removed = true;
      }
      else
      {
        CLog::LogF(LOGERROR, "failed to remove orphaned add-on/dependency: {}", dep->Name());
      }
    }
  }

  return removedItems;
}

bool CAddonInstaller::Install(const std::string& addonId,
                              const CAddonVersion& version,
                              const std::string& repoId)
{
  CLog::Log(LOGDEBUG, "CAddonInstaller: installing '{}' version '{}' from repository '{}'", addonId,
            version.asString(), repoId);

  AddonPtr addon;
  CAddonDatabase database;

  if (!database.Open() || !database.GetAddon(addonId, version, repoId, addon))
    return false;

  AddonPtr repo;
  if (!CServiceBroker::GetAddonMgr().GetAddon(repoId, repo, AddonType::REPOSITORY,
                                              OnlyEnabled::CHOICE_YES))
    return false;

  return DoInstall(addon, std::static_pointer_cast<CRepository>(repo), BackgroundJob::CHOICE_YES,
                   ModalJob::CHOICE_NO, AutoUpdateJob::CHOICE_NO, AllowCheckForUpdates::CHOICE_YES);
}

bool CAddonInstaller::DoInstall(const AddonPtr& addon,
                                const RepositoryPtr& repo,
                                BackgroundJob background,
                                ModalJob modal,
                                AutoUpdateJob autoUpdate,
                                AllowCheckForUpdates allowCheckForUpdates)
{
  // check whether we already have the addon installing
  std::unique_lock lock(m_critSection);
  if (m_downloadJobs.contains(addon->ID()))
    return false;

  auto installJob = std::make_unique<CAddonInstallJob>(addon, repo, autoUpdate);
  if (background == BackgroundJob::CHOICE_YES)
  {
    // Workaround: because CAddonInstallJob is blocking waiting for other jobs, it needs to be run
    // with priority dedicated.
    unsigned int jobID = CServiceBroker::GetJobManager()->AddJob(installJob.release(), this,
                                                                 CJob::PRIORITY_DEDICATED);
    m_downloadJobs.try_emplace(addon->ID(), CDownloadJob(jobID));
    m_idle.Reset();

    return true;
  }

  m_downloadJobs.try_emplace(addon->ID(), CDownloadJob(0));
  m_idle.Reset();
  lock.unlock();

  installJob->SetAllowCheckForUpdates(allowCheckForUpdates);

  bool result = false;
  if (modal == ModalJob::CHOICE_YES)
    result = installJob->DoModal();
  else
    result = installJob->DoWork();

  installJob.reset();

  lock.lock();
  auto i = m_downloadJobs.find(addon->ID());
  if (i != m_downloadJobs.end())
    RemoveJob(i);
  if (m_downloadJobs.empty())
    m_idle.Set();

  return result;
}

bool CAddonInstaller::InstallFromZip(const std::string &path)
{
  if (!g_passwordManager.CheckMenuLock(WINDOW_ADDON_BROWSER))
    return false;

  CLog::Log(LOGDEBUG, "CAddonInstaller: installing from zip '{}'", CURL::GetRedacted(path));

  // grab the descriptive XML document from the zip, and read it in
  CFileItemList items;
  //! @bug some zip files return a single item (root folder) that we think is stored, so we don't use the zip:// protocol
  CURL pathToUrl(path);
  CURL zipDir = URIUtils::CreateArchivePath("zip", pathToUrl, "");
  auto eventLog = CServiceBroker::GetEventLog();
  if (!CDirectory::GetDirectory(zipDir, items, "", DIR_FLAG_DEFAULTS) || items.Size() != 1 ||
      !items[0]->IsFolder())
  {
    if (eventLog)
      eventLog->AddWithNotification(std::make_shared<const CNotificationEvent>(
          24045,
          StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24143), path),
          "special://xbmc/media/icon256x256.png", EventLevel::Error));

    CLog::Log(LOGERROR, "CAddonInstaller: installing addon failed '{}' - item count: {}{}",
              CURL::GetRedacted(path), items.Size(),
              items.Size() > 0 ? fmt::format(", first item is folder: {}", items[0]->IsFolder())
                               : "");
    return false;
  }

  AddonPtr addon;
  if (CServiceBroker::GetAddonMgr().LoadAddonDescription(items[0]->GetPath(), addon))
    return DoInstall(addon, RepositoryPtr(), BackgroundJob::CHOICE_YES, ModalJob::CHOICE_NO,
                     AutoUpdateJob::CHOICE_NO, AllowCheckForUpdates::CHOICE_YES);

  if (eventLog)
    eventLog->AddWithNotification(std::make_shared<const CNotificationEvent>(
        24045,
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24143),
                            path),
        "special://xbmc/media/icon256x256.png", EventLevel::Error));
  return false;
}

bool CAddonInstaller::UnInstall(const AddonPtr& addon, bool removeData)
{
  CServiceBroker::GetJobManager()->AddJob(new CAddonUnInstallJob(addon, removeData), this);
  return true;
}

CAddonInstaller::Reservation CAddonInstaller::ReserveDependencies(
    const std::string& addonId, const std::vector<std::string>& dependencies)
{
  std::unique_lock lock(m_critSection);
  const auto busy = std::ranges::find_if(dependencies,
                                         [this](const std::string& id)
                                         {
                                           const auto it = m_downloadJobs.find(id);
                                           return it != m_downloadJobs.end() &&
                                                  (!it->second.gaveWay || it->second.taken);
                                         });
  const auto self = m_downloadJobs.find(addonId);
  if (busy == dependencies.end())
  {
    if (self != m_downloadJobs.end())
      self->second.waitsFor.clear();
    for (const auto& id : dependencies)
    {
      if (const auto [it, isNew] = m_downloadJobs.try_emplace(id, CDownloadJob(0)); !isNew)
        it->second.taken = true;
    }
    return Reservation::DONE;
  }

  // Add-ons that need each other would wait for each other for ever. This one gives way: the others
  // can bring it, and one of them has given way to nobody. (Nobody waits for long for one that gave
  // way: it is free, or waits itself for the end of the installation that brings it)
  bool mutual = false;
  for (auto it = m_downloadJobs.find(*busy);
       it != m_downloadJobs.end() && !it->second.gaveWay && !mutual;
       it = m_downloadJobs.find(it->second.waitsFor))
    mutual = it->second.waitsFor == addonId;

  if (self != m_downloadJobs.end())
  {
    self->second.waitsFor = *busy;
    self->second.gaveWay = mutual;
  }
  return mutual ? Reservation::MUTUAL : Reservation::BUSY;
}

bool CAddonInstaller::TakeBack(const std::string& addonId)
{
  std::unique_lock lock(m_critSection);
  const auto self = m_downloadJobs.find(addonId);
  if (self == m_downloadJobs.end() || !self->second.gaveWay)
    return true;
  if (self->second.taken || m_downloadJobs.contains(self->second.waitsFor))
    return false;
  self->second.waitsFor.clear();
  self->second.gaveWay = false;
  return true;
}

void CAddonInstaller::ReleaseDependencies(const std::vector<std::string>& dependencies)
{
  std::unique_lock lock(m_critSection);
  for (const auto& id : dependencies)
  {
    // One that gave way still has its own installation
    if (const auto it = m_downloadJobs.find(id);
        it != m_downloadJobs.end() && !std::exchange(it->second.taken, false))
      m_downloadJobs.erase(it);
  }
  if (m_downloadJobs.empty())
    m_idle.Set();
}

void CAddonInstaller::RemoveJob(JobMap::iterator job)
{
  // The installation that brings it goes on without this one, and lets go of it
  if (job->second.taken)
    job->second = CDownloadJob(0);
  else
    m_downloadJobs.erase(job);
}

void CAddonInstaller::InstallAddons(const VECADDONS& addons,
                                    bool wait,
                                    AllowCheckForUpdates allowCheckForUpdates)
{
  for (const auto& addon : addons)
  {
    AddonPtr toInstall;
    RepositoryPtr repo;
    if (CAddonInstallJob::GetAddon(addon->ID(), repo, toInstall))
      DoInstall(toInstall, repo, BackgroundJob::CHOICE_NO, ModalJob::CHOICE_NO,
                AutoUpdateJob::CHOICE_YES, allowCheckForUpdates);
  }
  if (wait)
  {
    std::unique_lock lock(m_critSection);
    if (!m_downloadJobs.empty())
    {
      m_idle.Reset();
      lock.unlock();
      m_idle.Wait();
    }
  }
}

namespace
{
CAddonInstallJob::CAddonInstallJob(const AddonPtr& addon,
                                   const RepositoryPtr& repo,
                                   AutoUpdateJob isAutoUpdate)
  : m_addon(addon), m_repo(repo), m_isAutoUpdate(isAutoUpdate)
{
}

bool CAddonInstallJob::GetAddon(const std::string& addonID,
                                RepositoryPtr& repo,
                                ADDON::AddonPtr& addon)
{
  if (!CServiceBroker::GetAddonMgr().FindInstallableById(addonID, addon))
    return false;

  AddonPtr tmp;
  if (!CServiceBroker::GetAddonMgr().GetAddon(addon->Origin(), tmp, AddonType::REPOSITORY,
                                              OnlyEnabled::CHOICE_YES))
    return false;

  repo = std::static_pointer_cast<CRepository>(tmp);

  return true;
}

bool CAddonInstallJob::Equals(const CJob* job) const
{
  // not by its type, which changes while the job is run
  const CAddonInstallJob* installJob = dynamic_cast<const CAddonInstallJob*>(job);
  if (installJob == nullptr)
    return false;

  if (!m_addon || !installJob->m_addon)
    return false;

  return m_addon->ID() == installJob->m_addon->ID();
}

bool CAddonInstallJob::DoWork()
{
  m_currentType = CAddonInstallJob::TYPE_DOWNLOAD;

  SetTitle(StringUtils::Format(
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24057), m_addon->Name()));
  SetProgress(0);

  // A repository that needs only add-ons of other repositories isn't installed. If it names one
  // that comes with Kodi too, as they do (xbmc.addon), it is like any other add-on.
  if (const auto& needs = m_addon->GetDependencies();
      !needs.empty() && m_addon->HasType(AddonType::REPOSITORY) &&
      std::ranges::none_of(needs, [](const DependencyInfo& dep)
                           { return CServiceBroker::GetAddonMgr().IsSystemAddon(dep.id); }))
  {
    CLog::LogF(LOGERROR, "failed to install repository [{}]. It has dependencies defined",
               m_addon->ID());
    ReportInstallError(m_addon->ID(), m_addon->ID(),
                       CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24088));
    return false;
  }

  // Find all that it needs, before anything is changed. It is installed together with the add-on,
  // or nothing is.
  SetText(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24058));
  CAddonDependencies dependencies;
  CReservation reservation(m_addon->ID());
  if (!FindDependencies(dependencies, reservation))
    return false;

  // The installation that this one gave way to has brought it
  if (m_gaveWay && IsInstalled())
  {
    SetProgress(100);
    MarkFinished();
    return true;
  }

  auto toInstall = dependencies.GetToInstall();
  for (const auto& [addon, repo] : toInstall)
    CLog::Log(LOGINFO, "CAddonInstallJob[{}]: needs {} {}, from {} repository {}", m_addon->ID(),
              addon->ID(), addon->Version().asString(),
              CAddonRepos::IsOfficialRepo(repo->ID()) ? "the official" : "the third-party",
              repo->ID());
  toInstall.emplace_back(m_addon, m_repo);

  // Unpack all of them before taking a running add-on offline. The add-on itself is fetched first:
  // without it nobody needs the others.
  CAddonInstallTransaction transaction;
  for (const auto& [addon, repo] : toInstall | std::views::reverse)
  {
    std::string package;
    if (!FetchPackage(addon, repo, package))
      return false;

    if (!transaction.AddBefore(addon, repo, package))
    {
      ReportPackageError(addon, addon->ID());
      return false;
    }
  }

  m_currentType = CAddonInstallJob::TYPE_INSTALL;

  // The last moment to cancel: from here on it takes as long as renaming some folders
  SetText(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24086));
  if (ShouldCancel(0, 1))
    return false;

  if (!transaction.Apply(dependencies.GetInstalled()))
  {
    // An add-on that is in use is updated another time, without bothering anybody
    if (const auto& failed = transaction.GetFailed();
        failed && !(failed->ID() == m_addon->ID() && transaction.IsFailedInUse()))
      ReportPackageError(failed->ID() == m_addon->ID() ? m_addon : failed, failed->ID());
    return false;
  }
  SetProgress(100);

  const auto& items = transaction.GetItems();
  for (const auto& item : items)
  {
    if (&item != &items.back())
      AfterInstall(item.addon, item.repo, item.isUpdate, DependencyJob::CHOICE_YES);
  }
  reservation.Release();

  m_addon = items.back().addon;
  AfterInstall(m_addon, m_repo, items.back().isUpdate, DependencyJob::CHOICE_NO);

  // and we're done!
  MarkFinished();
  return true;
}

bool CAddonInstallJob::IsInstalled() const
{
  AddonPtr installed;
  return m_repo &&
         CServiceBroker::GetAddonMgr().GetAddon(m_addon->ID(), installed,
                                                OnlyEnabled::CHOICE_YES) &&
         installed->Version() == m_addon->Version() && installed->Origin() == m_repo->ID();
}

bool CAddonInstallJob::FindDependencies(CAddonDependencies& dependencies, CReservation& reservation)
{
  const auto wait = [this]
  {
    const auto jobManager = CServiceBroker::GetJobManager();
    if (!jobManager || !jobManager->IsRunning() || ShouldCancel(0, 1))
      return false;
    KODI::TIME::Sleep(50ms);
    return true;
  };

  while (dependencies.Find(m_addon, GetParentRepoId()))
  {
    std::vector<std::string> ids;
    for (const auto& [addon, _] : dependencies.GetToInstall())
      ids.emplace_back(addon->ID());

    // Nobody else has installed one of them since they were looked for
    if (ids == reservation.Get())
      return true;

    // Another installation may bring one of them. Wait for its end and look again: there is nothing
    // to do then, or it has failed and this one tries.
    reservation.Release();
    for (;;)
    {
      const auto result = reservation.Take(ids);
      if (result == CAddonInstaller::Reservation::DONE)
        break;
      if (result == CAddonInstaller::Reservation::MUTUAL)
      {
        CLog::Log(LOGINFO,
                  "CAddonInstallJob[{}]: left to the installation that waits for this add-on",
                  m_addon->ID());
        m_gaveWay = true;
        while (!CAddonInstaller::GetInstance().TakeBack(m_addon->ID()))
        {
          if (!wait())
            return false;
        }
        break; // It has it, or it has failed and this one tries
      }
      if (!wait())
        return false;
    }
  }

  const auto& [failedId, failedVersion] = dependencies.GetUnavailable();
  std::string details =
      StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24142),
                          failedId, failedVersion);
  CLog::Log(LOGERROR, "CAddonInstallJob[{}]: {}", m_addon->ID(), details);
  ReportInstallError(m_addon->ID(), m_addon->ID(), details);
  return false;
}

bool CAddonInstallJob::FetchPackage(const AddonPtr& addon,
                                    const RepositoryPtr& repo,
                                    std::string& package)
{
  // Addons are installed by downloading the .zip package on the server to the local
  // packages folder, then extracting from the local .zip package into the addons folder
  // Both these functions are achieved by "copying" using the vfs.

  if (!repo && URIUtils::HasSlashAtEnd(addon->Path()))
  { // passed in a folder - all we need do is copy it across
    package = addon->Path();
    return true;
  }

  std::string path{addon->Path()};
  TypedDigest hash;
  if (repo)
  {
    CRepository::ResolveResult resolvedAddon = repo->ResolvePathAndHash(addon);
    path = resolvedAddon.location;
    hash = resolvedAddon.digest;
    if (path.empty())
    {
      CLog::Log(LOGERROR, "CAddonInstallJob[{}]: failed to resolve addon install source path",
                addon->ID());
      ReportPackageError(addon, addon->ID());
      return false;
    }
  }

  CAddonDatabase db;
  if (!db.Open())
  {
    CLog::Log(LOGERROR, "CAddonInstallJob[{}]: failed to open database", addon->ID());
    ReportPackageError(addon, addon->ID());
    return false;
  }

  std::string packageOriginalPath;
  std::string packageFileName;
  URIUtils::Split(path, packageOriginalPath, packageFileName);
  // Use ChangeBasePath so the URL is decoded if necessary
  const std::string packagePath = "special://home/addons/packages/";
  //!@todo fix design flaw in file copying: We use CFileOperationJob to download the package from the internet
  // to the local cache. It tries to be "smart" and decode the URL. But it never tells us what the result is,
  // so if we try for example to download "http://localhost/a+b.zip" the result ends up in "a b.zip".
  // First bug is that it actually decodes "+", which is not necessary except in query parts. Second bug
  // is that we cannot know that it does this and what the result is so the package will not be found without
  // using ChangeBasePath here (which is the same function the copying code uses and performs the translation).
  package = URIUtils::ChangeBasePath(packageOriginalPath, packageFileName, packagePath);

  // check that we don't already have a valid copy
  if (!hash.Empty())
  {
    std::string hashExisting;
    if (db.GetPackageHash(addon->ID(), package, hashExisting) && hash.value != hashExisting)
    {
      db.RemovePackage(package);
    }
    if (CFile::Exists(package))
    {
      CFile::Delete(package);
    }
  }

  // Hades: without a digest, a package of the cache is installed as it is only for the add-on,
  // version, repository and address it was fetched for, and only while it is the same file
  // (PackageCacheMark.h); anything else is fetched again
  const PACKAGE_CACHE::Source source{addon->ID(), addon->Version().asString(),
                                     repo ? repo->ID() : std::string{}, path};
  const bool sourceIsCache = path == package;
  bool fetchAgain = false;
  if (hash.Empty() && !sourceIsCache && CFile::Exists(package))
  {
    std::string kept;
    db.GetPackageHash(addon->ID(), package, kept);
    if (!PACKAGE_CACHE::MayReuse(
            kept, source, CUtil::GetFileDigest(package, KODI::UTILITY::CDigest::Type::SHA256)))
    {
      CLog::Log(LOGINFO,
                "CAddonInstallJob[{}]: {} in the cache was not fetched for this version and "
                "source, fetching it again",
                addon->ID(), URIUtils::GetFileName(package));
      db.RemovePackage(package);
      CFile::Delete(package);
      fetchAgain = true;
    }
  }

  // zip passed in - download + extract
  if ((fetchAgain || !CFile::Exists(package)) && !DownloadPackage(addon, path, packagePath))
  {
    CFile::Delete(package);

    CLog::Log(LOGERROR, "CAddonInstallJob[{}]: failed to download {}", addon->ID(), package);
    ReportPackageError(addon, URIUtils::GetFileName(package));
    return false;
  }

  // at this point we have the package - check that it is valid
  SetText(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
      addon == m_addon ? 24077 : 24079));
  if (!hash.Empty())
  {
    TypedDigest actualHash{hash.type, CUtil::GetFileDigest(package, hash.type)};
    if (hash != actualHash)
    {
      CFile::Delete(package);

      CLog::Log(LOGERROR,
                "CAddonInstallJob[{}]: Hash mismatch after download. Expected {}, was {}",
                addon->ID(), hash.value, actualHash.value);
      ReportPackageError(addon, URIUtils::GetFileName(package));
      return false;
    }

    db.AddPackage(addon->ID(), package, hash.value);
  }

  // check if the archive is valid
  CURL archive = URIUtils::CreateArchivePath("zip", CURL(package), "");

  CFileItemList archivedFiles;
  AddonPtr temp;
  if (!CDirectory::GetDirectory(archive, archivedFiles, "", DIR_FLAG_DEFAULTS) ||
      archivedFiles.Size() != 1 || !archivedFiles[0]->IsFolder() ||
      !CServiceBroker::GetAddonMgr().LoadAddonDescription(archivedFiles[0]->GetPath(), temp))
  {
    CLog::Log(LOGERROR, "CAddonInstallJob[{}]: invalid package {}", addon->ID(), package);
    db.RemovePackage(package);
    CFile::Delete(package);
    ReportPackageError(addon, URIUtils::GetFileName(package));
    return false;
  }

  // Hades: the package must hold the add-on and version asked for. Another one would replace the
  // files of this add-on and then fail to load as it (CAddonMgr::FindAddon())
  if (temp->ID() != addon->ID() || temp->Version() != addon->Version())
  {
    CLog::Log(LOGERROR, "CAddonInstallJob[{}]: package {} holds {} {}, not version {} of it",
              addon->ID(), package, temp->ID(), temp->Version().asString(),
              addon->Version().asString());
    db.RemovePackage(package);
    CFile::Delete(package);
    ReportPackageError(addon, URIUtils::GetFileName(package));
    return false;
  }

  // Hades: what a package fetched without a digest was fetched for (PackageCacheMark.h)
  if (hash.Empty() && !sourceIsCache)
  {
    db.RemovePackage(package);
    const std::string mark = PACKAGE_CACHE::Mark(
        source, CUtil::GetFileDigest(package, KODI::UTILITY::CDigest::Type::SHA256));
    if (!mark.empty())
      db.AddPackage(addon->ID(), package, mark);
  }
  return true;
}

void CAddonInstallJob::AfterInstall(const AddonPtr& addon,
                                    const RepositoryPtr& repo,
                                    bool isUpdate,
                                    DependencyJob dependency)
{
  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().LoadAddonStrings(
      URIUtils::AddFileToFolder(addon->Path(), "resources/language/"),
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_LOCALE_LANGUAGE),
      addon->ID());

  ADDON::OnPostInstall(addon, isUpdate, IsModal());

  // Write origin to database via addon manager, where this information is up-to-date.
  // Needed to set origin correctly for new installed addons.

  std::string origin;
  if (addon->Origin() == ORIGIN_SYSTEM)
  {
    origin = ORIGIN_SYSTEM; // keep system add-on origin as ORIGIN_SYSTEM
  }
  else if (addon->HasMainType(AddonType::REPOSITORY))
  {
    origin = addon->ID(); // use own id as origin if repository

    // if a repository is updated during the add-on migration process, we need to skip
    // calling CheckForUpdates() on the repo to prevent deadlock issues during migration

    if (m_allowCheckForUpdates == AllowCheckForUpdates::CHOICE_YES)
    {
      if (isUpdate)
      {
        CLog::Log(LOGDEBUG, "ADDONS: repository [{}] updated. now checking for content updates.",
                  addon->ID());
        CServiceBroker::GetRepositoryUpdater().CheckForUpdates(
            std::static_pointer_cast<CRepository>(addon), false);
      }
    }
    else
    {
      CLog::Log(LOGDEBUG, "ADDONS: skipping CheckForUpdates() on repository [{}].", addon->ID());
    }
  }
  else if (repo)
  {
    origin = repo->ID(); // use repo id as origin
  }

  CServiceBroker::GetAddonMgr().SetAddonOrigin(addon->ID(), origin, isUpdate);

  if (dependency == DependencyJob::CHOICE_YES)
  {
    CLog::Log(LOGDEBUG, "ADDONS: dependency [{}] will not be version checked and unpinned",
              addon->ID());
  }
  else
  {
    // we only do pinning/unpinning for non-system add-ons
    if (addon->Origin() != ORIGIN_SYSTEM)
    {
      // get all compatible versions of an addon-id regardless of their origin
      // from all installed repositories
      std::vector<std::shared_ptr<IAddon>> compatibleVersions =
          CServiceBroker::GetAddonMgr().GetCompatibleVersions(addon->ID());

      if (!addon->Origin().empty())
      {
        // handle add-ons that originate from a repository

        // find the latest version for the origin we installed from
        CAddonVersion latestVersion;
        for (const auto& compatibleVersion : compatibleVersions)
        {
          if (compatibleVersion->Origin() == addon->Origin() &&
              compatibleVersion->Version() > latestVersion)
          {
            latestVersion = compatibleVersion->Version();
          }
        }

        if (addon->Version() == latestVersion)
        {
          // unpin the installed addon if it's the latest of its origin
          CServiceBroker::GetAddonMgr().RemoveUpdateRuleFromList(addon->ID(),
                                                                 AddonUpdateRule::PIN_OLD_VERSION);
          CLog::Log(LOGDEBUG, "ADDONS: unpinned Addon: [{}] Origin: [{}] Version: [{}]",
                    addon->ID(), addon->Origin(), addon->Version().asString());
        }
        else
        {
          // pin if it is not the latest
          CServiceBroker::GetAddonMgr().AddUpdateRuleToList(addon->ID(),
                                                            AddonUpdateRule::PIN_OLD_VERSION);
          CLog::Log(LOGDEBUG, "ADDONS: pinned Addon: [{}] Origin: [{}] Version: [{}]",
                    addon->ID(), addon->Origin(), addon->Version().asString());
        }
      }
      else
      {
        // handle manually installed add-ons

        // find the latest version of any origin/repository
        CAddonVersion latestVersion;
        for (const auto& compatibleVersion : compatibleVersions)
        {
          if (compatibleVersion->Version() > latestVersion)
          {
            latestVersion = compatibleVersion->Version();
          }
        }

        if (addon->Version() < latestVersion)
        {
          // pin zip version if it's lesser than latest from repo(s)
          CServiceBroker::GetAddonMgr().AddUpdateRuleToList(addon->ID(),
                                                            AddonUpdateRule::PIN_ZIP_INSTALL);
          CLog::Log(LOGDEBUG, "ADDONS: pinned zip installed Addon: [{}] Version: [{}]",
                    addon->ID(), addon->Version().asString());
        }
        else
        {
          // unpin zip version if it's >= the latest from repos
          CServiceBroker::GetAddonMgr().RemoveUpdateRuleFromList(addon->ID(),
                                                                 AddonUpdateRule::PIN_ZIP_INSTALL);
          CLog::Log(LOGDEBUG, "ADDONS: unpinned zip installed Addon: [{}] Version: [{}]",
                    addon->ID(), addon->Version().asString());
        }
      }
    }
  }

  bool notify = (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                     CSettings::SETTING_ADDONS_NOTIFICATIONS) ||
                 m_isAutoUpdate == AutoUpdateJob::CHOICE_NO) &&
                !IsModal() && dependency == DependencyJob::CHOICE_NO;
  auto eventLog = CServiceBroker::GetEventLog();
  if (eventLog)
    eventLog->Add(
        std::make_shared<const CAddonManagementEvent>(addon, isUpdate ? 24065 : 24084), notify,
        false);

  if (dependency == DependencyJob::CHOICE_NO && m_isAutoUpdate == AutoUpdateJob::CHOICE_YES &&
      addon->LifecycleState() == AddonLifecycleState::BROKEN)
  {
    CLog::Log(LOGDEBUG, "CAddonInstallJob[{}]: auto-disabling due to being marked as broken",
              addon->ID());
    CServiceBroker::GetAddonMgr().DisableAddon(addon->ID(), AddonDisabledReason::USER);
    if (eventLog)
      eventLog->Add(std::make_shared<const CAddonManagementEvent>(addon, 24094), true, false);
  }
  else if (addon->LifecycleState() == AddonLifecycleState::DEPRECATED)
  {
    CLog::Log(LOGDEBUG, "CAddonInstallJob[{}]: installed addon marked as deprecated",
              addon->ID());
    std::string text =
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24168),
                            addon->LifecycleStateDescription());
    if (eventLog)
      eventLog->Add(std::make_shared<const CAddonManagementEvent>(addon, text), true, false);
  }
}

void CAddonInstallJob::ReportPackageError(const AddonPtr& addon, const std::string& fileName)
{
  if (ShouldCancel(0, 1))
  {
    CLog::Log(LOGINFO, "CAddonInstallJob[{}]: canceled", m_addon->ID());
    return;
  }

  // what is missing is told, not only that something is
  if (addon == m_addon)
    ReportInstallError(m_addon->ID(), fileName);
  else
    ReportInstallError(
        m_addon->ID(), m_addon->ID(),
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24142),
                            addon->ID(), addon->Version().asString()));
}

std::string CAddonInstallJob::GetParentRepoId() const
{
  // the origin is empty at least if an add-on is installed for the first time
  return m_addon->Origin().empty() && m_repo ? m_repo->ID() : m_addon->Origin();
}

bool CAddonInstallJob::DownloadPackage(const AddonPtr& addon,
                                       const std::string& path,
                                       const std::string& dest)
{
  if (ShouldCancel(0, 1))
    return false;

  SetText(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
      addon == m_addon ? 24078 : 24079));

  // need to download/copy the package first
  CFileItemList list;
  list.Add(std::make_shared<CFileItem>(path, false));
  list[0]->Select(true);

  return DoFileOperation(CFileOperationJob::ActionReplace, list, dest, true);
}

bool CAddonInstallJob::DoFileOperation(FileAction action, CFileItemList &items, const std::string &file, bool useSameJob /* = true */)
{
  bool result = false;
  if (useSameJob)
  {
    SetFileOperation(action, items, file);

    // temporarily disable auto-closing so not to close the current progress indicator
    bool autoClose = GetAutoClose();
    if (autoClose)
      SetAutoClose(false);
    // temporarily disable updating title or text
    bool updateInformation = GetUpdateInformation();
    if (updateInformation)
      SetUpdateInformation(false);

    result = CFileOperationJob::DoWork();

    SetUpdateInformation(updateInformation);
    SetAutoClose(autoClose);
  }
  else
  {
    CFileOperationJob job(action, items, file);

    // pass our progress indicators to the temporary job and only allow it to
    // show progress updates (no title or text changes)
    job.SetProgressIndicators(GetProgressBar(), GetProgressDialog(), GetUpdateProgress(), false);

    result = job.DoWork();
  }

  return result;
}

void CAddonInstallJob::ReportInstallError(const std::string& addonID, const std::string& fileName, const std::string& message /* = "" */)
{
  AddonPtr addon;
  CServiceBroker::GetAddonMgr().FindInstallableById(addonID, addon);

  MarkFinished();

  std::string msg = message;
  EventPtr activity;
  if (addon != nullptr)
  {
    AddonPtr addon2;
    bool success = CServiceBroker::GetAddonMgr().GetAddon(addonID, addon2, OnlyEnabled::CHOICE_YES);
    if (msg.empty())
    {
      msg = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
          addon2 != nullptr && success ? 113 : 114);
    }

    activity = std::make_shared<const CAddonManagementEvent>(addon, EventLevel::Error, msg);
    if (IsModal())
      HELPERS::ShowOKDialogText(CVariant{m_addon->Name()}, CVariant{msg});
  }
  else
  {
    activity = std::make_shared<const CNotificationEvent>(
        24045,
        !msg.empty() ? msg
                     : StringUtils::Format(
                           CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24143),
                           fileName),
        EventLevel::Error);

    if (IsModal())
      HELPERS::ShowOKDialogText(CVariant{fileName}, CVariant{msg});
  }

  auto eventLog = CServiceBroker::GetEventLog();
  if (eventLog)
    eventLog->Add(activity, !IsModal(), false);
}

CAddonUnInstallJob::CAddonUnInstallJob(const AddonPtr& addon, bool removeData)
  : m_addon(addon), m_removeData(removeData)
{ }

bool CAddonUnInstallJob::DoWork()
{
  ADDON::OnPreUnInstall(m_addon);

  //Unregister addon with the manager to ensure nothing tries
  //to interact with it while we are uninstalling.
  if (!CServiceBroker::GetAddonMgr().UnloadAddon(m_addon->ID()))
  {
    CLog::Log(LOGERROR, "CAddonUnInstallJob[{}]: failed to unload addon.", m_addon->ID());
    return false;
  }

  CFilesystemInstaller fsInstaller;
  if (!fsInstaller.UnInstallFromFilesystem(m_addon->Path()))
  {
    CServiceBroker::GetAddonMgr().CancelAddonChange(m_addon->ID(), true);
    CLog::Log(LOGERROR, "CAddonUnInstallJob[{}]: could not delete addon data.", m_addon->ID());
    return false;
  }

  ClearFavourites();
  if (m_removeData)
  {
    CFileUtils::DeleteItem(m_addon->Profile());
  }

  AddonPtr addon;

  // try to get the addon object from the repository as the local one does not exist anymore
  // if that doesn't work fall back to the local one
  if (!CServiceBroker::GetAddonMgr().FindInstallableById(m_addon->ID(), addon) || addon == nullptr)
  {
    addon = m_addon;
  }

  auto eventLog = CServiceBroker::GetEventLog();
  if (eventLog)
    eventLog->Add(
        std::make_shared<const CAddonManagementEvent>(addon, 24144)); // Add-on uninstalled

  CServiceBroker::GetAddonMgr().OnPostUnInstall(m_addon->ID());

  CAddonDatabase database;
  if (database.Open())
    database.OnPostUnInstall(m_addon->ID());

  ADDON::OnPostUnInstall(m_addon);

  if (m_recurseOrphaned == RecurseOrphaned::CHOICE_YES)
  {
    const auto removedItems = CAddonInstaller::GetInstance().RemoveOrphanedDepsRecursively();

    if (!removedItems.empty())
    {
      CLog::Log(LOGINFO, "AddonUnInstallJob[{}]: removed orphaned dependencies ({})", m_addon->ID(),
                StringUtils::Join(removedItems, ", "));
    }
  }

  return true;
}

void CAddonUnInstallJob::ClearFavourites()
{
  bool bSave = false;
  CFileItemList items;
  CServiceBroker::GetFavouritesService().GetAll(items);
  for (int i = 0; i < items.Size(); i++)
  {
    if (items[i]->GetPath().find(m_addon->ID()) != std::string::npos)
    {
      items.Remove(items[i].get());
      bSave = true;
    }
  }

  if (bSave)
    CServiceBroker::GetFavouritesService().Save(items);
}
} // unnamed namespace
