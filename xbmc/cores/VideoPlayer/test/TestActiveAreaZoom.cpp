/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: the zoom to the active area (ActiveAreaZoom.h): the area zoomed to picture by picture
// (CAreaHysteresis), the place of the whole picture (PlaceForArea()), the subtitles kept on the
// screen (KeptInViewOffset()), what the player information is told (Shown, WhyOf()) and, where the
// Dolby Vision bridge is built, its reading of the level 5 block (dvbridge_l5_area()) and the
// measurement that tells the two readings of an HD picture apart (dvbridge_l5check.h).

#include "cores/VideoPlayer/VideoRenderers/ActiveAreaZoom.h"

#if defined(HAVE_DVBRIDGE) && __has_include("dvbridge_l5area.h")
#define ACTIVEAREA_TEST_L5 1
#include "dvbridge_l5area.h"
#include "dvbridge_l5check.h"
extern "C"
{
#include <libavutil/dovi_meta.h>
}
#endif

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace ACTIVEAREA;

namespace
{
constexpr int W = 3840;
constexpr int H = 2160;
const Area WHOLE{0, 0, W, H};
const Area SCOPE{0, 276, W, 1883}; // 2.39:1 in 16:9 (L5 0/0/276/277)
const Area FLAT{0, 56, W, 2104}; // 1.90:1 IMAX in 16:9

Picture Pic(const Area* area, double t, bool cut = false, const char* noArea = nullptr)
{
  Picture p;
  p.width = W;
  p.height = H;
  if (area)
    p.area = *area;
  else
    p.noArea = noArea ? noArea : "the metadata have no level 5 block";
  p.sceneCut = cut;
  p.seconds = t;
  p.timed = true;
  return p;
}

constexpr double F = 1.0 / 24.0;
} // namespace

TEST(ActiveAreaHysteresis, FirstPictureIsTakenAtOnce)
{
  CAreaHysteresis h;
  const Decision d = h.Next(Pic(&SCOPE, 0.0));
  EXPECT_TRUE(d.Zoom());
  EXPECT_EQ(d.area, SCOPE);
  EXPECT_TRUE(d.asked);
}

TEST(ActiveAreaHysteresis, OnePictureWithMoreActiveMovesNothing)
{
  CAreaHysteresis h;
  h.Next(Pic(&SCOPE, 0.0));
  for (int i = 1; i < 30; ++i)
    h.Next(Pic(&SCOPE, i * F));
  // one picture whose level 5 says the whole picture, without a cut, then the area again
  Decision d = h.Next(Pic(&WHOLE, 30 * F));
  EXPECT_EQ(d.area, SCOPE);
  for (int i = 31; i < 40; ++i)
  {
    d = h.Next(Pic(&SCOPE, i * F));
    EXPECT_EQ(d.area, SCOPE) << i;
  }
  // ... and, later, one picture without a level 5 block
  d = h.Next(Pic(nullptr, 40 * F));
  EXPECT_EQ(d.area, SCOPE);
  d = h.Next(Pic(&SCOPE, 41 * F));
  EXPECT_EQ(d.area, SCOPE);
}

TEST(ActiveAreaHysteresis, MoreActiveForTwoPicturesIsTaken)
{
  CAreaHysteresis h;
  h.Next(Pic(&SCOPE, 0.0));
  Decision d = h.Next(Pic(&FLAT, F));
  EXPECT_EQ(d.area, SCOPE);
  d = h.Next(Pic(&FLAT, 2 * F));
  EXPECT_EQ(d.area, FLAT);
  EXPECT_STREQ(d.how, "after two pictures of four with more of the picture active");
}

TEST(ActiveAreaHysteresis, AlternatingMoreActiveIsTakenAndHolds)
{
  CAreaHysteresis h;
  h.Next(Pic(&SCOPE, 0.0));
  for (int i = 1; i < 30; ++i)
    h.Next(Pic(&SCOPE, i * F));
  // a block that alternates, picture by picture, with one that has more of the picture active:
  // taken at its second picture, and then held (no zoom that pumps)
  const Area wider{0, 200, W, 1960};
  Decision d = h.Next(Pic(&wider, 30 * F));
  EXPECT_EQ(d.area, SCOPE);
  d = h.Next(Pic(&SCOPE, 31 * F));
  EXPECT_EQ(d.area, SCOPE);
  d = h.Next(Pic(&wider, 32 * F));
  EXPECT_EQ(d.area, wider);
  for (int i = 33; i < 200; ++i)
  {
    d = h.Next(Pic(i % 2 ? &SCOPE : &wider, i * F));
    EXPECT_EQ(d.area, wider) << i;
  }
  // two pictures with more of it further apart than the window are two glitches
  CAreaHysteresis g;
  g.Next(Pic(&SCOPE, 0.0));
  g.Next(Pic(&wider, F));
  for (int i = 2; i < 5; ++i)
    g.Next(Pic(&SCOPE, i * F));
  d = g.Next(Pic(&wider, 5 * F));
  EXPECT_EQ(d.area, SCOPE);
}

TEST(ActiveAreaHysteresis, MoreActiveTakesTheUnionOfWhatCame)
{
  CAreaHysteresis h;
  h.Next(Pic(&SCOPE, 0.0));
  const Area a{0, 200, W, 1900};
  const Area b{0, 250, W, 2000};
  h.Next(Pic(&a, F));
  const Decision d = h.Next(Pic(&b, 2 * F));
  EXPECT_EQ(d.area, (Area{0, 200, W, 2000}));
}

