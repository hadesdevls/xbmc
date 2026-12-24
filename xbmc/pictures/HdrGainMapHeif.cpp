/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HdrGainMapHeif.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <utility>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/gain_map.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

namespace KODI::PICTURES::HDRGAINMAPHEIF
{
namespace
{
namespace M = GAINMAPMATH;

constexpr uint32_t FourCc(const char (&s)[5])
{
  return (static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(s[3]));
}

// ------------------------------------------------------------------------------------------- ISOBMFF
//! Big-endian reads within [pos, end): a read past the end sets !ok and gives 0
struct Bytes
{
  const uint8_t* p;
  size_t pos, end;
  bool ok{true};
  uint64_t Read(int n)
  {
    if (!ok || end - pos < static_cast<size_t>(n) || pos > end)
    {
      ok = false;
      return 0;
    }
    uint64_t v = 0;
    for (int i = 0; i < n; ++i)
      v = (v << 8) | p[pos++];
    return v;
  }
  void Skip(size_t n)
  {
    if (!ok || pos > end || end - pos < n)
      ok = false;
    else
      pos += n;
  }
};

struct Box
{
  uint32_t type{0};
  size_t start{0}, end{0}; //!< its payload
};

//! The box at pos (within [pos, end)), and pos after it; false at the end or where it does not fit
bool NextBox(const uint8_t* p, size_t& pos, size_t end, Box& box)
{
  if (pos >= end || end - pos < 8)
    return false;
  Bytes b{p, pos, end};
  uint64_t size = b.Read(4);
  box.type = static_cast<uint32_t>(b.Read(4));
  size_t header = 8;
  if (size == 1)
  {
    size = b.Read(8);
    header = 16;
  }
  else if (size == 0)
    size = end - pos;
  if (!b.ok || size < header || size > end - pos)
    return false;
  box.start = pos + header;
  box.end = pos + static_cast<size_t>(size);
  pos = box.end;
  return true;
}

void ReadColr(const uint8_t* p, const Box& box, ItemColour& colour)
{
  Bytes b{p, box.start, box.end};
  const uint32_t kind = static_cast<uint32_t>(b.Read(4));
  if (!b.ok)
    return;
  if (kind == FourCc("nclx"))
  {
    const int pri = static_cast<int>(b.Read(2)), trc = static_cast<int>(b.Read(2)),
              mat = static_cast<int>(b.Read(2));
    const bool full = (b.Read(1) & 0x80) != 0;
    if (b.ok && !colour.nclx)
    {
      colour.nclx = true;
      colour.primaries = pri, colour.transfer = trc, colour.matrix = mat, colour.full = full;
    }
  }
  else if ((kind == FourCc("prof") || kind == FourCc("rICC")) && colour.icc.empty())
    colour.icc.assign(p + b.pos, p + box.end);
}

// ------------------------------------------------------------------------------------------- ICC
double S15(const uint8_t* p)
{
  const int32_t v = static_cast<int32_t>((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                                         (static_cast<uint32_t>(p[2]) << 8) | p[3]);
  return v / 65536.0;
}

// ------------------------------------------------------------------------------------------- FFmpeg
struct Memory
{
  const uint8_t* data;
  size_t size;
  size_t pos;
};

int ReadMemory(void* opaque, uint8_t* buf, int size)
{
  auto* m = static_cast<Memory*>(opaque);
  const size_t n = std::min(static_cast<size_t>(std::max(size, 0)), m->size - m->pos);
  if (n == 0)
    return AVERROR_EOF;
  std::memcpy(buf, m->data + m->pos, n);
  m->pos += n;
  return static_cast<int>(n);
}

int64_t SeekMemory(void* opaque, int64_t offset, int whence)
{
  auto* m = static_cast<Memory*>(opaque);
  if (whence == AVSEEK_SIZE)
    return static_cast<int64_t>(m->size);
  int64_t to = offset;
  if ((whence & ~AVSEEK_FORCE) == SEEK_CUR)
    to += static_cast<int64_t>(m->pos);
  else if ((whence & ~AVSEEK_FORCE) == SEEK_END)
    to += static_cast<int64_t>(m->size);
  if (to < 0 || to > static_cast<int64_t>(m->size))
    return -1;
  m->pos = static_cast<size_t>(to);
  return to;
}

//! A file opened by FFmpeg from memory
class CInput
{
public:
  CInput(const uint8_t* data, size_t size, const char* format) : m_memory{data, size, 0}
  {
    constexpr int BUFFER = 64 * 1024;
    auto* buffer = static_cast<unsigned char*>(av_malloc(BUFFER));
    m_io = buffer ? avio_alloc_context(buffer, BUFFER, 0, &m_memory, ReadMemory, nullptr, SeekMemory)
                  : nullptr;
    if (!m_io)
    {
      av_free(buffer);
      return;
    }
    m_fc = avformat_alloc_context();
    if (!m_fc)
      return;
    m_fc->pb = m_io;
    if (avformat_open_input(&m_fc, nullptr, av_find_input_format(format), nullptr) != 0)
      m_fc = nullptr; // (freed by avformat_open_input on failure)
  }
  ~CInput()
  {
    if (m_fc)
      avformat_close_input(&m_fc);
    if (m_io)
    {
      av_freep(&m_io->buffer);
      avio_context_free(&m_io);
    }
  }
  CInput(const CInput&) = delete;
  CInput& operator=(const CInput&) = delete;
  AVFormatContext* Get() const { return m_fc; }

private:
  Memory m_memory;
  AVIOContext* m_io{nullptr};
  AVFormatContext* m_fc{nullptr};
};

using FramePtr = std::unique_ptr<AVFrame, void (*)(AVFrame*)>;
FramePtr NewFrame()
{
  return FramePtr(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
}

//! The item id of an entry of a group (a stream or a group of its own: HEIF gives each its item's id)
int64_t EntryId(const AVStreamGroupEntry* e)
{
  return e->type == AV_STREAM_GROUP_ENTRY_STREAM ? e->stream->id : e->stream_group->id;
}

const AVPacketSideData* EntrySideData(const AVStreamGroupEntry* e, AVPacketSideDataType type)
{
  if (e->type == AV_STREAM_GROUP_ENTRY_STREAM)
    return av_packet_side_data_get(e->stream->codecpar->coded_side_data,
                                   e->stream->codecpar->nb_coded_side_data, type);
  return av_packet_side_data_get(e->stream_group->coded_side_data, e->stream_group->nb_coded_side_data,
                                 type);
}

bool EntryIsDefault(const AVStreamGroupEntry* e)
{
  return e->type == AV_STREAM_GROUP_ENTRY_STREAM ? (e->stream->disposition & AV_DISPOSITION_DEFAULT) != 0
                                                 : (e->stream_group->disposition & AV_DISPOSITION_DEFAULT) != 0;
}

struct Found
{
  const AVStreamGroup* group{nullptr};
  const AVStreamGroupEntry* base{nullptr};
  const AVStreamGroupEntry* map{nullptr};
  M::Params params;
};

double Q(AVRational r)
{
  return r.den ? static_cast<double>(r.num) / r.den : 0.0;
}

//! The gain map of ISO 21496-1 of the file's picture: a group of FFmpeg made of a 'tmap' item (not of Apple's
//! auxiliary picture: its id is then that of its map), its two entries, the parameters on its map; where the group
//! or its base is the file's picture
bool FindGainMap(const AVFormatContext* fc, const std::vector<std::pair<uint32_t, uint32_t>>& types, Found& out)
{
  for (unsigned int i = 0; i < fc->nb_stream_groups; ++i)
  {
    const AVStreamGroup* g = fc->stream_groups[i];
    if (g->type != AV_STREAM_GROUP_PARAMS_GAIN_MAP || g->nb_entries != 2 || !g->params.layered_video)
      continue;
    const bool tmap = std::any_of(types.begin(), types.end(), [g](const auto& t)
                                  { return t.first == g->id && t.second == FourCc("tmap"); });
    const unsigned int el = g->params.layered_video->el_index;
    if (!tmap || el > 1)
      continue;
    const AVStreamGroupEntry* base = g->entries[1 - el];
    const AVStreamGroupEntry* map = g->entries[el];
    if (EntryId(base) == g->id || EntryId(map) == g->id)
      continue;
    if (!(g->disposition & AV_DISPOSITION_DEFAULT) && !EntryIsDefault(base))
      continue;
    const AVPacketSideData* sd = EntrySideData(map, AV_PKT_DATA_GAIN_MAP_PARAMS);
    if (!sd || sd->size < sizeof(AVGainMapParams))
      continue;
    const auto* gp = reinterpret_cast<const AVGainMapParams*>(sd->data);
    M::Params p;
    p.baseHeadroom = Q(gp->base_hdr_headroom);
    p.alternateHeadroom = Q(gp->alternate_hdr_headroom);
    p.useBaseColourSpace = gp->use_base_color_space != 0;
    for (int c = 0; c < 3; ++c)
    {
      const auto& ch = gp->channels[c < static_cast<int>(gp->nb_channels) ? c : 0];
      p.channel[c].min = Q(ch.gain_map_min);
      p.channel[c].max = Q(ch.gain_map_max);
      p.channel[c].gamma = Q(ch.gamma);
      p.channel[c].baseOffset = Q(ch.base_offset);
      p.channel[c].alternateOffset = Q(ch.alternate_offset);
    }
    if (!M::Valid(p))
      continue;
    out = {g, base, map, p};
    return true;
  }
  return false;
}

//! EXIF orientation (1 to 8) of a display matrix, 0 where it is none of them
int Orientation(const AVPacketSideData* sd)
{
  if (!sd || sd->size < 9 * sizeof(int32_t))
    return 0;
  int32_t m[9];
  std::memcpy(m, sd->data, sizeof(m));
  const bool flipped = static_cast<int64_t>(m[0]) * m[4] - static_cast<int64_t>(m[1]) * m[3] < 0;
  if (flipped)
    av_display_matrix_flip(m, 1, 0);
  const double rotation = av_display_rotation_get(m);
  if (std::isnan(rotation))
    return 0;
  constexpr int ORIENTATIONS[2][4] = {{1, 8, 3, 6}, {2, 7, 4, 5}};
  const int turns = (static_cast<int>(std::lround(rotation / 90.0)) % 4 + 4) % 4;
  return ORIENTATIONS[flipped ? 1 : 0][turns];
}

//! Every packet of the file, by stream
class CPackets
{
public:
  explicit CPackets(AVFormatContext* fc)
  {
    AVPacket* pkt = av_packet_alloc();
    while (pkt && av_read_frame(fc, pkt) >= 0)
    {
      if (!m_packets.count(pkt->stream_index))
        m_packets[pkt->stream_index] = av_packet_clone(pkt);
      av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
  }
  ~CPackets()
  {
    for (auto& [index, pkt] : m_packets)
      av_packet_free(&pkt);
  }
  CPackets(const CPackets&) = delete;
  CPackets& operator=(const CPackets&) = delete;
  const AVPacket* Of(int index) const
  {
    const auto it = m_packets.find(index);
    return it == m_packets.end() ? nullptr : it->second;
  }

private:
  std::map<int, AVPacket*> m_packets;
};

FramePtr DecodeStream(const AVStream* st, const CPackets& packets)
{
  FramePtr frame = NewFrame();
  const AVPacket* pkt = packets.Of(st->index);
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  if (!frame || !pkt || !codec)
    return FramePtr(nullptr, [](AVFrame*) {});
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  const bool decoded = ctx && avcodec_parameters_to_context(ctx, st->codecpar) >= 0 &&
                       avcodec_open2(ctx, codec, nullptr) >= 0 && avcodec_send_packet(ctx, pkt) >= 0 &&
                       avcodec_send_packet(ctx, nullptr) >= 0 && avcodec_receive_frame(ctx, frame.get()) >= 0;
  avcodec_free_context(&ctx);
  if (!decoded)
    frame.reset();
  return frame;
}

//! The tiles of a grid decoded and placed on a canvas of their format, cropped to the grid's size (as CFFmpegImage
//! makes it); offsets must fall on the chroma's samples
FramePtr DecodeGrid(const AVStreamGroup* g, const CPackets& packets, std::string& why)
{
  FramePtr none(nullptr, [](AVFrame*) {});
  const AVStreamGroupTileGrid* grid = g->params.tile_grid;
  if (!grid || grid->nb_tiles == 0 || grid->coded_width <= 0 || grid->coded_height <= 0 ||
      grid->horizontal_offset < 0 || grid->vertical_offset < 0 || grid->width <= 0 || grid->height <= 0 ||
      grid->width > grid->coded_width - grid->horizontal_offset ||
      grid->height > grid->coded_height - grid->vertical_offset ||
      static_cast<int64_t>(grid->coded_width) * grid->coded_height > MAX_PIXELS * 2)
  {
    why = "a grid of a size it cannot be";
    return none;
  }
  FramePtr canvas = NewFrame();
  const AVPixFmtDescriptor* desc = nullptr;
  for (unsigned int i = 0; i < grid->nb_tiles; ++i)
  {
    if (grid->offsets[i].idx >= g->nb_entries ||
        g->entries[grid->offsets[i].idx]->type != AV_STREAM_GROUP_ENTRY_STREAM)
    {
      why = "a tile of the grid that is not a stream";
      return none;
    }
    FramePtr tile = DecodeStream(g->entries[grid->offsets[i].idx]->stream, packets);
    if (!tile)
    {
      why = "a tile of the grid could not be decoded";
      return none;
    }
    if (!canvas->data[0])
    {
      canvas->format = tile->format;
      canvas->width = grid->coded_width;
      canvas->height = grid->coded_height;
      canvas->color_range = tile->color_range;
      canvas->color_primaries = tile->color_primaries;
      canvas->color_trc = tile->color_trc;
      canvas->colorspace = tile->colorspace;
      canvas->chroma_location = tile->chroma_location;
      desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(tile->format));
      if (!desc || (desc->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM)) ||
          av_frame_get_buffer(canvas.get(), 0) < 0)
      {
        why = "no canvas for the grid";
        return none;
      }
      // black where no tile is (Y' and R'G'B' 0; chroma at its middle)
      for (int k = 0; k < desc->nb_components && k < 4; ++k)
      {
        const int plane = desc->comp[k].plane;
        const bool chroma = !(desc->flags & AV_PIX_FMT_FLAG_RGB) && (k == 1 || k == 2);
        const int ph = k == 1 || k == 2 ? AV_CEIL_RSHIFT(canvas->height, desc->log2_chroma_h) : canvas->height;
        const int pw = k == 1 || k == 2 ? AV_CEIL_RSHIFT(canvas->width, desc->log2_chroma_w) : canvas->width;
        const int depth = desc->comp[k].depth;
        const uint32_t v = chroma ? (1u << (depth - 1)) : 0u;
        for (int y = 0; y < ph; ++y)
          for (int x = 0; x < pw; ++x)
          {
            uint8_t* row = canvas->data[plane] + static_cast<ptrdiff_t>(y) * canvas->linesize[plane];
            if (desc->comp[k].step == 1)
              row[x] = static_cast<uint8_t>(v);
            else
              reinterpret_cast<uint16_t*>(row)[x] = static_cast<uint16_t>(v);
          }
      }
    }
    if (tile->format != canvas->format)
    {
      why = "tiles of the grid of different formats";
      return none;
    }
    const int ox = grid->offsets[i].horizontal, oy = grid->offsets[i].vertical;
    if (ox < 0 || oy < 0 || ox >= canvas->width || oy >= canvas->height ||
        (ox & ((1 << desc->log2_chroma_w) - 1)) || (oy & ((1 << desc->log2_chroma_h) - 1)))
    {
      why = "a tile placed where it cannot be";
      return none;
    }
    const int bytes = desc->comp[0].step;
    for (int k = 0; k < desc->nb_components && k < 4; ++k)
    {
      const int plane = desc->comp[k].plane;
      const bool sub = !(desc->flags & AV_PIX_FMT_FLAG_RGB) && (k == 1 || k == 2);
      const int sx = sub ? desc->log2_chroma_w : 0, sy = sub ? desc->log2_chroma_h : 0;
      const int cw = AV_CEIL_RSHIFT(canvas->width, sx), ch = AV_CEIL_RSHIFT(canvas->height, sy);
      const int tw = AV_CEIL_RSHIFT(tile->width, sx), th = AV_CEIL_RSHIFT(tile->height, sy);
      const int px = ox >> sx, py = oy >> sy;
      const int w = std::min(tw, cw - px), h = std::min(th, ch - py);
      for (int y = 0; y < h; ++y)
        std::memcpy(canvas->data[plane] + static_cast<ptrdiff_t>(py + y) * canvas->linesize[plane] + px * bytes,
                    tile->data[plane] + static_cast<ptrdiff_t>(y) * tile->linesize[plane],
                    static_cast<size_t>(w) * bytes);
    }
  }
  canvas->crop_left = grid->horizontal_offset;
  canvas->crop_top = grid->vertical_offset;
  canvas->crop_right = grid->coded_width - grid->width - grid->horizontal_offset;
  canvas->crop_bottom = grid->coded_height - grid->height - grid->vertical_offset;
  if (av_frame_apply_cropping(canvas.get(), AV_FRAME_CROP_UNALIGNED) < 0)
  {
    why = "the grid could not be cropped";
    return none;
  }
  return canvas;
}

FramePtr DecodeEntry(const AVStreamGroupEntry* e, const CPackets& packets, std::string& why)
{
  if (e->type == AV_STREAM_GROUP_ENTRY_STREAM)
  {
    FramePtr f = DecodeStream(e->stream, packets);
    if (!f)
      why = "a picture could not be decoded";
    return f;
  }
  if (e->stream_group->type == AV_STREAM_GROUP_PARAMS_TILE_GRID)
    return DecodeGrid(e->stream_group, packets, why);
  why = "a picture of a kind it does not read";
  return FramePtr(nullptr, [](AVFrame*) {});
}

// ------------------------------------------------------------------------------------------- reading pictures
//! The planes of a decoded picture read as R'G'B' (0 to 1), its chroma made full size (linear between samples)
class CPlanes
{
public:
  bool Set(const AVFrame* f, const ItemColour& colour, bool useNclx, std::string& why)
  {
    m_f = f;
    m_desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format));
    if (!m_desc || (m_desc->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM |
                                      AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_FLOAT)))
    {
      why = std::string("a picture of ") + (m_desc ? m_desc->name : "an unknown format");
      return false;
    }
    m_gray = m_desc->nb_components < 3;
    m_rgb = (m_desc->flags & AV_PIX_FMT_FLAG_RGB) != 0;
    if (m_rgb && !(m_desc->flags & AV_PIX_FMT_FLAG_PLANAR))
    {
      why = std::string("a picture of packed ") + m_desc->name;
      return false;
    }
    for (int k = 0; k < (m_gray ? 1 : 3); ++k)
    {
      if (m_desc->comp[k].shift || m_desc->comp[k].offset || m_desc->comp[k].depth > 16 ||
          (m_desc->comp[k].step != 1 && m_desc->comp[k].step != 2))
      {
        why = std::string("a picture of ") + m_desc->name;
        return false;
      }
    }
    m_depth = m_desc->comp[0].depth;
    m_sx = m_gray || m_rgb ? 0 : m_desc->log2_chroma_w;
    m_sy = m_gray || m_rgb ? 0 : m_desc->log2_chroma_h;
    const int matrix = useNclx ? colour.matrix : static_cast<int>(f->colorspace);
    m_full = useNclx ? colour.full : f->color_range == AVCOL_RANGE_JPEG;
    M::Primaries p = M::BT709;
    M::PrimariesOf(useNclx ? colour.primaries : static_cast<int>(f->color_primaries), p);
    if (m_rgb)
      m_matrix.kind = M::YCbCr::Kind::IDENTITY;
    else if (!m_gray && !M::YCbCrOf(matrix, p, m_matrix))
    {
      why = "a picture of Y'CbCr " + std::to_string(matrix) + ", that it does not read";
      return false;
    }
    if (m_rgb)
      m_full = useNclx ? colour.full || colour.matrix == 0 : true;
    // where the chroma samples are, against the luma's (H.273 chroma_sample_loc_type; unsaid: in the middle)
    const AVChromaLocation loc = f->chroma_location;
    m_cositedX = loc == AVCHROMA_LOC_LEFT || loc == AVCHROMA_LOC_TOPLEFT || loc == AVCHROMA_LOC_BOTTOMLEFT;
    m_cositedY = loc == AVCHROMA_LOC_TOPLEFT || loc == AVCHROMA_LOC_TOP;
    return true;
  }
  int Width() const { return m_f->width; }
  int Height() const { return m_f->height; }
  std::string Name() const
  {
    return std::string(m_desc->name) + (m_full ? " full range" : " limited range");
  }

