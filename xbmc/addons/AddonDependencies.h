/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ADDON
{
class CAddonRepos;
class CRepository;
class IAddon;
struct DependencyInfo;

/*!
 * \brief Finds all that an add-on needs, and changes nothing.
 *
 * Add-ons that are missing or too old are looked for where CAddonRepos::FindDependency() allows it:
 * in the official repositories, and in the one of the add-on that needs them. What those need is
 * found as well, so an installation knows before its first change whether it can be completed.
 */
class CAddonDependencies
{
public:
  using AddonPtr = std::shared_ptr<IAddon>;
  using RepositoryPtr = std::shared_ptr<CRepository>;

  CAddonDependencies();
  ~CAddonDependencies();

  /*!
   * \brief Find what an add-on needs
   * \param addon the add-on that is going to be installed
   * \param repoId the repository it comes from, empty if none
   * \return false if something is not available, see GetUnavailable()
   */
  bool Find(const AddonPtr& addon, const std::string& repoId);

  /*! \brief The add-ons to install or update, each one after those that it needs itself */
  const std::vector<std::pair<AddonPtr, RepositoryPtr>>& GetToInstall() const
  {
    return m_toInstall;
  }

  /*! \brief The installed add-ons that are needed, each one after those that it needs itself */
  const std::vector<std::string>& GetInstalled() const { return m_installed; }

  /*! \brief ID and version of what is not available, after a failed Find() */
  const std::pair<std::string, std::string>& GetUnavailable() const { return m_unavailable; }

private:
  bool FindFor(const std::string& addonId,
               const std::vector<DependencyInfo>& dependencies,
               const std::string& repoId,
               bool isInstalled);
  bool SetUnavailable(const std::string& addonId, const DependencyInfo& dependency);

  std::unique_ptr<CAddonRepos> m_repos; // reads the content of all repositories: only if needed
  std::map<std::string, AddonPtr, std::less<>> m_new; // the add-on itself and m_toInstall
  std::set<std::string, std::less<>> m_checked;
  std::vector<std::pair<AddonPtr, RepositoryPtr>> m_toInstall;
  std::vector<std::string> m_installed;
  std::pair<std::string, std::string> m_unavailable;
};
} // namespace ADDON
