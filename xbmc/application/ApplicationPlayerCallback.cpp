/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlayerCallback.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationStackHelper.h"
#include "dialogs/GUIDialogKaiToast.h"
#ifdef HAVE_LIBBLURAY
#include "filesystem/BlurayDirectory.h"
#endif
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h"
#include "interfaces/python/XBPython.h"
#include "jobs/JobManager.h"
#include "music/MusicFileItemClassify.h"
#include "network/NetworkFileItemClassify.h"
#include "pictures/MotionPhoto.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "utils/SaveFileStateJob.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDDemuxers/DoviL1Graph.h"
#endif
#include "video/VideoUtils.h"

#include <algorithm>
#include <chrono>
#include <memory>

using namespace KODI;
using namespace std::chrono_literals;

namespace
{
/*!
 * \brief Hades: a notification of a player is about the latest open of a file that the application
 *        handed to it; with CApplicationPlayer::LockOpens() held. One of an earlier open is left
 *        out: it is about a file that no longer plays, and would act on the later one (an end that
 *        moves on in a playlist or closes the player, a stop that ends the playlist).
 */
bool OfLatestOpen(const CApplicationPlayer& appPlayer, unsigned int openId, const char* what)
{
  if (appPlayer.IsLatestOpen(openId))
    return true;
  CLog::Log(LOGINFO,
            "CApplicationPlayerCallback: the {} of an earlier open ({}) is left out: another file "
            "has been opened since",
            what, openId);
  return false;
}

std::shared_ptr<CApplicationPlayer> GetAppPlayer()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}
} // namespace

void CApplicationPlayerCallback::OnPlayBackEnded()
{
  OnPlayBackEndedOf(0);
}