TEST(ActiveAreaHysteresis, LessActiveIsTakenAfterASecond)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 0.0));
  Decision d;
  int i = 1;
  for (; i <= 24; ++i)
  {
    d = h.Next(Pic(&SCOPE, 10.0 + (i - 1) * F));
    if (i < 24)
    {
      EXPECT_EQ(d.area, FLAT) << i;
    }
  }
  // 24 pictures at 24 fps span 23/24 s: not yet; the 25th is a second after the first
  EXPECT_EQ(d.area, FLAT);
  d = h.Next(Pic(&SCOPE, 10.0 + 24 * F));
  EXPECT_EQ(d.area, SCOPE);
  EXPECT_STREQ(d.how, "after a second with less of the picture active");
}

TEST(ActiveAreaHysteresis, ACutMarkedByTheRpuIsTakenWithItsPicture)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 0.0));
  for (int i = 1; i < 48; ++i)
    h.Next(Pic(&FLAT, i * F));
  Decision d = h.Next(Pic(&SCOPE, 48 * F, true));
  EXPECT_EQ(d.area, SCOPE);
  EXPECT_STREQ(d.how, "at a new scene, which the RPU marks");
  for (int i = 49; i < 96; ++i)
    h.Next(Pic(&SCOPE, i * F));
  d = h.Next(Pic(&FLAT, 96 * F, true));
  EXPECT_EQ(d.area, FLAT);
}

TEST(ActiveAreaHysteresis, MarksOnEveryPictureAreNoCuts)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 0.0, true));
  // an RPU that marks every picture: alternating areas move nothing
  for (int i = 1; i < 100; ++i)
  {
    const Decision d = h.Next(Pic(i % 2 ? &SCOPE : &FLAT, i * F, true));
    EXPECT_EQ(d.area, FLAT) << i;
  }
}

TEST(ActiveAreaHysteresis, SmallChangesAreNoChange)
{
  CAreaHysteresis h;
  h.Next(Pic(&SCOPE, 0.0));
  // less of the picture by up to 1/256 of its height on an edge: nothing, even held, even at a cut
  const Area inside{0, 276 + H / 256, W, 1883 - H / 256};
  Decision d;
  for (int i = 1; i < 60; ++i)
    d = h.Next(Pic(&inside, i * F, i == 30));
  EXPECT_EQ(d.area, SCOPE);
  // more of it by one row is not left out: taken after two pictures
  const Area more{0, 275, W, 1883};
  h.Next(Pic(&more, 60 * F));
  d = h.Next(Pic(&more, 61 * F));
  EXPECT_EQ(d.area, more);
}

TEST(ActiveAreaHysteresis, FluctuatingLessActiveIsNeverTaken)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 0.0));
  // a dark scene whose level 5 wanders by more than the tolerance, inside the area zoomed to
  for (int i = 1; i < 200; ++i)
  {
    const Area a{0, 276 + (i % 3) * 30, W, 1883 - (i % 3) * 30};
    const Decision d = h.Next(Pic(&a, i * F));
    EXPECT_EQ(d.area, FLAT) << i;
  }
}

TEST(ActiveAreaHysteresis, WithoutAnAreaTheWholePicture)
{
  CAreaHysteresis h;
  Decision d = h.Next(Pic(nullptr, 0.0, false, "the metadata have no level 5 block"));
  EXPECT_FALSE(d.Zoom());
  EXPECT_EQ(d.area, WHOLE);
  EXPECT_STREQ(d.why, "the metadata have no level 5 block");
  // an area of less than 40 % of the picture in height is not used
  const Area thin{0, 700, W, 1500};
  CAreaHysteresis h2;
  d = h2.Next(Pic(&thin, 0.0));
  EXPECT_FALSE(d.Zoom());
  EXPECT_STREQ(d.why, "the active area is less than 40 % of the picture in width or height");
  // nor one outside the picture
  const Area outside{0, -10, W, 1883};
  CAreaHysteresis h3;
  d = h3.Next(Pic(&outside, 0.0));
  EXPECT_FALSE(d.Zoom());
  // the zoom stops (fail-closed) within two pictures when the block goes away
  CAreaHysteresis h4;
  h4.Next(Pic(&SCOPE, 0.0));
  h4.Next(Pic(nullptr, F));
  d = h4.Next(Pic(nullptr, 2 * F));
  EXPECT_FALSE(d.Zoom());
  EXPECT_STREQ(d.why, "the metadata have no level 5 block");
}

TEST(ActiveAreaHysteresis, WithoutTimesByPictures)
{
  CAreaHysteresis h;
  Picture p = Pic(&FLAT, 0.0);
  p.timed = false;
  h.Next(p);
  Decision d;
  p.area = SCOPE;
  for (int i = 1; i < CAreaHysteresis::SHRINK_PICTURES; ++i)
  {
    d = h.Next(p);
    EXPECT_EQ(d.area, FLAT) << i;
  }
  d = h.Next(p);
  EXPECT_EQ(d.area, SCOPE);
}

