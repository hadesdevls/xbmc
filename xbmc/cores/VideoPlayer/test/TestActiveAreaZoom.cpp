/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: the zoom to the active area (ActiveAreaZoom.h): the area zoomed to picture by picture
// (CAreaHysteresis), the place of the whole picture (PlaceForArea()), the subtitles kept on the
// screen (KeptInViewOffset()) and, where the Dolby Vision bridge is built, its reading of the level 5
// block (dvbridge_l5_area()).

#include "cores/VideoPlayer/VideoRenderers/ActiveAreaZoom.h"

#if defined(HAVE_DVBRIDGE) && __has_include("dvbridge_l5area.h")
#define ACTIVEAREA_TEST_L5 1
#include "dvbridge_l5area.h"
extern "C"
{
#include <libavutil/dovi_meta.h>
}
#endif

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

using namespace ACTIVEAREA;

namespace
{
constexpr int W = 3840;
constexpr int H = 2160;
const Area WHOLE{0, 0, W, H};
const Area SCOPE{0, 276, W, 1883}; // 2.39:1 in 16:9 (L5 0/0/276/277)
const Area FLAT{0, 56, W, 2104};   // 1.90:1 IMAX in 16:9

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
            unsigned* offsets = nullptr)
{
  int a[4] = {-1, -1, -1, -1};
  const char* r = dvbridge_l5_area(meta.bytes.data(), meta.bytes.size(), w, h, a, cut, offsets);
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
  EXPECT_STREQ(dvbridge_l5_area(torn.bytes.data(), sizeof(AVDOVIMetadata) - 1, W, H, a, nullptr, nullptr),
               "the Dolby Vision metadata cannot be read");
  torn.m()->num_ext_blocks = 1000;
  EXPECT_STREQ(dvbridge_l5_area(torn.bytes.data(), torn.bytes.size(), W, H, a, nullptr, nullptr),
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
#endif
