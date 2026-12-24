/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

////////////////////////////////////////////////////////////////////////////////////
// Class: CueDocument
// This class handles the .cue file format.  This is produced by programs such as
// EAC and CDRwin when one extracts audio data from a CD as a continuous .WAV
// containing all the audio tracks in one big file.  The .cue file contains all the
// track and timing information.  An example file is:
//
// PERFORMER "Pink Floyd"
// TITLE "The Dark Side Of The Moon"
// FILE "The Dark Side Of The Moon.mp3" WAVE
//   TRACK 01 AUDIO
//     TITLE "Speak To Me / Breathe"
//     PERFORMER "Pink Floyd"
//     INDEX 00 00:00:00
//     INDEX 01 00:00:32
//   TRACK 02 AUDIO
//     TITLE "On The Run"
//     PERFORMER "Pink Floyd"
//     INDEX 00 03:58:72
//     INDEX 01 04:00:72
//   TRACK 03 AUDIO
//     TITLE "Time"
//     PERFORMER "Pink Floyd"
//     INDEX 00 07:31:70
//     INDEX 01 07:33:70
//
// etc.
//
// The CCueDocument class member functions extract this information, and construct
// the playlist items needed to seek to a track directly.  This works best on CBR
// compressed files - VBR files do not seek accurately enough for it to work well.
//
////////////////////////////////////////////////////////////////////////////////////

#include "CueDocument.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "music/tags/MusicInfoTag.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/CharsetConverter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <ranges>
#include <set>
#include <utility>

using namespace XFILE;

// Stuff for read CUE data from different sources.
class CueReader
{
public:
  virtual bool ready() const = 0;
  virtual bool ReadLine(std::string &line) = 0;
  virtual ~CueReader() = default;
};

class FileReader : public CueReader
{
public:
  explicit FileReader(const std::string& strFile) { m_opened = m_file.Open(strFile); }

  bool ReadLine(std::string &line) override
  {
    // Read the next line.
    while (m_file.ReadLine(line))
    {
      // Remove the white space at the beginning and end of the line.
      StringUtils::Trim(line);
      if (!line.empty())
        return true;
      // If we are here, we have an empty line so try the next line
    }
    return false;
  }

  bool ready() const override
  {
    return m_opened;
  }

  ~FileReader() override
  {
    if (m_opened)
      m_file.Close();
  }

private:
  CFile m_file;
  bool m_opened;
};

class BufferReader : public CueReader
{
public:
  explicit BufferReader(const std::string& strContent) : m_data(strContent) {}

  bool ReadLine(std::string &line) override
  {
    // Read the next line.
    line.clear();
    while (m_pos < m_data.size())
    {
      // Remove the white space at the beginning of the line.
      char ch = m_data.at(m_pos++);
      if (ch == '\r' || ch == '\n') {
        StringUtils::Trim(line);
        if (!line.empty())
          return true;
      }
      else
      {
        line.push_back(ch);
      }
    }

    StringUtils::Trim(line);
    return !line.empty();
  }

  bool ready() const override { return !m_data.empty(); }

private:
  std::string m_data;
  size_t m_pos = 0;
};

CCueDocument::~CCueDocument() = default;

////////////////////////////////////////////////////////////////////////////////////
// Function: ParseFile()
// Opens the CUE file for reading, and constructs the track database information
////////////////////////////////////////////////////////////////////////////////////
bool CCueDocument::ParseFile(const std::string &strFilePath)
{
  FileReader reader(strFilePath);
  return Parse(reader, strFilePath);
}

////////////////////////////////////////////////////////////////////////////////////
// Function: ParseTag()
// Reads CUE data from string buffer, and constructs the track database information
////////////////////////////////////////////////////////////////////////////////////
bool CCueDocument::ParseTag(const std::string &strContent)
{
  BufferReader reader(strContent);
  return Parse(reader);
}

//////////////////////////////////////////////////////////////////////////////////
// Function:GetSongs()
// Store track information into songs list.
//////////////////////////////////////////////////////////////////////////////////
void CCueDocument::GetSongs(std::vector<CSong>& songs)
{
  AppendSongs(songs, nullptr);
}