TEST(ActiveAreaHysteresis, TimeGoingBackRestartsTheWait)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 100.0));
  h.Next(Pic(&SCOPE, 100.5));
  // the times of the stream go back (a discontinuity): the second is counted from there
  Decision d = h.Next(Pic(&SCOPE, 10.0));
  EXPECT_EQ(d.area, FLAT);
  d = h.Next(Pic(&SCOPE, 10.9));
  EXPECT_EQ(d.area, FLAT);
  d = h.Next(Pic(&SCOPE, 11.0));
  EXPECT_EQ(d.area, SCOPE);
}

TEST(ActiveAreaHysteresis, AnotherSizeStartsAgain)
{
  CAreaHysteresis h;
  h.Next(Pic(&FLAT, 0.0));
  Picture p;
  p.width = 1920;
  p.height = 1080;
  p.area = {0, 138, 1920, 942};
  p.seconds = F;
  p.timed = true;
  const Decision d = h.Next(p);
  EXPECT_EQ(d.area, p.area);
  EXPECT_EQ(d.width, 1920);
  EXPECT_STREQ(d.how, "with the first picture after a start or a seek");
}

TEST(ActiveAreaHysteresis, NotAskedIsNoZoom)
{
  Decision d;
  EXPECT_FALSE(d.Zoom());
  d.width = W;
  d.height = H;
  d.area = SCOPE;
  EXPECT_FALSE(d.Zoom());
  d.asked = true;
  EXPECT_TRUE(d.Zoom());
}

// Kodi's place of a picture of the given shape in the view (CBaseRenderer::CalcDestRect() without
// zoom, shift, pixel ratio or error allowed): as wide as fits, centred, on whole pixels
static CRect Fit(const CRect& view, double ratio)
{
  const double vx = static_cast<double>(view.x1);
  const double vy = static_cast<double>(view.y1);
  const double vw = static_cast<double>(view.Width());
  const double vh = static_cast<double>(view.Height());
  double w = vw;
  double h = w / ratio;
  if (h > vh)
  {
    h = vh;
    w = h * ratio;
  }
  const double x = std::round(vx + (vw - w) / 2);
  const double y = std::round(vy + (vh - h) / 2);
  return CRect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + std::round(w)),
               static_cast<float>(y + std::round(h)));
}

TEST(ActiveAreaPlace, ScopeOnAScopeScreenIsTheWholePictureAtItsSize)
{
  // a 2.39:1 screen set in the video calibration of a 3840x2160 projector (rows 276 to 1883)
  const CRect band(0, 276, W, 1883);
  const double frame = 16.0 / 9.0;
  const CRect whole = Fit(band, frame);
  const double ratio = frame * (double(SCOPE.Width()) / W) / (double(SCOPE.Height()) / H);
  const CRect fitted = Fit(band, ratio);
  CRect dest;
  ASSERT_TRUE(PlaceForArea(fitted, whole, W, H, SCOPE, dest));
  EXPECT_EQ(dest, CRect(0, 0, W, H));
}

TEST(ActiveAreaPlace, ScopeOnA16x9TvChangesNothing)
{
  const CRect tv(0, 0, W, H);
  const double frame = 16.0 / 9.0;
  const double ratio = frame * (double(SCOPE.Width()) / W) / (double(SCOPE.Height()) / H);
  CRect dest;
  EXPECT_FALSE(PlaceForArea(Fit(tv, ratio), Fit(tv, frame), W, H, SCOPE, dest));
}

TEST(ActiveAreaPlace, WindowboxedScopeOfAnImaxMasterFillsTheWidth)
{
  // a 2.39:1 scene inside a 1.43:1 picture pillarboxed in 16:9
  const Area area{375, 434, 3465, 1726};
  const CRect tv(0, 0, W, H);
  const double frame = 16.0 / 9.0;
  const double ratio = frame * (double(area.Width()) / W) / (double(area.Height()) / H);
  const CRect fitted = Fit(tv, ratio);
  CRect dest;
  ASSERT_TRUE(PlaceForArea(fitted, Fit(tv, frame), W, H, area, dest));
  // the area lands where Kodi would place a picture of its shape, to the pixel
  const double sx = static_cast<double>(dest.Width()) / W;
  const double sy = static_cast<double>(dest.Height()) / H;
  EXPECT_NEAR(static_cast<double>(dest.x1) + area.x1 * sx, static_cast<double>(fitted.x1), 1.0);
  EXPECT_NEAR(static_cast<double>(dest.x1) + area.x2 * sx, static_cast<double>(fitted.x2), 1.0);
  EXPECT_NEAR(static_cast<double>(dest.y1) + area.y1 * sy, static_cast<double>(fitted.y1), 1.0);
  EXPECT_NEAR(static_cast<double>(dest.y1) + area.y2 * sy, static_cast<double>(fitted.y2), 1.0);
  EXPECT_LT(dest.x1, 0.0f);
  EXPECT_GT(dest.x2, float(W));
}

TEST(ActiveAreaPlace, TallerThanTheScreenKeepsItsHeight)
{
  // a 1.90:1 IMAX scene on a 2.39:1 screen: as high as the screen, bars at the sides, nothing cut
  const CRect band(0, 276, W, 1883);
  const double frame = 16.0 / 9.0;
  const double ratio = frame * (double(FLAT.Width()) / W) / (double(FLAT.Height()) / H);
  const CRect fitted = Fit(band, ratio);
  EXPECT_FLOAT_EQ(fitted.Height(), band.Height());
  EXPECT_LT(fitted.Width(), band.Width());
  CRect dest;
  ASSERT_TRUE(PlaceForArea(fitted, Fit(band, frame), W, H, FLAT, dest));
  const double sy = static_cast<double>(dest.Height()) / H;
  EXPECT_NEAR(static_cast<double>(dest.y1) + FLAT.y1 * sy, static_cast<double>(band.y1), 1.0);
  EXPECT_NEAR(static_cast<double>(dest.y1) + FLAT.y2 * sy, static_cast<double>(band.y2), 1.0);
}

