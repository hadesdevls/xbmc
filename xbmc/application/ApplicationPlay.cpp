/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlay.h"

#include "ApplicationStackHelper.h"
#include "FileItem.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "dialogs/GUIDialogBusy.h"
#include "filesystem/CredentialOrigin.h"
#include "filesystem/CurlFile.h"
#include "filesystem/DirectoryFactory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/HttpSourceMemory.h"
#include "messaging/ApplicationMessenger.h"
#include "music/MusicFileItemClassify.h"
#include "network/WakeOnAccess.h"
#include "playlists/PlayList.h"
#include "playlists/PlayListFileItemClassify.h"
#include "settings/AdvancedSettings.h"
#include "settings/DiscSettings.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/IRunnable.h"
#include "utils/DiscsUtils.h"
#include "utils/FileExtensionProvider.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoUtils.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

using namespace KODI;
using namespace XFILE;

bool CApplicationPlay::AsksAServer(const std::string& path)
{
  const CURL url{path};
  // an archive or a disc image (zip://, rar://, iso9660://, udf://...): the file that holds it
  if (url.HasParentInHostname())
    return AsksAServer(url.GetHostName());
  return URIUtils::IsNetworkFilesystem(path);
}

namespace
{
//! Hades: what ResolveKeepingGuiAlive() made of an item to play
enum class Resolved
{
  PLAYABLE,
  NOT_PLAYABLE,
  CANCELLED,
};

/*!
 * \brief The directory that resolves an item to play, made and asked with the thread of the
 * interface going on while a server is asked (Hades)
 *
 * To know which directory resolves the item, CDirectoryFactory::Create() asks the file system
 * whether its path is a folder (CFile::Stat()) and, for some types of file (a disc image, an
 * archive, a file of an audio decoder add-on), opens it to see whether it holds files. For a file
 * on a server that is a request to the server, which takes as long as the server takes to answer,
 * up to the timeout of its client; and SMB and NFS have one lock for their whole client, which a
 * read of another file holds while its server does not answer (a video stopped a moment before,
 * whose read still waits: CFileCache::CloseInBackground()). Asked on the thread of the interface,
 * that was the interface frozen for all that time: 47 s in QEMU, playing again the video just
 * stopped while its SMB server did not answer, with CFile::Stat() under
 * CDirectoryFactory::Create() on the stack of that thread.
 *
 * The directory then resolves the item (IDirectory::Resolve()), and some ask their server for
 * that too: a UPnP item, played from the library, a favourite or a playlist with its upnp:// path,
 * is resolved by browsing its metadata on its media server (CUPnPDirectory::Resolve(),
 * PLT_SyncMediaBrowser::BrowseSync(), which waits up to 30 s for the answer). With the server
 * stopped that was the interface frozen for those 30 s in QEMU, with
 * PLT_SyncMediaBrowser::BrowseSync() under CUPnPDirectory::Resolve() on its stack.
 *
 * For a path on a server (CApplicationPlay::AsksAServer()), on the thread of the interface, the
 * directory is made, and resolves a copy of the item, on a thread of its own, and the thread of
 * the interface waits for it as for the MIME type of a stream (FillInMimeTypeKeepingGuiAlive()):
 * drawing and taking input, with the busy dialog after 100 ms; the copy, resolved, then replaces
 * the item. The wait can be cancelled (Back): the item is not played, as when the choice of a
 * disc's playlist is cancelled, and the work is left to end on its thread, which frees what it
 * made (CGUIDialogBusy::WaitDetached()). Wake-on-access, which shows its progress dialog only on
 * this thread, is asked here first, as CDirectoryFactory::Create() would; that call then finds the
 * host just woken and does not wake it again (CWakeOnAccess::FindOrTouchHostEntry()). What is
 * asked, the directory made and what it makes of the item are the same: only the thread changes.
 *
 * Any other path (a local file, an add-on, PVR, whose directories may show their own dialogs), or
 * on any other thread, is made and resolved where it was.
 */
Resolved ResolveKeepingGuiAlive(CFileItem& item)
{
  const std::string path{item.GetDynPath()};
  if (!CApplicationPlay::AsksAServer(path) || !CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    const std::unique_ptr<IDirectory> dir{CDirectoryFactory::Create(item)};
    return dir && !dir->Resolve(item) ? Resolved::NOT_PLAYABLE : Resolved::PLAYABLE;
  }

  // as CDirectoryFactory::Create() does when the host could not be woken: no directory, so
  // nothing to resolve
  if (!CWakeOnAccess::GetInstance().WakeUpHost(CURL{path}))
    return Resolved::PLAYABLE;

  struct Made
  {
    explicit Made(const CFileItem& toMake) : item(toMake) {}
    CFileItem item;
    bool resolved{true};
  };
  const auto made = std::make_shared<Made>(item);
  const auto start = std::chrono::steady_clock::now();
  const bool ended = CGUIDialogBusy::WaitDetached(
      [made](const std::atomic<bool>&)
      {
        const std::unique_ptr<IDirectory> dir{CDirectoryFactory::Create(made->item)};
        if (dir)
          made->resolved = dir->Resolve(made->item);
      },
      100, true);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();
  if (!ended)
  {
    CLog::Log(LOGINFO,
              "CApplicationPlay: {} is not played: the wait for its server was cancelled after {} "
              "ms",
              CURL::GetRedacted(path), ms);
    return Resolved::CANCELLED;
  }
  // the work has ended and let go of it: the item as the directory left it, as if resolved here
  item = std::move(made->item);
  if (ms >= 100)
    CLog::Log(LOGINFO,
              "CApplicationPlay: the server of {} said what it is in {} ms, the interface going on "
              "meanwhile",
              CURL::GetRedacted(path), ms);
  return made->resolved ? Resolved::PLAYABLE : Resolved::NOT_PLAYABLE;
}
} // namespace

