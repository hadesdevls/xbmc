/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayRendererUtil.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySSA.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DisplayInfo.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>

namespace OVERLAY
{

static uint32_t build_rgba(int a, int r, int g, int b, bool mergealpha)
{
  if(mergealpha)
    return      a        << PIXEL_ASHIFT
         | (r * a / 255) << PIXEL_RSHIFT
         | (g * a / 255) << PIXEL_GSHIFT
         | (b * a / 255) << PIXEL_BSHIFT;
  else
    return a << PIXEL_ASHIFT
         | r << PIXEL_RSHIFT
         | g << PIXEL_GSHIFT
         | b << PIXEL_BSHIFT;
}

#define clamp(x) (x) > 255.0 ? 255 : ((x) < 0.0 ? 0 : (int)(x + 0.5))
static uint32_t build_rgba(const int yuv[3], int alpha, bool mergealpha)
{
  int    a = alpha + ( (alpha << 4) & 0xff );
  double r = 1.164 * (yuv[0] - 16)                          + 1.596 * (yuv[2] - 128);
  double g = 1.164 * (yuv[0] - 16) - 0.391 * (yuv[1] - 128) - 0.813 * (yuv[2] - 128);
  double b = 1.164 * (yuv[0] - 16) + 2.018 * (yuv[1] - 128);
  return build_rgba(a, clamp(r), clamp(g), clamp(b), mergealpha);
}
#undef clamp

void convert_rgba(const CDVDOverlayImage& o,
                  bool mergealpha,
                  std::vector<uint32_t>& rgba,
                  const std::vector<uint32_t>* paletteOverride)
{
  const std::vector<uint32_t>& srcPalette = paletteOverride ? *paletteOverride : o.palette;

  uint32_t palette[256] = {};
  for (size_t i = 0; i < srcPalette.size(); i++)
    palette[i] = build_rgba(
        (srcPalette[i] >> PIXEL_ASHIFT) & 0xff, (srcPalette[i] >> PIXEL_RSHIFT) & 0xff,
        (srcPalette[i] >> PIXEL_GSHIFT) & 0xff, (srcPalette[i] >> PIXEL_BSHIFT) & 0xff, mergealpha);

  for (int row = 0; row < o.height; row++)
    for (int col = 0; col < o.width; col++)
      rgba[row * o.width + col] = palette[o.pixels[row * o.linesize + col]];
}

void convert_rgba(const CDVDOverlaySpu& o,
                  bool mergealpha,
                  int& min_x,
                  int& max_x,
                  int& min_y,
                  int& max_y,
                  std::vector<uint32_t>& rgba,
                  float light,
                  float saturation)
{
  uint32_t palette[8];
  for (int i = 0; i < 4; i++)
  {
    palette[i] = build_rgba(o.color[i], o.alpha[i], mergealpha);
    palette[i + 4] = build_rgba(o.highlight_color[i], o.highlight_alpha[i], mergealpha);
  }
  // Hades: dimmed in light, and in saturation, before the alpha is merged into the colour
  if (light < 1.0f || saturation < 1.0f)
  {
    const auto dim = [light, saturation, mergealpha](const int yuv[3], int alpha)
    {
      const uint32_t own{AdjustColour(build_rgba(yuv, alpha, false), light, saturation, false)};
      return build_rgba((own >> PIXEL_ASHIFT) & 0xff, (own >> PIXEL_RSHIFT) & 0xff,
                        (own >> PIXEL_GSHIFT) & 0xff, (own >> PIXEL_BSHIFT) & 0xff, mergealpha);
    };
    for (int i = 0; i < 4; i++)
    {
      palette[i] = dim(o.color[i], o.alpha[i]);
      palette[i + 4] = dim(o.highlight_color[i], o.highlight_alpha[i]);
    }
  }

  uint32_t  color;
  uint32_t* trg;
  uint16_t* src;

  int len, idx, draw;

  int btn_x_start = 0
    , btn_x_end   = 0
    , btn_y_start = 0
    , btn_y_end   = 0;

  if (o.bForced)
  {
    btn_x_start = o.crop_i_x_start - o.x;
    btn_x_end = o.crop_i_x_end - o.x;
    btn_y_start = o.crop_i_y_start - o.y;
    btn_y_end = o.crop_i_y_end - o.y;
  }

  min_x = o.width;
  max_x = 0;
  min_y = o.height;
  max_y = 0;

  trg = rgba.data();
  src = (uint16_t*)o.result;

  for (int y = 0; y < o.height; y++)
  {
    for (int x = 0; x < o.width; x += len)
    {
      /* Get the RLE part, then draw the line */
      idx = *src & 0x3;
      len = *src++ >> 2;

      while( len > 0 )
      {
        draw  = len;
        color = palette[idx];

        if (y >= btn_y_start && y <= btn_y_end)
        {
          if     ( x <  btn_x_start && x + len >= btn_x_start) // starts outside
            draw = btn_x_start - x;
          else if( x >= btn_x_start && x       <= btn_x_end)   // starts inside
          {
            color = palette[idx + 4];
            draw  = btn_x_end - x + 1;
          }
        }
        /* make sure we are not requested to draw to far */
        /* that part will be taken care of in next pass */
        if( draw > len )
          draw = len;

        /* calculate cropping */
        if(color & 0xff000000)
        {
          if(x < min_x)
            min_x = x;
          if(y < min_y)
            min_y = y;
          if(x + draw > max_x)
            max_x = x + draw;
          if(y + 1    > max_y)
            max_y = y + 1;
        }

        for(int i = 0; i < draw; i++)
          trg[x + i] = color;

        len -= draw;
        x   += draw;
      }
    }
    trg += o.width;
  }

  /* if nothing visible, just output a dummy pixel */
  if(max_x <= min_x
  || max_y <= min_y)
  {
    max_y = max_x = 1;
    min_y = min_x = 0;
  }
}

bool convert_quad(ASS_Image* images, SQuads& quads, int max_x)
{
  ASS_Image* img;
  int count = 0;

  if (!images)
    return false;

  // first calculate how many glyph we have and the total x length

  for(img = images; img; img = img->next)
  {
    // fully transparent or width or height is 0 -> not displayed
    if((img->color & 0xff) == 0xff || img->w == 0 || img->h == 0)
      continue;

    quads.size_x += img->w + 1;
    count++;
  }

  if (count == 0)
    return false;

  if (quads.size_x > max_x)
    quads.size_x = max_x;

  int curr_x = 0;
  int curr_y = 0;

  // calculate the y size of the texture

  for(img = images; img; img = img->next)
  {
    if((img->color & 0xff) == 0xff || img->w == 0 || img->h == 0)
      continue;

    // check if we need to split to new line
    if (curr_x + img->w >= quads.size_x)
    {
      quads.size_y += curr_y + 1;
      curr_x = 0;
      curr_y = 0;
    }

    curr_x += img->w + 1;

    if (img->h > curr_y)
      curr_y = img->h;
  }

  quads.size_y += curr_y + 1;

  // allocate space for the glyph positions and texturedata
  quads.quad.resize(count);
  quads.texture.resize(static_cast<size_t>(quads.size_x) * quads.size_y);

  SQuad* v = quads.quad.data();
  uint8_t* data = quads.texture.data();

  int y = 0;

  curr_x = 0;
  curr_y = 0;

  for (img = images; img; img = img->next)
  {
    if ((img->color & 0xff) == 0xff || img->w == 0 || img->h == 0)
      continue;

    unsigned int color = img->color;
    unsigned int alpha = (color & 0xff);

    if (curr_x + img->w >= quads.size_x)
    {
      curr_y += y + 1;
      curr_x = 0;
      y = 0;
      data = quads.texture.data() + curr_y * quads.size_x;
    }

    unsigned int r = ((color >> 24) & 0xff);
    unsigned int g = ((color >> 16) & 0xff);
    unsigned int b = ((color >> 8 ) & 0xff);

    v->a = 255 - alpha;
    v->r = r;
    v->g = g;
    v->b = b;

    v->u = curr_x;
    v->v = curr_y;

    v->x = img->dst_x;
    v->y = img->dst_y;

    v->w = img->w;
    v->h = img->h;

    v++;

    for (int i = 0; i < img->h; i++)
      memcpy(data + quads.size_x * i, img->bitmap + img->stride * i, img->w);

    if (img->h > y)
      y = img->h;

    curr_x += img->w + 1;
    data   += img->w + 1;
  }
  return true;
}

bool convert_quad_pages(ASS_Image* images, std::vector<SQuads>& pages, int maxTextureSize)
{
  pages.clear();
  if (maxTextureSize < 4)
    return false;

  struct Tile
  {
    ASS_Image image;
    int left;
    int top;
    int right;
    int bottom;
  };
  std::vector<Tile> tiles;
  for (ASS_Image* image = images; image; image = image->next)
  {
    if ((image->color & 0xff) == 0xff || image->w <= 0 || image->h <= 0)
      continue;
    const int tileWidth = image->w < maxTextureSize ? image->w : maxTextureSize - 3;
    const int tileHeight = image->h < maxTextureSize ? image->h : maxTextureSize - 3;
    for (int y = 0; y < image->h; y += tileHeight)
    {
      for (int x = 0; x < image->w; x += tileWidth)
      {
        const int width = std::min(image->w - x, tileWidth);
        const int height = std::min(image->h - y, tileHeight);
        Tile tile{*image, x > 0, y > 0, x + width < image->w, y + height < image->h};
        // Include neighbouring texels for GL_LINEAR at internal tile edges.
        // Only the original tile area will be drawn, so these borders never overlap.
        tile.image.w = width + tile.left + tile.right;
        tile.image.h = height + tile.top + tile.bottom;
        tile.image.bitmap += static_cast<size_t>(y - tile.top) * image->stride + x - tile.left;
        tile.image.dst_x += x - tile.left;
        tile.image.dst_y += y - tile.top;
        tile.image.next = nullptr;
        tiles.push_back(tile);
      }
    }
  }

  size_t begin = 0;
  while (begin < tiles.size())
  {
    // Match convert_quad's shelf packing, including its one-pixel gutter.
    int x = 0;
    int y = 0;
    int rowHeight = 0;
    size_t end = begin;
    for (; end < tiles.size(); ++end)
    {
      const ASS_Image& tile = tiles[end].image;
      if (x + tile.w >= maxTextureSize)
      {
        y += rowHeight + 1;
        x = 0;
        rowHeight = 0;
      }
      if (y + std::max(rowHeight, tile.h) + 1 > maxTextureSize)
        break;
      x += tile.w + 1;
      rowHeight = std::max(rowHeight, tile.h);
    }

    for (size_t i = begin; i < end; ++i)
      tiles[i].image.next = i + 1 < end ? &tiles[i + 1].image : nullptr;
    pages.emplace_back();
    convert_quad(&tiles[begin].image, pages.back(), maxTextureSize);
    for (size_t i = begin; i < end; ++i)
    {
      const Tile& tile = tiles[i];
      SQuad& quad = pages.back().quad[i - begin];
      quad.u += tile.left;
      quad.v += tile.top;
      quad.x += tile.left;
      quad.y += tile.top;
      quad.w -= tile.left + tile.right;
      quad.h -= tile.top + tile.bottom;
    }
    begin = end;
  }
  return !pages.empty();
}

bool ShouldConvertPQPaletteToSRGB(bool isHDROverlay)
{
  if (!isHDROverlay)
    return false;

  // Convert to sRGB unless the overlay is going to a PQ destination: the HDR
  // composite, or a GUI layer that is output as an HDR signal.
  const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  const bool destinationIsPQ =
      winSystem->IsHdrComposite() || winSystem->GetEotf() != KODI::UTILS::Eotf::TRADITIONAL_SDR;
  return !destinationIsPQ;
}

void ConvertPQPaletteToSRGB(std::vector<uint32_t>& palette)
{
  for (uint32_t& entry : palette)
    entry = ConvertPQColourToSRGB(entry);
}

float BitmapSubtitleLight(const CDVDOverlay& o)
{
  if (!o.IsBitmapSubtitle())
    return 1.0f;
  const int perc{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_SUBTITLES_HADESBITMAPBRIGHTNESS)};
  if (perc >= 100 || perc <= 0)
    return 1.0f;
  return static_cast<float>(perc) / 100.0f;
}

void ScaleLight(std::vector<uint32_t>& palette, float factor, bool pq)
{
  for (uint32_t& entry : palette)
    entry = ScaleLight(entry, factor, pq);
}

void AdjustColours(std::vector<uint32_t>& palette, float light, float saturation, bool pq)
{
  for (uint32_t& entry : palette)
    entry = AdjustColour(entry, light, saturation, pq);
}

float BitmapSubtitleSaturation(const CDVDOverlay& o)
{
  if (!o.IsBitmapSubtitle())
    return 1.0f;
  const int perc{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_SUBTITLES_HADESBITMAPSATURATION)};
  if (perc >= 100 || perc < 0)
    return 1.0f;
  return static_cast<float>(perc) / 100.0f;
}

int GetStereoscopicDepth()
{
  int depth = 0;

  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode() != RenderStereoMode::MONO &&
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode() != RenderStereoMode::OFF)
  {
    depth  = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_SUBTITLES_STEREOSCOPICDEPTH);
    depth *=
        (CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView() == RenderStereoView::LEFT
             ? 1
             : -1);
  }

  return depth;
}

}
