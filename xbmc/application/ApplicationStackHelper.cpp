/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationStackHelper.h"

#include "ApplicationPlay.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "dialogs/GUIDialogBusy.h"
#include "filesystem/Directory.h"
#include "filesystem/StackDirectory.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoUtils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

using namespace XFILE;
using namespace std::chrono_literals;

void CApplicationStackHelper::Clear()
{
  m_currentStackPosition = 0;
  m_stackTotalTime = 0ms;
  m_knownStackParts = 0;
  m_stackPaths.clear();
  m_originalStackItems.Clear();
  m_oldStackPath.clear();
  m_stackMap.clear();
  m_wasDiscStack = false;
  m_partFinished = false;
  m_seekingParts = false;
}

void CApplicationStackHelper::OnPlayBackStarted()
{
  m_partFinished = false;
  m_seekingParts = false;
}

namespace
{
/*!
 * \brief Hades: the durations of the parts of a stack on a server, read with the thread of the
 * interface going on
 *
 * A stack whose times are not in the database takes them from its parts: each part is opened and
 * its header read (CDVDFileInfo::GetFileDuration()). For parts on a server that is a request to
 * the server per part, which takes as long as the server takes to answer, up to the timeout of its
 * client, and longer while another read holds that client (SMB and NFS have one lock for their
 * whole client): read on the thread of the interface, the interface was frozen for all that time.
 *
 * On the thread of the interface, for a regular stack on a server
 * (CApplicationPlay::AsksAServer()) whose times are not in the database, the parts are read here,
 * on a thread of their own, while the thread of the interface waits with the busy dialog, drawing
 * and taking input (CGUIDialogBusy::WaitDetached()). That is before anything of the helper
 * changes: what the loops of the busy dialog run (another playback, for one) finds the helper as it
 * was. The wait can be cancelled (Back): the reading stops at its next read, or when its server
 * answers. The durations are the same, read from the same paths by the same function:
 * InitializeStack() takes them instead of reading the parts again.
 *
 * \return the duration read of each part (0 where none could be read); empty where nothing is read
 * here (any other stack, or on any other thread: InitializeStack() reads as it did); nothing if
 * the user cancelled
 */
std::optional<std::map<std::string, std::chrono::milliseconds>> ReadPartTimesKeepingGuiAlive(
    const CFileItem& item)
{
  const std::map<std::string, std::chrono::milliseconds> none;
  const std::string stackPath{item.GetDynPath()};
  if (!CApplicationPlay::AsksAServer(stackPath) ||
      !CServiceBroker::GetAppMessenger()->IsProcessThread())
    return none;

  CStackDirectory dir;
  CFileItemList parts;
  if (!dir.GetDirectory(CURL{stackPath}, parts) || parts.IsEmpty())
    return none;
  std::vector<std::string> paths;
  for (const auto& part : parts)
  {
    const std::string& path{part->GetDynPath()};
    // a disc stack (CApplicationStackHelper::HasDiscParts()), or a part read as a folder
    if (URIUtils::IsDiscImage(path) || URIUtils::IsDVDFile(path) || URIUtils::IsBDFile(path) ||
        URIUtils::IsBlurayPath(path))
      return none;
    paths.emplace_back(path);
  }
  {
    CVideoDatabase db;
    if (std::vector<std::chrono::milliseconds> times;
        db.Open() && db.GetStackTimes(stackPath, times))
      return none;
  }

  struct Read
  {
    std::vector<std::string> paths;
    std::map<std::string, std::chrono::milliseconds> times;
  };
  const auto read = std::make_shared<Read>();
  read->paths = std::move(paths);
  const auto start = std::chrono::steady_clock::now();
  const bool ended = CGUIDialogBusy::WaitDetached(
      [read](const std::atomic<bool>& stop)
      {
        for (const std::string& path : read->paths)
        {
          if (stop)
            return;
          int duration{0};
          read->times[path] = CDVDFileInfo::GetFileDuration(path, duration, &stop)
                                  ? std::chrono::milliseconds{duration}
                                  : 0ms;
        }
      },
      100, true);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count();
  if (!ended)
  {
    CLog::Log(LOGINFO,
              "CApplicationStackHelper: {} is not played: the reading of its parts was cancelled "
              "after {} ms",
              CURL::GetRedacted(stackPath), ms);
    return std::nullopt;
  }
  CLog::Log(LOGINFO,
            "CApplicationStackHelper: the durations of the {} part(s) of {} read in {} ms, the "
            "interface going on meanwhile",
            read->paths.size(), CURL::GetRedacted(stackPath), ms);
  return std::move(read->times);
}
} // namespace

