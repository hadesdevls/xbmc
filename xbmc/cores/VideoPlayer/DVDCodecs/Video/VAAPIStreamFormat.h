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
} // namespace VAAPI