  //! R'G'B' (0 to 1) at a position of the picture's luma (a pixel's centre is at x + 0.5)
  void At(float fx, float fy, float rgb[3]) const
  {
    const float y = Sample(0, fx, fy, 0, 0);
    if (m_gray)
    {
      rgb[0] = rgb[1] = rgb[2] = std::clamp(M::Normalize(y, m_depth, m_full, false), 0.0f, 1.0f);
      return;
    }
    float cx = fx, cy = fy;
    if (m_sx)
      cx = m_cositedX ? fx / (1 << m_sx) : (fx + 0.5f) / (1 << m_sx) - 0.5f;
    if (m_sy)
      cy = m_cositedY ? fy / (1 << m_sy) : (fy + 0.5f) / (1 << m_sy) - 0.5f;
    const float cb = Sample(1, cx, cy, m_sx, m_sy), cr = Sample(2, cx, cy, m_sx, m_sy);
    const bool identity = m_matrix.kind == M::YCbCr::Kind::IDENTITY;
    M::ToRgb(m_matrix, M::Normalize(y, m_depth, m_full, false), M::Normalize(cb, m_depth, m_full, !identity),
             M::Normalize(cr, m_depth, m_full, !identity), rgb);
  }

private:
  float Code(int k, int x, int y) const
  {
    const int plane = m_desc->comp[k].plane;
    const uint8_t* row = m_f->data[plane] + static_cast<ptrdiff_t>(y) * m_f->linesize[plane];
    return m_desc->comp[k].step == 1 ? static_cast<float>(row[x])
                                     : static_cast<float>(reinterpret_cast<const uint16_t*>(row)[x]);
  }
  // a component at a position of its own plane, linear between its four nearest samples
  float Sample(int k, float fx, float fy, int sx, int sy) const
  {
    const int w = AV_CEIL_RSHIFT(m_f->width, sx), h = AV_CEIL_RSHIFT(m_f->height, sy);
    const float x = std::clamp(fx, 0.0f, static_cast<float>(w - 1));
    const float y = std::clamp(fy, 0.0f, static_cast<float>(h - 1));
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float ax = x - static_cast<float>(x0), ay = y - static_cast<float>(y0);
    if (ax == 0.0f && ay == 0.0f)
      return Code(k, x0, y0);
    const float top = Code(k, x0, y0) + (Code(k, x1, y0) - Code(k, x0, y0)) * ax;
    const float bottom = Code(k, x0, y1) + (Code(k, x1, y1) - Code(k, x0, y1)) * ax;
    return top + (bottom - top) * ay;
  }