bool CApplicationPlay::ResolvePath()
{
  // Get bluray:// path for resolution if present
  if (m_item.HasVideoInfoTag() && m_item.GetVideoInfoTag()->GetPath().starts_with("bluray://"))
    m_item.SetDynPath(m_item.GetVideoInfoTag()->m_strFileNameAndPath);

  // Translate/Resolve the url if needed - recursively, but only limited times.
  std::string lastDynPath{m_item.GetDynPath()};
  size_t itemResolveAttempt{0};
  while (itemResolveAttempt < MAX_ITEM_RESOLVE_ATTEMPTS)
  {
    itemResolveAttempt++;

    // (Hades: the interface goes on while a server is asked)
    switch (ResolveKeepingGuiAlive(m_item))
    {
      case Resolved::CANCELLED:
        m_cancelled = true;
        return false;
      case Resolved::NOT_PLAYABLE:
        CLog::LogF(LOGERROR, "Error resolving item. Item '{}' is not playable.",
                   m_item.GetDynPath());
        return false;
      case Resolved::PLAYABLE:
        break;
    }

    std::string newDynPath{m_item.GetDynPath()};
    if (newDynPath == lastDynPath)
      break; // done

    lastDynPath = std::move(newDynPath);
  }
  return true;
}

namespace
{
bool GetEpisodeBookmark(const CFileItem& item, CPlayerOptions& options, CVideoDatabase& db)
{
  if (item.HasVideoInfoTag())
  {
    const CVideoInfoTag* tag{item.GetVideoInfoTag()};
    if (tag->m_iBookmarkId > 0)
    {
      CBookmark bookmark;
      db.GetBookMarkForEpisode(*tag, bookmark);
      options.state = bookmark.playerState;

      // Only apply starttime for non-local/LAN items where EDL parser won't run
      if (!URIUtils::IsLocalOrLAN(item.GetDynPath()))
        options.starttime = bookmark.timeInSeconds;

      return true;
    }
  }
  return false;
}
} // namespace