void CCueDocument::AppendSongs(std::vector<CSong>& songs,
                               const std::string* media,
                               std::vector<int>* ticks) const
{
  int source = -1;
  const auto separator =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_musicItemSeparator;

  // Select by the resolved path before copying album data and building each song.
  auto selected = m_tracks | std::views::filter([media](const CCueTrack& track)
                                               { return !media || track.strFile == *media; });
  std::ranges::for_each(
      selected,
      [&songs, ticks, &source, &artist = m_strArtist, &album = m_strAlbum,
       &replayGain = m_albumReplayGain,
       disc = m_iDiscNumber, year = StringUtils::Format("{:04}", m_iYear),
       artists = StringUtils::Split(m_strArtist, separator),
       genres = StringUtils::Split(m_strGenre, separator)](const auto& track)
      {
        if (ticks)
        {
          // Resolving embedded sheets can map unrelated FILE entries to one recording.
          if (ticks->empty())
            source = track.file;
          ticks->emplace_back(source == track.file ? track.index : -1);
        }
        CSong aSong;
        //Pass artist to MusicInfoTag object by setting artist description string only.
        //Artist credits not used during loading from cue sheet.
        if (track.strArtist.empty() && !artist.empty())
          aSong.strArtistDesc = artist;
        else
          aSong.strArtistDesc = track.strArtist;
        //Pass album artist to MusicInfoTag object by setting album artist vector.
        aSong.SetAlbumArtist(artists);
        aSong.strAlbum = album;
        aSong.genre = genres;
        aSong.strReleaseDate = year;
        aSong.iTrack = track.iTrackNumber;
        if (disc > 0)
          aSong.iTrack |= disc << 16; // see CMusicInfoTag::GetDiscNumber()
        if (track.strTitle.length() == 0) // No track information for this track!
          aSong.strTitle = StringUtils::Format("Track {:2d}", track.iTrackNumber);
        else
          aSong.strTitle = track.strTitle;
        aSong.strFileName = track.strFile;
        aSong.iStartOffset = track.iStartTime;
        aSong.iEndOffset = track.iEndTime;
        if (aSong.iEndOffset)
          // Round the millisecond interval to whole seconds for display.
          aSong.iDuration =
              CUtil::ConvertMilliSecsToSecsIntRounded(aSong.iEndOffset - aSong.iStartOffset);
        else
          aSong.iDuration = 0;

        if (replayGain.Valid())
          aSong.replayGain.Set(ReplayGain::ALBUM, replayGain);

        if (track.replayGain.Valid())
          aSong.replayGain.Set(ReplayGain::TRACK, track.replayGain);

        songs.emplace_back(std::move(aSong));
      });
}

void CCueDocument::UpdateMediaFile(const std::string& oldMediaFile, const std::string& mediaFile)
{
  for (auto& track : m_tracks)
  {
    if (track.strFile == oldMediaFile)
      track.strFile = mediaFile;
  }
}

void CCueDocument::GetMediaFiles(std::vector<std::string>& mediaFiles)
{
  std::set<std::string, std::less<>> uniqueFiles;
  std::ranges::transform(m_tracks, std::inserter(uniqueFiles, uniqueFiles.end()),
                         [](const auto& track) { return track.strFile; });

  std::ranges::copy(uniqueFiles, std::back_inserter(mediaFiles));
}

bool CCueDocument::IsLoaded() const
{
  return !m_tracks.empty();
}

bool CCueDocument::IsOneFilePerTrack() const
{
  return m_bOneFilePerTrack;
}

// Private Functions start here

