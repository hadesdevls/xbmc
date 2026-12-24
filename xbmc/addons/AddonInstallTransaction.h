/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/AddonInstallJournal.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

class CFilesystemInstaller;

namespace ADDON
{
class CRepository;
class IAddon;
enum class AddonDisabledReason;

/*!
 * \brief Installs an add-on and all that it needs, or nothing.
 *
 * Every package is unpacked before the first change. If one of the add-ons can't be replaced or
 * loaded, all of them are again what they were: installed or not, with their files and their
 * record, enabled or disabled. So they are at the next start if this one, or the power, ends in
 * between (CAddonInstallJournal).
 */
class CAddonInstallTransaction
{
public:
  using AddonPtr = std::shared_ptr<IAddon>;
  using RepositoryPtr = std::shared_ptr<CRepository>;

  struct Item
  {
    AddonPtr addon; //!< The one to install; after Apply(), the one installed
    RepositoryPtr repo; //!< Where it comes from, nullptr if from a file
    bool isUpdate{false};
    bool unloaded{false};
    std::unique_ptr<CFilesystemInstaller> files;
  };

  CAddonInstallTransaction();
  ~CAddonInstallTransaction();
  CAddonInstallTransaction(const CAddonInstallTransaction&) = delete;
  CAddonInstallTransaction& operator=(const CAddonInstallTransaction&) = delete;

  /*!
   * \brief Unpack an add-on, next to the installed ones
   * \param addon the add-on, to be installed before the ones that have been added already
   * \param repo the repository it comes from, nullptr if from a file
   * \param package the package or folder it is copied from
   */
  bool AddBefore(const AddonPtr& addon, const RepositoryPtr& repo, const std::string& package);

  /*!
   * \brief Install all that has been added
   * \param needed the installed add-ons that these need. A disabled one is enabled.
   * \return false if everything is as it was, see GetFailed()
   */
  bool Apply(const std::vector<std::string>& needed);

  const std::vector<Item>& GetItems() const { return m_items; }

  /*! \brief After a failed Apply(), the add-on that could not be installed */
  const AddonPtr& GetFailed() const { return m_failed; }

  /*! \brief True if it failed only because that add-on is in use, or is being changed already */
  bool IsFailedInUse() const { return m_failedInUse; }

private:
  bool Fail(const AddonPtr& addon, bool inUse);
  bool Enable();
  void RollBack();

  std::vector<Item> m_items;
  std::vector<std::pair<std::string, AddonDisabledReason>> m_disabled; // before Apply()
  CAddonInstallJournal m_journal;
  AddonPtr m_failed;
  bool m_failedInUse{false};
};
} // namespace ADDON
