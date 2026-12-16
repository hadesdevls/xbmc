/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HdrStill.h"

#include <algorithm>
#include <cstring>
#include <memory>

extern "C"
{
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace KODI::PICTURES::HDRSTILL
{
namespace
{
// ------------------------------------------------------------------------------------------- Matroska (RFC 9559)
constexpr uint32_t EBML = 0x1A45DFA3, EBML_VERSION = 0x4286, EBML_READ_VERSION = 0x42F7,
                   EBML_MAX_ID = 0x42F2, EBML_MAX_SIZE = 0x42F3, DOCTYPE = 0x4282,
                   DOCTYPE_VERSION = 0x4287, DOCTYPE_READ_VERSION = 0x4285;
constexpr uint32_t SEGMENT = 0x18538067, INFO = 0x1549A966, TIMESTAMP_SCALE = 0x2AD7B1,
                   DURATION = 0x4489, MUXING_APP = 0x4D80, WRITING_APP = 0x5741;
constexpr uint32_t TRACKS = 0x1654AE6B, TRACK_ENTRY = 0xAE, TRACK_NUMBER = 0xD7, TRACK_UID = 0x73C5,
                   TRACK_TYPE = 0x83, FLAG_LACING = 0x9C, LANGUAGE = 0x22B59C, CODEC_ID = 0x86,
                   DEFAULT_DURATION = 0x23E383;
constexpr uint32_t VIDEO = 0xE0, PIXEL_WIDTH = 0xB0, PIXEL_HEIGHT = 0xBA, FLAG_INTERLACED = 0x9A,
                   COLOUR_SPACE = 0x2EB524;
constexpr uint32_t COLOUR = 0x55B0, MATRIX = 0x55B1, RANGE = 0x55B9, TRANSFER = 0x55BA,
                   PRIMARIES = 0x55BB, MAX_CLL = 0x55BC, MAX_FALL = 0x55BD, MASTERING = 0x55D0,
                   LUMINANCE_MAX = 0x55D9, LUMINANCE_MIN = 0x55DA;
constexpr uint32_t MASTERING_XY[8] = {0x55D1, 0x55D2, 0x55D3, 0x55D4,
                                      0x55D5, 0x55D6, 0x55D7, 0x55D8};
constexpr uint32_t CLUSTER = 0x1F43B675, CLUSTER_TIMESTAMP = 0xE7, SIMPLE_BLOCK = 0xA3;
constexpr uint32_t CUES = 0x1C53BB6B, CUE_POINT = 0xBB, CUE_TIME = 0xB3, CUE_TRACK_POSITIONS = 0xB7,
                   CUE_TRACK = 0xF7, CUE_CLUSTER_POSITION = 0xF1;

using Bytes = std::vector<uint8_t>;

void PutId(Bytes& b, uint32_t id)
{
  int n = id > 0xFFFFFF ? 4 : id > 0xFFFF ? 3 : id > 0xFF ? 2 : 1;
  for (int i = n - 1; i >= 0; --i)
    b.push_back(static_cast<uint8_t>(id >> (8 * i)));
}

void PutSize(Bytes& b, uint64_t size)
{
  int n = 1;
  while (n < 8 && size >= (uint64_t{1} << (7 * n)) - 1)
    ++n;
  const uint64_t v = (uint64_t{1} << (7 * n)) | size;
  for (int i = n - 1; i >= 0; --i)
    b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

Bytes El(uint32_t id, const Bytes& payload)
{
  Bytes b;
  PutId(b, id);
  PutSize(b, payload.size());
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}

Bytes Uint(uint32_t id, uint64_t v, int length = 0)
{
  Bytes p;
  int n = length;
  if (n == 0)
    for (n = 1; n < 8 && (v >> (8 * n)) != 0; ++n)
      ;
  for (int i = n - 1; i >= 0; --i)
    p.push_back(static_cast<uint8_t>(v >> (8 * i)));
  return El(id, p);
}

Bytes Float(uint32_t id, double v)
{
  uint64_t bits;
  std::memcpy(&bits, &v, sizeof bits);
  return Uint(id, bits, 8);
}

Bytes Text(uint32_t id, const std::string& s)
{
  return El(id, Bytes(s.begin(), s.end()));
}

Bytes Cat(std::initializer_list<Bytes> parts)
{
  Bytes b;
  for (const Bytes& p : parts)
    b.insert(b.end(), p.begin(), p.end());
  return b;
}

double Q(AVRational r)
{
  return r.den ? static_cast<double>(r.num) / r.den : 0.0;
}

// ------------------------------------------------------------------------------------------------ the picture
struct Planes
{
  int w{0}, h{0};
  std::vector<uint16_t> p[3]; // Y, Cb, Cr: 10 bits, 4:2:0
};

// the source sample (sx, sy) of the output sample (x, y) of a plane turned as an EXIF orientation says (1 to 8), the
// source being sw x sh
inline void Source(int o, int x, int y, int sw, int sh, int& sx, int& sy)
{
  switch (o)
  {
    case 2: // mirrored left to right
      sx = sw - 1 - x, sy = y;
      break;
    case 3: // half a turn
      sx = sw - 1 - x, sy = sh - 1 - y;
      break;
    case 4: // mirrored top to bottom
      sx = x, sy = sh - 1 - y;
      break;
    case 5: // mirrored along the diagonal from the top left
      sx = y, sy = x;
      break;
    case 6: // shown a quarter turn clockwise: the source's bottom left is the top left
      sx = y, sy = sh - 1 - x;
      break;
    case 7: // mirrored along the other diagonal
      sx = sw - 1 - y, sy = sh - 1 - x;
      break;
    case 8: // shown a quarter turn anticlockwise: the source's top right is the top left
      sx = sw - 1 - y, sy = x;
      break;
    default:
      sx = x, sy = y;
      break;
  }
}

void Turn(Planes& p, int o)
{
  if (o < 2 || o > 8)
    return;
  const bool swap = o >= 5;
  Planes out;
  out.w = swap ? p.h : p.w;
  out.h = swap ? p.w : p.h;
  for (int k = 0; k < 3; ++k)
  {
    const int sw = k ? p.w / 2 : p.w, sh = k ? p.h / 2 : p.h;
    const int w = k ? out.w / 2 : out.w, h = k ? out.h / 2 : out.h;
    out.p[k].resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
      {
        int sx, sy;
        Source(o, x, y, sw, sh, sx, sy);
        out.p[k][static_cast<size_t>(y) * w + x] = p.p[k][static_cast<size_t>(sy) * sw + sx];
      }
  }
  p = std::move(out);
}
} // unnamed namespace

Signal SignalOf(const AVFrame* frame)
{
  if (!frame)
    return Signal::NONE;
  if (frame->color_trc == AVCOL_TRC_SMPTE2084)
    return Signal::PQ;
  if (frame->color_trc == AVCOL_TRC_ARIB_STD_B67)
    return Signal::HLG;
  return Signal::NONE;
}

const char* SignalName(Signal signal)
{
  return signal == Signal::PQ ? "PQ" : signal == Signal::HLG ? "HLG" : "none";
}

bool Make(const AVFrame* frame,
          const Options& options,
          std::vector<uint8_t>& out,
          std::string& why,
          int* width,
          int* height)
{
  out.clear();
  if (SignalOf(frame) == Signal::NONE)
  {
    why = "the picture has no HDR signal";
    return false;
  }
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
  if (!desc ||
      (desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL)) ||
      desc->nb_components < 3)
  {
    why =
        std::string("a picture of ") + (desc ? desc->name : "an unknown format") + " is not Y'CbCr";
    return false;
  }

  // the crop (a grid's output size), on a reference of the frame
  std::unique_ptr<AVFrame, void (*)(AVFrame*)> ref(av_frame_clone(frame),
                                                   [](AVFrame* f) { av_frame_free(&f); });
  if (!ref || av_frame_apply_cropping(ref.get(), AV_FRAME_CROP_UNALIGNED) < 0)
  {
    why = "the picture could not be cropped";
    return false;
  }
  const int sw = ref->width, sh = ref->height;
  if (sw < 2 || sh < 2 || options.maxWidth < 2 || options.maxHeight < 2)
  {
    why = "a picture too small";
    return false;
  }

  // the size: that of the picture as it is seen (turned), made smaller to fit, never larger; even
  const bool swap = options.orientation >= 5 && options.orientation <= 8;
  const int vw = swap ? sh : sw, vh = swap ? sw : sh;
  double scale = std::min({1.0, static_cast<double>(options.maxWidth) / vw,
                           static_cast<double>(options.maxHeight) / vh});
  int ow = std::max(2, static_cast<int>(vw * scale) & ~1),
      oh = std::max(2, static_cast<int>(vh * scale) & ~1);
  if (scale >= 1.0)
  {
    ow = vw & ~1;
    oh = vh & ~1;
  }
  // (before the turn)
  const int tw = swap ? oh : ow, th = swap ? ow : oh;

  // Y'CbCr to Y'CbCr 4:2:0 at 10 bits, in the picture's own colour and range: nothing but the size and the depth
  SwsContext* sws = sws_getContext(
      sw, sh, static_cast<AVPixelFormat>(ref->format), tw, th, AV_PIX_FMT_YUV420P10LE,
      SWS_LANCZOS | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr, nullptr, nullptr);
  if (!sws)
  {
    why = std::string("no conversion from ") + desc->name;
    return false;
  }
  const bool fullRange = ref->color_range == AVCOL_RANGE_JPEG;
  {
    int *inv, *table, srcRange, dstRange, brightness, contrast, saturation;
    if (sws_getColorspaceDetails(sws, &inv, &srcRange, &table, &dstRange, &brightness, &contrast,
                                 &saturation) >= 0)
      sws_setColorspaceDetails(sws, inv, fullRange ? 1 : 0, table, fullRange ? 1 : 0, brightness,
                               contrast, saturation);
  }
  Planes p;
  p.w = tw;
  p.h = th;
  for (int k = 0; k < 3; ++k)
    p.p[k].resize(k ? static_cast<size_t>(tw / 2) * (th / 2) : static_cast<size_t>(tw) * th);
  uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(p.p[0].data()),
                     reinterpret_cast<uint8_t*>(p.p[1].data()),
                     reinterpret_cast<uint8_t*>(p.p[2].data()), nullptr};
  int dstStride[4] = {tw * 2, tw, tw, 0};
  const int rows = sws_scale(sws, ref->data, ref->linesize, 0, sh, dst, dstStride);
  sws_freeContext(sws);
  if (rows != th)
  {
    why = "the conversion did not make the picture";
    return false;
  }
  Turn(p, options.orientation);

  // ---------------------------------------------------------------------------------------------- the file
  const int fpsNum = std::max(1, options.fpsNum), fpsDen = std::max(1, options.fpsDen);
  const uint64_t frameNs = (uint64_t{2} * 1000000000 * fpsDen + fpsNum) / (uint64_t{2} * fpsNum);
  const int64_t hold = std::max<int64_t>(options.holdMs, 1);

  Bytes colour = Cat({Uint(MATRIX, ref->colorspace), Uint(RANGE, fullRange ? 2 : 1),
                      Uint(TRANSFER, ref->color_trc), Uint(PRIMARIES, ref->color_primaries)});
  if (const AVFrameSideData* sd =
          av_frame_get_side_data(ref.get(), AV_FRAME_DATA_CONTENT_LIGHT_LEVEL))
  {
    const auto* cll = reinterpret_cast<const AVContentLightMetadata*>(sd->data);
    colour = Cat({colour, Uint(MAX_CLL, cll->MaxCLL), Uint(MAX_FALL, cll->MaxFALL)});
  }
  if (const AVFrameSideData* sd =
          av_frame_get_side_data(ref.get(), AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
  {
    const auto* md = reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data);
    if (md->has_primaries && md->has_luminance)
    {
      Bytes m;
      const double xy[8] = {Q(md->display_primaries[0][0]), Q(md->display_primaries[0][1]),
                            Q(md->display_primaries[1][0]), Q(md->display_primaries[1][1]),
                            Q(md->display_primaries[2][0]), Q(md->display_primaries[2][1]),
                            Q(md->white_point[0]),          Q(md->white_point[1])};
      for (int i = 0; i < 8; ++i)
        m = Cat({m, Float(MASTERING_XY[i], xy[i])});
      m = Cat({m, Float(LUMINANCE_MAX, Q(md->max_luminance)),
               Float(LUMINANCE_MIN, Q(md->min_luminance))});
      colour = Cat({colour, El(MASTERING, m)});
    }
  }
  // the FourCC of yuv420p10le in FFmpeg's raw formats (libavcodec/raw.c: 'Y', '3', 11, 10)
  const Bytes fourcc = {'Y', '3', 11, 10};
  const Bytes video =
      El(VIDEO, Cat({Uint(PIXEL_WIDTH, p.w), Uint(PIXEL_HEIGHT, p.h), Uint(FLAG_INTERLACED, 2),
                     El(COLOUR_SPACE, fourcc), El(COLOUR, colour)}));
  const Bytes tracks =
      El(TRACKS, El(TRACK_ENTRY, Cat({Uint(TRACK_NUMBER, 1), Uint(TRACK_UID, 1),
                                      Uint(TRACK_TYPE, 1), Uint(FLAG_LACING, 0),
                                      Text(LANGUAGE, "und"), Text(CODEC_ID, "V_UNCOMPRESSED"),
                                      Uint(DEFAULT_DURATION, frameNs), video})));
  const Bytes info = El(
      INFO, Cat({Uint(TIMESTAMP_SCALE, 1000000), Text(MUXING_APP, "LibreELEC Hades"),
                 Text(WRITING_APP, "LibreELEC Hades"),
                 Float(DURATION, static_cast<double>(hold) + static_cast<double>(frameNs) / 1e6)}));
  Bytes picture;
  picture.reserve((p.p[0].size() + p.p[1].size() + p.p[2].size()) * 2 + 4);
  picture.push_back(0x81); // track 1
  picture.push_back(0x00); // at the cluster's time
  picture.push_back(0x00);
  picture.push_back(0x80); // a key frame
  for (int k = 0; k < 3; ++k)
    for (uint16_t v : p.p[k])
    {
      picture.push_back(static_cast<uint8_t>(v & 0xFF));
      picture.push_back(static_cast<uint8_t>(v >> 8));
    }
  const Bytes block = El(SIMPLE_BLOCK, picture);
  const Bytes c0 = El(CLUSTER, Cat({Uint(CLUSTER_TIMESTAMP, 0), block}));
  const Bytes c1 = El(CLUSTER, Cat({Uint(CLUSTER_TIMESTAMP, static_cast<uint64_t>(hold)), block}));
  // the cues: the position of each cluster from the start of the segment's data
  const uint64_t pos0 = info.size() + tracks.size(), pos1 = pos0 + c0.size();
  const Bytes cues = El(
      CUES,
      Cat({El(CUE_POINT, Cat({Uint(CUE_TIME, 0),
                              El(CUE_TRACK_POSITIONS,
                                 Cat({Uint(CUE_TRACK, 1), Uint(CUE_CLUSTER_POSITION, pos0, 8)}))})),
           El(CUE_POINT,
              Cat({Uint(CUE_TIME, static_cast<uint64_t>(hold)),
                   El(CUE_TRACK_POSITIONS,
                      Cat({Uint(CUE_TRACK, 1), Uint(CUE_CLUSTER_POSITION, pos1, 8)}))}))}));
  const Bytes header =
      El(EBML, Cat({Uint(EBML_VERSION, 1), Uint(EBML_READ_VERSION, 1), Uint(EBML_MAX_ID, 4),
                    Uint(EBML_MAX_SIZE, 8), Text(DOCTYPE, "matroska"), Uint(DOCTYPE_VERSION, 4),
                    Uint(DOCTYPE_READ_VERSION, 2)}));
  out = Cat({header, El(SEGMENT, Cat({info, tracks, c0, c1, cues}))});
  if (width)
    *width = p.w;
  if (height)
    *height = p.h;
  return true;
}
} // namespace KODI::PICTURES::HDRSTILL
