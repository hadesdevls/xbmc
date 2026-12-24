/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureConvert.h"

#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"
#include "utils/LimitedRange.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <system_error>
#include <thread>
#include <vector>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#if defined(HAVE_DVBRIDGE)
#include "dvbridge_placebo.h"
#include "dvbridge_render.h"
#endif
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

namespace
{

bool CaptureIsDeep(AVPixelFormat format)
{
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  return desc && desc->comp[0].depth > 8;
}

// source coding to width x height BGRA8, channel order and orientation only, no
// tonemap: the Python RenderCapture contract and the SDR fallback.
bool RawToBGRA8(const CaptureResult& result,
                const uint8_t* src0,
                unsigned int width,
                unsigned int height,
                uint8_t* buffer)
{
  // byte-exact fast path for a BGRA source at the requested size (the Python
  // RenderCapture contract): a stride-aware row copy, no swscale rounding
  if (result.format == AV_PIX_FMT_BGRA && result.width == width && result.height == height &&
      result.stride > 0)
  {
    for (unsigned int y = 0; y < height; y++)
      std::memcpy(buffer + static_cast<size_t>(y) * width * 4,
                  src0 + static_cast<size_t>(y) * result.stride, static_cast<size_t>(width) * 4);
    return true;
  }

  SwsContext* context =
      sws_getContext(static_cast<int>(result.width), static_cast<int>(result.height), result.format,
                     static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_BGRA,
                     SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!context)
    return false;

  const uint8_t* src[] = {src0, nullptr, nullptr, nullptr};
  const int srcStride[] = {result.stride, 0, 0, 0};
  uint8_t* dst[] = {buffer, nullptr, nullptr, nullptr};
  const int dstStride[] = {static_cast<int>(width * 4), 0, 0, 0};
  sws_scale(context, src, srcStride, 0, static_cast<int>(result.height), dst, dstStride);
  sws_freeContext(context);
  return true;
}

// swscale forces full range on RGB input, so limited-range RGB is expanded to full
bool ExpandRange(const CaptureResult& result, const uint8_t* src0, std::vector<uint8_t>& out)
{
  const int stride = static_cast<int>(result.width * 8);
  out.resize(static_cast<size_t>(stride) * result.height);

  SwsContext* context =
      sws_getContext(static_cast<int>(result.width), static_cast<int>(result.height), result.format,
                     static_cast<int>(result.width), static_cast<int>(result.height),
                     AV_PIX_FMT_RGBA64LE, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!context)
    return false;

  const uint8_t* src[] = {src0, nullptr, nullptr, nullptr};
  const int srcStride[] = {result.stride, 0, 0, 0};
  uint8_t* dst[] = {out.data(), nullptr, nullptr, nullptr};
  const int dstStride[] = {stride, 0, 0, 0};
  sws_scale(context, src, srcStride, 0, static_cast<int>(result.height), dst, dstStride);
  sws_freeContext(context);

  // black..white of the limited range, scaled to 16-bit -> full 0..65535, alpha left alone
  // (Hades: at the depth of the output: 16 * 257 and 235 * 257 at 8 bits)
  const KODI::UTILS::LIMITED_RANGE::Range range =
      KODI::UTILS::LIMITED_RANGE::Of(result.color.rangeBits);
  const int64_t lo = std::lround(range.black * 65535.0f);
  const int64_t hi = std::lround((range.black + range.scale) * 65535.0f);
  uint16_t* samples = reinterpret_cast<uint16_t*>(out.data());
  const size_t count = out.size() / 2;
  for (size_t i = 0; i < count; i++)
  {
    if (i % 4 == 3)
      continue; // alpha
    const int64_t v = (static_cast<int64_t>(samples[i]) - lo) * 65535 / (hi - lo);
    samples[i] = static_cast<uint16_t>(std::clamp<int64_t>(v, 0, 65535));
  }
  return true;
}

// Color-managed conversion honoring the capture's tags: PQ/HLG BT.2020 input
// tonemapped to 8-bit sRGB BT.709, matching what the thumbnail extractor does.
// (Hades: dstTransfer, the transfer of the result: BT.709 for the thumbnails, the sRGB one for
// the SDR copy of a screenshot)
bool ConvertColorManaged(const CaptureResult& result,
                         const uint8_t* src0,
                         unsigned int width,
                         unsigned int height,
                         uint8_t* buffer,
                         AVColorTransferCharacteristic dstTransfer = AVCOL_TRC_BT709)
{
  std::vector<uint8_t> expanded;
  const uint8_t* srcData = src0;
  AVPixelFormat srcFormat = result.format;
  int srcStride = result.stride;
  if (result.color.range == AVCOL_RANGE_MPEG && ExpandRange(result, src0, expanded))
  {
    srcData = expanded.data();
    srcFormat = AV_PIX_FMT_RGBA64LE;
    srcStride = static_cast<int>(result.width * 8);
  }

  bool converted = false;

#if LIBSWSCALE_BUILD >= AV_VERSION_INT(9, 0, 100)
  {
    AVFrame* srcFrame = av_frame_alloc();
    AVFrame* dstFrame = av_frame_alloc();
    SwsContext* sws = sws_alloc_context();
    if (srcFrame && dstFrame && sws)
    {
      srcFrame->width = static_cast<int>(result.width);
      srcFrame->height = static_cast<int>(result.height);
      srcFrame->format = srcFormat;
      srcFrame->data[0] = const_cast<uint8_t*>(srcData);
      srcFrame->linesize[0] = srcStride; // signed; negative = bottom-up
      srcFrame->colorspace = AVCOL_SPC_RGB;
      srcFrame->color_range = AVCOL_RANGE_JPEG; // full: raw was full, or expanded above
      srcFrame->color_primaries = static_cast<AVColorPrimaries>(result.color.primaries);
      srcFrame->color_trc = static_cast<AVColorTransferCharacteristic>(result.color.transfer);

      // the source peak: without it swscale assumes the full PQ range and crushes.
      // (Hades: swscale reads the peak of the mastering display only, not MaxCLL: the peak of
      // CaptureSourcePeak() is given to it there, 1000 where none is known)
      if (result.color.transfer == AVCOL_TRC_SMPTE2084)
      {
        AVMasteringDisplayMetadata* mdm = av_mastering_display_metadata_create_side_data(srcFrame);
        if (mdm)
        {
          if (result.hasDisplayMetadata)
            *mdm = result.displayMetadata;
          if (!mdm->has_luminance)
            mdm->min_luminance = AVRational{0, 1};
          mdm->max_luminance =
              AVRational{static_cast<int>(std::lround(CaptureSourcePeak(result) * 10000.0)), 10000};
          mdm->has_luminance = 1;
        }
      }
      else if (result.hasDisplayMetadata)
      {
        AVMasteringDisplayMetadata* mdm = av_mastering_display_metadata_create_side_data(srcFrame);
        if (mdm)
          *mdm = result.displayMetadata;
      }
      if (result.hasLightMetadata)
      {
        AVContentLightMetadata* clm = av_content_light_metadata_create_side_data(srcFrame);
        if (clm)
          *clm = result.lightMetadata;
      }

      dstFrame->width = static_cast<int>(width);
      dstFrame->height = static_cast<int>(height);
      dstFrame->format = AV_PIX_FMT_BGRA;
      dstFrame->data[0] = buffer;
      dstFrame->linesize[0] = static_cast<int>(width * 4);
      dstFrame->colorspace = AVCOL_SPC_RGB;
      dstFrame->color_range = AVCOL_RANGE_JPEG;
      dstFrame->color_primaries = AVCOL_PRI_BT709;
      dstFrame->color_trc = dstTransfer;

      sws->flags = SWS_BILINEAR;
      // stated explicitly: the default intent is relative colorimetric, which clips
      sws->intent = SWS_INTENT_PERCEPTUAL;

      const int res = sws_scale_frame(sws, dstFrame, srcFrame);
      if (res < 0)
        CLog::LogF(LOGWARNING, "sws_scale_frame failed ({}), using legacy conversion", res);
      else
        converted = true;
    }
    sws_free_context(&sws);
    av_frame_free(&srcFrame);
    av_frame_free(&dstFrame);
  }
#endif

  if (!converted)
  {
    // pre-CMS swscale cannot tonemap: plain-convert so the image at least has
    // the right size and depth; the output coding stays baked in
    SwsContext* context =
        sws_getContext(static_cast<int>(result.width), static_cast<int>(result.height), srcFormat,
                       static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_BGRA,
                       SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!context)
      return false;
    const uint8_t* src[] = {srcData, nullptr, nullptr, nullptr};
    const int srcStrides[] = {srcStride, 0, 0, 0};
    uint8_t* dst[] = {buffer, nullptr, nullptr, nullptr};
    const int dstStride[] = {static_cast<int>(width * 4), 0, 0, 0};
    sws_scale(context, src, srcStrides, 0, static_cast<int>(result.height), dst, dstStride);
    sws_freeContext(context);
    converted = true;
  }

  return converted;
}

#if defined(HAVE_DVBRIDGE)
// Hades: an HDR capture as PQ, BT.2020, full range, 16 bits a component (RGBA64LE), at its own size:
// a PQ one as it is coded, an HLG one as the light of an HLG display of DVBRIDGE_HLG_NOMINAL_PEAK
// (BT.2100, the peak the renderer takes HLG at)
bool ToPQ64(const CaptureResult& result, const uint8_t* src0, std::vector<uint16_t>& out)
{
  std::vector<uint8_t> expanded;
  const uint8_t* srcData = src0;
  AVPixelFormat srcFormat = result.format;
  int srcStride = result.stride;
  if (result.color.range == AVCOL_RANGE_MPEG && ExpandRange(result, src0, expanded))
  {
    srcData = expanded.data();
    srcFormat = AV_PIX_FMT_RGBA64LE;
    srcStride = static_cast<int>(result.width * 8);
  }
  out.assign(static_cast<size_t>(result.width) * result.height * 4, 0);

  bool converted = false;
  AVFrame* srcFrame = av_frame_alloc();
  AVFrame* dstFrame = av_frame_alloc();
  SwsContext* sws = sws_alloc_context();
  if (srcFrame && dstFrame && sws)
  {
    srcFrame->width = dstFrame->width = static_cast<int>(result.width);
    srcFrame->height = dstFrame->height = static_cast<int>(result.height);
    srcFrame->format = srcFormat;
    srcFrame->data[0] = const_cast<uint8_t*>(srcData);
    srcFrame->linesize[0] = srcStride; // signed; negative = bottom-up
    dstFrame->format = AV_PIX_FMT_RGBA64LE;
    dstFrame->data[0] = reinterpret_cast<uint8_t*>(out.data());
    dstFrame->linesize[0] = static_cast<int>(result.width * 8);
    srcFrame->colorspace = dstFrame->colorspace = AVCOL_SPC_RGB;
    srcFrame->color_range = dstFrame->color_range = AVCOL_RANGE_JPEG;
    srcFrame->color_primaries = static_cast<AVColorPrimaries>(result.color.primaries);
    dstFrame->color_primaries = AVCOL_PRI_BT2020;
    srcFrame->color_trc = static_cast<AVColorTransferCharacteristic>(result.color.transfer);
    dstFrame->color_trc = AVCOL_TRC_SMPTE2084;
    // HLG to PQ at the same peak, so that swscale changes the coding and not the tones (its HLG
    // display is of 1000 cd/m2; HLG's reference white, 0.75, comes out at 203)
    if (result.color.transfer == AVCOL_TRC_ARIB_STD_B67)
    {
      AVMasteringDisplayMetadata* mdm = av_mastering_display_metadata_create_side_data(dstFrame);
      if (mdm)
      {
        mdm->has_luminance = 1;
        mdm->min_luminance = AVRational{0, 1};
        mdm->max_luminance = AVRational{static_cast<int>(DVBRIDGE_HLG_NOMINAL_PEAK), 1};
      }
    }
    sws->flags = SWS_BILINEAR;
    sws->intent = SWS_INTENT_PERCEPTUAL;
    const int res = sws_scale_frame(sws, dstFrame, srcFrame);
    if (res < 0)
      CLog::LogF(LOGWARNING, "sws_scale_frame to PQ failed ({})", res);
    else
      converted = true;
  }
  sws_free_context(&sws);
  av_frame_free(&srcFrame);
  av_frame_free(&dstFrame);
  return converted;
}

// Hades: an HDR (PQ or HLG) capture to width x height 8-bit BGRA in SDR, its tones mapped as the SDR
// output of Hades maps the picture (dvbridge_sdr_tone_new(): the BT.2390 curve with the knee of ITU-R
// BT.2408, from the peak of CaptureSourcePeak(), to the reference white of 203 cd/m2). swscale then
// maps the gamut (perceptually, as libplacebo does) and codes it in dstTransfer; it is told that the
// picture was mastered at that white, so its own tone mapping (a spline, darker: libplacebo's default
// curve, not the one of the SDR output) has nothing left to do.
bool ConvertAsSdrOutput(const CaptureResult& result,
                        const uint8_t* src0,
                        unsigned int width,
                        unsigned int height,
                        uint8_t* buffer,
                        AVColorTransferCharacteristic dstTransfer)
{
  std::vector<uint16_t> pq;
  if (!ToPQ64(result, src0, pq))
    return false;

  const bool hlg = result.color.transfer == AVCOL_TRC_ARIB_STD_B67;
  const AVMasteringDisplayMetadata& d = result.displayMetadata;
  float xy[8];
  const bool known = !hlg && result.hasDisplayMetadata && d.has_primaries;
  if (known)
  {
    const AVRational q[8] = {d.display_primaries[0][0], d.display_primaries[0][1],
                             d.display_primaries[1][0], d.display_primaries[1][1],
                             d.display_primaries[2][0], d.display_primaries[2][1],
                             d.white_point[0],          d.white_point[1]};
    for (int i = 0; i < 8; ++i)
      xy[i] = q[i].den ? static_cast<float>(av_q2d(q[i])) : 0.0f;
  }
  const float peak =
      hlg ? DVBRIDGE_HLG_NOMINAL_PEAK : static_cast<float>(CaptureSourcePeak(result));
  const float fall =
      !hlg && result.hasLightMetadata ? static_cast<float>(result.lightMetadata.MaxFALL) : 0.0f;
  dvbridge_sdr_tone* tone = dvbridge_sdr_tone_new(peak, 0.0f, fall, known ? xy : nullptr);
  if (!tone)
    return false;
  // every pixel on its own, so the pixels are shared out among up to 8 threads (a 3840x2160
  // capture is 8 million pixels, the mapping of one is some 30 powers), at most half of the cores:
  // a screenshot taken during playback leaves the rest to the decoding; the same values either way
  const auto map = [&pq, tone](size_t first, size_t last)
  {
    for (size_t i = first * 4; i < last * 4; i += 4)
    {
      float px[3] = {pq[i] / 65535.0f, pq[i + 1] / 65535.0f, pq[i + 2] / 65535.0f};
      dvbridge_sdr_tone_pq(tone, px);
      for (int c = 0; c < 3; c++)
        pq[i + c] = static_cast<uint16_t>(std::lround(std::clamp(px[c], 0.0f, 1.0f) * 65535.0f));
    }
  };
  const size_t count = pq.size() / 4;
  const size_t workers =
      count < 65536 ? 1 : std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 8);
  const size_t share = (count + workers - 1) / workers;
  std::vector<std::thread> threads;
  for (size_t w = 1; w < workers && w * share < count; ++w)
  {
    const size_t first = w * share, last = std::min(count, first + share);
    try
    {
      threads.emplace_back(map, first, last);
    }
    catch (const std::system_error&)
    {
      map(first, last); // (no thread to be had: this one does that share)
    }
  }
  map(0, std::min(count, share));
  for (std::thread& thread : threads)
    thread.join();
  dvbridge_sdr_tone_free(tone);