  const AVFrame* m_f{nullptr};
  const AVPixFmtDescriptor* m_desc{nullptr};
  bool m_gray{false}, m_rgb{false}, m_full{false}, m_cositedX{false}, m_cositedY{false};
  int m_depth{8}, m_sx{0}, m_sy{0};
  M::YCbCr m_matrix;
};

const char* TransferName(M::Transfer t)
{
  switch (t)
  {
    case M::Transfer::BT709:
      return "BT.709";
    case M::Transfer::SRGB:
      return "sRGB";
    case M::Transfer::GAMMA22:
      return "gamma 2.2";
    case M::Transfer::GAMMA28:
      return "gamma 2.8";
    case M::Transfer::SMPTE240:
      return "SMPTE 240M";
    case M::Transfer::LINEAR:
      return "linear";
    case M::Transfer::PQ:
      return "PQ";
    case M::Transfer::HLG:
      return "HLG";
  }
  return "?";
}

std::string PrimariesName(const M::Primaries& p)
{
  if (M::Same(p, M::BT709))
    return "BT.709";
  if (M::Same(p, M::BT2020))
    return "BT.2020";
  if (M::Same(p, M::DISPLAY_P3))
    return "Display P3";
  char s[96];
  std::snprintf(s, sizeof(s), "R %.3f,%.3f G %.3f,%.3f B %.3f,%.3f W %.4f,%.4f", p.rx, p.ry, p.gx, p.gy, p.bx,
                p.by, p.wx, p.wy);
  return s;
}
} // unnamed namespace

