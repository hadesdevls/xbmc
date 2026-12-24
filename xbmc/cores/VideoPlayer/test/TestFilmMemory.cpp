/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/FilmMemory.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"

#include <gtest/gtest.h>

using namespace KODI::FILMMEMORY;

namespace
{
// (as KODI::UTILS::LanguageVariety numbers them)
constexpr int SPAIN = 1;
constexpr int LATIN_AMERICA = 2;

Track T(std::string language, std::string name, std::string codec, int channels, int flags = 0)
{
  Track t;
  t.language = std::move(language);
  t.name = std::move(name);
  t.codec = std::move(codec);
  t.channels = channels;
  t.flags = flags;
  return t;
}

std::vector<Track> Placed(std::vector<Track> tracks)
{
  AssignPlaces(tracks);
  return tracks;
}

Release R(int64_t ms, int w = 3840, int h = 1600, float aspect = 2.4f, int hdr = 1)
{
  Release r;
  r.durationMs = ms;
  r.picture.width = w;
  r.picture.height = h;
  r.picture.aspect = aspect;
  r.picture.hdr = hdr;
  r.videoStreams = 1;
  return r;
}

constexpr int64_t FILM = 2 * 3600 * 1000 + 13 * 60 * 1000; // 2:13:00
} // namespace

// ---- what a video is

TEST(TestFilmMemory, IdentityOfAFilm)
{
  const auto id = IdentityOf("movie", "tt0111161", "278", "", -1, -1);
  ASSERT_TRUE(id.has_value());
  EXPECT_EQ(Kind::MOVIE, id->kind);
  EXPECT_EQ("tt0111161", id->imdb);
  EXPECT_EQ("278", id->tmdb);
  EXPECT_TRUE(id->tvdb.empty());
  // (as an add-on writes ids it does not have: Python's str(None), a 0)
  const auto partial = IdentityOf("Movie", " TT0111161 ", "None", "0", -1, -1);
  ASSERT_TRUE(partial.has_value());
  EXPECT_EQ("tt0111161", partial->imdb);
  EXPECT_TRUE(partial->tmdb.empty());
  EXPECT_TRUE(partial->tvdb.empty());
}

TEST(TestFilmMemory, NoIdentityWithoutIdsOrOfOtherVideos)
{
  EXPECT_FALSE(IdentityOf("movie", "", "None", "0", -1, -1).has_value());
  EXPECT_FALSE(IdentityOf("movie", "tt12", "abc", "", -1, -1).has_value());
  // (a generic video, a show, a music video: no film nor episode is named)
  EXPECT_FALSE(IdentityOf("video", "tt0111161", "278", "", -1, -1).has_value());
  EXPECT_FALSE(IdentityOf("tvshow", "tt0944947", "1399", "121361", -1, -1).has_value());
  EXPECT_FALSE(IdentityOf("", "tt0111161", "", "", -1, -1).has_value());
  // an episode needs its season and its number
  EXPECT_FALSE(IdentityOf("episode", "tt0944947", "1399", "121361", -1, 3).has_value());
  EXPECT_FALSE(IdentityOf("episode", "tt0944947", "1399", "121361", 1, -1).has_value());
}

TEST(TestFilmMemory, AnEpisodeIsNamedByItsShowSeasonAndNumber)
{
  // (add-ons give the ids of the show with the season and the number of the episode)
  const auto e = IdentityOf("episode", "tt0944947", "1399", "121361", 1, 2);
  ASSERT_TRUE(e.has_value());
  EXPECT_EQ(Kind::EPISODE, e->kind);
  const auto same = IdentityOf("episode", "tt0944947", "", "", 1, 2);
  const auto next = IdentityOf("episode", "tt0944947", "1399", "121361", 1, 3);
  const auto otherSeason = IdentityOf("episode", "tt0944947", "1399", "121361", 2, 2);
  ASSERT_TRUE(same && next && otherSeason);
  EXPECT_TRUE(SameVideo(*e, *same));
  EXPECT_FALSE(SameVideo(*e, *next));
  EXPECT_FALSE(SameVideo(*e, *otherSeason));
}

