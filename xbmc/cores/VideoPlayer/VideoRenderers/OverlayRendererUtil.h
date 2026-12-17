/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "OverlayColour.h"

#include <stdint.h>
#include <stdlib.h>
#include <vector>

class CDVDOverlay;
class CDVDOverlayImage;
class CDVDOverlaySpu;
class CDVDOverlaySSA;
typedef struct ass_image ASS_Image;

namespace OVERLAY
{

struct SQuad
{
  int u, v;
  unsigned char r, g, b, a;
  int x, y;
  int w, h;
};

struct SQuads
{
  int size_x{0};
  int size_y{0};
  std::vector<uint8_t> texture;
  std::vector<SQuad> quad;
};

//! True when a PQ overlay palette (isHDROverlay) must be converted to sRGB
//! for the surface it will be drawn into.
bool ShouldConvertPQPaletteToSRGB(bool isHDROverlay);

//! Converts a PGS palette (CDVDOverlayImage::palette - PIXEL_A/R/G/BSHIFT-
//! packed, see PlatformDefs.h) in place from BT.2020 ST.2084 (PQ) to
//! BT.709/sRGB, with reference white (203 nits, ITU-R BT.2408) mapped to
//! sRGB white and brighter colours scaled down to it, hue kept. Alpha is
//! untouched.
void ConvertPQPaletteToSRGB(std::vector<uint32_t>& palette);

//! Hades: (ConvertPQColourToSRGB() of one colour, ConvertPQPixelsToSRGB() of a picture and
//! ScaleLight() of one colour are in OverlayColour.h)

//! Hades: the share of its light that a bitmap subtitle is drawn with (the setting
//! subtitles.hadesbitmapbrightness): 1 for anything that is not a bitmap subtitle (disc menus,
//! DVD highlights, DVB, text), and 1 at 100 %, which leaves its pixels as they are.
float BitmapSubtitleLight(const CDVDOverlay& o);

//! Hades: the share of its saturation that a bitmap subtitle is drawn with (the setting
//! subtitles.hadesbitmapsaturation): 1 for anything that is not a bitmap subtitle, and 1 at 100 %,
//! which leaves its colours as they are.
float BitmapSubtitleSaturation(const CDVDOverlay& o);

//! Hades: ScaleLight() (OverlayColour.h) of each colour of a palette
void ScaleLight(std::vector<uint32_t>& palette, float factor, bool pq);
//! Hades: AdjustColour() (OverlayColour.h) of each colour of a palette
void AdjustColours(std::vector<uint32_t>& palette, float light, float saturation, bool pq);

//! paletteOverride, when non-null, is used in place of o.palette - e.g.
//! a palette already converted by ConvertPQPaletteToSRGB() above. o.pixels
//! (the per-pixel palette indices) is always taken from o itself either way.
void convert_rgba(const CDVDOverlayImage& o,
                  bool mergealpha,
                  std::vector<uint32_t>& rgba,
                  const std::vector<uint32_t>* paletteOverride = nullptr);
//! light, saturation (Hades): the share of their light and of their saturation the colours are
//! drawn with, see AdjustColour()
void convert_rgba(const CDVDOverlaySpu& o,
                  bool mergealpha,
                  int& min_x,
                  int& max_x,
                  int& min_y,
                  int& max_y,
                  std::vector<uint32_t>& rgba,
                  float light = 1.0f,
                  float saturation = 1.0f);
bool convert_quad(ASS_Image* images, SQuads& quads, int max_x);
// GPU-bounded atlas pages in libass drawing order.
bool convert_quad_pages(ASS_Image* images, std::vector<SQuads>& pages, int maxTextureSize);
int GetStereoscopicDepth();

} // namespace OVERLAY