// ------------------------------------------------------------------------------------------- the items
bool ReadItems(const uint8_t* data,
               size_t size,
               uint32_t colourOf,
               std::vector<std::pair<uint32_t, uint32_t>>& types,
               ItemColour& colour)
{
  types.clear();
  colour = ItemColour{};
  if (!data)
    return false;
  size_t pos = 0;
  Box box, meta;
  bool found = false;
  while (NextBox(data, pos, size, box))
    if (box.type == FourCc("meta"))
    {
      meta = box;
      found = true;
      break;
    }
  if (!found || meta.end - meta.start < 4)
    return false;
  std::vector<Box> properties;
  // the associations of the item asked for
  std::vector<uint32_t> associated;
  pos = meta.start + 4; // (its version and flags)
  while (NextBox(data, pos, meta.end, box))
  {
    if (box.type == FourCc("iinf"))
    {
      Bytes b{data, box.start, box.end};
      const int version = static_cast<int>(b.Read(1));
      b.Skip(3);
      const uint64_t count = b.Read(version == 0 ? 2 : 4);
      if (!b.ok)
        return false;
      size_t at = b.pos;
      Box infe;
      for (uint64_t i = 0; i < count && NextBox(data, at, box.end, infe); ++i)
      {
        if (infe.type != FourCc("infe"))
          continue;
        Bytes e{data, infe.start, infe.end};
        const int v = static_cast<int>(e.Read(1));
        e.Skip(3);
        if (v < 2)
          continue;
        const uint32_t id = static_cast<uint32_t>(e.Read(v == 2 ? 2 : 4));
        e.Skip(2); // item_protection_index
        const uint32_t type = static_cast<uint32_t>(e.Read(4));
        if (e.ok)
          types.emplace_back(id, type);
      }
    }
    else if (box.type == FourCc("iprp"))
    {
      size_t at = box.start;
      Box inner;
      while (NextBox(data, at, box.end, inner))
      {
        if (inner.type == FourCc("ipco"))
        {
          size_t p = inner.start;
          Box property;
          while (properties.size() < 4096 && NextBox(data, p, inner.end, property))
            properties.push_back(property);
        }
        else if (inner.type == FourCc("ipma"))
        {
          Bytes b{data, inner.start, inner.end};
          const int version = static_cast<int>(b.Read(1));
          const uint32_t flags = static_cast<uint32_t>(b.Read(3));
          const uint64_t count = b.Read(4);
          for (uint64_t i = 0; i < count && b.ok; ++i)
          {
            const uint32_t id = static_cast<uint32_t>(b.Read(version < 1 ? 2 : 4));
            const int n = static_cast<int>(b.Read(1));
            for (int k = 0; k < n && b.ok; ++k)
            {
              const uint32_t v = static_cast<uint32_t>(b.Read((flags & 1) ? 2 : 1));
              const uint32_t index = v & ((flags & 1) ? 0x7fff : 0x7f);
              if (b.ok && id == colourOf && index > 0)
                associated.push_back(index);
            }
          }
        }
      }
    }
  }
  for (const uint32_t index : associated)
    if (index <= properties.size() && properties[index - 1].type == FourCc("colr"))
      ReadColr(data, properties[index - 1], colour);
  return true;
}

