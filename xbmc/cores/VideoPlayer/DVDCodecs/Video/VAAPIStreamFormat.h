/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
}

namespace VAAPI
{
/*!
 * \brief Hades: the bit depth of what the bitstream decodes to, for a hardware decoder that the
 *        get_format() callback opens
 *
 * libavcodec's ff_get_format() sets sw_pix_fmt to the software format of the list it offers, which
 * the decoder derived from the parameter sets it is about to decode with, right before it calls
 * get_format(). bits_per_raw_sample is not that: VideoPlayer sets it from the stream's hints, and
 * only the H.264 decoder overwrites it from its SPS (the HEVC, VP9 and AV1 decoders never write
 * it). The hints of a stream whose parameters the demuxer never saw say 8 bits (a transport stream
 * that is joined live is opened without avformat_find_stream_info()), and a 10-bit stream then got
 * 8-bit surfaces.
 *
 * Without a software format in hand (sw_pix_fmt unset, or a hardware format), the answer is what it
 * was before: bits_per_raw_sample, else the depth of pix_fmt.
 */
inline int StreamBitDepth(const AVCodecContext& avctx)
{
  const AVPixFmtDescriptor* stream = av_pix_fmt_desc_get(avctx.sw_pix_fmt);
  if (stream && !(stream->flags & AV_PIX_FMT_FLAG_HWACCEL) && stream->comp[0].depth > 0)
    return stream->comp[0].depth;

  if (avctx.bits_per_raw_sample != 0)
    return avctx.bits_per_raw_sample;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(avctx.pix_fmt);
  return desc ? desc->comp[0].depth : 0;
}

/*!
 * \brief Hades: what the surfaces of a hardware decoder are made for, of what the bitstream decodes
 *        to: its bit depth (StreamBitDepth()) and the subsampling of its chroma (that of
 *        sw_pix_fmt; -1 where no software format is in hand)
 *
 * libavcodec asks get_format() again for a new sequence (a new SPS, a new sequence header) that
 * changes what it decodes to, and CDecoder::Reuse() keeps the decoder where nothing that it was
 * opened for changed. The profile does not say the depth: AV1 Main is 8 or 10 bits, and HEVC Main 10,
 * H.264 High 10 and VP9 profile 2 take 8-bit pictures too. Nor does pix_fmt in every decoder: HEVC
 * sets it to the software format of the new sequence before it asks, AV1, VP9 and H.264 leave the
 * answer of the last time there (AV_PIX_FMT_VAAPI). A decoder kept for a sequence of another depth
 * would decode it into the surfaces of the other one; ff_get_format() sets sw_pix_fmt before it asks,
 * in every decoder.
 */
struct SurfaceKind
{
  int depth = 0;
  int chromaWidth = -1; //!< log2 of the horizontal subsampling of the chroma
  int chromaHeight = -1; //!< ... and of the vertical one
  bool operator==(const SurfaceKind& other) const = default;
};

inline SurfaceKind StreamSurfaceKind(const AVCodecContext& avctx)
{
  SurfaceKind kind;
  kind.depth = StreamBitDepth(avctx);
  const AVPixFmtDescriptor* stream = av_pix_fmt_desc_get(avctx.sw_pix_fmt);
  if (stream && !(stream->flags & AV_PIX_FMT_FLAG_HWACCEL))
  {
    kind.chromaWidth = stream->log2_chroma_w;
    kind.chromaHeight = stream->log2_chroma_h;
  }
  return kind;
}

//! Hades: the chroma of a SurfaceKind as it is said (4:2:0, 4:2:2, 4:4:4), for kodi.log
inline const char* ChromaName(const SurfaceKind& kind)
{
  if (kind.chromaWidth == 1 && kind.chromaHeight == 1)
    return "4:2:0";
  if (kind.chromaWidth == 1 && kind.chromaHeight == 0)
    return "4:2:2";
  if (kind.chromaWidth == 0 && kind.chromaHeight == 0)
    return "4:4:4";
  return kind.chromaWidth < 0 ? "not known" : "another";
}
} // namespace VAAPI