void CApplicationPlay::GetOptionsAndUpdateItem()
{
  if (m_item.HasProperty("StartPercent"))
  {
    m_options.startpercent = m_item.GetProperty("StartPercent").asDouble();
    m_item.SetStartOffset(0);
  }
  m_options.starttime = CUtil::ConvertMilliSecsToSecs(m_item.GetStartOffset());

  if (VIDEO::IsVideo(m_item))
  {
    if (m_item.HasProperty("savedplayerstate"))
    {
      // savedplayerstate is set in CPowerManager on sleep
      m_options.starttime = CUtil::ConvertMilliSecsToSecs(m_item.GetStartOffset());
      m_options.state = m_item.GetProperty("savedplayerstate").asString();
      m_item.ClearProperty("savedplayerstate");
      return;
    }

    CVideoDatabase db;
    if (!db.Open())
      return;

    // Get path
    std::string path{m_item.GetPath()};
    if (m_item.HasVideoInfoTag())
    {
      const std::string videoInfoTagPath{m_item.GetVideoInfoTag()->m_strFileNameAndPath};
      // removable:// may be embedded in bluray:// path
      if (CURL::Decode(videoInfoTagPath).find("removable://") != std::string::npos ||
          VIDEO::IsVideoDb(m_item))
        path = videoInfoTagPath;
    }
    else if (m_item.HasProperty("original_listitem_url") &&
             URIUtils::IsPlugin(m_item.GetProperty("original_listitem_url").asString()))
    {
      path = m_item.GetProperty("original_listitem_url").asString();
    }

    // Note that we need to load the tag from database also if the item already has a tag,
    // because for example the (full) video info for strm files will be loaded here.
    db.LoadVideoInfo(path, *m_item.GetVideoInfoTag());

    if (m_item.GetStartOffset() == STARTOFFSET_RESUME)
    {
      m_options.starttime = 0.0;

      // See if resume point is set in the item
      if (m_item.IsResumePointSet())
      {
        m_options.starttime = m_item.GetCurrentResumeTime();
        if (m_item.HasVideoInfoTag())
          m_options.state = m_item.GetVideoInfoTag()->GetResumePoint().playerState;
      }
      else
      {
        // See if there is resume point in the database
        CBookmark bookmark;
        if (db.GetResumeBookMark(path, bookmark))
        {
          m_options.starttime = bookmark.timeInSeconds;
          m_options.state = bookmark.playerState;
        }
        else if (m_options.starttime == 0.0)
          GetEpisodeBookmark(m_item, m_options, db);
      }

      // No resume data found from any source — clear the stale resume request
      // so downstream code (e.g. DVDInputStreamBluray::Open) doesn't attempt
      // to resume from a non-existent state.
      if (m_options.starttime == 0.0)
        m_item.SetStartOffset(0);
    }
    else
      GetEpisodeBookmark(m_item, m_options, db);

    db.Close();
  }
}

namespace
{
MenuDecision GetMenuDecisions(const CFileItem& item,
                              const std::string& player,
                              const CPlayerOptions& options)
{
  using enum MenuDecision;
  const CPlayerCoreFactory& playerCoreFactory{CServiceBroker::GetPlayerCoreFactory()};
  const std::string defaultPlayer{player.empty() ? playerCoreFactory.GetDefaultPlayer(item)
                                                 : player};

  // No video selection when using external or remote players (they handle it if supported)
  const bool isExternalPlayer{playerCoreFactory.IsExternalPlayer(defaultPlayer)};
  const bool isRemotePlayer{playerCoreFactory.IsRemotePlayer(defaultPlayer)};
  if (isExternalPlayer || isRemotePlayer)
    return NO_ACTION;

  // The playlist has just been chosen for this item, so play it as it is
  if (item.GetProperty("playlist_chosen").asBoolean(false))
    return NO_ACTION;

  // See if disc image is a Blu-ray (as an image could be a DVD as well) or if the path is a BDMV folder
  const bool isBluray{::UTILS::DISCS::IsBlurayDiscImage(item) ||
                      URIUtils::IsBDFile(item.GetDynPath())};

  // If already a bluray:// path then playlist selection may not be needed
  // Unless overridden by context menu 'Choose Playlist' or 'Simple Menu' in settings
  const bool isBlurayPath{URIUtils::IsBlurayPath(item.GetDynPath())};

  const int playbackSetting{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_DISC_PLAYBACK)};
  const bool atStart{options.startpercent == 0.0 && options.starttime == 0.0};

  // See if choose (new) playlist has been selected from context menu
  const bool forceSelectionAlways{item.GetProperty("force_playlist_selection").asBoolean(false)};

