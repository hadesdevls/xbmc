/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace ADDON
{
class CAddonDatabase;
enum class AddonDisabledReason;

/*!
 * \brief Says how to undo an installation that Kodi or the computer did not live to finish.
 *
 * It is on the disk while the folders of add-ons are being replaced. If there is one when Kodi
 * starts, nothing of that installation is kept: the add-ons have the files and the state they had.
 */
class CAddonInstallJournal
{
public:
  struct Entry
  {
    std::string id;
    std::string name; //!< of its folders, see CFilesystemInstaller::GetName()
    bool isInstalled{false}; //!< There is a previous version
  };

  /*!
   * \brief Write it, after the unpacked files have reached the disk
   * \param entries the add-ons that are going to be replaced or installed
   * \param disabled those that are disabled now, which the installation may enable
   */
  bool Write(const std::vector<Entry>& entries,
             const std::vector<std::pair<std::string, AddonDisabledReason>>& disabled);

  /*! \brief The installation is complete, or undone. False if it is still there. */
  bool Remove();

  /*!
   * \brief Undo what was cut short, and delete the folders that nobody needs any more
   *
   * To be called once, before the installed add-ons are looked for and any of them is installed.
   */
  static void Recover(CAddonDatabase& database);

private:
  std::string m_path;
};
} // namespace ADDON
