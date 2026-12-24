/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MultiviewPacker.h"

#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#if defined(__x86_64__) && defined(__SSE2__)
#include <emmintrin.h>
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/stereo3d.h>
}

using namespace KODI::MULTIVIEW;

const AVCodec* KODI::MULTIVIEW::DecoderOfTwoViews(int codecId)
{
  if (codecId == AV_CODEC_ID_H264)
    return avcodec_find_decoder_by_name(DECODER_NAME);
  if (codecId != AV_CODEC_ID_HEVC)
    return nullptr;
  const AVCodec* decoder = avcodec_find_decoder_by_name(HEVC_DECODER_NAME);
  if (!decoder || !decoder->priv_class ||
      !av_opt_find(const_cast<void*>(static_cast<const void*>(&decoder->priv_class)),
                   DECODER_VIEWS_OPTION, nullptr, 0, AV_OPT_SEARCH_FAKE_OBJ))
    return nullptr;
  return decoder;
}

namespace
{
// a picture without a presentation time has none for KODI::MULTIVIEW either
static_assert(NO_TIME == AV_NOPTS_VALUE);

View Describe(const AVFrame* frame)
{
  View view;
  // the decoder names the view of a picture when it outputs more than one view
  const AVFrameSideData* side = av_frame_get_side_data(frame, AV_FRAME_DATA_VIEW_ID);
  if (side && side->size >= sizeof(int))
  {
    view.hasId = true;
    std::memcpy(&view.id, side->data, sizeof(int));
  }
  view.time = frame->pts;
  view.width = frame->width;
  view.height = frame->height;
  view.format = frame->format;
  return view;
}

//! What a picture says of its own eye: the 3D reference displays information of MV-HEVC, which
//! FFmpeg's HEVC decoder gives as AVStereo3D of the type AV_STEREO3D_FRAMESEQUENCE
PictureEye EyeOf(const AVFrame* frame)
{
  const AVFrameSideData* side = av_frame_get_side_data(frame, AV_FRAME_DATA_STEREO3D);
  if (!side || side->size < sizeof(AVStereo3D))
    return PictureEye::UNSAID;
  const auto* stereo = reinterpret_cast<const AVStereo3D*>(side->data);
  if (stereo->type != AV_STEREO3D_FRAMESEQUENCE)
    return PictureEye::UNSAID;
  return stereo->view == AV_STEREO3D_VIEW_LEFT    ? PictureEye::LEFT
         : stereo->view == AV_STEREO3D_VIEW_RIGHT ? PictureEye::RIGHT
                                                  : PictureEye::UNSAID;
}

/*!
 * \brief The format of the picture of two views, for views of this format
 *
 * The same, but for P010, which NVIDIA's decoder gives for 10 bits (each sample in the high bits
 * of 16, the two chroma planes in one) and which Kodi's renderers on GBM do not take: its views
 * go into a picture of the planar 10-bit format that the processor's decoder gives, in the same
 * pass, sample for sample (the low 6 bits of P010 are zero).
 */
AVPixelFormat PackedFormat(AVPixelFormat view)
{
  return view == AV_PIX_FMT_P010LE ? AV_PIX_FMT_YUV420P10LE : view;
}

#if defined(__x86_64__) && defined(__SSE2__)
// The input can start at any address. Write only complete, aligned cache lines.
void StreamRow(uint8_t* dst, const uint8_t* src, int bytes)
{
  for (int x = 0; x < bytes; x += 64)
  {
    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x));
    const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x + 16));
    const auto c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x + 32));
    const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x + 48));
    _mm_stream_si128(reinterpret_cast<__m128i*>(dst + x), a);
    _mm_stream_si128(reinterpret_cast<__m128i*>(dst + x + 16), b);
    _mm_stream_si128(reinterpret_cast<__m128i*>(dst + x + 32), c);
    _mm_stream_si128(reinterpret_cast<__m128i*>(dst + x + 48), d);
  }
}
#endif