  // Choose Playlist has been selected on the context menu, either for an already resolved
  // playlist or for a disc (BDMV folder or ISO). This overrides the disc playback setting.
  if (forceSelectionAlways && (isBlurayPath || isBluray))
    return SHOW_SIMPLE_MENU;

  // An extra stored as one of a disc's playlists plays that playlist rather than the disc menu or
  // main title
  const auto isExtraPlaylist{[&item, isBlurayPath]
                             {
                               CVideoDatabase db;
                               return isBlurayPath && db.Open() &&
                                      db.GetVideoVersionInfo(item.GetDynPath()).m_assetType ==
                                          VideoAssetType::EXTRA;
                             }};

  // Show Disc menu
  // This takes priority over the simple menu
  const bool useDiscMenuSetting{playbackSetting == BD_PLAYBACK_DISC_MENU};
  if ((isBluray || isBlurayPath) && atStart && useDiscMenuSetting && !isExtraPlaylist())
    return SHOW_DISC_MENU;

  // Select main title
  const bool useMainTitleSetting{playbackSetting == BD_PLAYBACK_MAIN_TITLE};
  if ((isBluray || isBlurayPath) && atStart && useMainTitleSetting && !isExtraPlaylist())
    return GET_MAIN_TITLE;

  const bool forceSelectionAtStart{playbackSetting == BD_PLAYBACK_SIMPLE_MENU};
  const bool mainTitle{playbackSetting == BD_PLAYBACK_MAIN_TITLE};

  // Show simple menu:
  // If we don't have a playlist (ie. ISO or BDMV) and we're at the start
  if (isBluray && atStart && !mainTitle)
    return SHOW_SIMPLE_MENU;

  // If we already have a playlist but we're at the start and simple menu is enabled in settings
  if (forceSelectionAtStart && isBlurayPath && atStart)
    return SHOW_SIMPLE_MENU;

  return NO_ACTION;
}
} // namespace

bool CApplicationPlay::GetPlaylistIfDisc()
{
  using enum MenuDecision;
  switch (MenuDecision menuDecision{GetMenuDecisions(m_item, m_player, m_options)}; menuDecision)
  {
    case SHOW_DISC_MENU:
    {
      // Generate a bluray:// menu path
      m_item.SetDynPath(URIUtils::GetBlurayMenuPath(m_item.GetDynPath()));
      break;
    }
    case SHOW_SIMPLE_MENU:
    case GET_MAIN_TITLE:
    case SILENT:
    {
      // Select playlist, showing simple menu if needed
      CFileItemList items;
      const std::string oldPath{m_item.GetDynPath()};
      const int oldFileId{m_item.HasVideoInfoTag() ? m_item.GetVideoInfoTag()->m_iFileId : -1};
      if (!CDiscDirectoryHelper::GetOrShowPlaylistSelection(m_item, items, menuDecision) ||
          items.IsEmpty())
        return false; // User cancelled
      m_item = *items[0];

      // A choice the user made is saved now rather than when playback finishes
      if (menuDecision == SHOW_SIMPLE_MENU && m_item.GetDynPath() != oldPath)
      {
        if (KODI::VIDEO::UTILS::CanSaveDiscPlaylist(m_item))
        {
          if (!KODI::VIDEO::UTILS::SaveDiscPlaylist(m_item))
            m_item.SetProperty("new_playlist_path", true); // Retried at playback end
          // Lets a listing entry still holding the old file id match the update at playback end
          else if (m_item.GetVideoInfoTag()->m_iFileId != oldFileId)
            m_item.SetProperty("replaced_file_id", oldFileId);
        }
        else if (m_item.GetVideoContentType() == VideoDbContentType::UNKNOWN)
          // Removable disc, saved at playback end
          m_item.SetProperty("new_playlist_path", true);
      }
      // A main title picked for an item still stored as its disc is saved at playback end
      else if (menuDecision == GET_MAIN_TITLE)
        KODI::VIDEO::UTILS::FlagMainTitleToSave(m_item, oldPath);

      // Reset any resume state as new playlist chosen
      m_options.starttime = m_options.startpercent = 0.0;
      m_options.state = {};
      m_item.ClearProperty("force_playlist_selection");
      break;
    }
    case NO_ACTION:
      break;
  }
  m_item.ClearProperty("playlist_chosen");
  return true;
}