TEST(ActiveAreaPlace, NothingToPlaceOnNothing)
{
  CRect dest;
  EXPECT_FALSE(PlaceForArea(CRect(), CRect(0, 0, W, H), W, H, SCOPE, dest));
  EXPECT_FALSE(PlaceForArea(CRect(0, 0, W, H), CRect(0, 0, W, H), W, H, Area{}, dest));
}

TEST(ActiveAreaSubtitles, KeptInView)
{
  // on the screen: not moved; below it: moved up just onto it; above: down; taller than it: left
  EXPECT_FLOAT_EQ(KeptInViewOffset(1700, 1800, 276, 1883), 0.0f);
  EXPECT_FLOAT_EQ(KeptInViewOffset(1900, 2000, 276, 1883), -117.0f);
  EXPECT_FLOAT_EQ(KeptInViewOffset(200, 300, 276, 1883), 76.0f);
  EXPECT_FLOAT_EQ(KeptInViewOffset(100, 2000, 276, 1883), 0.0f);
}

// --- what the player information says (Shown, WhyOf())
TEST(ActiveAreaShown, WhatTheRendererSaidIsRead)
{
  Shown s;
  s.asked = true;
  s.on = true;
  s.area = SCOPE;
  s.width = W;
  s.height = H;
  s.ratio = 2.39;
  s.factor = 1.333;
  SetShown(s);
  const Shown got = GetShown();
  EXPECT_TRUE(got.asked && got.on);
  EXPECT_EQ(got.area, SCOPE);
  EXPECT_DOUBLE_EQ(got.factor, 1.333);
  SetShown({});
  EXPECT_FALSE(GetShown().asked);
}

TEST(ActiveAreaShown, EachReasonInWords)
{
  // (by the text, not by where it is kept: each file has its own copy of a constant's text)
  const std::string view(OFF_VIEW_MODE);
  EXPECT_EQ(WhyOf(view.c_str(), nullptr), Why::VIEW_MODE);
  EXPECT_EQ(WhyOf(nullptr, nullptr), Why::NONE);
  EXPECT_EQ(WhyOf(OFF_SETTING, nullptr), Why::SETTING);
  EXPECT_EQ(WhyOf(OFF_NO_METADATA, nullptr), Why::NO_DATA);
  EXPECT_EQ(WhyOf(OFF_MEASURED, nullptr), Why::MEASURED);
  EXPECT_EQ(WhyOf(OFF_WHOLE, nullptr), Why::WHOLE);
  EXPECT_EQ(WhyOf(OFF_SMALL, nullptr), Why::SMALL);
  EXPECT_EQ(WhyOf(OFF_NOT_LARGER, nullptr), Why::NOT_LARGER);
  EXPECT_EQ(WhyOf(OFF_MENU, nullptr), Why::MENU);
  EXPECT_EQ(WhyOf(OFF_3D, nullptr), Why::THREE_D);
  EXPECT_EQ(WhyOf(OFF_SIZE, nullptr), Why::WAITING);
  EXPECT_EQ(WhyOf(OFF_OUTSIDE, nullptr), Why::NO_FIT);
  // the reasons of the bridge that say there is no active area, as the caller names them
  const char* const noData[] = {"the metadata have no level 5 block", nullptr};
  EXPECT_EQ(WhyOf("the metadata have no level 5 block", noData), Why::NO_DATA);
  EXPECT_EQ(WhyOf("the metadata have more than one level 5 block", noData), Why::NO_FIT);
}

#ifdef ACTIVEAREA_TEST_L5
// --- dvbridge_l5_area(): AVDOVIMetadata laid out as FFmpeg lays it out (av_dovi_metadata_alloc())
namespace
{
struct Meta
{
  std::vector<uint8_t> bytes;
  AVDOVIMetadata* m() { return reinterpret_cast<AVDOVIMetadata*>(bytes.data()); }
};

size_t Align(size_t n, size_t a)
{
  return (n + a - 1) / a * a;
}

Meta MakeMeta(const std::vector<std::array<int, 4>>& l5, bool cut = false, bool withOther = true)
{
  Meta out;
  size_t at = Align(sizeof(AVDOVIMetadata), alignof(AVDOVIRpuDataHeader));
  const size_t header = at;
  at = Align(at + sizeof(AVDOVIRpuDataHeader), alignof(AVDOVIDataMapping));
  const size_t mapping = at;
  at = Align(at + sizeof(AVDOVIDataMapping), alignof(AVDOVIColorMetadata));
  const size_t color = at;
  at = Align(at + sizeof(AVDOVIColorMetadata), alignof(AVDOVIDmData));
  const size_t ext = at;
  const size_t n = l5.size() + (withOther ? 1 : 0);
  out.bytes.assign(ext + n * sizeof(AVDOVIDmData) + 64, 0);
  AVDOVIMetadata* m = out.m();
  m->header_offset = header;
  m->mapping_offset = mapping;
  m->color_offset = color;
  m->ext_block_offset = ext;
  m->ext_block_size = sizeof(AVDOVIDmData);
  m->num_ext_blocks = static_cast<int>(n);
  av_dovi_get_color(m)->scene_refresh_flag = cut ? 1 : 0;
  int i = 0;
  if (withOther)
    av_dovi_get_ext(m, i++)->level = 1;
  for (const auto& o : l5)
  {
    AVDOVIDmData* e = av_dovi_get_ext(m, i++);
    e->level = 5;
    e->l5.left_offset = o[0];
    e->l5.right_offset = o[1];
    e->l5.top_offset = o[2];
    e->l5.bottom_offset = o[3];
  }
  return out;
}

Area L5Area(Meta& meta,
            int w,
            int h,
            const char** why = nullptr,
            bool* cut = nullptr,
            unsigned* offsets = nullptr,
            bool ofPicture = false)
{
  int a[4] = {-1, -1, -1, -1};
  const char* r =
      dvbridge_l5_area(meta.bytes.data(), meta.bytes.size(), w, h, ofPicture, a, cut, offsets);
  if (why)
    *why = r;
  return r ? Area{-1, -1, -1, -1} : Area{a[0], a[1], a[2], a[3]};
}
} // namespace