// Unshifted planar 10-bit 4:2:0. The views have equal dimensions and an even width.
// A UHD pair occupies almost 50 MB. Finish a row before moving on and avoid bringing
// the old contents of the output buffer into the decoder's cache just to overwrite them.
bool CopyLargePair(AVFrame& dst, const AVFrame& left, const AVFrame& right)
{
  const int widths[3] = {2 * left.width, left.width, left.width};
  // Check every plane before the first store. Never return a partially streamed buffer.
  for (int p = 0; p < 3; ++p)
  {
    if (!left.data[p] || !right.data[p] || !dst.data[p] || left.linesize[p] < widths[p] ||
        right.linesize[p] < widths[p] || dst.linesize[p] < 2 * widths[p])
      return false;
  }

#if defined(__x86_64__) && defined(__SSE2__)
  bool streamed = false;
#endif
  for (int p = 0; p < 3; ++p)
  {
    const int bytes = widths[p];
    const int rows = p == 0 ? left.height : (left.height + 1) / 2;
#if defined(__x86_64__) && defined(__SSE2__)
    const bool aligned = reinterpret_cast<std::uintptr_t>(dst.data[p]) % 64 == 0 &&
                         dst.linesize[p] % 64 == 0 && bytes % 64 == 0;
    streamed |= aligned;
#endif
    for (ptrdiff_t y = 0; y < rows; ++y)
    {
      uint8_t* out = dst.data[p] + y * dst.linesize[p];
      const uint8_t* l = left.data[p] + y * left.linesize[p];
      const uint8_t* r = right.data[p] + y * right.linesize[p];
#if defined(__x86_64__) && defined(__SSE2__)
      if (aligned)
      {
        StreamRow(out, l, bytes);
        StreamRow(out + bytes, r, bytes);
        continue;
      }
#endif
      std::memcpy(out, l, bytes);
      std::memcpy(out + bytes, r, bytes);
    }
  }
#if defined(__x86_64__) && defined(__SSE2__)
  if (streamed)
    _mm_sfence(); // publish all three planes together, before handing the frame to another thread
#endif
  return true;
}

//! The value of a picture with nothing in it (black, no colour, opaque) for one component, in
//! its bits and at its place
uint32_t Empty(const AVPixFmtDescriptor& desc, int component, bool fullRange)
{
  const AVComponentDescriptor& comp = desc.comp[component];
  const int depth = comp.depth;
  uint32_t value = 0;
  if (desc.flags & AV_PIX_FMT_FLAG_RGB)
    value = (desc.flags & AV_PIX_FMT_FLAG_ALPHA) && component == 3 ? (1u << depth) - 1 : 0;
  else if (component == 0)
    value = fullRange ? 0 : 16u << (depth - 8);
  else if (component < 3)
    value = 1u << (depth - 1);
  else
    value = (1u << depth) - 1;
  return value << comp.shift;
}

/*!
 * \brief One plane of one view into its half of the picture of two, moved sideways
 * \param shift how far the view goes to the right, in positions of this plane (a position is
 *        what a pixel of the plane takes: a sample, or a pair of chroma samples where two are
 *        interleaved); where it leaves an edge without picture, the picture is empty there
 */
void CopyPlane(const AVPixFmtDescriptor& desc,
               int plane,
               bool fullRange,
               uint8_t* dst,
               int dstLinesize,
               const uint8_t* src,
               int srcLinesize,
               int rowBytes,
               int positions,
               int rows,
               int shift)
{
  if (shift == 0 || positions <= 0)
  {
    av_image_copy_plane(dst, dstLinesize, src, srcLinesize, rowBytes, rows);
    return;
  }
  const int bytes = rowBytes / positions;
  // the bytes of one empty position of this plane
  uint8_t empty[16] = {};
  if (bytes > static_cast<int>(sizeof(empty)))
    return;
  for (int c = 0; c < desc.nb_components; ++c)
  {
    const AVComponentDescriptor& comp = desc.comp[c];
    if (comp.plane != plane)
      continue;
    const uint32_t value = Empty(desc, c, fullRange);
    if (comp.step > 1 || comp.depth > 8)
    {
      // (16 bits, little-endian, at the byte of the component)
      empty[comp.offset] = static_cast<uint8_t>(value & 0xff);
      if (comp.offset + 1 < bytes)
        empty[comp.offset + 1] = static_cast<uint8_t>(value >> 8);
    }
    else
      empty[comp.offset] = static_cast<uint8_t>(value);
  }
  const int moved = std::min(std::abs(shift), positions);
  const int kept = positions - moved;
  for (int y = 0; y < rows; ++y)
  {
    uint8_t* row = dst + static_cast<ptrdiff_t>(y) * dstLinesize;
    const uint8_t* from = src + static_cast<ptrdiff_t>(y) * srcLinesize;
    // to the right: the edge on the left is empty; to the left: the one on the right
    uint8_t* edge = shift > 0 ? row : row + static_cast<ptrdiff_t>(kept) * bytes;
    for (int x = 0; x < moved; ++x)
      std::memcpy(edge + static_cast<ptrdiff_t>(x) * bytes, empty, bytes);
    if (shift > 0)
      std::memcpy(row + static_cast<ptrdiff_t>(moved) * bytes, from,
                  static_cast<size_t>(kept) * bytes);
    else
      std::memcpy(row, from + static_cast<ptrdiff_t>(moved) * bytes,
                  static_cast<size_t>(kept) * bytes);
  }
}