void CCueDocument::Clear()
{
  m_strArtist.clear();
  m_strAlbum.clear();
  m_strGenre.clear();
  m_iYear = 0;
  m_iTrack = 0;
  m_iDiscNumber = 0;
  m_albumReplayGain = ReplayGain::Info();
  m_bOneFilePerTrack = false;
  m_tracks.clear();
}
////////////////////////////////////////////////////////////////////////////////////
// Function: Parse()
// Constructs the track database information from CUE source
////////////////////////////////////////////////////////////////////////////////////
bool CCueDocument::Parse(CueReader& reader, const std::string& strFile)
{
  Clear();
  if (!reader.ready())
    return false;

  std::string strLine;
  std::string strCurrentFile = "";
  bool bCurrentFileChanged = false;
  int totalTracks = -1;
  int numberFiles = -1;

  // Run through the .CUE file and extract the tracks...
  while (reader.ReadLine(strLine))
  {
    constexpr std::string_view keyword = "INDEX";
    if (StringUtils::StartsWithNoCase(strLine, keyword))
    {
      // Only INDEX 01 separates tracks. Skip pregaps and later subindexes.
      const size_t number = strLine.find_first_not_of(" \t", keyword.size());
      if (number == keyword.size() || number == std::string::npos ||
          strLine.compare(number, 2, "01") != 0)
        continue;

      if (bCurrentFileChanged)
      {
        CLog::Log(LOGERROR, "Track split over multiple files, unsupported.");
        Clear();
        return false;
      }

      int tick;
      const int time = ExtractTimeFromIndex(std::string_view{strLine}.substr(number + 2), tick);
      if (time < 0)
      {
        CLog::Log(LOGERROR, "Invalid INDEX 01 time in CUE file.");
        Clear();
        return false;
      }
      if (totalTracks > 0 && m_tracks[totalTracks - 1].strFile == strCurrentFile) // Set the end time of the last track
        m_tracks[totalTracks - 1].iEndTime = time;

      if (totalTracks >= 0) // start time of the next track
      {
        auto& track = m_tracks[totalTracks];
        track.iStartTime = time;
        // A repeated INDEX 01 leaves the existing millisecond interpretation intact.
        track.index = track.index == -1 ? tick : -2;
      }
    }
    else if (StringUtils::StartsWithNoCase(strLine, "TITLE"))
    {
      if (totalTracks == -1) // No tracks yet
        m_strAlbum = ExtractInfo(strLine.substr(5));
      else
        m_tracks[totalTracks].strTitle = ExtractInfo(strLine.substr(5));
    }
    else if (StringUtils::StartsWithNoCase(strLine, "PERFORMER"))
    {
      if (totalTracks == -1) // No tracks yet
        m_strArtist = ExtractInfo(strLine.substr(9));
      else // New Artist for this track
        m_tracks[totalTracks].strArtist = ExtractInfo(strLine.substr(9));
    }
    else if (StringUtils::StartsWithNoCase(strLine, "TRACK"))
    {
      int iTrackNumber = ExtractNumericInfo(strLine.substr(5));

      totalTracks++;

      CCueTrack track;
      track.file = numberFiles;
      m_tracks.push_back(track);
      m_tracks[totalTracks].strFile = strCurrentFile;
      if (iTrackNumber > 0)
        m_tracks[totalTracks].iTrackNumber = iTrackNumber;
      else
        m_tracks[totalTracks].iTrackNumber = totalTracks + 1;

      bCurrentFileChanged = false;
    }
    else if (StringUtils::StartsWithNoCase(strLine, "REM DISCNUMBER"))
    {
      int iDiscNumber = ExtractNumericInfo(strLine.substr(14));
      if (iDiscNumber > 0)
        m_iDiscNumber = iDiscNumber;
    }
    else if (StringUtils::StartsWithNoCase(strLine, "FILE"))
    {
      numberFiles++;
      // already a file name? then the time computation will be changed
      if (!strCurrentFile.empty())
        bCurrentFileChanged = true;

      strCurrentFile = ExtractInfo(strLine.substr(4));

      // Resolve absolute paths (if needed).
      if (!strFile.empty() && !strCurrentFile.empty())
        ResolvePath(strCurrentFile, strFile);
    }
    else if (StringUtils::StartsWithNoCase(strLine, "REM DATE"))
    {
      int iYear = ExtractNumericInfo(strLine.substr(8));
      if (iYear > 0)
        m_iYear = iYear;
    }
    else if (StringUtils::StartsWithNoCase(strLine, "REM GENRE"))
    {
      m_strGenre = ExtractInfo(strLine.substr(9));
    }
    else if (StringUtils::StartsWithNoCase(strLine, "REM REPLAYGAIN_ALBUM_GAIN"))
      m_albumReplayGain.SetGain(strLine.substr(26));
    else if (StringUtils::StartsWithNoCase(strLine, "REM REPLAYGAIN_ALBUM_PEAK"))
      m_albumReplayGain.SetPeak(strLine.substr(26));
    else if (StringUtils::StartsWithNoCase(strLine, "REM REPLAYGAIN_TRACK_GAIN") && totalTracks >= 0)
      m_tracks[totalTracks].replayGain.SetGain(strLine.substr(26));
    else if (StringUtils::StartsWithNoCase(strLine, "REM REPLAYGAIN_TRACK_PEAK") && totalTracks >= 0)
      m_tracks[totalTracks].replayGain.SetPeak(strLine.substr(26));
  }

  // reset track counter to 0, and fill in the last tracks end time
  m_iTrack = 0;
  if (totalTracks >= 0)
    m_tracks[totalTracks].iEndTime = 0;
  else
    CLog::Log(LOGERROR, "No INDEX 01 tags in CUE file!");

  m_bOneFilePerTrack = totalTracks >= 0 && totalTracks == numberFiles;

  return (totalTracks >= 0);
}

