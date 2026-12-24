/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "FilesystemInstaller.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/FileOperationJob.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

using namespace XFILE;

namespace
{
// An add-on that is not in place yet, and one that no longer is
constexpr const char* STAGED = ".new";
constexpr const char* PREVIOUS = ".old";

bool UnpackArchive(std::string path, const std::string& dest)
{
  if (!URIUtils::IsProtocol(path, "zip"))
    path = URIUtils::CreateArchivePath("zip", CURL(path), "").Get();

  CFileItemList files;
  if (!CDirectory::GetDirectory(path, files, "", DIR_FLAG_DEFAULTS))
    return false;

  if (files.Size() == 1 && files[0]->IsFolder())
  {
    path = files[0]->GetPath();
    files.Clear();
    if (!CDirectory::GetDirectory(path, files, "", DIR_FLAG_DEFAULTS))
      return false;
  }
  CLog::Log(LOGDEBUG, "Unpacking {} to {}", path, dest);

  for (auto i = 0; i < files.Size(); ++i)
    files[i]->Select(true);

  CFileOperationJob job(CFileOperationJob::ActionCopy, files, dest);
  return job.DoWork();
}
} // unnamed namespace

CFilesystemInstaller::CFilesystemInstaller()
  : m_addonFolder(CSpecialProtocol::TranslatePath("special://home/addons/")),
    m_tempFolder(CSpecialProtocol::TranslatePath("special://home/addons/temp/"))
{
}

CFilesystemInstaller::~CFilesystemInstaller()
{
  // Only the new, unpacked files are disposable. A failed restore may
  // have left the user's previous version in m_previous.
  if (!m_staged.empty() && !m_replaced && !m_keep && !CDirectory::RemoveRecursive(m_staged))
    CLog::Log(LOGWARNING, "Failed to remove staged add-on files in '{}'", m_staged);
}

bool CFilesystemInstaller::Prepare(const std::string& archive, const std::string& addonId)
{
  if (!m_staged.empty())
    return false;
  m_destination = URIUtils::AddFileToFolder(m_addonFolder, addonId);
  m_name = StringUtils::CreateUUID();
  const auto path = URIUtils::AddFileToFolder(m_tempFolder, GetStagedName(m_name));
  if (CDirectory::Exists(path) || !CDirectory::Create(path))
    return false;
  m_staged = path;
  if (!UnpackArchive(archive, m_staged))
  {
    CLog::Log(LOGERROR, "Failed to unpack archive '{}' to '{}'", archive, m_staged);
    return false;
  }
  m_ready = true;
  return true;
}

bool CFilesystemInstaller::Replace()
{
  if (!m_ready)
    return false;
  m_ready = false;
  if (CDirectory::Exists(m_destination))
  {
    const auto previous = URIUtils::AddFileToFolder(m_tempFolder, m_name + PREVIOUS);
    if (CDirectory::Exists(previous) || !CFile::Rename(m_destination, previous))
    {
      CLog::Log(LOGERROR, "Failed to move old add-on files from '{}' to '{}'", m_destination,
                previous);
      return false;
    }
    m_previous = previous;
  }
  if (!CFile::Rename(m_staged, m_destination))
  {
    CLog::Log(LOGERROR, "Failed to move new add-on files from '{}' to '{}'", m_staged,
              m_destination);
    return false;
  }
  m_replaced = true;
  return true;
}

bool CFilesystemInstaller::Restore()
{
  if (m_replaced && (CDirectory::Exists(m_staged) || !CFile::Rename(m_destination, m_staged)))
  {
    CLog::Log(LOGERROR, "Cannot move rejected add-on '{}' aside. Previous files at '{}'",
              m_destination, m_previous);
    return false;
  }
  m_replaced = false;
  if (!m_previous.empty() &&
      (CDirectory::Exists(m_destination) || !CFile::Rename(m_previous, m_destination)))
  {
    CLog::Log(LOGERROR, "Cannot restore '{}' from '{}'", m_destination, m_previous);
    return false;
  }
  m_previous.clear();
  return true;
}

void CFilesystemInstaller::Commit()
{
  if (!m_replaced)
    return;
  m_staged.clear();
  m_replaced = false;
  if (!m_previous.empty() && !CDirectory::RemoveRecursive(m_previous))
    CLog::Log(LOGWARNING, "Failed to delete old add-on files in '{}'", m_previous);
  m_previous.clear();
}

std::string CFilesystemInstaller::GetStagedName(const std::string& name)
{
  return name + STAGED;
}

bool CFilesystemInstaller::HasPrevious() const
{
  return CDirectory::Exists(m_destination);
}

bool CFilesystemInstaller::Undo(const std::string& addonId,
                                const std::string& name,
                                bool isInstalled)
{
  const CFilesystemInstaller folders;
  const auto destination = URIUtils::AddFileToFolder(folders.m_addonFolder, addonId);
  const auto staged = URIUtils::AddFileToFolder(folders.m_tempFolder, GetStagedName(name));
  const auto previous = URIUtils::AddFileToFolder(folders.m_tempFolder, name + PREVIOUS);

  // The previous one has not been moved, or is back
  if (isInstalled && !CDirectory::Exists(previous, false))
    return true;

  if (CDirectory::Exists(destination, false))
  {
    // The new one is not there yet: that is another one
    if (CDirectory::Exists(staged, false))
      return true;
    if (!CFile::Rename(destination, staged))
    {
      CLog::Log(LOGERROR, "Cannot move the new files of '{}' aside", destination);
      return false;
    }
  }
  if (isInstalled && !CFile::Rename(previous, destination))
  {
    CLog::Log(LOGERROR, "Cannot restore '{}' from '{}'", destination, previous);
    return false;
  }
  return true;
}

void CFilesystemInstaller::DeleteLeftovers(const std::set<std::string, std::less<>>& needed)
{
  CFileItemList items;
  CDirectory::GetDirectory(CFilesystemInstaller().m_tempFolder, items, "",
                           DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_BYPASS_CACHE);
  for (const auto& item : items)
  {
    std::string path = item->GetPath();
    URIUtils::RemoveSlashAtEnd(path);
    std::string name = URIUtils::GetFileName(path);
    if (!item->IsFolder() || !(name.ends_with(STAGED) || name.ends_with(PREVIOUS)))
      continue;

    name.erase(name.size() - std::string_view(STAGED).size());
    if (needed.contains(name))
      continue;

    CLog::Log(LOGINFO, "Deleting the files that an installation has left in '{}'", path);
    if (!CDirectory::RemoveRecursive(item->GetPath()))
      CLog::Log(LOGWARNING, "Failed to delete '{}'", path);
  }
}

bool CFilesystemInstaller::UnInstallFromFilesystem(const std::string& addonFolder) const
{
  const std::string tempFolder =
      URIUtils::AddFileToFolder(m_tempFolder, StringUtils::CreateUUID() + PREVIOUS);
  if (!CFile::Rename(addonFolder, tempFolder))
  {
    CLog::Log(LOGERROR, "Failed to move old addon files from '{}' to '{}'", addonFolder,
              tempFolder);
    return false;
  }

  if (!CDirectory::RemoveRecursive(tempFolder))
  {
    CLog::Log(LOGWARNING, "Failed to delete old addon files in '{}'", tempFolder);
  }
  return true;
}