bool CApplicationStackHelper::InitializeStack(const CFileItem& item,
                                              bool* cancelled /* = nullptr */)
{
  // Hades: the parts on a server are read first, before anything here changes
  const auto readTimes{ReadPartTimesKeepingGuiAlive(item)};

  std::unique_lock stackLock(m_critSection);

  Clear();

  if (!readTimes)
  {
    if (cancelled)
      *cancelled = true;
    return false;
  }

  // Get a FileItem for each part of the stack
  // (note this just populates m_strPath of the FileItem)
  // Assumes item.GetDynPath() is the stack:// path
  CStackDirectory dir;
  CURL stackPath{item.GetDynPath()};
  if (!dir.GetDirectory(stackPath, m_originalStackItems) || m_originalStackItems.IsEmpty())
    return false;

  // Populate stack map
  // Key is the path of each part (derived from stack:// above)
  const auto stack{std::make_shared<CFileItem>(item)};
  for (int i = 0; const auto& file : m_originalStackItems)
  {
    // This adds a blank VideoInfoTag, if none exists, to avoid mis-identification as a game
    file->GetVideoInfoTag();

    const std::string& path{file->GetPath()};
    const auto& part{GetOrCreateStackPartInformation(path)};
    part->stackItem = stack;
    part->partNumber = i++;
    m_stackPaths.emplace_back(path);
    CLog::LogF(LOGDEBUG, "Populating stack with {} (part number {})", path, part->partNumber);
  }

  // Now see what times we have for each part
  CVideoDatabase db;
  std::vector<std::chrono::milliseconds> times;
  bool haveTimes{false};

  if (db.Open())
    haveTimes = db.GetStackTimes(item.GetDynPath(), times);

  // Times from database, otherwise derive below as
  // fallback for a stack scanned before they were recorded
  const bool timesFromDatabase{haveTimes};

  // If no times and is a regular (file) stack then get times from files
  // Not possible for BD/DVD (folder) stacks due as the playlist/title not known yet
  if (!haveTimes && !IsPlayingDiscStack())
  {
    std::chrono::milliseconds totalTime{0ms};
    for (int i = 0; i < m_originalStackItems.Size(); ++i)
    {
      const auto& part{m_originalStackItems.Get(i)};
      const std::string& partPath{part->GetDynPath()};

      std::chrono::milliseconds partTime{0ms};
      if (URIUtils::IsBlurayPath(partPath))
      {
        CFileItemList parts;
        if (CDirectory::GetDirectory(partPath, parts, "", DIR_FLAG_DEFAULTS) && !parts.IsEmpty() &&
            parts[0]->HasVideoInfoTag())
          partTime = std::chrono::seconds{parts[0]->GetVideoInfoTag()->GetDuration()};
      }
      else if (const auto known{readTimes->find(partPath)}; known != readTimes->end())
        partTime = known->second; // (Hades: read above)
      else if (int duration{0}; CDVDFileInfo::GetFileDuration(partPath, duration))
        partTime = std::chrono::milliseconds{duration};

      if (partTime <= 0ms)
      {
        Clear();
        CLog::LogF(LOGERROR, "Unable to get file duration from {}", partPath);
        return false;
      }
      totalTime += partTime;
      times.emplace_back(totalTime);
    }
    if (db.IsOpen())
      db.SetStackTimes(item.GetDynPath(), times);
    haveTimes = true;
  }

  db.Close();

  // If now have times (saved or found above) then update stack items in stackmap
  if (haveTimes)
  {
    const std::chrono::milliseconds totalTime{times.back()};
    for (int i = 0; i < static_cast<int>(times.size()); ++i)
    {
      const auto& part{GetStackPartInformation(*m_originalStackItems.Get(i))};
      part->stackItem->SetEndOffset(times[i].count());
      part->startTime = i == 0 ? 0ms : times[i - 1];
      CLog::LogF(LOGDEBUG, "Stack part {} runs from {}ms to {}ms", i, part->startTime.count(),
                 times[i].count());
    }
    SetStackTotalTime(totalTime); // Set total time
    m_knownStackParts = static_cast<int>(times.size());
    CLog::LogF(LOGDEBUG, "Initialized stack with {} (known) parts and total time {}ms (times {})",
               m_knownStackParts, totalTime.count(),
               timesFromDatabase ? "from the database" : "derived from the parts");
  }

  // Remember if this was a disc stack
  m_wasDiscStack = HasDiscParts();

  return true;
}