////////////////////////////////////////////////////////////////////////////////////
// Function: ExtractInfo()
// Extracts the information in quotes from the string line, returning it in quote
////////////////////////////////////////////////////////////////////////////////////
std::string CCueDocument::ExtractInfo(const std::string &line)
{
  size_t left = line.find('\"');
  if (left != std::string::npos)
  {
    size_t right = line.find('\"', left + 1);
    if (right != std::string::npos)
    {
      std::string text = line.substr(left + 1, right - left - 1);
      g_charsetConverter.unknownToUTF8(text);
      return text;
    }
  }
  std::string text = line;
  StringUtils::Trim(text);
  g_charsetConverter.unknownToUTF8(text);
  return text;
}

int CCueDocument::ExtractTimeFromIndex(std::string_view index, int& tick)
{
  // INDEX 01 must be separated from its MM:SS:FF time.
  const size_t start = index.find_first_not_of(" \t");
  if (start == 0 || start == std::string_view::npos)
    return -1;

  const char* current = index.data() + start;
  const char* const end = index.data() + index.size();
  const auto readField = [&current, end](uint32_t& value)
  {
    const auto [next, error] = std::from_chars(current, end, value);
    if (error != std::errc{} || next == end || *next != ':')
      return false;

    current = next + 1;
    return true;
  };

  uint32_t minutes{}, seconds{}, frames{};
  if (!readField(minutes) || !readField(seconds) || seconds >= 60)
    return -1;

  constexpr uint32_t framesPerSecond = 75;
  const auto [last, error] = std::from_chars(current, end, frames);
  if (error != std::errc{} || last != end || frames >= framesPerSecond)
    return -1;

  // Count whole CUE frames first. Keep the existing truncation at the millisecond boundary.
  const int64_t totalFrames = (int64_t{minutes} * 60 + seconds) * framesPerSecond + frames;
  const int64_t milliseconds = totalFrames * 1000 / framesPerSecond;
  if (milliseconds > std::numeric_limits<int>::max())
    return -1;

  tick = static_cast<int>(totalFrames);
  return static_cast<int>(milliseconds);
}

////////////////////////////////////////////////////////////////////////////////////
// Function: ExtractNumericInfo()
// Extracts the numeric info from the string info, returning it as an integer value
////////////////////////////////////////////////////////////////////////////////////
int CCueDocument::ExtractNumericInfo(const std::string &info)
{
  std::string number(info);
  StringUtils::TrimLeft(number);
  if (number.empty() || !StringUtils::isasciidigit(number[0]))
    return -1;
  return atoi(number.c_str());
}

////////////////////////////////////////////////////////////////////////////////////
// Function: ResolvePath()
// Determines whether strPath is a relative path or not, and if so, converts it to an
// absolute path using the path information in strBase
////////////////////////////////////////////////////////////////////////////////////
bool CCueDocument::ResolvePath(std::string &strPath, const std::string &strBase)
{
  std::string strDirectory = URIUtils::GetDirectory(strBase);
  std::string strFilename = URIUtils::GetFileName(strPath);

  strPath = URIUtils::AddFileToFolder(strDirectory, strFilename);

  if (!CFile::Exists(strPath))
  {
    CFileItemList items;
    CDirectory::GetDirectory(strDirectory, items, "", DIR_FLAG_DEFAULTS);
    const auto it =
        std::ranges::find_if(items, [&strPath](const auto& item) { return item->IsPath(strPath); });
    if (it == items.end())
      CLog::Log(LOGERROR, "Could not find '{}' referenced in cue, case sensitivity issue?",
                strPath);
    return it != items.end();
  }

  return true;
}

