/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NFSLinkPaths.h"

#include "music/MusicDatabase.h"
#include "video/VideoDatabase.h"
#include "view/ViewDatabase.h"

namespace
{
// The end of what is below a folder, its path ending in a slash: '0' comes after '/'. A range is
// found with the index of the paths, which LIKE is not.
std::string EndOf(std::string folder)
{
  folder.back() = '0';
  return folder;
}
} // unnamed namespace

CNfsLinkPaths::CNfsLinkPaths() = default;
CNfsLinkPaths::~CNfsLinkPaths() = default;

bool CNfsLinkPaths::KeepsTarget(const std::string& target, const std::string& own)
{
  if (!m_open)
  {
    m_open = true;
    m_video = std::make_unique<CVideoDatabase>();
    m_music = std::make_unique<CMusicDatabase>();
    m_view = std::make_unique<CViewDatabase>();
    // What can't be asked is not changed
    if (!m_video->Open() || !m_music->Open() || !m_view->Open())
      m_video.reset();
    else
      m_anyTarget = Known(target.substr(0, target.find('/', target.find("://") + 3) + 1)) > 0;
  }
  if (!m_video)
    return true;
  if (!m_anyTarget)
    return false;

  const int known = Known(target);
  return known > 0 && known >= Known(own);
}

// How many paths, files and songs, and views, are stored: of a folder and all below it, or of a file
int CNfsLinkPaths::Known(const std::string& path) const
{
  if (!path.ends_with('/'))
  {
    const size_t slash = path.rfind('/') + 1;
    const std::string folder = path.substr(0, slash);
    const std::string file = path.substr(slash);
    return m_video->GetSingleValueInt(m_video->PrepareSQL(
               "SELECT COUNT(1) FROM files JOIN path ON path.idPath = files.idPath "
               "WHERE path.strPath = '%s' AND files.strFilename = '%s'",
               folder.c_str(), file.c_str())) +
           m_music->GetSingleValueInt(m_music->PrepareSQL(
               "SELECT COUNT(1) FROM song JOIN path ON path.idPath = song.idPath "
               "WHERE path.strPath = '%s' AND song.strFileName = '%s'",
               folder.c_str(), file.c_str()));
  }

  const std::string end = EndOf(path);
  const auto count = [&path, &end](const CDatabase& database, const char* sql)
  { return database.GetSingleValueInt(database.PrepareSQL(sql, path.c_str(), end.c_str())); };
  return count(*m_video, "SELECT COUNT(1) FROM path WHERE strPath >= '%s' AND strPath < '%s'") +
         count(*m_video, "SELECT COUNT(1) FROM files JOIN path ON path.idPath = files.idPath "
                         "WHERE path.strPath >= '%s' AND path.strPath < '%s'") +
         count(*m_music, "SELECT COUNT(1) FROM path WHERE strPath >= '%s' AND strPath < '%s'") +
         count(*m_music, "SELECT COUNT(1) FROM song JOIN path ON path.idPath = song.idPath "
                         "WHERE path.strPath >= '%s' AND path.strPath < '%s'") +
         count(*m_view, "SELECT COUNT(1) FROM view WHERE path >= '%s' AND path < '%s'");
}