TEST(TestFilmMemory, TwoFilmsAreNeverMixed)
{
  const auto a = IdentityOf("movie", "tt0111161", "278", "", -1, -1);
  const auto byTmdb = IdentityOf("movie", "", "278", "", -1, -1);
  const auto other = IdentityOf("movie", "tt0068646", "238", "", -1, -1);
  // the same TMDb id with another IMDb id: one of the two is wrong, neither is trusted
  const auto conflict = IdentityOf("movie", "tt0068646", "278", "", -1, -1);
  // no id of the same type in common
  const auto unrelated = IdentityOf("movie", "", "", "81189", -1, -1);
  // an episode with the ids of a film
  const auto episode = IdentityOf("episode", "tt0111161", "278", "", 1, 1);
  ASSERT_TRUE(a && byTmdb && other && conflict && unrelated && episode);
  EXPECT_TRUE(SameVideo(*a, *byTmdb));
  EXPECT_FALSE(SameVideo(*a, *other));
  EXPECT_FALSE(SameVideo(*a, *conflict));
  EXPECT_FALSE(SameVideo(*a, *unrelated));
  EXPECT_FALSE(SameVideo(*a, *episode));
}

// ---- the text of a record

TEST(TestFilmMemory, ARecordReadsAsItWasWritten)
{
  Record r;
  r.release = R(FILM);
  r.release.picture.stereo = "left_right";
  r.release.videoStreams = 2;
  r.settings.m_InterlaceMethod = VS_INTERLACEMETHOD_RENDER_BOB;
  r.settings.m_ScalingMethod = VS_SCALINGMETHOD_LANCZOS3;
  r.settings.m_ViewMode = ViewModeCustom;
  r.settings.m_CustomZoomAmount = 1.3333334f;
  r.settings.m_CustomPixelRatio = 0.97f;
  r.settings.m_CustomVerticalShift = -0.125f;
  r.settings.m_CustomNonLinStretch = true;
  r.settings.m_VolumeAmplification = 6.5f;
  r.settings.m_SubtitleDelay = -1.25f;
  r.settings.m_SubtitleOn = false;
  r.settings.m_Brightness = 52.0f;
  r.settings.m_Contrast = 48.5f;
  r.settings.m_Gamma = 21.0f;
  r.settings.m_NoiseReduction = 0.1f;
  r.settings.m_PostProcess = true;
  r.settings.m_Sharpness = 0.25f;
  r.settings.m_AudioDelay = 0.075f;
  r.settings.m_StereoMode = 3;
  r.settings.m_StereoInvert = true;
  r.settings.m_VideoStream = 1;
  r.settings.m_ToneMapMethod = VS_TONEMAPMETHOD_BT2390;
  r.settings.m_ToneMapParam = 1.5f;
  r.settings.m_Orientation = 180;
  r.settings.m_CenterMixLevel = 3;
  r.audio = T("spa", "Castellano \\ \"DTS-HD\"\nline", "truehd", 8, FLAG_DEFAULT);
  r.audio->variety = SPAIN;
  r.audio->index = 3;
  r.audio->ordinal = 1;
  r.subtitle = T("eng", "Forced", "subrip", 0, FLAG_FORCED);
  r.subtitle->external = true;
  r.subtitleChosen = true;

  Record back;
  ASSERT_TRUE(Parse(Serialize(r), CVideoSettings(), back));
  EXPECT_FALSE(back.settings != r.settings) << Serialize(back);
  EXPECT_EQ(r.release.durationMs, back.release.durationMs);
  EXPECT_EQ(3840, back.release.picture.width);
  EXPECT_EQ(1600, back.release.picture.height);
  EXPECT_FLOAT_EQ(2.4f, back.release.picture.aspect);
  EXPECT_EQ(1, back.release.picture.hdr);
  EXPECT_EQ("left_right", back.release.picture.stereo);
  EXPECT_EQ(2, back.release.videoStreams);
  ASSERT_TRUE(back.audio.has_value());
  EXPECT_EQ(r.audio->name, back.audio->name);
  EXPECT_EQ("spa", back.audio->language);
  EXPECT_EQ(SPAIN, back.audio->variety);
  EXPECT_EQ("truehd", back.audio->codec);
  EXPECT_EQ(8, back.audio->channels);
  EXPECT_EQ(FLAG_DEFAULT, back.audio->flags);
  EXPECT_EQ(3, back.audio->index);
  EXPECT_EQ(1, back.audio->ordinal);
  ASSERT_TRUE(back.subtitle.has_value());
  EXPECT_TRUE(back.subtitle->external);
  EXPECT_EQ(FLAG_FORCED, back.subtitle->flags);
  EXPECT_TRUE(back.subtitleChosen);
}

