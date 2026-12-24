/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlaylistDirectory.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/FrameMoveGuardLock.h"
#include "playlists/PlayList.h"

#include <memory>

using namespace KODI;
using namespace XFILE;

CPlaylistDirectory::CPlaylistDirectory() = default;

CPlaylistDirectory::~CPlaylistDirectory() = default;

bool CPlaylistDirectory::GetDirectory(const CURL& url, CFileItemList &items)
{
  PLAYLIST::Id playlistId = PLAYLIST::Id::TYPE_NONE;
  if (url.IsProtocol("playlistmusic"))
    playlistId = PLAYLIST::Id::TYPE_MUSIC;
  else if (url.IsProtocol("playlistvideo"))
    playlistId = PLAYLIST::Id::TYPE_VIDEO;

  if (playlistId == PLAYLIST::Id::TYPE_NONE)
    return false;

  // Hades: the items are the playlist's, and the main thread reads and changes them (the playlist
  // windows list them on that thread and keep them). Another thread (a job that fills a list of the
  // skin, a Python add-on's listing) gets copies, made with the frame move guard held, and sets
  // the properties below on those: it wrote them on the main thread's items while that thread read
  // them, and its list, as it ended, freed what they keep for drawing (their layouts) while that
  // thread drew them.
  const CFrameMoveGuardLock guard;
  const PLAYLIST::CPlayList& playlist = CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId);
  // the items as they are at one moment: the playlist can change on another thread meanwhile
  const std::vector<CFileItemPtr> entries = playlist.GetItems();
  items.Reserve(entries.size());

  for (int i = 0; i < static_cast<int>(entries.size()); ++i)
  {
    const CFileItemPtr item = guard.Held() ? std::make_shared<CFileItem>(*entries[i]) : entries[i];
    item->SetProperty("playlistposition", i);
    item->SetProperty("playlisttype", static_cast<int>(playlistId));
    //item->SetProgramCount(i); // the programCount is set as items are added!
    items.Add(item);
  }

  return true;
}