/*!
 * \brief A view of P010 into its half of a planar 10-bit picture (PackedFormat()), moved sideways
 *        as CopyPlane() moves one
 * \param shift in pixels, even
 */
void CopyP010(uint8_t* const dst[3],
              const int dstLinesize[3],
              const AVFrame* src,
              int width,
              int height,
              int shift,
              bool fullRange)
{
  const uint16_t black = fullRange ? 0 : 16 << 2;
  const uint16_t neutral = 512;
  // the samples of a row that come from the view (from first to end), the others empty: loops
  // without a test inside, which the compiler makes into vector code
  const auto span = [](int size, int by, int& first, int& end)
  {
    first = std::clamp(by, 0, size);
    end = std::clamp(size + by, 0, size);
  };
  int first = 0;
  int end = 0;
  span(width, shift, first, end);
  for (int y = 0; y < height; ++y)
  {
    auto* out = reinterpret_cast<uint16_t*>(dst[0] + static_cast<ptrdiff_t>(y) * dstLinesize[0]);
    const auto* in = reinterpret_cast<const uint16_t*>(src->data[0] + static_cast<ptrdiff_t>(y) *
                                                                          src->linesize[0]);
    for (int x = 0; x < first; ++x)
      out[x] = black;
    for (int x = first; x < end; ++x)
      out[x] = static_cast<uint16_t>(in[x - shift] >> 6);
    for (int x = end; x < width; ++x)
      out[x] = black;
  }
  const int chromaWidth = width / 2;
  const int chromaShift = shift / 2;
  span(chromaWidth, chromaShift, first, end);
  for (int y = 0; y < (height + 1) / 2; ++y)
  {
    auto* u = reinterpret_cast<uint16_t*>(dst[1] + static_cast<ptrdiff_t>(y) * dstLinesize[1]);
    auto* v = reinterpret_cast<uint16_t*>(dst[2] + static_cast<ptrdiff_t>(y) * dstLinesize[2]);
    const auto* in = reinterpret_cast<const uint16_t*>(src->data[1] + static_cast<ptrdiff_t>(y) *
                                                                          src->linesize[1]);
    for (int x = 0; x < first; ++x)
      u[x] = v[x] = neutral;
    for (int x = first; x < end; ++x)
    {
      u[x] = static_cast<uint16_t>(in[2 * (x - chromaShift)] >> 6);
      v[x] = static_cast<uint16_t>(in[2 * (x - chromaShift) + 1] >> 6);
    }
    for (int x = end; x < chromaWidth; ++x)
      u[x] = v[x] = neutral;
  }
}
/*!
 * \brief Both views into the planes of the picture of the two, side by side
 * \param packed the picture, with its planes, of the format PackedFormat() of that of the views
 * \param halves the left eye and the right eye (the same view twice where it is alone)
 * \param leftShift how far the left eye goes to the right, and the right eye to the left
 */