TEST(TestFilmMemory, ATextOfAnotherVersionKeepsWhatIsValidHere)
{
  CVideoSettings defaults;
  defaults.m_ViewMode = ViewModeZoom;
  Record r;
  // (no "v": not a record)
  EXPECT_FALSE(Parse("duration=5\n", defaults, r));
  EXPECT_FALSE(Parse("", defaults, r));
  // a later version: its new keys and values not valid here are left out
  ASSERT_TRUE(Parse("v=7\nduration=7980000\nviewmode=99\nzoom=nan\nscaling=1000\n"
                    "tonemapmethod=-1\norientation=45\nnewsetting=3\nbrightness=55\n"
                    "audiodelay=0.5x\nsubtitledelay=-0.25\n",
                    defaults, r));
  EXPECT_EQ(7980000, r.release.durationMs);
  EXPECT_EQ(ViewModeZoom, r.settings.m_ViewMode);
  EXPECT_EQ(1.0f, r.settings.m_CustomZoomAmount);
  EXPECT_EQ(defaults.m_ScalingMethod, r.settings.m_ScalingMethod);
  EXPECT_EQ(defaults.m_ToneMapMethod, r.settings.m_ToneMapMethod);
  EXPECT_EQ(0, r.settings.m_Orientation);
  EXPECT_EQ(55.0f, r.settings.m_Brightness);
  EXPECT_EQ(0.0f, r.settings.m_AudioDelay);
  EXPECT_EQ(-0.25f, r.settings.m_SubtitleDelay);
  EXPECT_FALSE(r.audio.has_value());
  EXPECT_FALSE(r.subtitle.has_value());
  // (a track number of the text is never a choice: the stream numbers are not taken from it)
  EXPECT_EQ(-1, r.settings.m_AudioStream);
  EXPECT_EQ(-1, r.settings.m_SubtitleStream);
}

// ---- tracks by what they are

TEST(TestFilmMemory, AnAudioTrackIsFoundByWhatItIsNotByItsNumber)
{
  Track kept = T("spa", "Castellano", "truehd", 8);
  kept.index = 3;
  kept.ordinal = 1;
  // another release: other order, the Spanish of Spain in another codec
  const auto streams = Placed({T("spa", "Latino", "ac3", 6), T("spa", "Castellano", "ac3", 6),
                               T("eng", "", "truehd", 8)});
  const TrackMatch m = FindTrack(kept, streams, false);
  EXPECT_EQ(1, m.index) << m.why;
  EXPECT_EQ(1, m.position);
}

TEST(TestFilmMemory, TheNumberOfATrackInAnotherReleaseIsNotTaken)
{
  // the Spanish track was the first of the release kept; this one has the English one first
  Track kept = T("spa", "Castellano", "ac3", 6);
  kept.index = 0;
  kept.ordinal = 0;
  const auto streams = Placed({T("eng", "", "ac3", 6), T("spa", "Castellano", "ac3", 6)});
  EXPECT_EQ(1, FindTrack(kept, streams, false).index);
  // the forced subtitles were the second track; here the second is the full one
  Track forced = T("eng", "", "subrip", 0, FLAG_FORCED);
  forced.index = 1;
  const auto subtitles = Placed({T("eng", "", "subrip", 0, FLAG_FORCED), T("eng", "", "subrip", 0)});
  EXPECT_EQ(0, FindTrack(forced, subtitles, true).index);
  // and where the language is not there at all, no other track is taken by its number
  EXPECT_EQ(-1, FindTrack(kept, Placed({T("eng", "", "ac3", 6), T("fre", "", "ac3", 6)}), false).index);
}