void CApplicationPlayerCallback::OnPlayBackEndedOf(unsigned int openId)
{
  CLog::LogF(LOGDEBUG, "call");

  const auto appPlayer{GetAppPlayer()};
  const auto lock{appPlayer->LockOpens()};
  if (!OfLatestOpen(*appPlayer, openId, "end"))
    return;

#ifdef HAVE_DVBRIDGE
  // Hades: the brightness graph of the film stops measuring it
  KODI::DOVI::CL1Graph::Stopped();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_ENDED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

namespace
{
bool ShouldUpdateStreamDetails(const CFileItem& file)
{
  // If a title/playlist hasn't been selected for a bluray/dvds then the stream details may not be known
  // (Hades: nor those of a .strm, whose video a scan reads only where it names one local file,
  // CDVDFileInfo::StrmTarget(); the file played keeps the .strm as its path)
  const bool isDiscOrStream{VIDEO::IsBDFile(file) || VIDEO::IsDVDFile(file) || file.IsDiscImage() ||
                            URIUtils::IsBlurayMenuPath(file.GetDynPath()) ||
                            NETWORK::IsInternetStream(file) || file.IsStrm()};

  // Stream details may be already set from a previous playback or nfo
  const bool hasNoStreamDetails{!file.HasVideoInfoTag() ||
                                !file.GetVideoInfoTag()->HasStreamDetails()};

  return hasNoStreamDetails && isDiscOrStream;
}
} // namespace

void CApplicationPlayerCallback::OnPlayBackStarted(const CFileItem& file)
{
  OnPlayBackStartedOf(0, file);
}

void CApplicationPlayerCallback::OnPlayBackStartedOf(unsigned int openId, const CFileItem& file)
{
  CLog::LogF(LOGDEBUG, "call");
  std::shared_ptr<CFileItem> itemCurrentFile;

  // Hades: what follows is done for the latest open only (OfLatestOpen())
  const auto appPlayer{GetAppPlayer()};
  const auto lock{appPlayer->LockOpens()};
  if (!OfLatestOpen(*appPlayer, openId, "start"))
    return;

  // check if VideoPlayer should set file item stream details from its current streams
  if (ShouldUpdateStreamDetails(file))
  {
    appPlayer->SetUpdateStreamDetails();
  }

  auto& components = CServiceBroker::GetAppComponents();
  const auto stackHelper = components.GetComponent<CApplicationStackHelper>();

  if (stackHelper->IsPlayingStack())
  {
    if (const auto part{stackHelper->GetStack(file)}; part)
      itemCurrentFile = std::make_shared<CFileItem>(*part);
    else
    {
      CLog::LogF(LOGERROR, "Stack part {} not found in stack", file.GetPath());
      return;
    }
  }
  else
    itemCurrentFile = std::make_shared<CFileItem>(file);

  /* When playing video pause any low priority jobs, they will be unpaused  when playback stops.
   * This should speed up player startup for files on internet filesystems (eg. webdav) and
   * increase performance on low powered systems (Atom/ARM).
   */
  if (VIDEO::IsVideo(file) || file.IsGame())
  {
    CServiceBroker::GetJobManager()->PauseJobs();
  }

  stackHelper->OnPlayBackStarted();

  CGUIMessage msg(GUI_MSG_PLAYBACK_STARTED, 0, 0, 0, 0, itemCurrentFile);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

namespace
{
#ifdef HAVE_LIBBLURAY
void UpdateRemovableBlurayPath(CFileItem& fileItem, bool updateStreamDetails)
{
  if (fileItem.HasVideoInfoTag())
  {
    const std::string dynPath{fileItem.GetDynPath()};
    if (URIUtils::IsBlurayPath(dynPath))
    {
      const CURL fileUrl{dynPath};
      CURL url;
      if (fileItem.GetVideoInfoTag()->m_strFileNameAndPath.starts_with("bluray://removable"))
      {
        // Played through Disc node
        url.Parse(fileItem.GetVideoInfoTag()->m_strFileNameAndPath);
      }
      else
      {
#ifdef HAS_OPTICAL_DRIVE
        // Played through Video->Files or Movie/TV Shows etc..
        // GetDiskUniqueId() returns a bluray://... URL for physical Blu-ray media; it may return
        // an empty string (or a non-bluray URL) for other media / failure cases.
        url.Parse(CServiceBroker::GetMediaManager().GetDiskUniqueId(fileUrl.GetHostName()));
        if (!url.IsProtocol("bluray")) // Not a bluray (ie. a DVD or CD)
          url.Reset();
#endif
      }
      // Will be empty if not a physical/mounted disc (ie. a mounted ISO file)
      if (!url.Get().empty())
      {
        url.SetFileName(fileUrl.GetFileName());
        fileItem.SetPath(url.Get());
        fileItem.SetDynPath("");
#ifdef HAS_OPTICAL_DRIVE
        CServiceBroker::GetMediaManager().ResetBlurayPlaylistStatus();
#endif
      }

      // Get streamdetails from file
      if (updateStreamDetails)
      {
        XFILE::CBlurayDirectory dir;
        CFileItemList items;
        dir.GetDirectory(CURL(fileItem.GetDynPath()), items);
        if (items.Size() == 1 && items.Get(0)->HasVideoInfoTag())
        {
          fileItem.GetVideoInfoTag()->m_streamDetails =
              items.Get(0)->GetVideoInfoTag()->m_streamDetails;
        }
      }
    }
  }
}
#endif

bool WithinPercentOfEnd(const CBookmark& bookmark, float ignorePercentAtEnd)
{
  return ignorePercentAtEnd > 0.0f &&
         (bookmark.totalTimeInSeconds - bookmark.timeInSeconds) <
             (static_cast<double>(ignorePercentAtEnd) * bookmark.totalTimeInSeconds / 100.0);
}

void ConvertRelativeStackTimesToAbsolute(
    CBookmark& bookmark,
    const CFileItem& file,
    const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // The bookmark from player is relative; needs to be corrected for absolute position within stack
  bookmark.timeInSeconds +=
      static_cast<double>(stackHelper->GetStackPartStartTime(file).count()) / 1000.0;
  bookmark.totalTimeInSeconds =
      static_cast<double>(stackHelper->GetStackTotalTime().count()) / 1000.0;
}

bool UpdateDiscStackBookmark(CBookmark& bookmark,
                             const CFileItem& file,
                             const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  const bool currentPartFinished{!file.GetProperty("stopped_before_end").asBoolean(false)};
  const bool allStackPartsPlayed{stackHelper->IsPlayingLastStackPart()};
  const bool noMainTitle{file.GetProperty("no_main_title").asBoolean(false)};

  bookmark.partNumber = stackHelper->GetStackPartNumber(file);
  stackHelper->SetCurrentPartFinished(currentPartFinished);
  if (currentPartFinished)
  {
    if (noMainTitle)
    {
      if (stackHelper->GetCurrentPartNumber() > 0)
      {
        // Not played main title of this part yet
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
      }
      else
      {
        // Not played anything yet
        bookmark.timeInSeconds = bookmark.totalTimeInSeconds = 0;
        return false;
      }
    }
    else
    {
      if (stackHelper->IsSeekingParts())
      {
        // Left for another part rather than ended, so keep the position in this one
        ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);
      }
      else if (allStackPartsPlayed)
      {
        // Finished entire stack
        bookmark.timeInSeconds = -1.0;
      }
      else
      {
        // Ended in menu (or non-main title) with part(s) still to play
        // Set the bookmark as a fraction
        // (eg. played parts 1 and 2 of 4 = 2/4 - so the progress will show as 50% in the library)
        bookmark.partNumber += 1;
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
      }
    }
  }
  else
  {
    // Not finished current part
    if (allStackPartsPlayed &&
        WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd))
      bookmark.timeInSeconds = -1.0;
    else if (stackHelper->GetCurrentPartNumber() == 0 &&
             bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
      bookmark.timeInSeconds = 0.0;
    else if (bookmark.partNumber > 0 && bookmark.partNumber >= stackHelper->GetKnownStackParts())
    {
      // Part played out of order has no start time in the stack, so keep the time relative to the
      // part with the player state needed to restore it. Resume from its start if barely played.
      if (bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart ||
          bookmark.playerState.empty())
      {
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = VIDEO::UTILS::MakeNextPartPlayerState(bookmark.partNumber, "");
      }
      else
      {
        bookmark.playerState =
            VIDEO::UTILS::MakeNextPartPlayerState(bookmark.partNumber, bookmark.playerState);
      }
    }
    else
      ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);
  }
  return true;
}

bool IsPartlyTimedDiscStack(const CFileItem& file,
                            const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // Disc stack parts are only timed once played in order, and the stack total time covers those
  return stackHelper->GetStack(file) != nullptr && stackHelper->WasPlayingDiscStack() &&
         stackHelper->GetKnownStackParts() < stackHelper->GetTotalPartNumbers();
}

bool IsFinished(double timeInSeconds, double totalTimeInSeconds)
{
  // If the total time is unknown then we can't determine if finished
  constexpr double FINISH_THRESHOLD{1.0}; // 1 second from end is considered finished
  return totalTimeInSeconds > 0.0 && (totalTimeInSeconds - timeInSeconds) <= FINISH_THRESHOLD;
}
} // namespace

