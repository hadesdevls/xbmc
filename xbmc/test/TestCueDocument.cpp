/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CueDocument.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/File.h"
#include "music/Song.h"
#include "music/tags/MusicInfoTag.h"
#include "test/TestUtils.h"
#include "utils/Archive.h"

#include <array>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI;

namespace
{

const std::string input =
    R"(PERFORMER "Pink Floyd"
TITLE "The Dark Side Of The Moon"
 FILE "The Dark Side Of The Moon.mp3" WAVE
   TRACK 01 AUDIO
     TITLE "Speak To Me / Breathe"
     PERFORMER "Pink Floyd"
     INDEX 00 00:00:00
     INDEX 01 00:00:32
   TRACK 02 AUDIO
     TITLE "On The Run"
     PERFORMER "Pink Floyd"
     INDEX 00 03:58:72
     INDEX 01 04:00:72
   TRACK 03 AUDIO
     TITLE "Time"
     PERFORMER "Pink Floyd"
     INDEX 00 07:31:70
     INDEX 01 07:33:70)";

}

TEST(TestCueDocument, LoadTracks)
{
  CCueDocument doc;
  doc.ParseTag(input);

  using namespace std::string_literals;

  CFileItem item("The Dark Side Of The Moon.mp3", false);
  auto& tag = *item.GetMusicInfoTag();
  tag.SetAlbum("TestAlbum"s);
  tag.SetLoaded(true);
  tag.SetAlbumArtist("TestAlbumArtist"s);
  tag.SetGenre("TestGenre"s);
  tag.SetArtist({"TestArtist1"s, "TestArtist2"s});
  tag.SetCueSheet("TestCueSheet"s);
  tag.SetYear(2005);
  tag.SetDuration(554);

  CFileItemList scannedItems;
  doc.LoadTracks(scannedItems, item);

  ASSERT_EQ(scannedItems.Size(), 3U);

  static const auto trackNames = std::array{
      "Speak To Me / Breathe"s,
      "On The Run"s,
      "Time"s,
  };
  static const auto duration = std::array{241, 213, 100};
  for (size_t i = 0; i < 3; ++i)
  {
    EXPECT_EQ(scannedItems[i]->GetPath(), "The Dark Side Of The Moon.mp3");
    ASSERT_TRUE(scannedItems[i]->GetMusicInfoTag() != nullptr);
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetArtist(), std::vector{"Pink Floyd"s});
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetAlbumArtist(), std::vector{"Pink Floyd"s});
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetCueSheet(), "TestCueSheet"s);
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetGenre(), std::vector{"TestGenre"s});
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetTitle(), trackNames[i]);
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetTrackNumber(), i + 1);
    EXPECT_EQ(scannedItems[i]->GetMusicInfoTag()->GetDuration(), duration[i]);
  }
}

namespace
{
const std::string separateFiles = R"(FILE "a.flac" WAVE
  TRACK 01 AUDIO
    TITLE "First"
    INDEX 01 00:00:00
FILE "b.flac" WAVE
  TRACK 02 AUDIO
    TITLE "Second"
    INDEX 01 00:10:00)";

void SetFileTags(CFileItem& item)
{
  auto& tag = *item.GetMusicInfoTag();
  tag.SetAlbum("Live");
  tag.SetArtist("Artist");
  tag.SetTitle("Full recording");
  tag.SetLoaded(true);
}
} // namespace

TEST(TestCueDocument, KeepTrackTitlesInAnEmbeddedCue)
{
  CFileItem item("album.flac", false);
  SetFileTags(item);
  item.GetMusicInfoTag()->SetCueSheet(separateFiles);
  item.LoadEmbeddedCue();

  CFileItemList tracks;
  ASSERT_TRUE(item.LoadTracksFromCueDocument(tracks));
  ASSERT_EQ(tracks.Size(), 2U);
  EXPECT_EQ(tracks[0]->GetMusicInfoTag()->GetTitle(), "First");
  EXPECT_EQ(tracks[1]->GetMusicInfoTag()->GetTitle(), "Second");
  EXPECT_EQ(tracks[0]->GetPath(), item.GetPath());
  EXPECT_EQ(tracks[1]->GetPath(), item.GetPath());
  EXPECT_EQ(tracks[1]->GetStartOffset(), 10000);
  EXPECT_EQ(tracks[1]->GetMusicInfoTag()->GetAlbum(), "Live");
  EXPECT_EQ(CCueDocument::GetTrackIndices(*tracks[0]).start, -1);
  EXPECT_EQ(CCueDocument::GetTrackIndices(*tracks[1]).start, -1);
}