TEST(TestFilmMemory, AnotherVarietyIsNotTheTrackKept)
{
  Track kept = T("spa", "", "eac3", 6);
  kept.variety = SPAIN;
  auto latino = T("spa", "", "eac3", 6);
  latino.variety = LATIN_AMERICA;
  EXPECT_EQ(-1, FindTrack(kept, Placed({latino}), false).index);
  // where the variety of one of them is not known, the language decides
  EXPECT_EQ(0, FindTrack(kept, Placed({T("spa", "", "ac3", 2)}), false).index);
}

TEST(TestFilmMemory, ACommentaryIsNeverTakenForTheFilm)
{
  const Track kept = T("eng", "", "truehd", 8);
  const auto streams = Placed({T("eng", "Director's commentary", "ac3", 2),
                               T("eng", "", "ac3", 2, FLAG_COMMENT)});
  const TrackMatch m = FindTrack(kept, streams, false);
  EXPECT_EQ(-1, m.index);
  EXPECT_FALSE(m.why.empty());
  // nor an audio description
  EXPECT_EQ(-1, FindTrack(kept, Placed({T("eng", "", "eac3", 6, FLAG_VISUAL_IMPAIRED)}), false).index);
  // and the other way round
  EXPECT_EQ(-1, FindTrack(T("eng", "Commentary", "ac3", 2), Placed({kept}), false).index);
}

TEST(TestFilmMemory, AForcedSubtitleIsNotTheFullOne)
{
  const Track forced = T("eng", "", "hdmv_pgs_subtitle", 0, FLAG_FORCED);
  // (one release flags it, another only names it)
  const auto streams = Placed({T("eng", "English", "subrip", 0), T("eng", "English Forced", "subrip", 0),
                               T("eng", "SDH", "subrip", 0, FLAG_HEARING_IMPAIRED)});
  EXPECT_EQ(1, FindTrack(forced, streams, true).index);
  // the full ones: the one for the hearing impaired where that was kept
  EXPECT_EQ(2, FindTrack(T("eng", "", "subrip", 0, FLAG_HEARING_IMPAIRED), streams, true).index);
  EXPECT_EQ(0, FindTrack(T("eng", "", "subrip", 0), streams, true).index);
  // a release with only the full ones has no forced subtitles
  EXPECT_EQ(-1, FindTrack(forced, Placed({T("eng", "", "subrip", 0)}), true).index);
}

TEST(TestFilmMemory, NoTrackOfAnotherLanguageOrBesideTheVideo)
{
  const TrackMatch m = FindTrack(T("fre", "", "ac3", 6), Placed({T("eng", "", "ac3", 6)}), false);
  EXPECT_EQ(-1, m.index);
  EXPECT_NE(std::string::npos, m.why.find("no track in that language"));
  Track external = T("spa", "", "subrip", 0);
  external.external = true;
  EXPECT_EQ(-1, FindTrack(external, Placed({T("spa", "", "subrip", 0)}), true).index);
  EXPECT_EQ(-1, FindTrack(T("eng", "", "ac3", 6), {}, false).index);
}

TEST(TestFilmMemory, TheSamePlaceAmongTheTracksOfItsLanguage)
{
  // two English tracks that tell nothing apart: the second one kept is the second one
  Track kept = T("eng", "", "ac3", 6);
  kept.ordinal = 1;
  const auto streams = Placed({T("ger", "", "ac3", 6), T("eng", "", "ac3", 6), T("eng", "", "ac3", 6)});
  EXPECT_EQ(2, FindTrack(kept, streams, false).index);
}

// ---- what a release takes from the records of its film

namespace
{
Record Kept(Release release)
{
  Record r;
  r.release = release;
  r.settings.m_AudioDelay = 0.2f;
  r.settings.m_SubtitleDelay = -1.5f;
  r.settings.m_ViewMode = ViewModeCustom;
  r.settings.m_CustomZoomAmount = 1.33f;
  r.settings.m_ScalingMethod = VS_SCALINGMETHOD_SPLINE36;
  r.settings.m_Sharpness = 0.3f;
  r.settings.m_VolumeAmplification = 4.0f;
  r.audio = T("spa", "Castellano", "truehd", 8);
  r.subtitle = T("spa", "Forzados", "hdmv_pgs_subtitle", 0, FLAG_FORCED);
  r.subtitleChosen = true;
  return r;
}

const std::vector<Track> AUDIO = Placed({T("eng", "", "eac3", 6), T("spa", "Castellano", "eac3", 6)});
const std::vector<Track> SUBTITLES =
    Placed({T("eng", "", "subrip", 0), T("spa", "", "subrip", 0), T("spa", "Forced", "subrip", 0)});
} // namespace