bool JoinViews(AVFrame& packed, const AVFrame* const halves[2], int leftShift)
{
  const AVFrame* base = halves[0];
  const auto format = static_cast<AVPixelFormat>(base->format);
  const auto packedFormat = static_cast<AVPixelFormat>(packed.format);
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  // (the range of the base view, whichever eye it is: the packer gave the picture its properties)
  const bool fullRange = packed.color_range == AVCOL_RANGE_JPEG;
  if (format == AV_PIX_FMT_YUV420P10LE && leftShift == 0 && base->width >= 3840 &&
      base->height >= 2160)
  {
    return CopyLargePair(packed, *halves[0], *halves[1]);
  }
  for (int half = 0; half < 2; ++half)
  {
    const AVFrame* view = halves[half];
    const int shift = half == 0 ? leftShift : -leftShift;
    if (packedFormat != format)
    {
      // P010 into planar 10 bits: the right half starts at the width of a view in each plane
      uint8_t* data[3] = {};
      int linesize[3] = {};
      for (int plane = 0; plane < 3; ++plane)
      {
        const int bytes = av_image_get_linesize(packedFormat, base->width, plane);
        if (bytes <= 0 || packed.linesize[plane] < 2 * bytes ||
            !view->data[plane < 2 ? plane : 1])
          return false;
        data[plane] = packed.data[plane] + half * bytes;
        linesize[plane] = packed.linesize[plane];
      }
      CopyP010(data, linesize, view, base->width, base->height, shift, fullRange);
      continue;
    }
    for (int plane = 0; plane < 4; ++plane)
    {
      if (!packed.data[plane])
        continue;
      // what a row of one view takes in this plane, which is where the right half starts
      const int bytes = av_image_get_linesize(format, base->width, plane);
      if (bytes <= 0 || !view->data[plane] || view->linesize[plane] < bytes ||
          packed.linesize[plane] < 2 * bytes)
        return false;
      // the positions of a row of this plane, and how far the view goes in them
      const bool chroma = plane > 0 && plane < 3 && !(desc->flags & AV_PIX_FMT_FLAG_RGB);
      const int positions = chroma ? AV_CEIL_RSHIFT(base->width, desc->log2_chroma_w) : base->width;
      const int rows = chroma ? AV_CEIL_RSHIFT(base->height, desc->log2_chroma_h) : base->height;
      CopyPlane(*desc, plane, fullRange, packed.data[plane] + half * bytes,
                packed.linesize[plane], view->data[plane], view->linesize[plane], bytes,
                positions, rows, chroma ? shift >> desc->log2_chroma_w : shift);
    }
  }
  return true;
}
} // namespace

CMultiviewPacker::CMultiviewPacker(BaseEye baseEye, bool eyeFromPictures)
  : m_baseEye(baseEye),
    m_eyeFromPictures(eyeFromPictures),
    m_waiting(av_frame_alloc()),
    m_packed(av_frame_alloc())
{
}

CMultiviewPacker::~CMultiviewPacker()
{
  // Hades: how often an eye was missing, said once the stream is done with
  if (m_paired + m_alone + m_unshown > 0)
    CLog::Log(m_alone + m_unshown > 0 ? LOGWARNING : LOGINFO,
              "CMultiviewPacker: {} pictures went out with both of their views, {} with the base view "
              "for both eyes (the other one did not come), and {} second views came without their "
              "base view and were left out",
              m_paired, m_alone, m_unshown);
  av_frame_free(&m_waiting);
  av_frame_free(&m_packed);
}

namespace
{
//! What says that the first buffer of a frame is a CMultiviewPair (av_buffer_get_opaque())
char g_pairTag = 0;
} // namespace

CMultiviewPair* CMultiviewPair::Of(const AVFrame* frame)
{
  if (!frame || frame->data[0] || !frame->buf[0] ||
      av_buffer_get_opaque(frame->buf[0]) != &g_pairTag)
    return nullptr;
  return reinterpret_cast<CMultiviewPair*>(frame->buf[0]->data);
}

CMultiviewPair::~CMultiviewPair()
{
  for (AVFrame*& half : m_halves)
    av_frame_free(&half);
  av_frame_free(&m_joined);
}

bool CMultiviewPair::Put(AVFrame& frame,
                         const AVFrame* const halves[2],
                         std::shared_ptr<CMultiviewPools> pools)
{
  auto* pair = new CMultiviewPair();
  pair->m_pools = std::move(pools);
  pair->m_format = frame.format;
  pair->m_width = frame.width;
  pair->m_height = frame.height;
  // (references to what the decoder wrote: it writes a picture that went out no more)
  pair->m_halves[0] = av_frame_clone(halves[0]);
  pair->m_halves[1] = av_frame_clone(halves[1]);
  if (pair->m_halves[0] && pair->m_halves[1])
    frame.buf[0] = av_buffer_create(
        reinterpret_cast<uint8_t*>(pair), sizeof(CMultiviewPair),
        [](void*, uint8_t* data) { delete reinterpret_cast<CMultiviewPair*>(data); }, &g_pairTag,
        AV_BUFFER_FLAG_READONLY);
  if (!frame.buf[0])
  {
    delete pair;
    return false;
  }
  return true;
}