KODI::UTILS::AUDIO_TIME::CueIndices CCueDocument::GetTrackIndices(const CFileItem& file)
{
  const auto* tag = file.GetMusicInfoTag();
  if (!tag || tag->m_cueIndices.start < 0 || tag->GetDatabaseId() >= 0 ||
      !tag->GetChapterMarks().empty() || tag->GetURL().empty() ||
      tag->GetURL() != file.GetPath() || tag->GetURL() != file.GetDynPath() ||
      !file.HasProperty("item_start") ||
      file.GetProperty("item_start").asInteger() != file.GetStartOffset() ||
      !tag->m_cueIndices.Matches(file.GetStartOffset(), file.GetEndOffset()))
    return {};

  return tag->m_cueIndices;
}

bool CCueDocument::LoadTracks(CFileItemList& scannedItems, const CFileItem& item)
{
  std::vector<CSong> tracks;
  std::vector<int> ticks;
  AppendSongs(tracks, &item.GetPath(), &ticks);
  if (tracks.empty())
    return false;

  const auto* tag = item.GetMusicInfoTag();
  const bool loaded = tag && tag->Loaded();
  // An embedded cue can resolve several FILE entries to this same recording.
  // Its file tag must not replace the individual track titles in that case.
  const bool preferFileTags = loaded && IsOneFilePerTrack() && tracks.size() == 1 &&
                              !tag->GetAlbum().empty() && !tag->GetArtist().empty() &&
                              !tag->GetTitle().empty();
  const bool indexed = ticks.size() == tracks.size() && ticks.front() >= 0 &&
                       std::ranges::adjacent_find(ticks, std::greater_equal{}) == ticks.end() &&
                       (!tag || tag->GetChapterMarks().empty());
  size_t i = 0;
  for (auto& song : tracks)
  {
    if (loaded)
    {
      if (song.strAlbum.empty() && !tag->GetAlbum().empty())
        song.strAlbum = tag->GetAlbum();
      if (song.GetAlbumArtist().empty() && !tag->GetAlbumArtist().empty())
        song.SetAlbumArtist(tag->GetAlbumArtist());
      if (song.genre.empty() && !tag->GetGenre().empty())
        song.genre = tag->GetGenre();
      // Cue sheets carry an artist description without individual artist credits.
      if (song.strArtistDesc.empty() && !tag->GetArtistString().empty())
        song.strArtistDesc = tag->GetArtistString();
      if (tag->GetDiscNumber())
        song.iTrack |= (tag->GetDiscNumber() << 16); // see CMusicInfoTag::GetDiscNumber()
      if (!tag->GetCueSheet().empty())
        song.strCueSheet = tag->GetCueSheet();

      if (tag->GetYear())
        song.strReleaseDate = tag->GetReleaseDate();
      if (song.embeddedArt.Empty() && !tag->GetCoverArtInfo().Empty())
        song.embeddedArt = tag->GetCoverArtInfo();
    }

    if (!song.iDuration && tag && tag->GetDuration() > 0)
    {
      song.iDuration = CUtil::ConvertMilliSecsToSecsIntRounded(
          CUtil::ConvertSecsToMilliSecs(tag->GetDuration()) - song.iStartOffset);
    }
    auto track = preferFileTags ? std::make_shared<CFileItem>(song, *tag)
                                : std::make_shared<CFileItem>(song);
    auto& indices = track->GetMusicInfoTag()->m_cueIndices;
    indices = {};
    if (indexed)
    {
      const KODI::UTILS::AUDIO_TIME::CueIndices cue{ticks[i],
                                                   i + 1 < ticks.size() ? ticks[i + 1] : 0};
      if (cue.Matches(song.iStartOffset, song.iEndOffset))
        indices = cue;
    }
    scannedItems.Add(track);
    ++i;
  }
  return true;
}
