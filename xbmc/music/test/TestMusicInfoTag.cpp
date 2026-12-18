/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "music/Album.h"
#include "music/Artist.h"
#include "music/tags/MusicInfoTag.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
template<typename T>
void CheckNfoVersion(T& details, const char* root)
{
  CXBMCTinyXML saved;
  ASSERT_TRUE(details.Save(&saved, root, "/music/"));
  ASSERT_NE(nullptr, saved.RootElement());
  EXPECT_STREQ(root, saved.RootElement()->Value());
  EXPECT_STREQ("0", saved.RootElement()->Attribute("version"));
  int version = -1;
  EXPECT_EQ(TIXML_SUCCESS, saved.RootElement()->QueryIntAttribute("version", &version));
  EXPECT_EQ(0, version);

  T reloaded;
  ASSERT_TRUE(reloaded.Load(saved.RootElement()));
  TiXmlElement container("musicdb");
  ASSERT_TRUE(reloaded.Save(&container, root, "/music/"));
  EXPECT_EQ(nullptr, container.Attribute("version"));
  EXPECT_TRUE(
      XMLUtils::AreNodesSerializationsEqual(saved.RootElement(), container.FirstChildElement()));

  saved.RootElement()->RemoveAttribute("version");
  T unversioned;
  ASSERT_TRUE(unversioned.Load(saved.RootElement()));
  CXBMCTinyXML unrelated;
  ASSERT_TRUE(unversioned.Save(&unrelated, "details", "/music/"));
  EXPECT_EQ(nullptr, unrelated.RootElement()->Attribute("version"));
  unrelated.RootElement()->SetValue(root);
  EXPECT_TRUE(XMLUtils::AreNodesSerializationsEqual(saved.RootElement(), unrelated.RootElement()));
}
} // namespace

TEST(TestMusicInfoTag, ArtistNfoVersionZero)
{
  CXBMCTinyXML input;
  const std::string document =
      "<artist><name>Test artist</name><biography>Test biography</biography>"
      "<album><title>Test album</title><year>2001</year></album></artist>";
  input.Parse(document);
  CArtist artist;
  ASSERT_TRUE(artist.Load(input.RootElement()));
  EXPECT_EQ("Test artist", artist.strArtist);
  EXPECT_EQ("Test biography", artist.strBiography);
  ASSERT_EQ(1u, artist.discography.size());
  EXPECT_EQ("Test album", artist.discography.front().strAlbum);
  CheckNfoVersion(artist, "artist");

  CXBMCTinyXML saved;
  ASSERT_TRUE(artist.Save(&saved, "artist", ""));
  ASSERT_NE(nullptr, saved.RootElement()->FirstChildElement("album"));
  EXPECT_EQ(nullptr, saved.RootElement()->FirstChildElement("album")->Attribute("version"));
}

TEST(TestMusicInfoTag, AlbumNfoVersionZero)
{
  CXBMCTinyXML input;
  const std::string document = "<album><title>Test album</title><review>Test review</review>"
                               "<rating>7.5</rating><votes>123</votes></album>";
  input.Parse(document);
  CAlbum album;
  ASSERT_TRUE(album.Load(input.RootElement()));
  EXPECT_EQ("Test album", album.strAlbum);
  EXPECT_EQ("Test review", album.strReview);
  EXPECT_FLOAT_EQ(7.5f, album.fRating);
  EXPECT_EQ(123, album.iVotes);
  CheckNfoVersion(album, "album");
}

namespace
{
CArtist ScrapedArtist(const std::string& mbid)
{
  CArtist artist;
  artist.strMusicBrainzArtistID = mbid;
  artist.bScrapedMBID = true;
  artist.strType = "Person";
  artist.strGender = "Male";
  artist.strDisambiguation = "Disambiguation";
  artist.genre = {"Rock"};
  artist.strBiography = "Biography";
  artist.styles = {"Style"};
  artist.moods = {"Mood"};
  artist.instruments = {"Guitar"};
  artist.strBorn = "1940";
  artist.strFormed = "1960";
  artist.strDied = "1980";
  artist.strDisbanded = "1970";
  artist.yearsActive = {"1960s"};
  return artist;
}

void ExpectSameDetails(const CArtist& expected, const CArtist& actual)
{
  EXPECT_EQ(expected.strType, actual.strType);
  EXPECT_EQ(expected.strGender, actual.strGender);
  EXPECT_EQ(expected.strDisambiguation, actual.strDisambiguation);
  EXPECT_EQ(expected.genre, actual.genre);
  EXPECT_EQ(expected.strBiography, actual.strBiography);
  EXPECT_EQ(expected.styles, actual.styles);
  EXPECT_EQ(expected.moods, actual.moods);
  EXPECT_EQ(expected.instruments, actual.instruments);
  EXPECT_EQ(expected.strBorn, actual.strBorn);
  EXPECT_EQ(expected.strFormed, actual.strFormed);
  EXPECT_EQ(expected.strDied, actual.strDied);
  EXPECT_EQ(expected.strDisbanded, actual.strDisbanded);
  EXPECT_EQ(expected.yearsActive, actual.yearsActive);
}
} // namespace

TEST(TestMusicInfoTag, MergeScrapedArtistKeepsWhatTheSameArtistsScrapeLacks)
{
  CArtist artist = ScrapedArtist("artist-mbid");
  CArtist scraped;
  scraped.strMusicBrainzArtistID = "artist-mbid";
  scraped.strBiography = "New biography";
  scraped.genre = {"Pop"};

  artist.MergeScrapedArtist(scraped);

  CArtist expected = ScrapedArtist("artist-mbid");
  expected.strBiography = "New biography";
  expected.genre = {"Pop"};
  ExpectSameDetails(expected, artist);
}

TEST(TestMusicInfoTag, MergeScrapedArtistReplacesAllWithoutTheSameMBID)
{
  for (const std::string mbid : {"other-mbid", ""})
  {
    SCOPED_TRACE(mbid);
    CArtist artist = ScrapedArtist("artist-mbid");
    CArtist scraped;
    scraped.strMusicBrainzArtistID = mbid;
    scraped.strBiography = "Other biography";

    artist.MergeScrapedArtist(scraped);

    ExpectSameDetails(scraped, artist);
  }
}

TEST(TestMusicInfoTag, MergeScrapedArtistReplacesAllWhenBothMBIDsAreMissing)
{
  CArtist artist = ScrapedArtist("");
  CArtist scraped;
  scraped.strBiography = "Other biography";

  artist.MergeScrapedArtist(scraped);

  ExpectSameDetails(scraped, artist);
}

TEST(TestMusicInfoTag, MergeScrapedArtistOverrideKeepsMissingDetails)
{
  CArtist artist = ScrapedArtist("artist-mbid");
  CArtist scraped;
  scraped.strMusicBrainzArtistID = "artist-mbid";
  scraped.strBiography = "New biography";

  artist.MergeScrapedArtist(scraped, true);

  CArtist expected = ScrapedArtist("artist-mbid");
  expected.strBiography = "New biography";

  ExpectSameDetails(expected, artist);
}

TEST(TestMusicInfoTag, TrimmingGenresTrimsTheTagsOwnCopies)
{
  MUSIC_INFO::CMusicInfoTag tag;
  tag.SetGenre(std::vector<std::string>{" Rock ", "Pop "}, true);
  EXPECT_EQ(tag.GetGenre(), (std::vector<std::string>{"Rock", "Pop"}));
}