TEST(TestCueDocument, PreferFileTagsForASeparateTrack)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag(separateFiles));
  CFileItemList tracks;
  CFileItem other("other.flac", false);
  SetFileTags(other);
  EXPECT_FALSE(doc.LoadTracks(tracks, other));
  EXPECT_EQ(tracks.Size(), 0U);

  CFileItem item("a.flac", false);
  SetFileTags(item);
  ASSERT_TRUE(doc.LoadTracks(tracks, item));
  ASSERT_EQ(tracks.Size(), 1U);
  EXPECT_EQ(tracks[0]->GetMusicInfoTag()->GetTitle(), "Full recording");

  CFileItem second("b.flac", false);
  ASSERT_TRUE(doc.LoadTracks(tracks, second));
  ASSERT_EQ(tracks.Size(), 2U);
  EXPECT_EQ(tracks[1]->GetMusicInfoTag()->GetTitle(), "Second");
  EXPECT_EQ(tracks[1]->GetPath(), second.GetPath());
}

TEST(TestCueDocument, ForgetFileLayoutWhenReusingDocument)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag(separateFiles));
  EXPECT_TRUE(doc.IsOneFilePerTrack());
  ASSERT_TRUE(doc.ParseTag(input));
  EXPECT_FALSE(doc.IsOneFilePerTrack());
  ASSERT_TRUE(doc.ParseTag(separateFiles));
  EXPECT_FALSE(doc.ParseTag(""));
  EXPECT_FALSE(doc.IsOneFilePerTrack());
}

TEST(TestCueDocument, KeepIndexBoundariesInMilliseconds)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag("FILE \"album.flac\" WAVE\r\n"
                           "  TRACK 01 AUDIO\r\n"
                           "    INDEX 01 00:00:00\r\n"
                           "  TRACK 02 AUDIO\r\n"
                           "    INDEX 00 00:00:00\r\n"
                           "    index\t01  0:0:1\r\n"
                           "    INDEX 02 00:00:02\r\n"
                           "  TRACK 03 AUDIO\r\n"
                           "    INDEX  01\t00:59:74  \r\n"
                           "  TRACK 04 AUDIO\r\n"
                           "    INDEX 01 01:00:00\r\n"
                           "  TRACK 05 AUDIO\r\n"
                           "    INDEX 01 35791:23:48"));

  std::vector<CSong> songs;
  doc.GetSongs(songs);
  // 35791:23:48 is the last whole frame that fits in a signed 32-bit millisecond offset.
  constexpr std::array boundaries{0, 13, 59986, 60000, 2147483640, 0};
  ASSERT_EQ(songs.size(), boundaries.size() - 1);
  for (size_t i = 0; i < songs.size(); ++i)
  {
    EXPECT_EQ(songs[i].iStartOffset, boundaries[i]);
    EXPECT_EQ(songs[i].iEndOffset, boundaries[i + 1]);
  }
}

TEST(TestCueDocument, RejectInvalidIndexWithoutLeavingPartialTracks)
{
  const std::string prefix = "FILE \"album.flac\" WAVE\n"
                             "  TRACK 01 AUDIO\n"
                             "    INDEX 01 00:00:00\n"
                             "  TRACK 02 AUDIO\n"
                             "    INDEX 01";
  CCueDocument doc;
  for (const auto* suffix : {"", "0 00:01:00", " 01:00", " :01:00", " 01::00", " 01:00:",
                             " -1:00:00", " 00:-1:00", " 00:00:-1", " 1x:00:00", " 00:1x:00",
                             " 00:00:1x", " 00:00:01x note", " 35791:23:49",
                             " 4294967296:00:00", " 00:4294967296:00", " 00:00:4294967296"})
  {
    SCOPED_TRACE(suffix);
    EXPECT_FALSE(doc.ParseTag(prefix + suffix));
    EXPECT_FALSE(doc.IsLoaded());
  }

  ASSERT_TRUE(doc.ParseTag(prefix + " 00:00:02"));
  std::vector<CSong> songs;
  doc.GetSongs(songs);
  ASSERT_EQ(songs.size(), 2U);
  EXPECT_EQ(songs[0].iEndOffset, 26);
  EXPECT_EQ(songs[1].iStartOffset, 26);
}

