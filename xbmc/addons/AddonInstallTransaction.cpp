/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonInstallTransaction.h"

#include "FilesystemInstaller.h"
#include "ServiceBroker.h"
#include "addons/Addon.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/IAddon.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "utils/log.h"

#include <algorithm>
#include <ranges>

namespace ADDON
{
namespace
{
// The repository that a new add-on is recorded with from its first record on
std::string GetOrigin(const CAddonInstallTransaction::Item& item)
{
  if (item.addon->HasMainType(AddonType::REPOSITORY))
    return item.addon->ID();
  return item.repo ? item.repo->ID() : item.addon->Origin();
}
} // unnamed namespace

CAddonInstallTransaction::CAddonInstallTransaction() = default;
CAddonInstallTransaction::~CAddonInstallTransaction() = default;

bool CAddonInstallTransaction::AddBefore(const AddonPtr& addon,
                                         const RepositoryPtr& repo,
                                         const std::string& package)
{
  Item item;
  item.addon = addon;
  item.repo = repo;
  item.isUpdate = CServiceBroker::GetAddonMgr().IsAddonInstalled(addon->ID());
  item.files = std::make_unique<CFilesystemInstaller>();
  if (!item.files->Prepare(package, addon->ID()))
    return false;
  m_items.insert(m_items.begin(), std::move(item));
  return true;
}

bool CAddonInstallTransaction::Apply(const std::vector<std::string>& needed)
{
  auto& manager = CServiceBroker::GetAddonMgr();

  const auto remember = [this, &manager](const std::string& id)
  {
    if (const auto reason = manager.GetDisabledReason(id);
        reason &&
        std::ranges::none_of(m_disabled, [&id](const auto& known) { return known.first == id; }))
      m_disabled.emplace_back(id, *reason);
  };
  for (const auto& id : needed)
    remember(id);
  for (const auto& item : m_items)
    remember(item.addon->ID());

  std::vector<CAddonInstallJournal::Entry> entries;
  for (const auto& item : m_items)
    entries.emplace_back(item.addon->ID(), item.files->GetName(), item.files->HasPrevious());
  if (!m_journal.Write(entries, m_disabled))
  {
    m_failed = m_items.back().addon;
    return false;
  }

  // The add-on that is asked for comes last: it isn't stopped in vain if another one is in use
  for (auto& item : m_items)
  {
    OnPreInstall(item.addon);
    if (!manager.UnloadAddon(item.addon->ID()))
      return Fail(item.addon, true);
    item.unloaded = true;
  }

  for (auto& item : m_items)
  {
    AddonPtr installed;
    if (!item.files->Replace() ||
        !manager.LoadAddon(item.addon->ID(), GetOrigin(item), item.addon->Version(), &installed))
      return Fail(item.addon, false);
    item.addon = std::move(installed);
  }

  if (!Enable())
    return false;

  // From here on it is installed
  if (!m_journal.Remove())
    return Fail(m_items.back().addon, false);

  for (auto& item : m_items)
  {
    manager.FinishAddonChange(item.addon->ID());
    item.files->Commit();
  }
  return true;
}

bool CAddonInstallTransaction::Enable()
{
  auto& manager = CServiceBroker::GetAddonMgr();

  // EnableAddon() accepts the request also when the add-on can't be enabled. One that was installed
  // is needed as it is; one of these isn't installed if it can't be used.
  for (const auto& [id, _] : m_disabled)
    manager.EnableAddon(id);

  // Nor is it if something has disabled it since it was loaded
  for (const auto& item : m_items)
  {
    if (manager.IsAddonDisabled(item.addon->ID()))
      return Fail(item.addon, false);
  }
  return true;
}

bool CAddonInstallTransaction::Fail(const AddonPtr& addon, bool inUse)
{
  CLog::Log(LOGERROR, "Failed to {} add-on '{}'. Undoing the changes made to {} add-on(s)",
            inUse ? "unload" : "replace or load", addon->ID(),
            std::ranges::count_if(m_items, &Item::unloaded));
  m_failed = addon;
  m_failedInUse = inUse;
  RollBack();
  return false;
}

void CAddonInstallTransaction::RollBack()
{
  auto& manager = CServiceBroker::GetAddonMgr();

  // while all of them are still loaded: an add-on that is not there can't be disabled
  for (const auto& [id, reason] : m_disabled)
  {
    const auto current = manager.GetDisabledReason(id);
    if (manager.IsAddonInstalled(id) && current != reason &&
        !(current ? manager.UpdateDisabledReason(id, reason) : manager.DisableAddon(id, reason)))
      CLog::Log(LOGERROR, "Add-on '{}' was disabled and can't be disabled again", id);
  }

  std::vector<bool> restored;
  for (const auto& item : m_items | std::views::reverse)
  {
    manager.RejectAddon(item.addon->ID());
    restored.insert(restored.begin(), !item.unloaded || item.files->Restore());
  }

  // each one starts again after those that it needs
  for (size_t i = 0; i < m_items.size(); ++i)
  {
    if (m_items[i].unloaded)
      manager.CancelAddonChange(m_items[i].addon->ID(), restored[i]);
  }

  // What can't be undone now is undone at the next start
  if (std::ranges::find(restored, false) != restored.end() || !m_journal.Remove())
  {
    for (const auto& item : m_items)
      item.files->Keep();
  }
}
} // namespace ADDON