bool CApplicationStackHelper::ProcessNextPartInBookmark(CFileItem& item, CBookmark& bookmark)
{
  std::unique_lock stackLock(m_critSection);

  if (std::optional<int> nextPart{KODI::VIDEO::UTILS::GetNextPartFromBookmark(bookmark)}; nextPart)
  {
    // An earlier version could save a part past the last one
    if (*nextPart < 0 || *nextPart >= m_originalStackItems.Size())
    {
      CLog::LogF(LOGWARNING, "Ignoring resume part {} for stack of {} parts", *nextPart,
                 m_originalStackItems.Size());
      bookmark = CBookmark{};
      return false;
    }

    // This updates the FileItem with the next part in the stack
    item = SetStackPartAsCurrent(*nextPart);
    // Resume within the part (time is relative to it) or from its start
    if (std::optional<std::string> state{
            KODI::VIDEO::UTILS::GetNextPartPlayerStateFromBookmark(bookmark)};
        state)
    {
      bookmark.playerState = *state;
      // The input stream reads a disc's resume state from the item (eg. a Blu-ray playlist)
      item.GetVideoInfoTag()->SetResumePoint(bookmark);
    }
    else
    {
      bookmark.timeInSeconds = 0.0;
      bookmark.playerState.clear();
    }
    CLog::LogF(LOGDEBUG, "Next part in stack is {} (resume at {}s)", item.GetDynPath(),
               bookmark.timeInSeconds);
    return true;
  }
  return false;
}

static constexpr std::chrono::milliseconds STARTOFFSET_RESUME_MS{-1ms};

void CApplicationStackHelper::GetStackPartAndOptions(CFileItem& item,
                                                     CPlayerOptions& options,
                                                     bool restart)
{
  std::unique_lock stackLock(m_critSection);

  std::chrono::milliseconds start{0ms};
  bool updated{false};

  std::string path{item.GetDynPath()}; // stack:// path
  if (item.HasProperty("original_listitem_url") &&
      URIUtils::IsPlugin(item.GetProperty("original_listitem_url").asString()))
    path = item.GetProperty("original_listitem_url").asString();

  if (restart)
  {
    m_currentStackPosition = 0;
    options = {};
  }
  else
  {
    // If resume then find start time in bookmark
    start = std::chrono::milliseconds(item.GetStartOffset());
    if (start == STARTOFFSET_RESUME_MS)
    {
      CVideoDatabase db;
      if (db.Open())
      {
        CBookmark bookmark;
        if (db.GetResumeBookMark(path, bookmark))
        {
          updated = ProcessNextPartInBookmark(item, bookmark);
          start = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::duration<double>(bookmark.timeInSeconds));
          options.starttime = bookmark.timeInSeconds;
          options.state = bookmark.playerState;
          item.SetStartOffset(STARTOFFSET_RESUME);
        }
        db.Close();
      }
    }
  }

  // Find stack part at this absolute time
  if (!updated)
  {
    m_currentStackPosition = GetStackPartNumberAtTime(start);

    // Disc stack parts beyond those already played have no times, so use the requested part
    if (const int startPart{item.GetStartPartNumber() - 1}; !restart && startPart > 0 &&
                                                            startPart >= m_knownStackParts &&
                                                            startPart < m_originalStackItems.Size())
      m_currentStackPosition = startPart;

    item = *m_originalStackItems.Get(m_currentStackPosition);
    options.starttime =
        std::chrono::duration<double>(start - GetStackPartStartTime(m_currentStackPosition))
            .count(); // Relative time in seconds
  }

  CLog::LogF(LOGDEBUG, "Returning stack part {} ({}) with start time {}ms", m_currentStackPosition,
             item.GetDynPath(), static_cast<int>(options.starttime * 1000));

  options.fullscreen =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreenOnMovieStart &&
      !CMediaSettings::GetInstance().DoesMediaStartWindowed();
}