TEST(TestCueDocument, CarrySecondsAndFramesOutOfRange)
{
  // Programs that round a position up write these. The album must still be split.
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag("FILE \"album.flac\" WAVE\n"
                           "  TRACK 01 AUDIO\n"
                           "    INDEX 01 00:00:75\n"
                           "  TRACK 02 AUDIO\n"
                           "    INDEX 01 00:60:00\n"
                           "  TRACK 03 AUDIO\n"
                           "    INDEX 01 01:59:76 ; moved\n"
                           "  TRACK 04 AUDIO\n"
                           "    INDEX 01 02:75:80\t// moved"));

  std::vector<CSong> songs;
  doc.GetSongs(songs);
  constexpr std::array boundaries{1000, 60000, 120013, 196066};
  ASSERT_EQ(songs.size(), boundaries.size());
  for (size_t i = 0; i < songs.size(); ++i)
    EXPECT_EQ(songs[i].iStartOffset, boundaries[i]);
}

TEST(TestCueDocument, DoNotCloseATrackWithAnIndexFromAnotherFile)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag(R"(FILE "a.flac" WAVE
  TRACK 01 AUDIO
    INDEX 01 00:01:00
FILE "b.flac" WAVE
  TRACK 02 AUDIO
    INDEX 00 00:00:00
    INDEX 01 00:00:01
FILE "c.flac" WAVE
  TRACK 03 AUDIO)"));

  std::vector<CSong> songs;
  doc.GetSongs(songs);
  ASSERT_EQ(songs.size(), 3U);
  EXPECT_EQ(songs[0].iStartOffset, 1000);
  EXPECT_EQ(songs[1].iStartOffset, 13);
  EXPECT_EQ(songs[2].iStartOffset, 0);
  for (const auto& song : songs)
    EXPECT_EQ(song.iEndOffset, 0);
}

TEST(TestCueDocument, ExpandAPendingCueOnceInEachCopy)
{
  auto source = std::make_shared<CFileItem>("album.flac", false);
  SetFileTags(*source);
  source->GetMusicInfoTag()->SetCueSheet(separateFiles);
  source->LoadEmbeddedCue();
  ASSERT_TRUE(source->HasCueDocument());

  CFileItemList original;
  original.Add(source);
  CFileItemList copied;
  ASSERT_TRUE(copied.Copy(original));
  ASSERT_EQ(copied.Size(), 1);
  ASSERT_NE(copied[0], source);

  CFileItemList tracks;
  ASSERT_TRUE(copied[0]->LoadTracksFromCueDocument(tracks));
  EXPECT_FALSE(copied[0]->HasCueDocument());
  EXPECT_FALSE(copied[0]->LoadTracksFromCueDocument(tracks));
  ASSERT_TRUE(source->HasCueDocument());
  ASSERT_TRUE(source->LoadTracksFromCueDocument(tracks));
  ASSERT_EQ(tracks.Size(), 4);
  EXPECT_EQ(tracks[0]->GetMusicInfoTag()->GetTitle(), "First");
  EXPECT_EQ(tracks[1]->GetStartOffset(), 10000);
  EXPECT_EQ(tracks[2]->GetMusicInfoTag()->GetTitle(), "First");
  EXPECT_EQ(tracks[3]->GetStartOffset(), 10000);
}

TEST(TestCueDocument, ReplaceAPendingCueAlongWithTheItem)
{
  CFileItem item("album.flac", false);
  SetFileTags(item);
  item.GetMusicInfoTag()->SetCueSheet(separateFiles);
  item.LoadEmbeddedCue();
  ASSERT_TRUE(item.HasCueDocument());

  CFileItem replacement("album.flac", false);
  SetFileTags(replacement);
  item = replacement;
  EXPECT_FALSE(item.HasCueDocument());
  CFileItemList tracks;
  EXPECT_FALSE(item.LoadTracksFromCueDocument(tracks));
  EXPECT_TRUE(tracks.IsEmpty());
}