TEST(ActiveAreaL5, UhdOffsetsAreThePicture)
{
  Meta meta = MakeMeta({{0, 0, 276, 277}});
  unsigned offsets[4] = {9, 9, 9, 9};
  EXPECT_EQ(L5Area(meta, W, H, nullptr, nullptr, offsets), (Area{0, 276, W, 1883}));
  // (the offsets as the RPU gives them, which a measurement of native output may leave aside)
  EXPECT_EQ(offsets[0], 0u);
  EXPECT_EQ(offsets[1], 0u);
  EXPECT_EQ(offsets[2], 276u);
  EXPECT_EQ(offsets[3], 277u);
}

TEST(ActiveAreaL5, HdOfAUhdMasterIsReadAsTheMaster)
{
  // an HD encode that kept the RPU of its 3840x2160 master: the bars are half as many rows
  Meta meta = MakeMeta({{0, 0, 276, 277}});
  EXPECT_EQ(L5Area(meta, 1920, 1080), (Area{0, 138, 1920, 941}));
}

TEST(ActiveAreaL5, ACropOfTheBarsHasNoneLeft)
{
  // a 3840x1600 encode with the bars cropped off and the master's RPU: no bars in the picture
  Meta meta = MakeMeta({{0, 0, 276, 277}});
  EXPECT_EQ(L5Area(meta, 3840, 1600), (Area{0, 0, 3840, 1600}));
}

TEST(ActiveAreaL5, NoBlockTwoBlocksNoPicture)
{
  const char* why = nullptr;
  Meta none = MakeMeta({});
  L5Area(none, W, H, &why);
  EXPECT_STREQ(why, "the metadata have no level 5 block");
  Meta two = MakeMeta({{0, 0, 276, 277}, {0, 0, 276, 277}});
  L5Area(two, W, H, &why);
  EXPECT_STREQ(why, "the metadata have more than one level 5 block");
  Meta all = MakeMeta({{0, 0, 1080, 1080}});
  L5Area(all, W, H, &why);
  EXPECT_STREQ(why, "the level 5 offsets leave no picture");
  Meta torn = MakeMeta({{0, 0, 276, 277}});
  int a[4];
  EXPECT_STREQ(dvbridge_l5_area(torn.bytes.data(), sizeof(AVDOVIMetadata) - 1, W, H, false, a,
                                nullptr, nullptr),
               "the Dolby Vision metadata cannot be read");
  torn.m()->num_ext_blocks = 1000;
  EXPECT_STREQ(
      dvbridge_l5_area(torn.bytes.data(), torn.bytes.size(), W, H, false, a, nullptr, nullptr),
      "the Dolby Vision metadata cannot be read");
}

TEST(ActiveAreaL5, TheSceneMark)
{
  bool cut = false;
  Meta meta = MakeMeta({{0, 0, 276, 277}}, true);
  L5Area(meta, W, H, nullptr, &cut);
  EXPECT_TRUE(cut);
  Meta plain = MakeMeta({{0, 0, 276, 277}}, false);
  L5Area(plain, W, H, nullptr, &cut);
  EXPECT_FALSE(cut);
}

TEST(ActiveAreaL5, ALargerPictureIsReadScaledToTheRaster)
{
  // a 4096x2160 picture: placed 3840x2025 in the raster, its margins brought back to its samples
  Meta meta = MakeMeta({{128, 128, 0, 0}});
  const Area a = L5Area(meta, 4096, 2160);
  EXPECT_NEAR(a.x1, 128, 1);
  EXPECT_NEAR(a.x2, 4096 - 128, 1);
  EXPECT_EQ(a.y1, 0);
  EXPECT_EQ(a.y2, 2160);
}