bool CMultiviewPair::GetPlanes(uint8_t* (&planes)[3], int (&strides)[3])
{
  std::unique_lock lock(m_lock);
  if (!m_joined)
  {
    AVFrame* joined = av_frame_alloc();
    if (joined)
    {
      joined->format = m_format;
      joined->width = m_width;
      joined->height = m_height;
    }
    if (!joined || !m_pools->Get(*joined) || !JoinViews(*joined, m_halves, 0))
      av_frame_free(&joined);
    m_joined = joined;
  }
  for (int plane = 0; plane < 3; ++plane)
  {
    planes[plane] = m_joined ? m_joined->data[plane] : nullptr;
    strides[plane] = m_joined ? m_joined->linesize[plane] : 0;
  }
  return m_joined != nullptr;
}

CMultiviewPools::~CMultiviewPools()
{
  // (a pool whose buffers a picture still holds is freed when the last one comes back)
  for (AVBufferPool*& pool : m_pools)
    av_buffer_pool_uninit(&pool);
}

bool CMultiviewPools::Get(AVFrame& frame)
{
  std::unique_lock lock(m_lock);
  const auto format = static_cast<AVPixelFormat>(frame.format);
  int widths[4] = {};
  if (av_image_fill_linesizes(widths, format, frame.width) < 0)
    return false;
  ptrdiff_t linesizes[4] = {};
  for (int plane = 0; plane < 4; ++plane)
    linesizes[plane] = (widths[plane] + 63) & ~63;
  size_t sizes[4] = {};
  if (av_image_fill_plane_sizes(sizes, format, frame.height, linesizes) < 0)
    return false;
  for (int plane = 0; plane < 4; ++plane)
  {
    if (!sizes[plane])
      continue;
    // (and what FFmpeg's own allocation adds at the end, for code that reads past a row)
    const size_t size = sizes[plane] + 64;
    if (!m_pools[plane] || m_sizes[plane] != size)
    {
      av_buffer_pool_uninit(&m_pools[plane]);
      m_pools[plane] = av_buffer_pool_init(size, nullptr);
      m_sizes[plane] = size;
    }
    if (!m_pools[plane])
      return false;
    frame.buf[plane] = av_buffer_pool_get(m_pools[plane]);
    if (!frame.buf[plane])
      return false;
    frame.data[plane] = frame.buf[plane]->data;
    frame.linesize[plane] = static_cast<int>(linesizes[plane]);
  }
  frame.extended_data = frame.data;
  return true;
}