namespace KODI::APPLICATION
{
void UpdateTimedStackBookmark(CBookmark& bookmark,
                              const CFileItem& file,
                              const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  const bool partFinished{IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds)};
  stackHelper->SetCurrentPartFinished(partFinished);

  ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);

  // The time of a disc's title that finished is past any end (see CVideoPlayer::UpdateClosingItem),
  // which would finish the whole stack
  if (const int nextPart{stackHelper->GetStackPartNumber(file) + 1};
      partFinished && nextPart < stackHelper->GetTotalPartNumbers())
    bookmark.timeInSeconds = std::min(
        bookmark.timeInSeconds,
        static_cast<double>(stackHelper->GetStackPartStartTime(nextPart).count()) / 1000.0);
}
} // namespace KODI::APPLICATION

namespace
{

void UpdateStackAndItem(const CFileItem& file,
                        CFileItem& fileItem,
                        CBookmark& bookmark,
                        const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // Get stack component (current fileItem refers to single part)
  if (const auto part{stackHelper->GetStack(file)}; part)
    fileItem = *part;
  else
  {
    CLog::LogF(LOGERROR, "Stack part {} not found in stack", file.GetPath());
    return;
  }

  if (stackHelper->WasPlayingDiscStack())
  {
    stackHelper->UpdateDiscStackAndTimes(file);

    if (file.GetProperty("update_stream_details").asBoolean(false))
    {
      fileItem.GetVideoInfoTag()->m_streamDetails =
          file.GetVideoInfoTag()->m_streamDetails; // Update streamdetails
    }

    const std::string oldStackPath{stackHelper->GetOldStackDynPath()};
    if (!oldStackPath.empty())
    {
      fileItem.SetProperty("new_stack_path", true);
      fileItem.SetProperty("old_stack_path", oldStackPath);
    }

    // Also update video info tag with total time of the stack (as this is read for the library display)
    fileItem.GetVideoInfoTag()->m_streamDetails.SetAllVideoDurations(static_cast<int>(
        std::chrono::duration_cast<std::chrono::seconds>(stackHelper->GetStackTotalTime())
            .count()));

    // Update bookmark
    if (!UpdateDiscStackBookmark(bookmark, file, stackHelper))
      fileItem.GetVideoInfoTag()
          ->m_streamDetails.Reset(); // Don't save streamdetails as nothing played
  }
  else
  {
    APPLICATION::UpdateTimedStackBookmark(bookmark, file, stackHelper);
  }
}

bool UpdatePlayCount(const CFileItem& fileItem, const CBookmark& bookmark, bool partlyTimedStack)
{
  if (bookmark.timeInSeconds < 0.0)
    return true; // Finished

  // Neither a next part bookmark's time nor a time in a partly timed stack is progress through
  // the whole stack
  if (partlyTimedStack || VIDEO::UTILS::GetNextPartFromBookmark(bookmark))
    return false;

  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const float percent{static_cast<float>(bookmark.timeInSeconds / bookmark.totalTimeInSeconds) *
                      100.0f};

  if (MUSIC::IsAudio(fileItem) && advancedSettings->m_audioPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_audioPlayCountMinimumPercent)
    return true;

  if (VIDEO::IsVideo(fileItem) && advancedSettings->m_videoPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_videoPlayCountMinimumPercent)
    return true;

  return false;
}
} // namespace