bool CApplicationStackHelper::UpdateDiscStackAndTimes(const CFileItem& playedFile)
{
  std::unique_lock stackLock(m_critSection);

  // Build stacktimes for disc image stacks after each disc is played
  // Assumes the stack dynpaths have already been updated
  if (m_stackMap.empty())
    return false;

  CVideoDatabase db;
  if (!db.Open())
    return false;

  // Get existing stacktimes (if any)
  const std::string newStackPath{m_stackMap.begin()->second->stackItem->GetDynPath()};
  const std::string path{!m_oldStackPath.empty() ? m_oldStackPath : newStackPath};
  CLog::LogF(LOGDEBUG, "Looking for existing stacktimes ({})", path);

  std::vector<std::chrono::milliseconds> times;
  const bool haveTimes{db.GetStackTimes(path, times)};

  // See if new part played
  if (GetKnownStackParts() - 1 == static_cast<int>(times.size()))
  {
    std::chrono::milliseconds thisPartTime{
        playedFile.GetVideoInfoTag()->m_streamDetails.GetVideoDuration() * 1000ms};
    const std::chrono::milliseconds startPartTime{haveTimes ? times.back() : 0ms};
    const std::chrono::milliseconds totalTime{startPartTime + thisPartTime};
    CLog::LogF(LOGDEBUG, "Updating stack total time to {}ms (was {}ms)", totalTime.count(),
               thisPartTime.count());

    // Add this part's time to end of stacktimes
    times.emplace_back(totalTime);
    db.SetStackTimes(newStackPath, times);
    db.Close();

    // Update stack times (for bookmark and % played)
    SetStackPartStartTime(playedFile, startPartTime);
    SetStackTotalTime(totalTime);

    return true;
  }

  db.Close();
  return true;
}

void CApplicationStackHelper::SetNextPartBookmark(const std::string& path)
{
  std::unique_lock stackLock(m_critSection);

  // When parts are played completely but the size of subsequent parts is not known (ie. blurays)
  //  then setting the time and total time as the parts played and total parts will show progress as a fraction
  //  in the library (ie. 1 of 2 parts played will show a progress bar of 50%)
  CBookmark bookmark;
  bookmark.timeInSeconds = GetCurrentPartNumber();
  bookmark.totalTimeInSeconds = GetTotalPartNumbers();

  bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", GetCurrentPartNumber());

  CVideoDatabase db;
  if (db.Open())
  {
    db.AddBookMarkToFile(path, bookmark, CBookmark::RESUME);
    db.Close();
  }
}

bool CApplicationStackHelper::IsPlayingStack() const
{
  return !m_stackMap.empty();
}

bool CApplicationStackHelper::IsPlayingDiscStack() const
{
  return !m_stackMap.empty() && !IsPlayingRegularStack();
}

bool CApplicationStackHelper::IsPlayingRegularStack() const
{
  return !m_stackMap.empty() && !HasDiscParts();
}

bool CApplicationStackHelper::IsPlayingResolvedDiscStack() const
{
  if (m_stackMap.empty() || !m_wasDiscStack)
    return false;

  for (int i = 0; i <= m_currentStackPosition; ++i)
  {
    const std::string path{m_stackPaths[i]};
    if (URIUtils::IsDiscImage(path) || URIUtils::IsDVDFile(path) || URIUtils::IsBDFile(path))
      return false; // Stack part not resolved
  }

  // All parts of stack up to the current have been resolved
  return true;
}