TEST(TestCueDocument, ReplacingAnItemWithASongClearsItsPendingCue)
{
  CFileItem item("album.flac", false);
  SetFileTags(item);
  item.GetMusicInfoTag()->SetCueSheet(separateFiles);
  item.LoadEmbeddedCue();
  ASSERT_TRUE(item.HasCueDocument());

  CSong replacement;
  replacement.strFileName = item.GetPath();
  replacement.iStartOffset = 13;
  item.SetFromSong(replacement);
  EXPECT_EQ(item.GetStartOffset(), 13);
  EXPECT_FALSE(item.HasCueDocument());
}

TEST(TestCueDocument, LoadingACachedItemClearsItsPendingCue)
{
  CFileItem item("album.flac", false);
  SetFileTags(item);
  item.GetMusicInfoTag()->SetCueSheet(separateFiles);
  item.LoadEmbeddedCue();
  ASSERT_TRUE(item.HasCueDocument());

  CFileItem replacement("album.flac", false);
  replacement.SetStartOffset(26);
  SetFileTags(replacement);
  auto* file = XBMC_CREATETEMPFILE(".ar");
  ASSERT_NE(file, nullptr);
  {
    CArchive output(file, CArchive::store);
    output << replacement;
    output.Close();
  }
  const auto pos = file->Seek(0, SEEK_SET);
  if (pos == 0)
  {
    CArchive input(file, CArchive::load);
    input >> item;
    input.Close();
  }
  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
  ASSERT_EQ(pos, 0);
  EXPECT_EQ(item.GetStartOffset(), 26);
  EXPECT_FALSE(item.HasCueDocument());
}

TEST(TestCueDocument, KeepNativeIndicesOnDirectTracksOnly)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag(R"(FILE "disc.flac" WAVE
  TRACK 01 AUDIO
    INDEX 01 00:00:01
  TRACK 02 AUDIO
    INDEX 00 00:00:01
    INDEX 01 00:00:02
  TRACK 03 AUDIO
    INDEX 01 00:00:04)"));

  CFileItemList tracks;
  ASSERT_TRUE(doc.LoadTracks(tracks, CFileItem("disc.flac", false)));
  ASSERT_EQ(tracks.Size(), 3U);
  using Cue = CCueDocument;
  CFileItem copy(*tracks[1]);
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, 2);
  EXPECT_EQ(Cue::GetTrackIndices(copy).end, 4);
  EXPECT_EQ(Cue::GetTrackIndices(*tracks[2]).end, 0);
  copy = *tracks[0];
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, 1);
  EXPECT_EQ(Cue::GetTrackIndices(copy).end, 2);
  EXPECT_EQ(copy.GetStartOffset(), 13);
  EXPECT_EQ(copy.GetEndOffset(), 26);

  copy.SetDynPath("other.flac");
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, -1);
  copy = *tracks[0];
  copy.SetEndOffset(27);
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, -1);
  copy = *tracks[0];
  copy.GetMusicInfoTag()->SetChapterMarks({ChapterDetails{}});
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, -1);
  copy = *tracks[0];
  copy.GetMusicInfoTag()->SetURL("other.flac");
  copy.GetMusicInfoTag()->SetURL("disc.flac");
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, -1);

  CSong chapter;
  chapter.strFileName = "disc.flac";
  chapter.iStartOffset = 13;
  chapter.iEndOffset = 26;
  copy = *tracks[0];
  copy.SetFromSong(chapter);
  EXPECT_EQ(Cue::GetTrackIndices(copy).start, -1);
  chapter.idSong = 17;
  CFileItem library(chapter);
  library.SetDynPath("disc.flac");
  EXPECT_EQ(Cue::GetTrackIndices(library).start, -1);
  EXPECT_EQ(Cue::GetTrackIndices(*tracks[0]).start, 1);
}