  CaptureResult mapped;
  mapped.width = result.width;
  mapped.height = result.height;
  mapped.stride = static_cast<int>(result.width * 8);
  mapped.format = AV_PIX_FMT_RGBA64LE;
  mapped.color = result.color;
  mapped.color.primaries = AVCOL_PRI_BT2020;
  mapped.color.transfer = AVCOL_TRC_SMPTE2084;
  mapped.color.range = AVCOL_RANGE_JPEG;
  mapped.hasDisplayMetadata = true;
  mapped.displayMetadata = {};
  if (known)
  {
    std::memcpy(mapped.displayMetadata.display_primaries, d.display_primaries,
                sizeof(d.display_primaries));
    std::memcpy(mapped.displayMetadata.white_point, d.white_point, sizeof(d.white_point));
    mapped.displayMetadata.has_primaries = 1;
  }
  mapped.displayMetadata.has_luminance = 1;
  mapped.displayMetadata.min_luminance = AVRational{0, 1};
  mapped.displayMetadata.max_luminance = AVRational{static_cast<int>(DVBRIDGE_SDR_WHITE), 1};
  return ConvertColorManaged(mapped, reinterpret_cast<const uint8_t*>(pq.data()), width, height,
                             buffer, dstTransfer);
}
#endif

} // namespace