bool CMultiviewPacker::Pack(const AVFrame* base, const AVFrame* other)
{
  av_frame_unref(m_packed);

  // only pictures that are in memory as whole bytes
  const auto format = static_cast<AVPixelFormat>(base->format);
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  if (!desc || (desc->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL |
                               AV_PIX_FMT_FLAG_BITSTREAM)))
    return false;
  // a picture that the decoder left to be cropped by whoever shows it
  if (base->crop_left || base->crop_right || base->crop_top || base->crop_bottom)
    return false;

  const auto size =
      PackedPicture(base->width, base->height, base->sample_aspect_ratio.num,
                    base->sample_aspect_ratio.den, desc->log2_chroma_w);
  if (!size)
    return false;

  const AVPixelFormat packedFormat = PackedFormat(format);
  m_packed->format = packedFormat;
  m_packed->width = size->width;
  m_packed->height = size->height;
  // the times, the flags and the colours of the picture are those of its base view
  if (av_frame_copy_props(m_packed, base) < 0)
  {
    av_frame_unref(m_packed);
    return false;
  }
  // The picture is shown at the presentation time of its base view, the time that the two
  // views were paired by. Kodi shows a picture at the time that the decoder guesses for it,
  // and for this decoder the guess is not that time everywhere: it takes a time that comes
  // twice, once for each view, for a fault of the stream, and may then go by decoding times.
  if (base->pts != AV_NOPTS_VALUE)
    m_packed->best_effort_timestamp = base->pts;

  // the eye of the base view: what the picture says of it first, where it may say it
  BaseEye eye = m_baseEye;
  if (m_eyeFromPictures)
  {
    eye = EyeOfBaseView(m_baseEye, EyeOf(base));
    if (eye != m_baseEye && !m_eyeTold)
    {
      m_eyeTold = true;
      CLog::Log(LOGINFO,
                "CMultiviewPacker: the stream says that its base view is the {} eye, where the "
                "container says {}: the stream is believed",
                BaseOnLeft(eye) ? "left" : "right", BaseOnLeft(m_baseEye) ? "left" : "right");
    }
  }

  // a base view that goes out alone is what both eyes see
  const AVFrame* second = other ? other : base;
  const AVFrame* halves[2] = {BaseOnLeft(eye) ? base : second, BaseOnLeft(eye) ? second : base};
  // the disparity adjustment of the stream: the left eye one way, the right eye the other
  // (KODI::MULTIVIEW::LeftEyeShift()), in whole chroma samples
  const int leftShift = LeftEyeShift(m_disparity, base->width, 1 << desc->log2_chroma_w);
  // Hades: the copy of both views is left for who reads the picture, where it can be
  const bool apart = m_leaveApart && CanStayApart(halves, packedFormat, leftShift);
  if (apart ? !CMultiviewPair::Put(*m_packed, halves, m_pools)
            : !m_pools->Get(*m_packed) || !JoinViews(*m_packed, halves, leftShift))
  {
    av_frame_unref(m_packed);
    return false;
  }

  m_packed->sample_aspect_ratio = AVRational{size->sarNum, size->sarDen};
  // Hades: once a stream, what its eyes are and what is made of them: the output that the display
  // takes for them then reduces each eye to it (frame packing at 1080p), or keeps more of it
  if (!m_sizeTold)
  {
    m_sizeTold = true;
    CLog::Log(LOGINFO,
              "CMultiviewPacker: each eye is {}x{} ({}), side by side in a picture of {}x{} ({}); "
              "each eye moved {} pixels for the disparity adjustment of the stream",
              base->width, base->height, av_get_pix_fmt_name(format), size->width, size->height,
              av_get_pix_fmt_name(packedFormat), std::abs(leftShift));
  }
  av_frame_remove_side_data(m_packed, AV_FRAME_DATA_VIEW_ID);
  // (what the base view said of its own eye is no word on the picture of the two)
  av_frame_remove_side_data(m_packed, AV_FRAME_DATA_STEREO3D);
  // The picture says what it is. The stream was announced the same way, but what a picture
  // says of itself is believed first.
  if (av_dict_set(&m_packed->metadata, "stereo_mode", PACKED_STEREO_MODE, 0) < 0)
  {
    av_frame_unref(m_packed);
    return false;
  }
  return true;
}

bool CMultiviewPacker::CanStayApart(const AVFrame* const halves[2], int packedFormat, int leftShift)
{
  const int format = halves[0]->format;
  if (leftShift != 0 || format != packedFormat ||
      (format != AV_PIX_FMT_YUV420P && format != AV_PIX_FMT_YUV420P10LE) ||
      halves[0]->width % 2 != 0)
    return false;
  // (what the copy asks of the views, so that it cannot fail later for them)
  for (int half = 0; half < 2; ++half)
    for (int plane = 0; plane < 3; ++plane)
    {
      const int bytes =
          av_image_get_linesize(static_cast<AVPixelFormat>(format), halves[0]->width, plane);
      if (bytes <= 0 || !halves[half]->data[plane] || halves[half]->linesize[plane] < bytes)
        return false;
    }
  return true;
}

bool CMultiviewPacker::PackTimed(const AVFrame* base, const AVFrame* other)
{
  const auto start = std::chrono::steady_clock::now();
  const bool packed = Pack(base, other);
  m_packMs +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  return packed;
}

void CMultiviewPacker::Keep(AVFrame* frame, const View& view)
{
  av_frame_unref(m_waiting);
  av_frame_move_ref(m_waiting, frame);
  m_waitingView = view;
}

void CMultiviewPacker::Forget()
{
  av_frame_unref(m_waiting);
  m_waitingView.reset();
}

