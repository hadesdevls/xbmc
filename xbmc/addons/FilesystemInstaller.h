/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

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

  bool UnInstallFromFilesystem(const std::string& addonPath) const;

private:
  std::string m_addonFolder;
  std::string m_tempFolder;
  std::string m_destination;
  std::string m_staged;
  std::string m_previous;
  bool m_ready{false};
  bool m_replaced{false};
};