TEST(TestFilmMemory, TheSameReleaseTakesEverything)
{
  const auto r = Restore({Kept(R(FILM))}, R(FILM + 400), CVideoSettings(), AUDIO, SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(0.2f, r->settings.m_AudioDelay);
  EXPECT_EQ(-1.5f, r->settings.m_SubtitleDelay);
  EXPECT_EQ(1, r->settings.m_AudioStream);
  EXPECT_EQ(2, r->settings.m_SubtitleStream);
  EXPECT_TRUE(r->settings.m_SubtitleOn);
  EXPECT_EQ(std::optional<bool>(false), r->settings.m_isDefaultVideoSettings);
  EXPECT_EQ(ViewModeCustom, r->settings.m_ViewMode);
  EXPECT_EQ(VS_SCALINGMETHOD_SPLINE36, r->settings.m_ScalingMethod);
  EXPECT_EQ(4.0f, r->settings.m_VolumeAmplification);
  EXPECT_EQ(GROUP_AUDIO | GROUP_SUBTITLES | GROUP_VIEW | GROUP_PICTURE | GROUP_AUDIO_LEVEL |
                GROUP_DELAYS,
            r->groups);
}

TEST(TestFilmMemory, AnotherReleaseOfTheSameCutIsTimedOtherwise)
{
  // 12 s longer (another distributor's logos): not its delays
  const auto r = Restore({Kept(R(FILM))}, R(FILM + 12000), CVideoSettings(), AUDIO, SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(0.0f, r->settings.m_AudioDelay);
  EXPECT_EQ(0.0f, r->settings.m_SubtitleDelay);
  EXPECT_EQ(0u, r->groups & GROUP_DELAYS);
  EXPECT_EQ(4.0f, r->settings.m_VolumeAmplification);
  EXPECT_EQ(1, r->settings.m_AudioStream);
  EXPECT_EQ(2, r->settings.m_SubtitleStream);
}

TEST(TestFilmMemory, AnotherCutTakesTheTracksButNotItsTiming)
{
  // the extended cut, 20 minutes longer, in the same format
  const auto r =
      Restore({Kept(R(FILM))}, R(FILM + 20 * 60 * 1000), CVideoSettings(), AUDIO, SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(0.0f, r->settings.m_AudioDelay);
  EXPECT_EQ(0.0f, r->settings.m_SubtitleDelay);
  EXPECT_EQ(0.0f, r->settings.m_VolumeAmplification);
  EXPECT_EQ(1, r->settings.m_AudioStream);
  EXPECT_EQ(2, r->settings.m_SubtitleStream);
  // the zoom is of the shape of the picture, the picture settings of its format
  EXPECT_EQ(ViewModeCustom, r->settings.m_ViewMode);
  EXPECT_EQ(VS_SCALINGMETHOD_SPLINE36, r->settings.m_ScalingMethod);
  // a cut within 30 s is the same cut; 44 s apart (the final cut of Blade Runner) is not
  EXPECT_TRUE(SameCut(R(FILM), R(FILM + 30000)));
  EXPECT_FALSE(SameCut(R(FILM), R(FILM + 44000)));
  // (an episode of 22 minutes: 6.6 s)
  EXPECT_TRUE(SameCut(R(22 * 60 * 1000), R(22 * 60 * 1000 + 6000)));
  EXPECT_FALSE(SameCut(R(22 * 60 * 1000), R(22 * 60 * 1000 + 8000)));
  // a length not known is no release and no cut
  EXPECT_FALSE(SameCut(R(0), R(0)));
  EXPECT_FALSE(SameRelease(R(0), R(0)));
}

TEST(TestFilmMemory, TheZoomOnlyForAPictureOfTheSameShape)
{
  // the IMAX release, 1.90:1, of the same length
  const auto r = Restore({Kept(R(FILM))}, R(FILM, 3840, 2020, 1.9f), CVideoSettings(), AUDIO,
                         SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(ViewModeNormal, r->settings.m_ViewMode);
  EXPECT_EQ(1.0f, r->settings.m_CustomZoomAmount);
  EXPECT_EQ(0u, r->groups & GROUP_VIEW);
  // (and its size is another format: not its picture settings, nor its delays)
  EXPECT_EQ(VS_SCALINGMETHOD_LINEAR, r->settings.m_ScalingMethod);
  EXPECT_EQ(0.0f, r->settings.m_AudioDelay);
}

TEST(TestFilmMemory, ThePictureSettingsOnlyForAVideoOfTheSameFormat)
{
  // a 1080p SDR release of the same shape and length
  const auto r = Restore({Kept(R(FILM))}, R(FILM, 1920, 800, 2.4f, 0), CVideoSettings(), AUDIO,
                         SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(VS_SCALINGMETHOD_LINEAR, r->settings.m_ScalingMethod);
  EXPECT_EQ(0.0f, r->settings.m_Sharpness);
  EXPECT_EQ(0u, r->groups & GROUP_PICTURE);
  EXPECT_EQ(ViewModeCustom, r->settings.m_ViewMode);
  EXPECT_EQ(0.0f, r->settings.m_SubtitleDelay);
}

TEST(TestFilmMemory, SubtitlesNotInThisSourceAreLeftToTheSettings)
{
  CVideoSettings current;
  current.m_isDefaultVideoSettings = true;
  const auto noSpanish = Placed({T("eng", "", "subrip", 0), T("fre", "", "subrip", 0)});
  const auto r = Restore({Kept(R(FILM))}, R(FILM), current, AUDIO, noSpanish);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(-1, r->settings.m_SubtitleStream);
  EXPECT_TRUE(r->settings.m_SubtitleOn);
  EXPECT_EQ(std::optional<bool>(true), r->settings.m_isDefaultVideoSettings);
  EXPECT_FALSE(r->subtitleChosen);
  EXPECT_EQ(0u, r->groups & GROUP_SUBTITLES);
  // but subtitles turned off stay off, in any source
  Record off = Kept(R(FILM));
  off.settings.m_SubtitleOn = false;
  const auto o = Restore({off}, R(FILM), current, AUDIO, noSpanish);
  ASSERT_TRUE(o.has_value());
  EXPECT_FALSE(o->settings.m_SubtitleOn);
  EXPECT_EQ(-1, o->settings.m_SubtitleStream);
  EXPECT_EQ(std::optional<bool>(false), o->settings.m_isDefaultVideoSettings);
  EXPECT_NE(0u, o->groups & GROUP_SUBTITLES);
}

TEST(TestFilmMemory, EachSettingFromTheLastPlaybackItAppliesTo)
{
  // the last playback, of another cut in 1080p, chose English; the one before, of this release,
  // Spanish and its delays
  Record last = Kept(R(FILM + 20 * 60 * 1000, 1920, 800, 2.4f, 0));
  last.audio = T("eng", "", "ac3", 6);
  last.settings.m_AudioDelay = 0.9f;
  last.settings.m_ScalingMethod = VS_SCALINGMETHOD_LANCZOS3;
  const auto r = Restore({last, Kept(R(FILM))}, R(FILM), CVideoSettings(), AUDIO, SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(0, r->settings.m_AudioStream);
  EXPECT_EQ(0.2f, r->settings.m_AudioDelay);
  EXPECT_EQ(VS_SCALINGMETHOD_SPLINE36, r->settings.m_ScalingMethod);
  EXPECT_FALSE(r->log.empty());
}

TEST(TestFilmMemory, NothingKeptNothingRestored)
{
  EXPECT_FALSE(Restore({}, R(FILM), CVideoSettings(), AUDIO, SUBTITLES).has_value());
  // a record with Kodi's defaults and no choice changes nothing
  Record plain;
  plain.release = R(FILM);
  const auto r = Restore({plain}, R(FILM), CVideoSettings(), AUDIO, SUBTITLES);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(0u, r->groups);
  EXPECT_FALSE(r->settings != CVideoSettings());
}