bool CaptureCopyBGRA8(const CaptureResult& result,
                      unsigned int width,
                      unsigned int height,
                      uint8_t* buffer)
{
  if (!result.pixels || result.width == 0 || result.height == 0 || width == 0 || height == 0)
    return false;

  CScopedCapturePixels lock(*result.pixels);
  if (!lock.data())
    return false;

  return RawToBGRA8(result, CaptureSrcRow0(lock.data(), result.stride, result.height), width,
                    height, buffer);
}

bool CaptureToBGRA(const CaptureResult& result,
                   unsigned int width,
                   unsigned int height,
                   uint8_t* buffer)
{
  if (!result.pixels || result.width == 0 || result.height == 0 || width == 0 || height == 0)
    return false;

  // tonemap by tags, not depth: an 8-bit PQ capture still needs the treatment
  const bool hdr = result.color.transfer == AVCOL_TRC_SMPTE2084 ||
                   result.color.transfer == AVCOL_TRC_ARIB_STD_B67;

  CScopedCapturePixels lock(*result.pixels);
  if (!lock.data())
    return false;
  const uint8_t* src0 = CaptureSrcRow0(lock.data(), result.stride, result.height);

#if defined(HAVE_DVBRIDGE)
  // (Hades: an HDR one as the SDR output maps it)
  if (hdr)
    return ConvertAsSdrOutput(result, src0, width, height, buffer, AVCOL_TRC_BT709);
#endif
  if (CaptureIsDeep(result.format) || hdr)
    return ConvertColorManaged(result, src0, width, height, buffer);

  return RawToBGRA8(result, src0, width, height, buffer);
}