namespace
{
enum class PlayMediaType : uint8_t
{
  MUSIC_PLAYLIST,
  VIDEO,
  VIDEO_PLAYLIST
};

bool ShouldGoFullScreen(PlayMediaType mediaType)
{
  // Determine if we should go fullscreen based on the media type and settings
  if (const bool windowedStart{CMediaSettings::GetInstance().DoesMediaStartWindowed()};
      windowedStart)
    return false;

  const auto settings{CServiceBroker::GetSettingsComponent()};
  const bool fullScreenOnMovieStart{settings->GetAdvancedSettings()->m_fullScreenOnMovieStart};
  const bool hasPlayedFirstFile{CServiceBroker::GetPlaylistPlayer().HasPlayedFirstFile()};

  using enum PlayMediaType;
  switch (mediaType)
  {
    case VIDEO_PLAYLIST:
      return !hasPlayedFirstFile && fullScreenOnMovieStart;
    case MUSIC_PLAYLIST:
      return !hasPlayedFirstFile &&
             settings->GetSettings()->GetBool(CSettings::SETTING_MUSICFILES_SELECTACTION);
    case VIDEO:
      return fullScreenOnMovieStart;
    default:
      break;
  }

  return false; // should never reach here
}
} // namespace

void CApplicationPlay::DetermineFullScreen()
{
  // Get current playlist info
  const auto playlistId{CServiceBroker::GetPlaylistPlayer().GetCurrentPlaylist()};

  // Determine fullscreen status based on media type and playlist
  using enum PlayMediaType;
  if (MUSIC::IsAudio(m_item) && playlistId == PLAYLIST::Id::TYPE_MUSIC)
    m_options.fullscreen = ShouldGoFullScreen(MUSIC_PLAYLIST);
  else if (VIDEO::IsVideo(m_item) && playlistId == PLAYLIST::Id::TYPE_VIDEO &&
           CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId).size() > 1)
  {
    m_options.fullscreen = ShouldGoFullScreen(VIDEO_PLAYLIST);
  }
  else
    m_options.fullscreen = ShouldGoFullScreen(VIDEO);
}

namespace
{
//! Asks the server of an internet stream for the MIME type of an item, on a thread of its own
//! (Hades: see FillInMimeTypeKeepingGuiAlive())
class CMimeTypeLookup : public IRunnable
{
public:
  explicit CMimeTypeLookup(const CFileItem& item) : m_item(item) {}
  void Run() override { m_item.FillInMimeType(true); }
  //! (read only after Run() has returned)
  const CFileItem& Item() const { return m_item; }

private:
  CFileItem m_item;
};

/*!
 * \brief CFileItem::FillInMimeType(), with the thread of the interface going on while a server is
 * asked (Hades)
 *
 * For an http(s) or shout path without a MIME type, FillInMimeType() asks the server
 * (CCurlFile::Stat(): a HEAD request, a GET where HEAD is refused), which takes as long as the
 * server takes to answer: 3 to 7 s for an add-on's resolver in the tests on hardware,
 * up to curl's timeouts (30 s each). Asked on the thread of the interface, that was the interface
 * and its pointer frozen for all that time ("a pass of the main loop took 3200 to 6700 ms", with
 * CCurlFile::Stat() on the stack of that thread, at every start of such a stream).
 *
 * The same request is made here on a thread of its own, and the thread of the interface waits for
 * it as Kodi waits for a plugin that resolves the path of the item in this same function
 * (ResolvePath(), CScriptRunner::WaitOnScriptResult()) and for the listing of a folder
 * (CGUIMediaWindow::GetDirectory()): drawing and taking input, with the busy dialog after 100 ms.
 * It cannot be cancelled (a request of curl cannot be stopped from outside), as before. What is
 * asked and what is done with the answer are the same: the copy of the item that asks changes only
 * the MIME type and, for an MMS stream, the dynamic path, and both are taken back.
 *
 * Where no server is asked (any other path, an item that has a MIME type, a folder, a PVR channel)
 * or on any other thread, FillInMimeType() runs where it did.
 *
 * An item whose content is not to be looked up (ListItem.setContentLookup(False) of an add-on,
 * which says so to spare its server the request) is not asked for its type, as
 * SetMimeTypeForInternetFile() does not ask for it either.
 */
void FillInMimeTypeKeepingGuiAlive(CFileItem& item)
{
  const bool askServer{item.ContentLookup()};
  CFileItem withoutAsking{item};
  withoutAsking.FillInMimeType(false);
  if (!askServer || !withoutAsking.GetMimeType().empty() ||
      !CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    item.FillInMimeType(askServer);
    return;
  }

  const auto start = std::chrono::steady_clock::now();
  CMimeTypeLookup lookup{item};
  CGUIDialogBusy::Wait(&lookup, 100, false);
  item.SetMimeType(lookup.Item().GetMimeType());
  if (lookup.Item().GetDynPath() != item.GetDynPath())
    item.SetDynPath(lookup.Item().GetDynPath());

  CLog::Log(LOGINFO,
            "CApplicationPlay: the server of the stream gave its type ({}) in {} ms, the interface "
            "going on meanwhile",
            item.GetMimeType(),
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  start)
                .count());
}

