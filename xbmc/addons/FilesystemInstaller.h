/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <functional>
#include <set>
#include <string>

/*!
 * Responsible for safely unpacking/copying/removing addon files from/to the addon folder.
 */
class CFilesystemInstaller
{
public:
  CFilesystemInstaller();
  ~CFilesystemInstaller();
  CFilesystemInstaller(const CFilesystemInstaller&) = delete;
  CFilesystemInstaller& operator=(const CFilesystemInstaller&) = delete;

  //! Prepare the replacement while the old add-on is still available.
  bool Prepare(const std::string& archive, const std::string& addonId);
  //! Swap folders. Keep the previous one until the new add-on has loaded.
  bool Replace();
  bool Restore();
  void Commit();

  //! Leave the folders as they are for the next start, which can still tell which one is which.
  void Keep() { m_keep = true; }

  //! The name of the folders that this one uses until Commit()
  const std::string& GetName() const { return m_name; }

  //! The one of them with the new files, before Replace()
  static std::string GetStagedName(const std::string& name);

  //! Whether the add-on has files that this one is going to replace
  bool HasPrevious() const;

  //! Do at the next start what Restore() would have done.
  static bool Undo(const std::string& addonId, const std::string& name, bool isInstalled);

  //! Delete the folders that replaced or removed add-ons have left, except those of these names.
  static void DeleteLeftovers(const std::set<std::string, std::less<>>& needed);

  bool UnInstallFromFilesystem(const std::string& addonPath) const;

private:
  std::string m_addonFolder;
  std::string m_tempFolder;
  std::string m_name;
  std::string m_destination;
  std::string m_staged;
  std::string m_previous;
  bool m_ready{false};
  bool m_replaced{false};
  bool m_keep{false};
};