// --- the two readings of an HD picture, and the measurement that tells them (dvbridge_l5check.h)
TEST(ActiveAreaL5, HdOfItsOwnIsReadAsThePictureWhereMeasured)
{
  // an HD stream whose RPU is of its own size, 2.39:1 bars of 138 rows: without a measurement the
  // smaller reading (half of the bars); measured, the offsets of the picture
  Meta meta = MakeMeta({{0, 0, 138, 138}});
  EXPECT_EQ(L5Area(meta, 1920, 1080), (Area{0, 69, 1920, 1011}));
  EXPECT_EQ(L5Area(meta, 1920, 1080, nullptr, nullptr, nullptr, true), (Area{0, 138, 1920, 942}));
  // a 3840x2160 picture: one reading, the same either way
  Meta uhd = MakeMeta({{0, 0, 276, 277}});
  EXPECT_EQ(L5Area(uhd, W, H, nullptr, nullptr, nullptr, true), (Area{0, 276, W, 1883}));
  EXPECT_EQ(L5Area(uhd, W, H), (Area{0, 276, W, 1883}));
  // offsets that do not fit the picture as its own: the master's reading, measured or not
  const unsigned crop[4] = {0, 0, 500, 500};
  int a[4] = {}, b[4] = {};
  EXPECT_EQ(dvbridge_l5_offsets_area(1920, 800, crop, false, a), nullptr);
  EXPECT_EQ(dvbridge_l5_offsets_area(1920, 800, crop, true, b), nullptr);
  EXPECT_EQ((Area{a[0], a[1], a[2], a[3]}), (Area{0, 0, 1920, 800}));
  EXPECT_EQ((Area{b[0], b[1], b[2], b[3]}), (Area{0, 0, 1920, 800}));
}

namespace
{
// a measurement of a w x h picture as dvbridge_measure.c gives it: per row of 2x2 blocks the
// brightest block of each of 16 bands of columns, per column of blocks that of each of 8 bands of
// rows; bright where a part of the picture is drawn
struct Raw
{
  int w, h, bw, bh;
  std::vector<float> rows, columns;
  dvbridge_measured_raw raw{};
  Raw(int width, int height)
    : w(width),
      h(height),
      bw(width / 2),
      bh(height / 2),
      rows(static_cast<size_t>(bh) * DVBRIDGE_MEASURED_BANDS * 4, 0.0f),
      columns(static_cast<size_t>(bw) * DVBRIDGE_MEASURED_COLUMN_BANDS, 0.0f)
  {
  }
  // a bright part in the samples [left, right) x [top, bottom), bands columns of the 16 of each row
  // (all of them that it reaches where 0)
  void Lit(int left, int top, int right, int bottom, int bands = 0)
  {
    for (int k = top / 2; k < (bottom + 1) / 2; k++)
      for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; b++)
      {
        const int from = b * w / DVBRIDGE_MEASURED_BANDS;
        const int to = (b + 1) * w / DVBRIDGE_MEASURED_BANDS;
        if ((bands ? b < bands : true) && from < right && to > left)
          rows[(static_cast<size_t>(k) * DVBRIDGE_MEASURED_BANDS + b) * 4 + 3] = 0.5f;
      }
    for (int k = left / 2; k < (right + 1) / 2; k++)
      for (int b = 0; b < DVBRIDGE_MEASURED_COLUMN_BANDS; b++)
      {
        const int from = b * h / DVBRIDGE_MEASURED_COLUMN_BANDS;
        const int to = (b + 1) * h / DVBRIDGE_MEASURED_COLUMN_BANDS;
        if (from < bottom && to > top)
          columns[static_cast<size_t>(k) * DVBRIDGE_MEASURED_COLUMN_BANDS + b] = 0.5f;
      }
  }
  const dvbridge_measured_raw* Get()
  {
    raw.blocks_w = bw;
    raw.blocks_h = bh;
    raw.window[0] = 0;
    raw.window[1] = bw;
    raw.rows = rows.data();
    raw.columns = columns.data();
    return &raw;
  }
};

const unsigned HALF[4] = {0, 0, 69, 69}; // 138 rows of bars read as those of a master
const unsigned OWN[4] = {0, 0, 138, 138}; // ... read as the picture's own
} // namespace

TEST(ActiveAreaL5Band, CroppedUhdKeepsTheRowsDeliveredByTheDecoder)
{
  // The coded picture may have 1608 rows, four of them padding removed by the decoder.
  // The same offsets also occur on a picture that still contains its own black bars.
  Meta meta = MakeMeta({{0, 0, 275, 276}});
  EXPECT_EQ(L5Area(meta, W, H), (Area{0, 275, W, 1884}));
  for (const int height : {1604, 1608})
  {
    SCOPED_TRACE(height);
    const Area whole{0, 0, W, height};
    const Area inner{0, 275, W, height - 276};
    unsigned offsets[4]{};
    ASSERT_EQ(L5Area(meta, W, height, nullptr, nullptr, offsets), whole);
    ASSERT_EQ(L5Area(meta, W, height, nullptr, nullptr, nullptr, true), inner);

    const unsigned none[4]{};
    dvbridge_l5check c{};
    dvbridge_l5check_video(&c, 1);
    dvbridge_l5check_value(&c, offsets);
    dvbridge_l5check_band(&c, none, offsets);
    auto measure = [&](int second, Raw& picture)
    {
      EXPECT_TRUE(dvbridge_l5check_band_wanted(&c, second, true));
      const double pts = second * 1000000.0;
      dvbridge_l5check_submitted(&c, second, pts, c.band.decided ? offsets : none, W, height);
      int change = 0;
      dvbridge_l5check_result(&c, picture.Get(), pts, second, &change);
      return change;
    };
    auto firstFrame = [&]()
    {
      Picture p;
      p.width = W;
      p.height = height;
      p.area = L5Area(meta, W, height, nullptr, nullptr, nullptr, c.band.decided);
      return CAreaHysteresis{}.Next(p);
    };

    Raw black(W, height), caption(W, height), bars(W, height), open(W, height);
    caption.Lit(0, inner.y1, W, inner.y2);
    caption.Lit(1200, height - 180, 2640, height - 150);
    bars.Lit(0, inner.y1, W, inner.y2);
    open.Lit(0, 0, W, height);
    EXPECT_EQ(measure(0, black), 0);
    EXPECT_EQ(measure(1, caption), 0);
    for (int i = 2; i < 5; ++i)
      EXPECT_EQ(measure(i, bars), 0);
    EXPECT_EQ(firstFrame().area, whole);
    ASSERT_EQ(measure(5, bars), 1);
    EXPECT_EQ(firstFrame().area, inner);
    EXPECT_TRUE(firstFrame().Zoom());
    ASSERT_EQ(measure(6, open), -1);
    EXPECT_EQ(firstFrame().area, whole);
    EXPECT_FALSE(firstFrame().Zoom());
    EXPECT_FALSE(dvbridge_l5check_band_wanted(&c, 12.0, true));
  }
}