bool IccColour(const uint8_t* icc, size_t size, M::Primaries& p, M::Transfer& t)
{
  if (!icc || size < 132)
    return false;
  Bytes h{icc, 0, size};
  const uint64_t length = h.Read(4);
  h.Skip(12);
  const uint32_t space = static_cast<uint32_t>(h.Read(4)), pcs = static_cast<uint32_t>(h.Read(4));
  if (!h.ok || length > size || space != FourCc("RGB ") || pcs != FourCc("XYZ "))
    return false;
  Bytes tags{icc, 128, size};
  const uint64_t count = tags.Read(4);
  const uint8_t* xyz[3] = {nullptr, nullptr, nullptr};
  const uint8_t* trc[3] = {nullptr, nullptr, nullptr};
  size_t trcSize[3] = {0, 0, 0};
  for (uint64_t i = 0; i < count && i < 256 && tags.ok; ++i)
  {
    const uint32_t sig = static_cast<uint32_t>(tags.Read(4));
    const uint64_t offset = tags.Read(4), n = tags.Read(4);
    if (!tags.ok || offset > size || n > size - offset || n < 12)
      continue;
    const uint8_t* at = icc + offset;
    const uint32_t type = (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
                          (static_cast<uint32_t>(at[2]) << 8) | at[3];
    const uint32_t xyzSig[3] = {FourCc("rXYZ"), FourCc("gXYZ"), FourCc("bXYZ")};
    const uint32_t trcSig[3] = {FourCc("rTRC"), FourCc("gTRC"), FourCc("bTRC")};
    for (int c = 0; c < 3; ++c)
    {
      if (sig == xyzSig[c] && type == FourCc("XYZ ") && n >= 20)
        xyz[c] = at + 8;
      if (sig == trcSig[c])
        trc[c] = at, trcSize[c] = static_cast<size_t>(n);
    }
  }
  if (!xyz[0] || !xyz[1] || !xyz[2] || !trc[0] || !trc[1] || !trc[2])
    return false;
  // the colorants, adapted to D50 (ICC.1): those of each known set, adapted with Bradford, to 0.003
  const M::Primaries known[] = {M::BT709, M::DISPLAY_P3, M::BT2020};
  bool matched = false;
  for (const M::Primaries& k : known)
  {
    const M::Matrix m = M::Multiply(M::Adapt(k.wx, k.wy, 0.3457, 0.3585), M::RgbToXyz(k));
    bool same = true;
    for (int c = 0; c < 3 && same; ++c)
      for (int i = 0; i < 3 && same; ++i)
        same = std::abs(S15(xyz[c] + 4 * i) - m[i][c]) <= 0.003;
    if (same)
    {
      p = k;
      matched = true;
      break;
    }
  }
  if (!matched)
    return false;
  // the three curves alike, and one of sRGB (parametric, type 3), a gamma or linear
  for (int c = 1; c < 3; ++c)
    if (trcSize[c] != trcSize[0] || std::memcmp(trc[c], trc[0], trcSize[0]) != 0)
      return false;
  Bytes b{trc[0], 0, trcSize[0]};
  const uint32_t type = static_cast<uint32_t>(b.Read(4));
  b.Skip(4);
  if (type == FourCc("curv"))
  {
    const uint64_t n = b.Read(4);
    if (!b.ok)
      return false;
    if (n == 0)
    {
      t = M::Transfer::LINEAR;
      return true;
    }
    if (n == 1)
    {
      const double gamma = b.Read(2) / 256.0;
      if (!b.ok)
        return false;
      if (std::abs(gamma - 1.0) < 0.01)
        t = M::Transfer::LINEAR;
      else if (std::abs(gamma - 2.2) < 0.01)
        t = M::Transfer::GAMMA22;
      else
        return false;
      return true;
    }
    return false;
  }
  if (type == FourCc("para"))
  {
    const int function = static_cast<int>(b.Read(2));
    b.Skip(2);
    double v[7] = {};
    const int counts[5] = {1, 3, 4, 5, 7};
    if (!b.ok || function < 0 || function > 4)
      return false;
    for (int i = 0; i < counts[function]; ++i)
    {
      const uint64_t raw = b.Read(4);
      v[i] = static_cast<int32_t>(static_cast<uint32_t>(raw)) / 65536.0;
    }
    if (!b.ok)
      return false;
    // sRGB: Y = (aX + b)^g where X >= d, else cX; g 2.4, a 1/1.055, b 0.055/1.055, c 1/12.92, d 0.04045
    if (function == 3 && std::abs(v[0] - 2.4) < 0.002 && std::abs(v[1] - 1 / 1.055) < 0.002 &&
        std::abs(v[2] - 0.055 / 1.055) < 0.002 && std::abs(v[3] - 1 / 12.92) < 0.002 &&
        std::abs(v[4] - 0.04045) < 0.002)
    {
      t = M::Transfer::SRGB;
      return true;
    }
    if (function == 0 && std::abs(v[0] - 2.2) < 0.01)
    {
      t = M::Transfer::GAMMA22;
      return true;
    }
    if (function == 0 && std::abs(v[0] - 1.0) < 0.01)
    {
      t = M::Transfer::LINEAR;
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------------------- what a file says
Facts Inspect(const uint8_t* data, size_t size, const char* format)
{
  Facts facts;
  std::vector<std::pair<uint32_t, uint32_t>> types;
  ItemColour unused;
  ReadItems(data, size, 0, types, unused);
  facts.tmapItem = std::any_of(types.begin(), types.end(),
                               [](const auto& t) { return t.second == FourCc("tmap"); });
  if (!facts.tmapItem)
    return facts;
  CInput input(data, size, format);
  Found found;
  if (input.Get() && FindGainMap(input.Get(), types, found))
  {
    facts.gainMap = true;
    facts.params = found.params;
  }
  return facts;
}

HDRSTILL::Signal SignalFor(const Facts& facts, bool hdr10Out, HDRSTILL::Signal baseSignal)
{
  if (facts.gainMap && hdr10Out)
    return HDRSTILL::Signal::PQ;
  if (facts.BaseHdr())
    return HDRSTILL::Signal::NONE;
  return baseSignal;
}

// ------------------------------------------------------------------------------------------- the rendition
AVFrame* Render(const uint8_t* data,
                size_t size,
                const char* format,
                double headroom,
                Target target,
                std::string& why,
                Made* made)
{
  std::vector<std::pair<uint32_t, uint32_t>> types;
  ItemColour unused;
  if (!data || !ReadItems(data, size, 0, types, unused))
  {
    why = "no items in the file";
    return nullptr;
  }
  CInput input(data, size, format);
  Found found;
  if (!input.Get() || !FindGainMap(input.Get(), types, found))
  {
    why = "no gain map of ISO 21496-1 that FFmpeg reads";
    return nullptr;
  }
  // the colour of the base and of the map as their items say, and of the 'tmap' (its alternate's primaries)
  ItemColour baseColour, mapColour, tmapColour;
  ReadItems(data, size, static_cast<uint32_t>(EntryId(found.base)), types, baseColour);
  ReadItems(data, size, static_cast<uint32_t>(EntryId(found.map)), types, mapColour);
  ReadItems(data, size, static_cast<uint32_t>(found.group->id), types, tmapColour);

  CPackets packets(input.Get());
  FramePtr base = DecodeEntry(found.base, packets, why);
  if (!base)
    return nullptr;
  FramePtr map = DecodeEntry(found.map, packets, why);
  if (!map)
    return nullptr;
  const int width = base->width, height = base->height;
  if (width < 2 || height < 2 || static_cast<int64_t>(width) * height > MAX_PIXELS || map->width < 1 ||
      map->height < 1)
  {
    why = "a picture of " + std::to_string(width) + "x" + std::to_string(height) + " (made up to " +
          std::to_string(MAX_PIXELS) + " pixels)";
    return nullptr;
  }

  // the base's colour: its nclx, else its ICC profile (where it is one of a known set), else what its coding says
  M::Primaries basePrimaries = M::BT709;
  M::Transfer baseTransfer = M::Transfer::SRGB;
  if (baseColour.nclx)
  {
    if (!M::PrimariesOf(baseColour.primaries, basePrimaries) ||
        !M::TransferOf(baseColour.transfer, baseTransfer))
    {
      why = "a base of primaries " + std::to_string(baseColour.primaries) + " and transfer " +
            std::to_string(baseColour.transfer) + ", that it does not read";
      return nullptr;
    }
  }
  else if (!baseColour.icc.empty())
  {
    if (!IccColour(baseColour.icc.data(), baseColour.icc.size(), basePrimaries, baseTransfer))
    {
      why = "a base of an ICC profile that is none of BT.709, Display P3 and BT.2020 of sRGB, a gamma or linear";
      return nullptr;
    }
  }
  else if (!M::PrimariesOf(base->color_primaries, basePrimaries) || !M::TransferOf(base->color_trc, baseTransfer))
  {
    why = "a base of primaries " + std::to_string(base->color_primaries) + " and transfer " +
          std::to_string(base->color_trc) + ", that it does not read";
    return nullptr;
  }
  CPlanes basePlanes, mapPlanes;
  if (!basePlanes.Set(base.get(), baseColour, baseColour.nclx, why) ||
      !mapPlanes.Set(map.get(), mapColour, mapColour.nclx, why))
    return nullptr;

  // the primaries the gain map is applied in: the base's, or the alternate's where it says them
  M::Primaries math = basePrimaries;
  if (!found.params.useBaseColourSpace && tmapColour.nclx && tmapColour.primaries != 2 &&
      !M::PrimariesOf(tmapColour.primaries, math))
  {
    why = "an alternate of primaries " + std::to_string(tmapColour.primaries) + ", that it does not read";
    return nullptr;
  }
  const float weight = static_cast<float>(M::Weight(found.params, headroom));

  FramePtr out = NewFrame();
  if (!out)
  {
    why = "no memory for the picture";
    return nullptr;
  }
  out->width = width;
  out->height = height;
  if (target == Target::PQ)
  {
    out->format = AV_PIX_FMT_YUV444P16;
    out->color_range = AVCOL_RANGE_MPEG;
    out->color_primaries = AVCOL_PRI_BT2020;
    out->color_trc = AVCOL_TRC_SMPTE2084;
    out->colorspace = AVCOL_SPC_BT2020_NCL;
  }
  else
  {
    out->format = AV_PIX_FMT_RGB24;
    out->color_range = AVCOL_RANGE_JPEG;
    out->color_primaries = AVCOL_PRI_BT709;
    out->color_trc = AVCOL_TRC_IEC61966_2_1;
    out->colorspace = AVCOL_SPC_RGB;
  }
  if (av_frame_get_buffer(out.get(), 0) < 0)
  {
    why = "no memory for the picture";
    return nullptr;
  }

  // the tables: the base made linear, the factor of each channel for this weight (of the map's value with its gamma
  // undone, smooth where a gamma above 1 is not); the conversions of the primaries
  const M::CTable linear(16384,
                         [baseTransfer](double v)
                         {
                           return baseTransfer == M::Transfer::HLG
                                      ? 0.0
                                      : static_cast<double>(M::ToLinear(baseTransfer, static_cast<float>(v)));
                         });
  const auto baseLuma = M::Luma(basePrimaries);
  std::vector<M::CTable> factor;
  for (int c = 0; c < 3; ++c)
    factor.emplace_back(8192, [&found, c, weight](double u)
                        { return M::FactorOf(found.params.channel[c], static_cast<float>(u), weight); });
  const bool toMath = !M::Same(basePrimaries, math);
  const M::Matrix in = M::Convert(basePrimaries, math);
  const M::Primaries& outPrimaries = target == Target::PQ ? M::BT2020 : M::BT709;
  const M::Matrix outM = M::Convert(math, outPrimaries);
  float inF[3][3], outF[3][3];
  const double scale = target == Target::PQ ? M::SDR_WHITE_NITS / M::PQ_MAX_NITS : 1.0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
    {
      inF[i][j] = static_cast<float>(in[i][j]);
      outF[i][j] = static_cast<float>(outM[i][j] * scale);
    }
  static const M::CPqTable pq;
  const bool sameSize = map->width == width && map->height == height;

  // rows in parallel: each part its own largest and sum of max(R, G, B)
  const int parts = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 8);
  std::vector<float> partMax(parts, 0.0f);
  std::vector<double> partSum(parts, 0.0);
  const auto work = [&](int part)
  {
    const int y0 = static_cast<int>(static_cast<int64_t>(height) * part / parts);
    const int y1 = static_cast<int>(static_cast<int64_t>(height) * (part + 1) / parts);
    float rowMax = 0;
    double sum = 0;
    constexpr float KR = 0.2627f, KB = 0.0593f, KG = 1.0f - KR - KB;
    constexpr float CB = 1.0f / (2.0f * (1.0f - KB)), CR = 1.0f / (2.0f * (1.0f - KR));
    const auto code16 = [](float v) -> uint16_t
    { return static_cast<uint16_t>(std::clamp(std::lround(v), 0L, 65535L)); };
    for (int y = y0; y < y1; ++y)
    {
      double rowSum = 0;
      for (int x = 0; x < width; ++x)
      {
        float e[3], l[3], g[3];
        basePlanes.At(static_cast<float>(x), static_cast<float>(y), e);
        if (baseTransfer == M::Transfer::HLG)
          M::HlgToLinear(e, baseLuma.data(), l);
        else
          for (int c = 0; c < 3; ++c)
            l[c] = linear(e[c]);
        if (toMath)
        {
          const float r = l[0], gg = l[1], b = l[2];
          for (int c = 0; c < 3; ++c)
            l[c] = inF[c][0] * r + inF[c][1] * gg + inF[c][2] * b;
        }
        if (sameSize)
          mapPlanes.At(static_cast<float>(x), static_cast<float>(y), g);
        else
          mapPlanes.At(M::MapCoordinate(x, width, map->width), M::MapCoordinate(y, height, map->height), g);
        float o[3];
        for (int c = 0; c < 3; ++c)
        {
          const M::Channel& ch = found.params.channel[c];
          o[c] = M::Applied(ch, l[c], factor[c](M::Ungamma(ch, g[c])));
        }
        float v[3];
        for (int c = 0; c < 3; ++c)
          v[c] = std::max(outF[c][0] * o[0] + outF[c][1] * o[1] + outF[c][2] * o[2], 0.0f);
        if (target == Target::PQ)
        {
          for (int c = 0; c < 3; ++c)
            v[c] = std::min(v[c], 1.0f);
          const float brightest = std::max({v[0], v[1], v[2]});
          rowMax = std::max(rowMax, brightest);
          rowSum += static_cast<double>(brightest);
          const float rp = pq(v[0]), gp = pq(v[1]), bp = pq(v[2]);
          const float yp = KR * rp + KG * gp + KB * bp;
          reinterpret_cast<uint16_t*>(out->data[0] + static_cast<ptrdiff_t>(y) * out->linesize[0])[x] =
              code16(4096.0f + 56064.0f * yp);
          reinterpret_cast<uint16_t*>(out->data[1] + static_cast<ptrdiff_t>(y) * out->linesize[1])[x] =
              code16(32768.0f + 57344.0f * (bp - yp) * CB);
          reinterpret_cast<uint16_t*>(out->data[2] + static_cast<ptrdiff_t>(y) * out->linesize[2])[x] =
              code16(32768.0f + 57344.0f * (rp - yp) * CR);
        }
        else
        {
          uint8_t* px = out->data[0] + static_cast<ptrdiff_t>(y) * out->linesize[0] + 3 * x;
          for (int c = 0; c < 3; ++c)
            px[c] = static_cast<uint8_t>(std::lround(M::SrgbOetf(std::min(v[c], 1.0f)) * 255.0));
        }
      }
      sum += rowSum;
    }
    partMax[part] = rowMax;
    partSum[part] = sum;
  };
  std::vector<std::thread> threads;
  for (int part = 1; part < parts; ++part)
    threads.emplace_back(work, part);
  work(0);
  for (std::thread& t : threads)
    t.join();

  if (target == Target::PQ)
  {
    float maxLight = 0;
    double sumLight = 0;
    for (int part = 0; part < parts; ++part)
    {
      maxLight = std::max(maxLight, partMax[part]);
      sumLight += partSum[part];
    }
    AVContentLightMetadata* cll = av_content_light_metadata_create_side_data(out.get());
    if (!cll)
    {
      why = "no memory for the light levels";
      return nullptr;
    }
    cll->MaxCLL = static_cast<unsigned>(std::lround(static_cast<double>(maxLight) * M::PQ_MAX_NITS));
    cll->MaxFALL = static_cast<unsigned>(
        std::lround(sumLight / (static_cast<double>(width) * height) * M::PQ_MAX_NITS));
  }
  if (made)
  {
    made->weight = weight;
    made->width = width;
    made->height = height;
    made->mapWidth = map->width;
    made->mapHeight = map->height;
    int orientation = Orientation(av_packet_side_data_get(found.group->coded_side_data,
                                                          found.group->nb_coded_side_data,
                                                          AV_PKT_DATA_DISPLAYMATRIX));
    if (orientation == 0)
      orientation = Orientation(EntrySideData(found.base, AV_PKT_DATA_DISPLAYMATRIX));
    made->orientation = orientation >= 1 && orientation <= 8 ? orientation : 1;
    made->base = std::string(TransferName(baseTransfer)) + ", " + PrimariesName(basePrimaries) + ", " +
                 basePlanes.Name() + (baseColour.nclx ? " (nclx)" : !baseColour.icc.empty() ? " (ICC)" : "");
    made->primaries = PrimariesName(math);
  }
  return out.release();
}
} // namespace KODI::PICTURES::HDRGAINMAPHEIF
