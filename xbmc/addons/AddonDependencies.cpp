/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonDependencies.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/AddonRepos.h"
#include "addons/AddonVersion.h"
#include "addons/IAddon.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "utils/log.h"

namespace ADDON
{
CAddonDependencies::CAddonDependencies() = default;
CAddonDependencies::~CAddonDependencies() = default;

bool CAddonDependencies::Find(const AddonPtr& addon, const std::string& repoId)
{
  m_new.clear();
  m_checked.clear();
  m_toInstall.clear();
  m_installed.clear();
  m_unavailable = {};

  m_new.try_emplace(addon->ID(), addon);
  return FindFor(addon->ID(), addon->GetDependencies(), repoId, false);
}

bool CAddonDependencies::FindFor(const std::string& addonId,
                                 const std::vector<DependencyInfo>& dependencies,
                                 const std::string& repoId,
                                 bool isInstalled)
{
  auto& manager = CServiceBroker::GetAddonMgr();

  for (const auto& dependency : dependencies)
  {
    // this installation brings it already, for another one that needs it or because both need each
    // other
    if (const auto it = m_new.find(dependency.id); it != m_new.end())
    {
      if (!it->second->MeetsVersion(dependency.versionMin, dependency.version))
        return SetUnavailable(addonId, dependency);
      continue;
    }

    // Hades: one that is only optional, and that somebody has turned off, stays off and as it is,
    // unless another add-on can't do without it. One that was never turned on (its reason is
    // NONE) comes with the add-on, as before.
    if (dependency.optional &&
        manager.GetDisabledReason(dependency.id) == AddonDisabledReason::USER)
    {
      CLog::Log(LOGINFO, "Add-on '{}' can use '{}', which is turned off and stays so", addonId,
                dependency.id);
      continue;
    }

    // what is installed, and not an instance that runs: that one may be of the version before
    const AddonInfoPtr installed = manager.GetAddonInfo(dependency.id, AddonType::UNKNOWN);
    if (installed ? installed->MeetsVersion(dependency.versionMin, dependency.version)
                  : dependency.optional)
    {
      if (installed && m_checked.insert(dependency.id).second)
      {
        if (!FindFor(dependency.id, installed->GetDependencies(), installed->Origin(), true))
          return false;
        m_installed.emplace_back(dependency.id);
      }
      continue;
    }

    AddonPtr found;
    if (isInstalled)
    {
      // an add-on that is installed already lacks it. It isn't brought with this installation, but
      // it has to exist
      if (!manager.FindInstallableById(dependency.id, found) ||
          !found->MeetsVersion(dependency.versionMin, dependency.version))
        return SetUnavailable(addonId, dependency);
      if (m_checked.insert(dependency.id).second &&
          !FindFor(dependency.id, found->GetDependencies(), found->Origin(), true))
        return false;
      continue;
    }

    if (!m_repos)
      m_repos = std::make_unique<CAddonRepos>();

    RepositoryPtr repo;
    if (!m_repos->IsValid() || !m_repos->FindDependency(dependency.id, repoId, found, repo) ||
        !found->MeetsVersion(dependency.versionMin, dependency.version))
      return SetUnavailable(addonId, dependency);

    m_new.try_emplace(dependency.id, found);
    if (!FindFor(dependency.id, found->GetDependencies(), found->Origin(), false))
      return false;

    m_toInstall.emplace_back(std::move(found), std::move(repo));
  }
  return true;
}

bool CAddonDependencies::SetUnavailable(const std::string& addonId,
                                        const DependencyInfo& dependency)
{
  CLog::Log(LOGERROR, "Add-on '{}' needs '{}' version {}, which is not available", addonId,
            dependency.id, dependency.version.asString());
  m_unavailable = {dependency.id, dependency.version.asString()};
  return false;
}
} // namespace ADDON