TEST(ActiveAreaL5Band, BarsOfItsOwnAreBars)
{
  Raw r(1920, 1080);
  r.Lit(0, 138, 1920, 942);
  EXPECT_EQ(dvbridge_l5_band_between(r.Get(), HALF, OWN, 1920, 1080), 1);
  // (a scaled edge that rings into the bar: the row of blocks at the edge is left out)
  r.Lit(0, 136, 1920, 138);
  EXPECT_EQ(dvbridge_l5_band_between(r.Get(), HALF, OWN, 1920, 1080), 1);
}

TEST(ActiveAreaL5Band, TheBarsOfAMasterArePicture)
{
  // an HD encode of a 2.04:1 master that kept its RPU (140 rows of bars there, 70 here)
  Raw r(1920, 1080);
  r.Lit(0, 70, 1920, 1010);
  const unsigned half[4] = {0, 0, 70, 70}, own[4] = {0, 0, 140, 140};
  EXPECT_EQ(dvbridge_l5_band_between(r.Get(), half, own, 1920, 1080), -1);
  // the 2.39:1 bars of a UHD master (276 rows there, 138 here), read as the picture's (276)
  Raw s(1920, 1080);
  s.Lit(0, 138, 1920, 942);
  const unsigned master[4] = {0, 0, 138, 138}, given[4] = {0, 0, 276, 276};
  EXPECT_EQ(dvbridge_l5_band_between(s.Get(), master, given, 1920, 1080), -1);
}

TEST(ActiveAreaL5Band, ADarkPictureOrALineInTheBarSaysNothing)
{
  // black
  Raw dark(1920, 1080);
  EXPECT_EQ(dvbridge_l5_band_between(dark.Get(), HALF, OWN, 1920, 1080), 0);
  // the picture dark next to the band (a night sky above, a black floor below)
  Raw middle(1920, 1080);
  middle.Lit(0, 400, 1920, 700);
  EXPECT_EQ(dvbridge_l5_band_between(middle.Get(), HALF, OWN, 1920, 1080), 0);
  // a line of subtitles in the lower bar, narrow or wide: not black, not picture across the band
  Raw line(1920, 1080);
  line.Lit(0, 138, 1920, 942);
  line.Lit(480, 980, 1440, 1000);
  EXPECT_EQ(dvbridge_l5_band_between(line.Get(), HALF, OWN, 1920, 1080), 0);
  Raw wide(1920, 1080);
  wide.Lit(0, 138, 1920, 942);
  wide.Lit(0, 976, 1920, 996);
  EXPECT_EQ(dvbridge_l5_band_between(wide.Get(), HALF, OWN, 1920, 1080), 0);
}

TEST(ActiveAreaL5Band, TheSidesOfAPillarbox)
{
  // 4:3 in a 1920x1080 picture, bars of 240 columns: of its own, and the bars of a master (120)
  const unsigned half[4] = {120, 120, 0, 0}, own[4] = {240, 240, 0, 0};
  Raw r(1920, 1080);
  r.Lit(240, 0, 1680, 1080);
  EXPECT_EQ(dvbridge_l5_band_between(r.Get(), half, own, 1920, 1080), 1);
  Raw m(1920, 1080);
  m.Lit(120, 0, 1800, 1080);
  EXPECT_EQ(dvbridge_l5_band_between(m.Get(), half, own, 1920, 1080), -1);
}

namespace
{
// a picture at t given to the check and measured as raw: what the band decision did (1, -1, 0)
int Measure(dvbridge_l5check& c, double t, Raw& raw)
{
  const double pts = t * 1000000.0;
  dvbridge_l5check_submitted(&c, t, pts, HALF, raw.w, raw.h);
  int band = 0;
  dvbridge_l5check_result(&c, raw.Get(), pts, t, &band);
  return band;
}

dvbridge_l5check Fresh()
{
  dvbridge_l5check c{};
  dvbridge_l5check_video(&c, 1);
  dvbridge_l5check_value(&c, OWN);
  dvbridge_l5check_band(&c, HALF, OWN);
  return c;
}
} // namespace