TEST(TestCueDocument, RejectAmbiguousClocksWithoutDroppingTracks)
{
  const std::string first = "FILE \"a.flac\" WAVE\n TRACK 01 AUDIO\n INDEX 01 00:00:02\n";
  for (const auto* extra : {" INDEX 01 00:00:03\n TRACK 02 AUDIO\n INDEX 01 00:00:05",
                            " TRACK 02 AUDIO\n INDEX 01 00:00:02",
                            " TRACK 02 AUDIO\n INDEX 01 00:00:01",
                            " TRACK 02 AUDIO",
                            " FILE \"a.flac\" WAVE\n TRACK 02 AUDIO\n INDEX 01 00:00:05"})
  {
    CCueDocument doc;
    ASSERT_TRUE(doc.ParseTag(first + extra));
    CFileItemList tracks;
    ASSERT_TRUE(doc.LoadTracks(tracks, CFileItem("a.flac", false)));
    ASSERT_EQ(tracks.Size(), 2U);
    EXPECT_EQ(CCueDocument::GetTrackIndices(*tracks[0]).start, -1);
    EXPECT_EQ(CCueDocument::GetTrackIndices(*tracks[1]).start, -1);
  }
}

TEST(TestCueDocument, KeepTheGainOfEachTrack)
{
  CCueDocument doc;
  ASSERT_TRUE(doc.ParseTag(R"(REM REPLAYGAIN_ALBUM_GAIN -6.00 dB
REM REPLAYGAIN_ALBUM_PEAK 0.950000
FILE "disc.flac" WAVE
  TRACK 01 AUDIO
    REM REPLAYGAIN_TRACK_GAIN -3.50 dB
    REM REPLAYGAIN_TRACK_PEAK 0.750000
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    REM REPLAYGAIN_TRACK_GAIN -8.25 dB
    REM REPLAYGAIN_TRACK_PEAK 0.950000
    INDEX 01 01:00:00
  TRACK 03 AUDIO
    INDEX 01 02:00:00)"));
  CFileItemList tracks;
  ASSERT_TRUE(doc.LoadTracks(tracks, CFileItem("disc.flac", false)));
  ASSERT_EQ(tracks.Size(), 3U);

  // The file has a gain of its own, as a single track an hour long.
  ReplayGain file;
  file.SetGain(ReplayGain::TRACK, -9.0f);
  file.SetPeak(ReplayGain::TRACK, 1.0f);
  const auto gain = [&](int track, bool part = true)
  {
    const auto& song = tracks[track]->GetMusicInfoTag()->GetReplayGain();
    return ReplayGain::OfSong(file, song, part);
  };
  EXPECT_FLOAT_EQ(gain(0).Get(ReplayGain::TRACK).Gain(), -3.5f);
  EXPECT_FLOAT_EQ(gain(0).Get(ReplayGain::TRACK).Peak(), 0.75f);
  EXPECT_FLOAT_EQ(gain(1).Get(ReplayGain::TRACK).Gain(), -8.25f);
  EXPECT_FLOAT_EQ(gain(2).Get(ReplayGain::TRACK).Gain(), -9.0f);
  EXPECT_FLOAT_EQ(gain(0, false).Get(ReplayGain::TRACK).Gain(), -9.0f);
  for (const int track : {0, 1, 2})
    EXPECT_FLOAT_EQ(gain(track).Get(ReplayGain::ALBUM).Gain(), -6.0f);
  EXPECT_FLOAT_EQ(gain(0).GetOrOther(ReplayGain::TRACK).Gain(), -3.5f);
  EXPECT_FLOAT_EQ(gain(0).GetOrOther(ReplayGain::ALBUM).Gain(), -6.0f);
  EXPECT_FLOAT_EQ(file.GetOrOther(ReplayGain::ALBUM).Gain(), -9.0f);

  // A sheet without the gain of the album: that of the file, not one of each song.
  ReplayGain song;
  song.SetGain(ReplayGain::TRACK, -3.5f);
  song.SetPeak(ReplayGain::TRACK, 0.75f);
  EXPECT_FLOAT_EQ(ReplayGain::OfSong(file, song, true).GetOrOther(ReplayGain::ALBUM).Gain(), -9.0f);

  file.SetGain(ReplayGain::ALBUM, -7.0f);
  file.SetPeak(ReplayGain::ALBUM, 1.0f);
  EXPECT_FLOAT_EQ(gain(0).Get(ReplayGain::ALBUM).Gain(), -7.0f);
}