bool CApplicationStackHelper::HasDiscParts() const
{
  return std::ranges::any_of(m_stackPaths,
                             [](const std::string& path) {
                               return URIUtils::IsDiscImage(path) || URIUtils::IsDVDFile(path) ||
                                      URIUtils::IsBDFile(path);
                             });
}

bool CApplicationStackHelper::HasNextStackPartFileItem() const
{
  return m_currentStackPosition < static_cast<int>(m_stackMap.size()) - 1;
}

bool CApplicationStackHelper::IsPlayingLastStackPart() const
{
  return m_currentStackPosition == static_cast<int>(m_stackMap.size()) - 1;
}

CFileItem& CApplicationStackHelper::SetNextStackPartAsCurrent()
{
  std::unique_lock stackLock(m_critSection);

  ++m_currentStackPosition;
  return GetCurrentStackPart();
}

CFileItem& CApplicationStackHelper::SetStackPartAsCurrent(int partNumber)
{
  std::unique_lock stackLock(m_critSection);

  m_currentStackPosition = partNumber;
  return GetCurrentStackPart();
}

CFileItem& CApplicationStackHelper::GetCurrentStackPart() const
{
  return *m_originalStackItems.Get(m_currentStackPosition);
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartEndTime(int partNumber) const
{
  if (partNumber < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[partNumber])}; part)
      return std::chrono::milliseconds(part->stackItem->GetEndOffset());
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartStartTime(int partNumber) const
{
  if (partNumber < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[partNumber])}; part)
      return part->startTime;
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetCurrentStackPartStartTime() const
{
  if (m_currentStackPosition < static_cast<int>(m_stackPaths.size()))
    if (const auto part{GetStackPartInformation(m_stackPaths[m_currentStackPosition])}; part)
      return part->startTime;
  return 0ms;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackTotalTime() const
{
  return m_stackTotalTime;
}

int CApplicationStackHelper::GetStackPartNumberAtTime(std::chrono::milliseconds msecs) const
{
  if (msecs > 0ms)
  {
    for (int i = m_knownStackParts - 1; i >= 0; --i)
    {
      const auto startTime{GetStackPartStartTime(i)};
      const auto endTime{GetStackPartEndTime(i)};
      if (endTime > 0ms && msecs >= startTime && msecs < endTime)
        return i;
    }
  }
  return 0;
}

std::shared_ptr<const CFileItem> CApplicationStackHelper::GetStack(const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->stackItem;
  return nullptr;
}

bool CApplicationStackHelper::IsInStack(const CFileItem& item) const
{
  auto it{m_stackMap.find(item.GetPath())};
  if (it == m_stackMap.end())
    it = m_stackMap.find(item.GetDynPath());
  return it != m_stackMap.end() && it->second != nullptr;
}

int CApplicationStackHelper::GetStackPartNumber(const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->partNumber;
  return 0;
}

std::chrono::milliseconds CApplicationStackHelper::GetStackPartStartTime(
    const CFileItem& item) const
{
  if (const auto part{GetStackPartInformation(item)}; part)
    return part->startTime;
  return 0ms;
}

void CApplicationStackHelper::SetStackFileIds(int fileId)
{
  std::unique_lock stackLock(m_critSection);

  for (const auto& stackMapItem : m_stackMap | std::views::values)
    stackMapItem->stackItem->GetVideoInfoTag()->m_iFileId = fileId;
}

void CApplicationStackHelper::SetStackPartStreamDetails(const CFileItem& item)
{
  std::unique_lock stackLock(m_critSection);

  if (const auto part{GetStackPartInformation(item)}; part)
  {
    CVideoInfoTag* tag{part->stackItem->GetVideoInfoTag()};
    if (tag && item.HasVideoInfoTag())
      tag->m_streamDetails = item.GetVideoInfoTag()->m_streamDetails;
  }
}

void CApplicationStackHelper::SetStackPartStartTime(const CFileItem& item,
                                                    std::chrono::milliseconds startTime) const
{
  std::unique_lock stackLock(m_critSection);

  if (const auto part{GetStackPartInformation(item)}; part)
    part->startTime = startTime;
}

void CApplicationStackHelper::SetStackDynPaths(const std::string& newPath) const
{
  for (const auto& stackMapItem : m_stackMap | std::views::values)
    stackMapItem->stackItem->SetDynPath(newPath);
}

void CApplicationStackHelper::SetStackPartPath(const CFileItem& item)
{
  std::unique_lock stackLock(m_critSection);

  if (m_stackMap.empty())
    return;

  // Get the current stack:// path and separate into individual paths
  std::vector<std::string> paths{};
  std::string stackedPath{m_stackMap.begin()->second->stackItem->GetDynPath()};
  CStackDirectory::GetPaths(stackedPath, paths);

  // Find the stack part to update
  auto it{std::ranges::find(paths, item.GetPath())};
  if (it == paths.end())
  {
    CLog::LogF(LOGERROR, "Item {} not found in stack {}", item.GetPath(), stackedPath);
    return;
  }
  const int partNumber{static_cast<int>(std::ranges::distance(paths.begin(), it))};

  // Save current (old) stack:// path
  m_oldStackPath = stackedPath;

  // Update the stack map with the new path for this part
  // Update the key (the path) in the map
  const std::string& newPath{item.GetDynPath()};
  const std::string oldPath{m_stackPaths[partNumber]};
  auto node{m_stackMap.extract(oldPath)};
  node.key() = newPath;
  node.mapped()->stackItem->SetPath(newPath);
  m_stackMap.insert(std::move(node));

  // Update stack paths and file item
  m_stackPaths[partNumber] = newPath;
  m_originalStackItems[partNumber]->SetPath(newPath);

  // Generate new stack:// path
  paths[partNumber] = newPath;
  CStackDirectory::ConstructStackPath(paths, stackedPath);
  SetStackDynPaths(stackedPath);
}

std::string CApplicationStackHelper::GetStackDynPath() const
{
  return !m_stackMap.empty() ? m_stackMap.begin()->second->stackItem->GetDynPath() : std::string{};
}

std::string CApplicationStackHelper::GetOldStackDynPath() const
{
  return m_oldStackPath;
}

void CApplicationStackHelper::SetStackTotalTime(const std::chrono::milliseconds totalTime)
{
  std::unique_lock stackLock(m_critSection);

  m_stackTotalTime = totalTime;
}

void CApplicationStackHelper::SetStackPartOffsets(const CFileItem& item,
                                                  const std::chrono::milliseconds startOffset,
                                                  const std::chrono::milliseconds endOffset) const
{
  std::unique_lock stackLock(m_critSection);

  if (const auto it{m_stackMap.find(item.GetPath())}; it != m_stackMap.end())
  {
    auto stackItem{it->second->stackItem};
    stackItem->SetStartOffset(startOffset.count());
    stackItem->SetEndOffset(endOffset.count());
  }
}

void CApplicationStackHelper::IncreaseKnownStackParts()
{
  std::unique_lock stackLock(m_critSection);

  m_knownStackParts += 1;
  m_oldStackPath.clear();
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetOrCreateStackPartInformation(const std::string& key)
{
  if (!m_stackMap.contains(key))
    m_stackMap[key] = std::make_shared<StackPartInformation>();
  return m_stackMap[key];
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetStackPartInformation(const std::string& key) const
{
  if (const auto it{m_stackMap.find(key)}; it != m_stackMap.end())
    return it->second;
  return std::make_shared<StackPartInformation>();
}

std::shared_ptr<CApplicationStackHelper::StackPartInformation> CApplicationStackHelper::
    GetStackPartInformation(const CFileItem& item) const
{
  auto it{m_stackMap.find(item.GetPath())};
  if (it == m_stackMap.end())
    it = m_stackMap.find(item.GetDynPath());

  return (it != m_stackMap.end() && it->second) ? it->second
                                                : std::make_shared<StackPartInformation>();
}