TEST(ActiveAreaL5Band, DecidedByFourPicturesOverThreeSeconds)
{
  dvbridge_l5check c = Fresh();
  Raw bars(1920, 1080);
  bars.Lit(0, 138, 1920, 942);
  EXPECT_EQ(Measure(c, 0.0, bars), 0);
  EXPECT_EQ(Measure(c, 1.0, bars), 0);
  EXPECT_EQ(Measure(c, 2.0, bars), 0);
  EXPECT_FALSE(c.band.decided);
  EXPECT_EQ(Measure(c, 3.0, bars), 1);
  EXPECT_TRUE(c.band.decided);
  EXPECT_EQ(Measure(c, 4.0, bars), 0);
  // four within a second are not enough: the span counts
  dvbridge_l5check d = Fresh();
  for (double t : {0.0, 0.25, 0.5, 0.75, 1.0})
    EXPECT_EQ(Measure(d, t, bars), 0);
  EXPECT_FALSE(d.band.decided);
  EXPECT_EQ(Measure(d, 3.0, bars), 1);
  // three over more than the span are not enough: the count counts
  dvbridge_l5check f = Fresh();
  for (double t : {0.0, 2.0, 4.0})
    EXPECT_EQ(Measure(f, t, bars), 0);
  EXPECT_FALSE(f.band.decided);
  EXPECT_EQ(Measure(f, 5.0, bars), 1);
  // dark pictures count for nothing
  dvbridge_l5check e = Fresh();
  Raw dark(1920, 1080);
  for (double t : {0.0, 1.0, 2.0, 3.0, 4.0})
    EXPECT_EQ(Measure(e, t, dark), 0);
  EXPECT_FALSE(e.band.decided);
}

TEST(ActiveAreaL5Band, OnePictureAcrossTakesItBackForTheVideo)
{
  dvbridge_l5check c = Fresh();
  Raw bars(1920, 1080);
  bars.Lit(0, 138, 1920, 942);
  Raw open(1920, 1080);
  open.Lit(0, 70, 1920, 1010);
  for (double t : {0.0, 1.0, 2.0})
    Measure(c, t, bars);
  ASSERT_EQ(Measure(c, 3.0, bars), 1);
  EXPECT_EQ(Measure(c, 10.0, open), -1);
  EXPECT_FALSE(c.band.decided);
  // and never again in the video, nor measured for it
  for (double t : {11.0, 12.0, 13.0, 14.0, 15.0})
    EXPECT_EQ(Measure(c, t, bars), 0);
  EXPECT_FALSE(c.band.decided);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&c, 20.0, true));
  // before any decision, one picture across it keeps it from ever being made
  dvbridge_l5check d = Fresh();
  Measure(d, 0.0, open);
  for (double t : {1.0, 2.0, 3.0, 4.0, 5.0})
    EXPECT_EQ(Measure(d, t, bars), 0);
  EXPECT_FALSE(d.band.decided);
}

TEST(ActiveAreaL5Band, TheDecisionIsOfTheVideo)
{
  dvbridge_l5check c = Fresh();
  Raw bars(1920, 1080);
  bars.Lit(0, 138, 1920, 942);
  for (double t : {0.0, 1.0, 2.0, 3.0})
    Measure(c, t, bars);
  ASSERT_TRUE(c.band.decided);
  // other offsets (a scene of another shape): the same unit, the decision stays
  const unsigned imax[4] = {0, 0, 28, 28};
  dvbridge_l5check_value(&c, imax);
  EXPECT_TRUE(c.band.decided);
  // another video: decided anew
  dvbridge_l5check_video(&c, 2);
  EXPECT_FALSE(c.band.decided);
  EXPECT_EQ(c.band.bars, 0u);
}

TEST(ActiveAreaL5Band, WhichPicturesAreMeasured)
{
  // no band (a 3840x2160 picture, or two readings that are one): none
  dvbridge_l5check none{};
  dvbridge_l5check_video(&none, 1);
  dvbridge_l5check_band(&none, OWN, OWN);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&none, 0.0, true));
  dvbridge_l5check_band(&none, nullptr, nullptr);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&none, 0.0, true));
  // until decided: a picture a second in the first DVBRIDGE_L5BAND_SEEK seconds
  dvbridge_l5check c = Fresh();
  Raw dark(1920, 1080);
  EXPECT_TRUE(dvbridge_l5check_band_wanted(&c, 100.0, false));
  Measure(c, 100.0, dark);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&c, 100.5, false));
  EXPECT_TRUE(dvbridge_l5check_band_wanted(&c, 101.0, false));
  Measure(c, 101.0, dark);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&c, 100.0 + DVBRIDGE_L5BAND_SEEK + 1.0, false));
  // decided: at a cut a second after the last, else every DVBRIDGE_L5BAND_WATCH_STEP seconds
  dvbridge_l5check d = Fresh();
  Raw bars(1920, 1080);
  bars.Lit(0, 138, 1920, 942);
  for (double t : {0.0, 1.0, 2.0, 3.0})
    Measure(d, t, bars);
  ASSERT_TRUE(d.band.decided);
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&d, 3.5, true));
  EXPECT_TRUE(dvbridge_l5check_band_wanted(&d, 4.0, true));
  EXPECT_FALSE(dvbridge_l5check_band_wanted(&d, 7.0, false));
  EXPECT_TRUE(dvbridge_l5check_band_wanted(&d, 8.0, false));
}
#endif