//! Hades: asks where an address leads and what its server says it is (DetectDiscImage())
class CTargetProbe : public IRunnable
{
public:
  explicit CTargetProbe(std::string url) : m_url(std::move(url)) {}
  void Run() override
  {
    XFILE::CCurlFile file;
    m_ok = file.ProbeTarget(CURL(m_url), m_target, m_mimeType, m_fileName);
  }

  const std::string m_url;
  bool m_ok{false};
  std::string m_target;
  std::string m_mimeType;
  std::string m_fileName;
};

/*!
 * \brief Hades: a disc image behind an address that does not say so.
 *
 * A streaming add-on gives Kodi the address of its resolver, often without the name of the file,
 * which sends to the CDN of the service; and a CDN may give the file an address without an
 * extension, telling what it is by its type (application/x-iso9660-image) or by the name in its
 * Content-Disposition. Kodi takes a disc image by the extension of its address, everywhere: such an
 * image was opened as a video file, which it is not, and did not play.
 *
 * An address of a web server whose extension says nothing of a video, sound or playlist, and whose
 * type is not known (or is the generic one), is asked once where it leads and what it is (a HEAD,
 * CCurlFile::ProbeTarget()). A disc image is played as a disc from the address it leads to (with
 * the options of the add-on's address, its credentials only on the same server,
 * XFILE::CREDENTIALS::CarryOver()): the choices for a disc (its menu, the main title, the list
 * of titles) then apply as for any other image. An address that leads to anything else is played as
 * before; the stream factory takes what was asked here instead of asking again
 * (CDVDFactoryInputStream).
 */
void DetectDiscImage(CFileItem& item)
{
  const std::string path{item.GetDynPath()};
  if (!URIUtils::IsProtocol(path, "http") && !URIUtils::IsProtocol(path, "https"))
    return;
  if (item.IsDiscImage() || !item.ContentLookup() || item.IsPVR() || item.IsLiveTV() ||
      MUSIC::IsAudio(item) || !item.GetProperty("inputstream").asString().empty())
    return;
  const auto& extensions = CServiceBroker::GetFileExtensionProvider();
  if (URIUtils::HasExtension(path, extensions.GetVideoExtensions() + "|" +
                                       extensions.GetMusicExtensions() +
                                       "|.m3u8|.mpd|.ism|.strm|.m3u|.pls"))
    return;
  if (const std::string mime{item.GetMimeType()};
      !mime.empty() && mime != "application/octet-stream" && mime != "binary/octet-stream" &&
      !XFILE::CHttpSourceMemory::IsDiscImageMimeType(mime))
    return;

  const auto start = std::chrono::steady_clock::now();
  CTargetProbe probe{path};
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
    CGUIDialogBusy::Wait(&probe, 100, false);
  else
    probe.Run();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();
  if (!probe.m_ok)
  {
    CLog::Log(LOGINFO,
              "CApplicationPlay: {} could not be asked where it leads ({} ms): the stream is "
              "played as before",
              XFILE::CHttpSourceMemory::ShortForLog(path), ms);
    return;
  }

  const bool byAddress{URIUtils::HasExtension(probe.m_target, ".img|.iso|.nrg|.udf")};
  const bool byType{XFILE::CHttpSourceMemory::IsDiscImageMimeType(probe.m_mimeType)};
  const bool byName{!probe.m_fileName.empty() &&
                    URIUtils::HasExtension(probe.m_fileName, ".img|.iso|.nrg|.udf")};
  if (!byAddress && !byType && !byName)
  {
    CLog::Log(LOGINFO, "CApplicationPlay: {} leads to {} ({}; {} ms): not a disc image",
              XFILE::CHttpSourceMemory::ShortForLog(path),
              XFILE::CHttpSourceMemory::ShortForLog(probe.m_target),
              probe.m_mimeType.empty() ? "no type" : probe.m_mimeType, ms);
    return;
  }

  CURL target{probe.m_target};
  XFILE::CREDENTIALS::CarryOver(CURL(path), target);
  if (!byAddress)
    XFILE::CHttpSourceMemory::RememberDiscImage(target.Get());
  item.SetDynPath(target.Get());
  if (!probe.m_mimeType.empty())
    item.SetMimeType(probe.m_mimeType);
  CLog::Log(
      LOGINFO,
      "CApplicationPlay: {} leads to a disc image, as {} says: {} ({} ms); it plays as a disc",
      XFILE::CHttpSourceMemory::ShortForLog(path),
      byAddress ? "the extension of the address it sends to"
      : byType  ? fmt::format("the type its server gives it ({})", probe.m_mimeType)
                : fmt::format("the name its server gives it ({})", probe.m_fileName),
      XFILE::CHttpSourceMemory::ShortForLog(target.Get()), ms);
}
} // namespace

