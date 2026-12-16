/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace ADDON
{

  class IAddonInstanceHandler;

  class CAddonInfo;
  using AddonInfoPtr = std::shared_ptr<CAddonInfo>;

  class CAddonDll;

  class CBinaryAddonBase : public std::enable_shared_from_this<CBinaryAddonBase>
  {
  public:
    explicit CBinaryAddonBase(const AddonInfoPtr& addonInfo) : m_addonInfo(addonInfo) { }

    const std::string& ID() const;

    std::shared_ptr<CAddonDll> GetAddon(IAddonInstanceHandler* handler);
    void ReleaseAddon(IAddonInstanceHandler* handler);
    size_t UsedInstanceCount() const;

    std::shared_ptr<CAddonDll> GetActiveAddon();

    /*!
     * @brief Tell an instance of installs, updates and uninstalls of the add-on
     * (IAddonInstanceHandler::ObserveInstalls())
     */
    void ObserveInstalls(const std::shared_ptr<IAddonInstanceHandler>& handler);

    void OnPreInstall() const;
    void OnPostInstall(bool update, bool modal) const;
    void OnPreUnInstall() const;
    void OnPostUnInstall() const;

  private:
    std::vector<std::weak_ptr<IAddonInstanceHandler>> InstallObservers() const;

    AddonInfoPtr m_addonInfo;

    mutable CCriticalSection m_critSection;
    std::shared_ptr<CAddonDll> m_activeAddon;
    std::unordered_set<IAddonInstanceHandler*> m_activeAddonHandlers;
    std::vector<std::weak_ptr<IAddonInstanceHandler>> m_installObservers;
  };

} /* namespace ADDON */