void CApplicationPlayerCallback::OnPlayerCloseFile(const CFileItem& file,
                                                   const CBookmark& bookmarkParam)
{
  auto& components{CServiceBroker::GetAppComponents()};
  const auto stackHelper{components.GetComponent<CApplicationStackHelper>()};
  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  CFileItem fileItem{file};
  CBookmark bookmark{bookmarkParam};

  // Make sure we don't reset existing bookmark etc. on eg. player start failure
  if (bookmark.timeInSeconds == 0.0)
    return;

  // Hades: the clip of a moving photo and the still of a photo of HDR, which the slideshow plays, are
  // no videos of the library: most are files of a moment, whose rows would stay in it for ever
  if (file.GetProperty(KODI::PICTURE::PART_OF_PHOTO).asBoolean(false))
    return;

  bool partlyTimedStack{false};

  if (VIDEO::IsVideo(fileItem))
  {
#ifdef HAVE_LIBBLURAY
    // Adjust paths of new fileItem for physical/removable blurays
    // DynPath contains the mpls (playlist) played
    // VideoInfoTag()->m_strFileNameAndPath contains the removable:// path (if played through Disc node)
    // otherwise if played through Video->Files we need to retrieve the removable:// path
    // We need to update DynPath with the removable:// path (for the database), keeping the playlist
    // Also flag if we need to update stream details from the played file
    UpdateRemovableBlurayPath(fileItem, file.GetProperty("update_stream_details").asBoolean(false));
#endif

    // Update the stack
    if (stackHelper->GetStack(file) != nullptr)
    {
      partlyTimedStack = IsPartlyTimedDiscStack(file, stackHelper);
      UpdateStackAndItem(file, fileItem, bookmark, stackHelper);
    }

    // Time based checks don't apply once finished, or to a next part bookmark (counts parts
    // rather than seconds)
    if (bookmark.timeInSeconds >= 0.0 && !VIDEO::UTILS::GetNextPartFromBookmark(bookmark))
    {
      // The end of a partly timed stack isn't known
      if (!partlyTimedStack &&
          (WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd) ||
           IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds)))
      {
        bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
      }
      else if (bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
      {
        bookmark.timeInSeconds = 0.0; // Not played enough to bookmark (bookmark cleared)
      }
    }
  }
  else if (MUSIC::IsAudio(fileItem))
  {
    if (IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds))
    {
      bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
    }
  }

  if (CServiceBroker::GetSettingsComponent()
          ->GetProfileManager()
          ->GetCurrentProfile()
          .canWriteDatabases())
  {
    CSaveFileState::DoWork(fileItem, bookmark,
                           UpdatePlayCount(fileItem, bookmark, partlyTimedStack));

    if (VIDEO::IsVideo(fileItem))
      stackHelper->SetStackFileIds(fileItem.GetVideoInfoTag()->m_iFileId);
  }
}

