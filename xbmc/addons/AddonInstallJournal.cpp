/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonInstallJournal.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "FilesystemInstaller.h"
#include "addons/AddonDatabase.h"
#include "addons/addoninfo/AddonInfo.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <charconv>
#include <set>

#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace XFILE;

namespace ADDON
{
namespace
{
constexpr const char* FOLDER = "special://home/addons/temp/";
constexpr const char* EXTENSION = ".journal";

// One line for each thing to undo, and a last one that tells that none is missing
constexpr std::string_view DATABASE = "database ";
constexpr std::string_view DISABLED = "disabled ";
constexpr std::string_view UPDATE = "update ";
constexpr std::string_view INSTALL = "install ";
constexpr std::string_view END = "end";

struct Contents
{
  std::string database;
  std::vector<CAddonInstallJournal::Entry> entries;
  std::vector<std::pair<std::string, AddonDisabledReason>> disabled;
};

// The database that has the state of the add-ons belongs to the profile
std::string GetDatabaseFolder()
{
  return CSpecialProtocol::TranslatePath("special://database/");
}

// An ID or the name of a folder, never a path to somewhere else
bool IsName(std::string_view name)
{
  return !name.empty() && name != "." && name != ".." &&
         name.find_first_of("/\\ ") == std::string_view::npos;
}

// The name of a file may reach the disk long before what is in it. The old files of an add-on are
// deleted once it is installed, so the new ones have to be there by then.
void SyncFiles()
{
#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
  const int fd =
      open(CSpecialProtocol::TranslatePath(FOLDER).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0 || syncfs(fd) != 0)
    CLog::Log(LOGWARNING, "Can't make sure that the files of an add-on are on the disk");
  if (fd >= 0)
    close(fd);
#endif
}

bool Read(const std::string& path, Contents& contents)
{
  CFile file;
  std::vector<uint8_t> buffer;
  if (file.LoadFile(path, buffer) <= 0)
    return false;

  bool complete = false;
  for (const auto& text : StringUtils::Split(std::string(buffer.begin(), buffer.end()), "\n"))
  {
    std::string_view line{text};
    const auto word = [&line](std::string_view prefix)
    {
      if (!line.starts_with(prefix))
        return false;
      line.remove_prefix(prefix.size());
      return true;
    };

    if (line.empty())
      continue;
    if (line == END)
      complete = true;
    else if (word(DATABASE))
      contents.database = line;
    else
    {
      const bool disabled = word(DISABLED);
      const bool update = !disabled && word(UPDATE);
      if (!disabled && !update && !word(INSTALL))
        return false;

      const size_t space = line.find(' ');
      if (space == std::string_view::npos)
        return false;
      const std::string_view first = line.substr(0, space);
      const std::string_view id = line.substr(space + 1);
      if (!IsName(first) || !IsName(id))
        return false;

      if (disabled)
      {
        int reason = 0;
        if (std::from_chars(first.data(), first.data() + first.size(), reason).ec != std::errc())
          return false;
        contents.disabled.emplace_back(id, static_cast<AddonDisabledReason>(reason));
      }
      else
        contents.entries.emplace_back(std::string(id), std::string(first), update);
    }
  }
  return complete;
}

bool Delete(const std::string& path)
{
  return !CFile::Exists(path, false) || CFile::Delete(path);
}
} // unnamed namespace

bool CAddonInstallJournal::Write(
    const std::vector<Entry>& entries,
    const std::vector<std::pair<std::string, AddonDisabledReason>>& disabled)
{
  SyncFiles();

  std::string text = StringUtils::Format("{}{}\n", DATABASE, GetDatabaseFolder());
  for (const auto& [id, reason] : disabled)
    text += StringUtils::Format("{}{} {}\n", DISABLED, static_cast<int>(reason), id);
  for (const auto& [id, name, isInstalled] : entries)
    text += StringUtils::Format("{}{} {}\n", isInstalled ? UPDATE : INSTALL, name, id);
  text += StringUtils::Format("{}\n", END);

  m_path = FOLDER + StringUtils::CreateUUID() + EXTENSION;
  CFile file;
  if (file.OpenForWrite(m_path, true) &&
      file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size()))
  {
    file.Flush();
    file.Close();
    return true;
  }
  file.Close();
  CLog::Log(LOGERROR, "Failed to write '{}'", m_path);
  Remove();
  return false;
}

bool CAddonInstallJournal::Remove()
{
  if (m_path.empty())
    return true;
  if (!Delete(m_path))
  {
    CLog::Log(LOGERROR, "Failed to delete '{}'", m_path);
    return false;
  }
  m_path.clear();
  return true;
}

void CAddonInstallJournal::Recover(CAddonDatabase& database)
{
  CFileItemList items;
  if (!CDirectory::Exists(FOLDER, false) ||
      !CDirectory::GetDirectory(FOLDER, items, "",
                                DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_BYPASS_CACHE))
    return;

  std::set<std::string, std::less<>> needed;
  for (const auto& item : items)
  {
    if (item->IsFolder() || !item->GetPath().ends_with(EXTENSION))
      continue;

    // Without its last line, nothing has been changed yet
    Contents contents;
    bool undone = true;
    if (Read(item->GetPath(), contents))
    {
      for (const auto& [id, name, isInstalled] : contents.entries)
      {
        CLog::Log(LOGWARNING, "The installation of add-on '{}' was cut short, undoing it", id);
        undone = CFilesystemInstaller::Undo(id, name, isInstalled) && undone;
      }

      const bool sameDatabase = contents.database == GetDatabaseFolder();
      for (const auto& [id, reason] : contents.disabled)
      {
        if (sameDatabase)
          undone = database.DisableAddon(id, reason) && undone;
        else
          CLog::Log(LOGWARNING, "Add-on '{}' was disabled in another profile, and may not be now",
                    id);
      }
    }

    // The next start needs the folders of one that can't be undone now, or that is still there
    if (!undone || !Delete(item->GetPath()))
    {
      CLog::Log(LOGERROR, "Failed to undo the installation in '{}'", item->GetPath());
      for (const auto& entry : contents.entries)
        needed.insert(entry.name);
    }
  }

  CFilesystemInstaller::DeleteLeftovers(needed);
}
} // namespace ADDON