CApplicationPlay::GatherPlaybackDetailsResult CApplicationPlay::GatherPlaybackDetails(
    const CFileItem& item, std::string player, bool restart)
{
  m_item = item;
  m_player = std::move(player);

  // Deal with stacks
  // This retrieves the individual stack part FileItem from the stack
  //  and also generates the PlayerOptions for the stack part.
  bool isStack{item.IsStack()};
  if (isStack)
  {
    // (Hades: the user may cancel the wait for the server of the parts)
    bool cancelled{false};
    if (!m_stackHelper.InitializeStack(item, &cancelled))
    {
      if (cancelled)
        return GatherPlaybackDetailsResult::RESULT_CANCELLED;
      CLog::LogF(LOGERROR, "Failed to initialise stack for {}. Aborting playback.",
                 item.GetDynPath());
      return GatherPlaybackDetailsResult::RESULT_ERROR;
    }
    m_stackHelper.GetStackPartAndOptions(m_item, m_options, restart);
  }

  // Ensure the MIME type has been retrieved for http:// and shout:// streams
  // (Hades: the interface goes on while the server is asked)
  if (m_item.GetMimeType().empty())
    FillInMimeTypeKeepingGuiAlive(m_item);

  if (VIDEO::IsDiscStub(m_item))
    return GatherPlaybackDetailsResult::RESULT_SUCCESS; // all done

  if (PLAYLIST::IsPlayList(m_item) && !m_item.IsGame())
    return GatherPlaybackDetailsResult::RESULT_ERROR; // non-game playlists not supported

  if (!ResolvePath())
    return m_cancelled ? GatherPlaybackDetailsResult::RESULT_CANCELLED
                       : GatherPlaybackDetailsResult::RESULT_ERROR;

  // Hades: a disc image behind an address that does not say so (a streaming add-on's resolver)
  DetectDiscImage(m_item);

  if (!isStack)
  {
    // May be set even if restarting (eg. moving between stack parts)
    m_options = {};
    m_options.starttime = CUtil::ConvertMilliSecsToSecs(item.GetStartOffset());

    GetOptionsAndUpdateItem();
  }

  if (!GetPlaylistIfDisc())
    return GatherPlaybackDetailsResult::
        RESULT_NO_PLAYLIST_SELECTED; // Playlist needed but none selected (ie. user cancelled) so abort playback

  DetermineFullScreen();

  // Stereo streams may have lower quality, i.e. 32bit vs 16 bit
  m_options.preferStereo =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoPreferStereoStream &&
      CServiceBroker::GetActiveAE()->HasStereoAudioChannelCount();

  return GatherPlaybackDetailsResult::RESULT_SUCCESS;
}