void CApplicationPlayerCallback::OnPlayBackPaused()
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackPaused();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_PAUSED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackResumed()
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackResumed();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_RESUMED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackStopped()
{
  OnPlayBackStoppedOf(0);
}

void CApplicationPlayerCallback::OnPlayBackStoppedOf(unsigned int openId)
{
  CLog::LogF(LOGDEBUG, "call");

  const auto appPlayer{GetAppPlayer()};
  const auto lock{appPlayer->LockOpens()};
  if (!OfLatestOpen(*appPlayer, openId, "stop"))
    return;

#ifdef HAVE_DVBRIDGE
  // Hades: the brightness graph of the film stops measuring it
  KODI::DOVI::CL1Graph::Stopped();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_STOPPED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackError()
{
  OnPlayBackErrorOf(0);
}

void CApplicationPlayerCallback::OnPlayBackErrorOf(unsigned int openId)
{
  // (Hades: the error and the stop that follows it in one step, for the latest open only)
  const auto appPlayer{GetAppPlayer()};
  const auto lock{appPlayer->LockOpens()};
  if (!OfLatestOpen(*appPlayer, openId, "error"))
    return;

  //@todo Playlists can be continued by calling OnPlaybackEnded instead
  // open error dialog
  CGUIMessage msg(GUI_MSG_PLAYBACK_ERROR, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  OnPlayBackStoppedOf(openId);
}

void CApplicationPlayerCallback::OnQueueNextItem()
{
  CLog::LogF(LOGDEBUG, "call");

  // informs python script currently running that we are requesting the next track
  // (does nothing if python is not loaded)
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnQueueNextItem(); // currently unimplemented
#endif

  CGUIMessage msg(GUI_MSG_QUEUE_NEXT_ITEM, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeek(int64_t iTime, int64_t seekOffset)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeek(static_cast<int>(iTime),
                                               static_cast<int>(seekOffset));
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SEEKED, 0, 0, iTime, seekOffset);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeekChapter(int iChapter)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeekChapter(iChapter);
#endif
}

void CApplicationPlayerCallback::OnPlayBackSpeedChanged(int iSpeed)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSpeedChanged(iSpeed);
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SPEED_CHANGED, 0, 0, iSpeed);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVChange()
{
  CLog::LogF(LOGDEBUG, "call");

  CServiceBroker::GetGUI()->GetStereoscopicsManager().OnStreamChange();
  // (Hades)
  CServiceBroker::GetGUI()->GetStereoscopicsManager().TellShownIn3D();

  CGUIMessage msg(GUI_MSG_PLAYBACK_AVCHANGE, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVStarted(const CFileItem& file)
{
  OnAVStartedOf(0, file);
}

void CApplicationPlayerCallback::OnAVStartedOf(unsigned int openId, const CFileItem& file)
{
  CLog::LogF(LOGDEBUG, "call");

  const auto appPlayer{GetAppPlayer()};
  const auto lock{appPlayer->LockOpens()};
  if (!OfLatestOpen(*appPlayer, openId, "start of audio and video"))
    return;

#ifdef HAVE_DVBRIDGE
  // Hades: the brightness of the whole film, for a Dolby Vision file on a disk of this device
  KODI::DOVI::CL1Graph::Started(file);
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_AVSTARTED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::RequestVideoSettings(const CFileItem& fileItem)
{
  CVideoDatabase dbs;
  if (dbs.Open())
  {
    CLog::Log(LOGDEBUG, "Loading settings for {}", CURL::GetRedacted(fileItem.GetPath()));

    // Hades: the tone mapping method Off kept for files up to 1.0, once per profile
    // (CMediaSettings::ToneMapOfFilesOnce())
    CMediaSettings::GetInstance().ToneMapOfFilesOnce(dbs);

    // Load stored settings if they exist, otherwise use default
    CVideoSettings vs;
    if (!dbs.GetVideoSettings(fileItem, vs))
      vs = CMediaSettings::GetInstance().GetDefaultVideoSettings();

    auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    appPlayer->SetVideoSettings(vs);

    dbs.Close();
  }
}

std::optional<KODI::FILMMEMORY::Restoration> CApplicationPlayerCallback::RestoreFilmSettings(
    const KODI::FILMMEMORY::Identity& identity,
    const KODI::FILMMEMORY::Release& release,
    const CVideoSettings& current,
    const std::vector<KODI::FILMMEMORY::Track>& audio,
    const std::vector<KODI::FILMMEMORY::Track>& subtitles)
{
  using namespace KODI::FILMMEMORY;
  std::vector<StoredRecord> stored;
  {
    CVideoDatabase db;
    if (!db.Open())
      return std::nullopt;
    db.GetFilmSettings(identity, stored);
    db.Close();
  }
  const CVideoSettings& defaults = CMediaSettings::GetInstance().GetDefaultVideoSettings();
  std::vector<Record> records;
  size_t leftOut = 0;
  for (const auto& row : stored)
  {
    Record record;
    if (SameVideo(row.identity, identity) && Parse(row.text, defaults, record))
      records.push_back(std::move(record));
    else
      ++leftOut;
  }
  if (leftOut > 0)
    CLog::Log(LOGINFO,
              "Film settings: {} records of the same kind with one of the ids of the {} are not "
              "of it (another id of the same type differs) or could not be read: left out",
              leftOut, identity.Describe());
  if (records.empty())
  {
    CLog::Log(LOGINFO, "Film settings: none kept yet for the {} (this source: {})",
              identity.Describe(), release.Describe());
    return std::nullopt;
  }
  auto restored = Restore(records, release, current, audio, subtitles);
  if (!restored)
    return std::nullopt;
  CLog::Log(LOGINFO,
            "Film settings: the {} (this source: {}) has the settings of {} playback(s) of it "
            "kept; what is taken again:",
            identity.Describe(), release.Describe(), records.size());
  for (const auto& line : restored->log)
    CLog::Log(LOGINFO, "Film settings:   {}", line);

  // a short notification of what was restored (the strings of Hades are translated in Estuary)
  if (restored->groups != 0)
  {
    std::vector<std::string> what;
    const std::pair<unsigned int, uint32_t> names[] = {
        {GROUP_AUDIO, 62654},   {GROUP_SUBTITLES, 62655},   {GROUP_VIEW, 62656},
        {GROUP_PICTURE, 62657}, {GROUP_AUDIO_LEVEL, 62658}, {GROUP_DELAYS, 62659}};
    for (const auto& [group, id] : names)
    {
      if (restored->groups & group)
        what.push_back(CGUIUtils::GetHadesString(id, id - 62654 + 54654));
    }
    std::string text = StringUtils::Join(what, ", ");
    if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
      text[0] = static_cast<char>(text[0] - 'a' + 'A');
    const uint32_t heading = identity.kind == Kind::EPISODE ? 62653 : 62652;
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                          CGUIUtils::GetHadesString(heading, heading - 8000), text,
                                          4000, false);
  }
  return restored;
}

void CApplicationPlayerCallback::StoreFilmSettings(const KODI::FILMMEMORY::Identity& identity,
                                                   const KODI::FILMMEMORY::Record& record,
                                                   const CVideoSettings& vs,
                                                   bool restored)
{
  using namespace KODI::FILMMEMORY;
  const CVideoSettings& defaults = CMediaSettings::GetInstance().GetDefaultVideoSettings();
  // (nothing chosen and nothing taken again: nothing to keep, as for a file)
  if (!restored && !(vs != defaults) && !record.audio && !record.subtitleChosen)
    return;
  CVideoDatabase db;
  if (!db.Open())
    return;
  std::vector<StoredRecord> stored;
  db.GetFilmSettings(identity, stored);
  // the record of this release, if it played before; the ids it was kept with that this playback
  // does not have stay with it
  int id = -1;
  Identity ids = identity;
  std::vector<int> others;
  for (const auto& row : stored)
  {
    Record kept;
    if (!SameVideo(row.identity, identity) || !Parse(row.text, defaults, kept))
      continue;
    if (id < 0 && SameRelease(kept.release, record.release))
    {
      id = row.id;
      for (const auto& [mine, theirs] :
           {std::pair{&ids.imdb, &row.identity.imdb}, std::pair{&ids.tmdb, &row.identity.tmdb},
            std::pair{&ids.tvdb, &row.identity.tvdb}})
      {
        if (mine->empty())
          *mine = *theirs;
      }
    }
    else
      others.push_back(row.id);
  }
  const int kept = db.SetFilmSettings(id, ids, record.release.durationMs, Serialize(record));
  // the least recently played records of this film past RECORDS_PER_VIDEO, and of all of them
  // past RECORDS_IN_ALL, are forgotten
  int forgotten = 0;
  for (size_t i = RECORDS_PER_VIDEO - 1; i < others.size(); ++i)
  {
    db.DeleteFilmSettings(others[i]);
    ++forgotten;
  }
  forgotten += db.TrimFilmSettings(RECORDS_IN_ALL);
  db.Close();
  if (kept < 0)
    return;
  CLog::Log(LOGINFO,
            "Film settings: kept for the {}, for this source ({}){}{}", identity.Describe(),
            record.release.Describe(), id < 0 ? "" : ", in place of what was kept for it before",
            forgotten > 0 ? StringUtils::Format("; {} older records forgotten", forgotten) : "");
}

void CApplicationPlayerCallback::StoreVideoSettings(const CFileItem& fileItem,
                                                    const CVideoSettings& vs)
{
  CVideoDatabase dbs;
  if (dbs.Open())
  {
    if (vs != CMediaSettings::GetInstance().GetDefaultVideoSettings())
    {
      dbs.SetVideoSettings(fileItem, vs);
    }
    else
    {
      dbs.EraseVideoSettings(fileItem);
    }
    dbs.Close();
  }
}
