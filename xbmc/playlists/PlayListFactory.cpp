/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayListFactory.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/ApplicationPlay.h"
#include "dialogs/GUIDialogBusy.h"
#include "messaging/ApplicationMessenger.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListASX.h"
#include "playlists/PlayListB4S.h"
#include "playlists/PlayListM3U.h"
#include "playlists/PlayListPLS.h"
#include "playlists/PlayListRAM.h"
#include "playlists/PlayListURL.h"
#include "playlists/PlayListWPL.h"
#include "playlists/PlayListXML.h"
#include "playlists/PlayListXSPF.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <atomic>
#include <chrono>
#include <utility>

namespace KODI::PLAYLIST
{

CPlayList* CPlayListFactory::Create(const CURL& url)
{
  CFileItem item{url.Get(), false};

  if (url.HasOption("mimetype"))
  {
    item.SetContentLookup(false);
    item.SetMimeType(url.GetOption("mimetype"));
  }

  return Create(item);
}

CPlayList* CPlayListFactory::Create(const std::string& filename)
{
  CFileItem item(filename,false);
  return Create(item);
}

CPlayListFactory::LoadResult CPlayListFactory::CreateAndLoad(CFileItem& item,
                                                             const std::string& path,
                                                             std::unique_ptr<CPlayList>& playlist)
{
  playlist.reset();
  if (!CApplicationPlay::AsksAServer(path) || !CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    playlist.reset(Create(item));
    if (!playlist)
      return LoadResult::NO_PLAYLIST;
    return playlist->Load(path) ? LoadResult::LOADED : LoadResult::NOT_LOADED;
  }

  // the work owns all it uses: the wait may be cancelled before it ends
  struct Made
  {
    Made(const CFileItem& toLoad, std::string toPath) : item(toLoad), path(std::move(toPath)) {}
    CFileItem item;
    const std::string path;
    std::unique_ptr<CPlayList> playlist;
    bool loaded{false};
  };
  const auto made = std::make_shared<Made>(item, path);
  const auto start = std::chrono::steady_clock::now();
  const bool ended = CGUIDialogBusy::WaitDetached(
      [made](const std::atomic<bool>&)
      {
        made->playlist.reset(Create(made->item));
        if (made->playlist)
          made->loaded = made->playlist->Load(made->path);
      },
      100, true);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();
  if (!ended)
  {
    CLog::Log(LOGINFO,
              "CPlayListFactory: {} is not loaded: the wait for its server was cancelled after {} "
              "ms",
              CURL::GetRedacted(path), ms);
    return LoadResult::CANCELLED;
  }
  // the work has ended and let go of it
  item.SetMimeType(made->item.GetMimeType());
  playlist = std::move(made->playlist);
  if (ms >= 100)
    CLog::Log(LOGINFO, "CPlayListFactory: {} was read in {} ms, the interface going on meanwhile",
              CURL::GetRedacted(path), ms);
  if (!playlist)
    return LoadResult::NO_PLAYLIST;
  return made->loaded ? LoadResult::LOADED : LoadResult::NOT_LOADED;
}

CPlayList* CPlayListFactory::Create(const CFileItem& item)
{
  if (NETWORK::IsInternetStream(item))
  {
    // Ensure the MIME type has been retrieved for http:// and shout:// streams
    // (Hades: not for an item whose content is not to be looked up)
    if (item.GetMimeType().empty())
      const_cast<CFileItem&>(item).FillInMimeType(item.ContentLookup());

    std::string strMimeType = item.GetMimeType();
    StringUtils::ToLower(strMimeType);

    if (strMimeType == "video/x-ms-asf"
    || strMimeType == "video/x-ms-asx"
    || strMimeType == "video/x-ms-wmv"
    || strMimeType == "video/x-ms-wma"
    || strMimeType == "video/x-ms-wfs"
    || strMimeType == "video/x-ms-wvx"
    || strMimeType == "video/x-ms-wax")
      return new CPlayListASX();

    if (strMimeType == "audio/x-pn-realaudio")
      return new CPlayListRAM();

    if (strMimeType == "audio/x-scpls"
    || strMimeType == "playlist"
    || strMimeType == "text/html")
      return new CPlayListPLS();

    // online m3u8 files are for hls streaming -- do not treat as playlist
    if (strMimeType == "audio/x-mpegurl" && !item.IsType(".m3u8"))
      return new CPlayListM3U();

    if (strMimeType == "application/vnd.ms-wpl")
      return new CPlayListWPL();

    if (strMimeType == "application/xspf+xml")
      return new CPlayListXSPF();
  }

  const std::string& path = item.GetDynPath();

  std::string extension = URIUtils::GetExtension(path);
  StringUtils::ToLower(extension);

  if (extension == ".m3u" || (extension == ".m3u8" && !NETWORK::IsInternetStream(item)) ||
      extension == ".strm")
    return new CPlayListM3U();

  if (extension == ".pls")
    return new CPlayListPLS();

  if (extension == ".b4s")
    return new CPlayListB4S();

  if (extension == ".wpl")
    return new CPlayListWPL();

  if (extension == ".asx")
    return new CPlayListASX();

  if (extension == ".ram")
    return new CPlayListRAM();

  if (extension == ".url")
    return new CPlayListURL();

  if (extension == ".pxml")
    return new CPlayListXML();

  if (extension == ".xspf")
    return new CPlayListXSPF();

  return NULL;

}

bool CPlayListFactory::IsPlaylist(const CFileItem& item)
{
  std::string strMimeType = item.GetMimeType();
  StringUtils::ToLower(strMimeType);

/* These are a bit uncertain
  if(strMimeType == "video/x-ms-asf"
  || strMimeType == "video/x-ms-asx"
  || strMimeType == "video/x-ms-wmv"
  || strMimeType == "video/x-ms-wma"
  || strMimeType == "video/x-ms-wfs"
  || strMimeType == "video/x-ms-wvx"
  || strMimeType == "video/x-ms-wax"
  || strMimeType == "video/x-ms-asf")
    return true;
*/

  // online m3u8 files are hls:// -- do not treat as playlist
  if (NETWORK::IsInternetStream(item) && item.IsType(".m3u8"))
    return false;

  if(strMimeType == "audio/x-pn-realaudio"
  || strMimeType == "playlist"
  || strMimeType == "audio/x-mpegurl")
    return true;

  return IsPlaylist(item.GetDynURL());
}

bool CPlayListFactory::IsPlaylist(const CURL& url)
{
  return url.HasExtension(".m3u|.m3u8|.b4s|.pls|.strm|.wpl|.asx|.ram|.url|.pxml|.xspf");
}

bool CPlayListFactory::IsPlaylist(const std::string& filename)
{
  return URIUtils::HasExtension(filename,
                     ".m3u|.m3u8|.b4s|.pls|.strm|.wpl|.asx|.ram|.url|.pxml|.xspf");
}

} // namespace KODI::PLAYLIST