CMultiviewPacker::Result CMultiviewPacker::Out(AVFrame* frame, bool packed, bool paired)
{
  if (!packed)
  {
    Fail("a picture of its two views could not be made");
    return Result::FAILED;
  }
  av_frame_move_ref(frame, m_packed);
  if (paired)
    ++m_paired;
  // (the 1st, the 10th, the 100th...: a stream that loses one now and then does not fill the log)
  else if (++m_alone == m_aloneTold)
  {
    m_aloneTold *= 10;
    CLog::Log(LOGWARNING,
              "CMultiviewPacker: the second view of a picture did not come: its base view is shown to "
              "both eyes ({} so far, {} pictures with both views)",
              m_alone, m_paired);
  }
  m_withoutPicture = 0;
  return Result::PICTURE;
}

CMultiviewPacker::Result CMultiviewPacker::Add(AVFrame* frame)
{
  const View view = Describe(frame);
  if (view.hasId && !m_baseId)
  {
    // the first picture that names its view is a base view (see KODI::MULTIVIEW::IsBase())
    m_baseId = view.id;
    CLog::Log(LOGINFO,
              "CMultiviewPacker: the decoder gives the views of the stream; view {} is the base "
              "view, which is the {} eye",
              *m_baseId, BaseOnLeft(m_baseEye) ? "left" : "right");
  }
  // what the stream is given up by (KODI::MULTIVIEW::GiveUp())
  m_unnamed = view.hasId ? 0 : m_unnamed + 1;
  ++m_withoutPicture;
  const int baseId = m_baseId.value_or(0);

  switch (Take(m_waitingView, view, baseId))
  {
    case Step::KEEP:
      Keep(frame, view);
      return Result::NONE;
    case Step::REPLACE:
      ++m_unshown;
      Keep(frame, view);
      return Result::NONE;
    case Step::PAIR:
    {
      const bool packed =
          IsBase(*m_waitingView, baseId) ? PackTimed(m_waiting, frame) : PackTimed(frame, m_waiting);
      Forget();
      av_frame_unref(frame);
      return Out(frame, packed, true);
    }
    case Step::ALONE_THEN_KEEP:
    {
      const bool packed = PackTimed(m_waiting, nullptr);
      Keep(frame, view);
      return Out(frame, packed, false);
    }
  }
  return Result::NONE;
}

CMultiviewPacker::Result CMultiviewPacker::Flush(AVFrame* frame)
{
  if (!AloneAtEnd(m_waitingView, m_baseId.value_or(0)))
  {
    if (m_waitingView)
      ++m_unshown;
    Forget();
    return Result::NONE;
  }
  const bool packed = PackTimed(m_waiting, nullptr);
  Forget();
  av_frame_unref(frame);
  return Out(frame, packed, false);
}

void CMultiviewPacker::Reset(bool behind)
{
  Forget();
  av_frame_unref(m_packed);
  m_refused = 0;
  m_withoutPicture = 0;
  // (the pace is judged anew after a seek, from its grace on)
  m_pace = PaceAfterFlush(m_pace, behind);
  m_packMs = 0.0;
  m_work = KODI::MULTIVIEW::WorkAfterFlush(m_work, behind);
  m_workSpan = {};
  m_workWindows = 0;
}

void CMultiviewPacker::Paced(bool late, bool judged, double busyMs, double fps)
{
  Paced(late, judged, PairTimes{busyMs, 0.0, 0.0}, fps);
}

void CMultiviewPacker::Paced(bool late, bool judged, PairTimes times, double fps)
{
  times.copyMs += std::exchange(m_packMs, 0.0);
  if (m_slow)
    return;
  const double busyMs = times.decoderMs;
  const unsigned int inWindow = m_work.inWindow;
  const bool slow = KODI::MULTIVIEW::Worked(m_work, busyMs, fps, judged);
  const auto elapsed = m_workSpan.Advance(m_work, judged && fps > 0.0,
                                          [] { return std::chrono::steady_clock::now(); });
  if (inWindow + 1 == WORK_WINDOW && m_work.inWindow == 0)
  {
    const auto said = KODI::MULTIVIEW::SayWork(m_work, fps);
    if (++m_workWindows <= 3 || m_workWindows % 30 == 0)
    {
      char span[128] = "elapsed time unavailable";
      if (elapsed)
        std::snprintf(span, sizeof(span), "%.1f ms elapsed for %.1f ms of video (all waits included)",
                      *elapsed, WORK_WINDOW * said.pictureMs);
      CLog::Log(LOGINFO,
                "CMultiviewPacker: the player waited {:.2f} ms a picture for the decoder of both "
                "views (window {} of {} pictures since the start or a seek), against {:.2f} ms a "
                "picture of the video ({:.3f} a second): {}, {}",
                said.waitedMs, m_workWindows, WORK_WINDOW, said.pictureMs, fps,
                said.holdsBack ? "decoder wait above limit" : "decoder wait within limit", span);
    }
    if (slow)
    {
      m_slow = true;
      m_slowMs = said.waitedMs;
      char text[320];
      std::snprintf(text, sizeof(text),
                    "decoder wait exceeded the limit in %u consecutive windows of %u pictures "
                    "(last window %.2f ms per picture, video %.3f fps)",
                    WORK_SLOW_WINDOWS, WORK_WINDOW, said.waitedMs, fps);
      m_slowText = text;
      Fail(m_slowText.c_str());
      return;
    }
  }
  Judge(late, judged, times);
}