double CaptureSourcePeak(const CaptureResult& result, bool* assumed)
{
  if (assumed)
    *assumed = false;
  if (result.color.transfer != AVCOL_TRC_SMPTE2084)
    return 0.0;
  const double mastering = result.hasDisplayMetadata && result.displayMetadata.has_luminance &&
                                   result.displayMetadata.max_luminance.den > 0
                               ? av_q2d(result.displayMetadata.max_luminance)
                               : 0.0;
  const double maxCll = result.hasLightMetadata && result.lightMetadata.MaxCLL >= 100
                            ? static_cast<double>(result.lightMetadata.MaxCLL)
                            : 0.0;
  if (maxCll > 0.0 && (mastering <= 0.0 || maxCll < mastering))
    return std::min(maxCll, 10000.0);
  if (mastering > 0.0)
    return std::min(mastering, 10000.0);
  if (assumed)
    *assumed = true;
  return 1000.0;
}

bool CaptureToSdrCopy(const CaptureResult& result, uint8_t* buffer)
{
  if (!result.pixels || result.width == 0 || result.height == 0 ||
      (result.color.transfer != AVCOL_TRC_SMPTE2084 &&
       result.color.transfer != AVCOL_TRC_ARIB_STD_B67))
    return false;

  CScopedCapturePixels lock(*result.pixels);
  if (!lock.data())
    return false;
#if defined(HAVE_DVBRIDGE)
  return ConvertAsSdrOutput(result, CaptureSrcRow0(lock.data(), result.stride, result.height),
                            result.width, result.height, buffer, AVCOL_TRC_IEC61966_2_1);
#else
  return ConvertColorManaged(result, CaptureSrcRow0(lock.data(), result.stride, result.height),
                             result.width, result.height, buffer, AVCOL_TRC_IEC61966_2_1);
#endif
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