void CMultiviewPacker::Paced(bool late, bool judged)
{
  Judge(late, judged, {});
}

void CMultiviewPacker::Judge(bool late, bool judged, const PairTimes& times)
{
  if (m_slow)
    return;
  const unsigned int inWindow = m_pace.inWindow;
  const bool slow = KODI::MULTIVIEW::Paced(m_pace, late, judged, times);
  if (inWindow + 1 == PACE_WINDOW && m_pace.inWindow == 0 && !slow &&
      (m_pace.heldBy == HeldBy::DRAW || m_pace.heldBy == HeldBy::COPY))
  {
    // said when it starts, when it is another stage, and every 30 windows
    if (m_pace.heldBy != m_heldTold || ++m_heldWindows % 30 == 0)
    {
      m_heldTold = m_pace.heldBy;
      m_heldWindows = 0;
      CLog::Log(LOGWARNING,
                "CMultiviewPacker: the playback falls behind ({} of {} pictures late), and not for "
                "the decoder: of {:.1f} ms from one picture to the next, the player waited {:.1f} ms "
                "for the decoder of both views, {:.1f} ms went in copies of the pictures and "
                "{:.1f} ms in waiting for the pictures before to be uploaded and drawn: {}; both "
                "views are kept, with the decoder they have",
                m_pace.saidLate, PACE_WINDOW, m_pace.said.elapsedMs, m_pace.said.decoderMs,
                m_pace.said.copyMs,
                m_pace.said.elapsedMs - m_pace.said.decoderMs - m_pace.said.copyMs,
                m_pace.heldBy == HeldBy::DRAW ? "the graphics card holds it back"
                                              : "the memory holds it back");
    }
  }
  if (!slow)
    return;
  m_slow = true;
  m_slowMs = m_pace.said.decoderMs;
  char text[320];
  const int length = std::snprintf(
      text, sizeof(text),
      "playback fell behind on at least %u of %u pictures in each of %u consecutive windows",
      PACE_LATE_IN_WINDOW, PACE_WINDOW, PACE_SLOW_WINDOWS);
  if (m_pace.said.elapsedMs > 0.0 && length > 0 && length < static_cast<int>(sizeof(text)))
    std::snprintf(text + length, sizeof(text) - length,
                  " and the decoder held it back (%.1f ms of wait in %.1f ms a picture)",
                  m_pace.said.decoderMs, m_pace.said.elapsedMs);
  m_slowText = text;
  Fail(m_slowText.c_str());
}

void CMultiviewPacker::Sent(bool refused)
{
  m_refused = refused ? m_refused + 1 : 0;
}

void CMultiviewPacker::Fail(const char* reason)
{
  if (!m_failure)
    m_failure = reason;
}

bool CMultiviewPacker::GivenUp() const
{
  return m_failure || GiveUp(m_paired, m_alone, m_refused, m_unnamed, m_withoutPicture);
}

const char* CMultiviewPacker::Reason() const
{
  if (m_failure)
    return m_failure;
  if (m_refused >= REFUSED_UNTIL_GIVEN_UP)
    return "the decoder refuses its packets";
  if (m_withoutPicture >= UNSHOWN_UNTIL_GIVEN_UP)
    return "pictures come from the decoder and none of them can be shown";
  if (m_paired == 0 && m_unnamed >= UNNAMED_UNTIL_GIVEN_UP)
    return "the decoder gives one view of it only";
  return "its second view does not come";
}
