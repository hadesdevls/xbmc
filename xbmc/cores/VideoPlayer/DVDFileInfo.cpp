/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFileInfo.h"

#include "DVDInputStreams/DVDInputStream.h"
#include "DVDStreamInfo.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "filesystem/StackDirectory.h"
#include "guilib/Texture.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#include "playlists/PlayListM3U.h"
#include "pvr/utils/PVRStreamUtils.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/DolbyVisionLibrary.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#ifdef HAVE_LIBBLURAY
#include "DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDDemuxers/DVDDemuxVobsub.h"
#include "DVDDemuxers/DVDFactoryDemuxer.h"
#include "DVDInputStreams/DVDFactoryInputStream.h"
#include "Process/ProcessInfo.h"
#include "Util.h"
#include "filesystem/File.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#ifdef HAVE_DVBRIDGE
#include "dvbridge_probe.h"
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

using namespace KODI;

namespace
{
//! Hades: StopReadings()
std::atomic<bool> g_readingsStopped{false};

//! Hades: whether the reads of a call that was given stop are not wanted any more
bool ReadingsStopped(const std::atomic<bool>* stop)
{
  return g_readingsStopped.load() || (stop && stop->load());
}

//! Hades: the check a demuxer is given to stop where stop says so (it is called by the thread that
//! reads, and stop belongs to whoever may set it: it outlives the call)
std::function<bool()> CancelCheck(const std::atomic<bool>* stop)
{
  return [stop] { return ReadingsStopped(stop); };
}
} // namespace

void CDVDFileInfo::StopReadings()
{
  g_readingsStopped = true;
}

bool CDVDFileInfo::AreReadingsStopped()
{
  return ReadingsStopped(nullptr);
}

bool CDVDFileInfo::GetFileDuration(const std::string& path,
                                   int& duration,
                                   const std::atomic<bool>* stop)
{
  std::unique_ptr<CDVDDemux> demux;

  CFileItem item(path, false);
  auto input = CDVDFactoryInputStream::CreateInputStream(NULL, item);
  if (!input)
    return false;

  // A DVD can only be read through a navigator driven by a player, and the title that would
  // give a meaningful duration is not known here anyway
  if (input->IsStreamType(DVDSTREAM_TYPE_DVD) || !input->Open())
    return false;

  demux.reset(CDVDFactoryDemuxer::CreateDemuxer(input, true, CancelCheck(stop)));
  if (!demux)
    return false;

  duration = demux->GetStreamLength();
  if (duration > 0)
    return true;
  else
    return false;
}

int DegreeToOrientation(int degrees)
{
  switch(degrees)
  {
    case 90:
      return 5;
    case 180:
      return 2;
    case 270:
      return 7;
    default:
      return 0;
  }
}

namespace
{
// The packets of the other streams are dropped, so only the video packets count against the
// budget: lossless audio alone brings dozens per video frame. The amount read is limited too.
constexpr int MAX_VIDEO_PACKETS = 640;
constexpr int64_t MAX_READ_BYTES = 64 * 1024 * 1024;
} // unnamed namespace

bool CDVDFileInfo::SeekAndDecodeFirstPicture(CDVDDemux& demuxer,
                                             CDVDVideoCodec& codec,
                                             int videoStream,
                                             int64_t seekTo_ms,
                                             VideoPicture& picture,
                                             int& packetsTried)
{
  if (!demuxer.SeekTime(static_cast<double>(seekTo_ms), true))
    return false;

  CDVDVideoCodec::VCReturn iDecoderState = CDVDVideoCodec::VC_NONE;

  int videoPacketsLeft = MAX_VIDEO_PACKETS;
  int64_t bytesLeft = MAX_READ_BYTES;
  bool keyFrameSeen = !demuxer.ReportsKeyFrames();
  while (videoPacketsLeft > 0 && bytesLeft > 0)
  {
    DemuxPacket* pPacket = demuxer.Read();
    packetsTried++;

    if (!pPacket)
      break;

    bytesLeft -= pPacket->iSize;

    if (pPacket->iStreamId != videoStream)
    {
      // A read that returned nothing counts like a video packet, so that a stalled source ends too
      if (pPacket->iSize == 0)
        --videoPacketsLeft;

      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    --videoPacketsLeft;

    // A seek can land between keyframes, nothing before the first one can be decoded
    keyFrameSeen = keyFrameSeen || pPacket->keyFrame;
    if (!keyFrameSeen)
    {
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    codec.AddData(*pPacket);
    CDVDDemuxUtils::FreeDemuxPacket(pPacket);

    iDecoderState = CDVDVideoCodec::VC_NONE;
    while (iDecoderState == CDVDVideoCodec::VC_NONE)
    {
      iDecoderState = codec.GetPicture(&picture);
    }

    if (iDecoderState == CDVDVideoCodec::VC_PICTURE)
    {
      if (!(picture.iFlags & DVP_FLAG_DROPPED))
        break;
    }
  }

  return iDecoderState == CDVDVideoCodec::VC_PICTURE && !(picture.iFlags & DVP_FLAG_DROPPED);
}

namespace
{
#if LIBSWSCALE_BUILD >= AV_VERSION_INT(9, 0, 100)
//! Hades: a swscale context kept from one thumbnail to the next. A context that maps the colours of
//! a picture (primaries other than BT.709, or HDR to SDR) generates a 3D LUT when it is set up, and
//! a new context did that for every thumbnail: for a DVD (BT.470 system B/G primaries) about 0.4 s
//! with 32 threads, 1.4 s on 4 cores and 3.7 s on one. A kept context generates it again only when
//! the next picture differs in size, format, colour tags or mastering display. One thumbnail uses
//! it at a time; one that finds it in use takes a context of its own, as before. It is never freed,
//! so that a thumbnail still converting while Kodi exits cannot lose it.
struct KeptSwsContext
{
  std::mutex inUse;
  SwsContext* context{nullptr};
};

//! The kept context when it is free, else a new context for this conversion only
class CThumbnailSws
{
public:
  explicit CThumbnailSws(KeptSwsContext* kept)
  {
    if (kept)
    {
      m_lock = std::unique_lock(kept->inUse, std::try_to_lock);
      if (m_lock.owns_lock())
      {
        if (!kept->context)
          kept->context = sws_alloc_context();
        m_kept = kept;
        m_context = kept->context;
        return;
      }
    }
    m_context = sws_alloc_context();
  }

  ~CThumbnailSws()
  {
    if (!m_kept)
      sws_free_context(&m_context);
  }

  CThumbnailSws(const CThumbnailSws&) = delete;
  CThumbnailSws& operator=(const CThumbnailSws&) = delete;

  SwsContext* Get() const { return m_context; }
  bool IsKept() const { return m_kept != nullptr; }

  //! After a failure the next thumbnail starts with a new context
  void Drop()
  {
    if (!m_kept)
      return;
    sws_free_context(&m_kept->context);
    m_context = nullptr;
  }

private:
  std::unique_lock<std::mutex> m_lock;
  KeptSwsContext* m_kept{nullptr};
  SwsContext* m_context{nullptr};
};

//! The context of a picture up to this size is kept: what it holds, its LUT and the picture in
//! RGBA64 twice, is a few MB
constexpr unsigned int KEPT_PICTURE_PIXELS = 1024 * 576;

KeptSwsContext* KeptSmallPictureContext()
{
  static auto* const kept = new KeptSwsContext;
  return kept;
}

//! The picture to the thumbnail in one swscale context, the kept one if `keep`
int ConvertInOnePass(const AVFrame* picture, AVFrame* thumbnail, bool keep, bool& kept)
{
  CThumbnailSws sws(keep ? KeptSmallPictureContext() : nullptr);
  kept = sws.IsKept();
  if (!sws.Get())
    return AVERROR(ENOMEM);

  sws.Get()->flags = SWS_BILINEAR;
  sws.Get()->intent = SWS_INTENT_PERCEPTUAL;
  const int res = sws_scale_frame(sws.Get(), thumbnail, picture);
  if (res < 0)
    sws.Drop();
  return res;
}

KeptSwsContext* KeptToneMappingContext()
{
  static auto* const kept = new KeptSwsContext;
  return kept;
}

//! Hades: tone map an HDR picture to the thumbnail in three steps: the picture to RGBA64 in its
//! own encoding, the tone mapping of that in place, and the scale to the thumbnail. In one context
//! swscale converted the picture to RGBA64 and mapped it into a second RGBA64 picture, both at
//! the size of the picture (66 MB each at 3840x2160), and a new context generated its 3D LUT for
//! every thumbnail. The mapping is the same (perceptual, the same LUT) and done at the same size,
//! before the scale, so highlights are mapped before they are averaged. The mapping step is a
//! context of its own that holds only its LUT and is kept; its 3D LUT is applied pixel by pixel,
//! which lets it write over its input.
int ToneMapThumbnail(const AVFrame* picture, AVFrame* thumbnail, bool& kept)
{
  AVFrame* full = av_frame_alloc();
  AVFrame* mapped = av_frame_alloc();
  int res = full && mapped ? 0 : AVERROR(ENOMEM);

  if (res >= 0)
    res = av_frame_copy_props(full, picture);
  if (res >= 0)
  {
    full->width = picture->width;
    full->height = picture->height;
    full->format = AV_PIX_FMT_RGBA64;
    full->colorspace = AVCOL_SPC_RGB;
    full->color_range = AVCOL_RANGE_JPEG;
    full->chroma_location = AVCHROMA_LOC_UNSPECIFIED;
    res = av_frame_get_buffer(full, 0);
  }
  if (res >= 0)
  {
    CThumbnailSws toRgb(nullptr);
    res = toRgb.Get() ? 0 : AVERROR(ENOMEM);
    if (res >= 0)
    {
      toRgb.Get()->flags = SWS_BILINEAR;
      res = sws_scale_frame(toRgb.Get(), full, picture);
    }
  }
  if (res >= 0)
  {
    mapped->width = full->width;
    mapped->height = full->height;
    mapped->format = AV_PIX_FMT_RGBA64;
    mapped->data[0] = full->data[0];
    mapped->linesize[0] = full->linesize[0];
    mapped->colorspace = AVCOL_SPC_RGB;
    mapped->color_range = AVCOL_RANGE_JPEG;
    mapped->color_primaries = thumbnail->color_primaries;
    mapped->color_trc = thumbnail->color_trc;

    CThumbnailSws toneMap(KeptToneMappingContext());
    kept = toneMap.IsKept();
    res = toneMap.Get() ? 0 : AVERROR(ENOMEM);
    if (res >= 0)
    {
      toneMap.Get()->flags = SWS_BILINEAR;
      toneMap.Get()->intent = SWS_INTENT_PERCEPTUAL;
      res = sws_scale_frame(toneMap.Get(), mapped, full);
      if (res < 0)
        toneMap.Drop();
    }
  }
  if (res >= 0)
  {
    CThumbnailSws toThumbnail(nullptr);
    res = toThumbnail.Get() ? 0 : AVERROR(ENOMEM);
    if (res >= 0)
    {
      toThumbnail.Get()->flags = SWS_BILINEAR;
      res = sws_scale_frame(toThumbnail.Get(), thumbnail, mapped);
    }
  }

  // mapped borrows the buffer of full
  av_frame_free(&mapped);
  av_frame_free(&full);
  return res;
}
#endif

// The tone curve is ln(1 + k * nits) / ln(1 + k * peak) with
// k = TONE_MAP_HIGHLIGHT_COMPRESSION / TONE_MAP_REFERENCE_WHITE. It is almost linear in the shadows
// and logarithmic above, so the highlights keep their detail and the peak ends at white.
//! Reference white of PQ content in nits, ITU-R BT.2408
constexpr float TONE_MAP_REFERENCE_WHITE = 203.0f;
//! The higher the value, the more the highlights are compressed
constexpr float TONE_MAP_HIGHLIGHT_COMPRESSION = 3.0f;

bool IsBT2020HDR(const VideoPicture& picture)
{
  return picture.color_primaries == AVCOL_PRI_BT2020 &&
         (picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
          picture.color_transfer == AVCOL_TRC_ARIB_STD_B67);
}

//! Peak luminance of the content in nits, MaxCLL or else the mastering display peak.
float GetPeakLuminance(const VideoPicture& picture)
{
  if (picture.hasLightMetadata && picture.lightMetadata.MaxCLL)
    return static_cast<float>(picture.lightMetadata.MaxCLL);

  if (picture.hasDisplayMetadata && picture.displayMetadata.has_luminance &&
      picture.displayMetadata.max_luminance.den)
  {
    const float luminance = static_cast<float>(av_q2d(picture.displayMetadata.max_luminance));
    if (luminance > 0.0f)
      return luminance;
  }

  return 1000.0f;
}

//! Linear light to the sRGB encoding, which has a linear segment near black.
float LinearToSrgb(float linear)
{
  return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
}

//! Tone map a PQ or HLG BT.2020 picture to BT.709. libswscale's color management builds a 3D LUT
//! for every source colorspace, which takes seconds on weak CPUs, so the scaled down picture
//! is mapped pixel by pixel instead.
bool ToneMapToTexture(const VideoPicture& picture,
                      uint8_t* planes[],
                      int stride[],
                      CTexture& texture)
{
  const int width = static_cast<int>(texture.GetWidth());
  const int height = static_cast<int>(texture.GetHeight());

  SwsContext* context =
      sws_getContext(picture.iWidth, picture.iHeight, picture.videoBuffer->GetFormat(), width,
                     height, AV_PIX_FMT_RGB48, SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!context)
    return false;

  sws_setColorspaceDetails(context, sws_getCoefficients(picture.color_space),
                           picture.color_range == 1 ? 1 : 0, sws_getCoefficients(AVCOL_SPC_BT709),
                           1, 0, 1 << 16, 1 << 16);
  std::vector<uint16_t> rgb(static_cast<size_t>(width) * height * 3);
  uint8_t* src[4] = {planes[0], planes[1], planes[2], nullptr};
  int srcStride[4] = {stride[0], stride[1], stride[2], 0};
  uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(rgb.data()), nullptr, nullptr, nullptr};
  int dstStride[4] = {width * 6, 0, 0, 0};
  const int rows = sws_scale(context, src, srcStride, 0, picture.iHeight, dst, dstStride);
  sws_freeContext(context);
  if (rows != height)
    return false;

  constexpr int LUT_BITS = 12;
  constexpr int LUT_SIZE = 1 << LUT_BITS;
  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;

  // Linear light, 1.0 = 10000 nits for PQ and scene light for HLG
  std::array<float, LUT_SIZE> toLinear;
  // HLG OOTF of a 1000 nit display: one gain from the scene luminance for all channels
  std::array<float, LUT_SIZE> hlgGain{};
  for (int i = 0; i < LUT_SIZE; i++)
  {
    const double v = static_cast<double>(i) / (LUT_SIZE - 1);
    if (pq)
    {
      constexpr double m1 = 2610.0 / 16384;
      constexpr double m2 = 2523.0 / 32;
      constexpr double c1 = 3424.0 / 4096;
      constexpr double c2 = 2413.0 / 128;
      constexpr double c3 = 2392.0 / 128;
      const double p = std::pow(v, 1 / m2);
      toLinear[i] = static_cast<float>(std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1 / m1));
    }
    else
    {
      // Inverse OETF
      constexpr double a = 0.17883277;
      constexpr double b = 0.28466892;
      constexpr double c = 0.55991073;
      const double e = v <= 0.5 ? v * v / 3 : (std::exp((v - c) / a) + b) / 12;
      toLinear[i] = static_cast<float>(std::min(e, 1.0));
      hlgGain[i] = static_cast<float>(0.1 * std::pow(v, 0.2));
    }
  }

  // Metadata can be missing or wrong, keep the peak in the range HDR masters are graded in
  const float peak = std::clamp(pq ? GetPeakLuminance(picture) : 1000.0f, 1000.0f, 10000.0f);

  const float logPeak =
      std::log1p(TONE_MAP_HIGHLIGHT_COMPRESSION * peak / TONE_MAP_REFERENCE_WHITE);
  // Indexed by the square root of the light relative to the peak, for precision in the shadows
  std::array<float, LUT_SIZE> toTone;
  std::array<uint8_t, LUT_SIZE> toDisplay;
  for (int i = 0; i < LUT_SIZE; i++)
  {
    const float s = static_cast<float>(i) / (LUT_SIZE - 1);
    const float nits = s * s * peak;
    toTone[i] =
        std::log1p(TONE_MAP_HIGHLIGHT_COMPRESSION * nits / TONE_MAP_REFERENCE_WHITE) / logPeak;
    toDisplay[i] = static_cast<uint8_t>(std::lround(LinearToSrgb(s * s) * 255.0f));
  }

  const auto display = [&toDisplay](float linear)
  {
    const float s = std::sqrt(std::clamp(linear, 0.0f, 1.0f));
    return toDisplay[static_cast<int>(s * (LUT_SIZE - 1) + 0.5f)];
  };

  const auto tone = [&toTone](float relative)
  {
    const float s = std::sqrt(std::clamp(relative, 0.0f, 1.0f));
    return toTone[static_cast<int>(s * (LUT_SIZE - 1) + 0.5f)];
  };

  const float toRelative = 10000.0f / peak;

  for (int y = 0; y < height; y++)
  {
    const uint16_t* in = rgb.data() + static_cast<size_t>(y) * width * 3;
    uint8_t* out = texture.GetPixels() + static_cast<size_t>(y) * texture.GetPitch();
    for (int x = 0; x < width; x++, in += 3, out += 4)
    {
      float r = toLinear[in[0] >> (16 - LUT_BITS)];
      float g = toLinear[in[1] >> (16 - LUT_BITS)];
      float b = toLinear[in[2] >> (16 - LUT_BITS)];
      float luma = 0.2627f * r + 0.6780f * g + 0.0593f * b;
      float gain = 1.0f;
      if (!pq)
      {
        gain = hlgGain[static_cast<int>(luma * (LUT_SIZE - 1) + 0.5f)];
        luma *= gain;
      }
      // Tone map the luminance and scale the color with it, which keeps the ratios between
      // the channels. A curve applied per channel lifts a small channel more than a bright
      // one and turns the color pale.
      if (luma > 0.0f)
        gain *= tone(luma * toRelative) / luma;
      r *= gain;
      g *= gain;
      b *= gain;
      // BT.2020 to BT.709 primaries
      const float red = 1.6605f * r - 0.5876f * g - 0.0728f * b;
      const float green = -0.1246f * r + 1.1329f * g - 0.0083f * b;
      const float blue = -0.0182f * r - 0.1006f * g + 1.1187f * b;
      // No gamut mapping: components below black or above white are clipped
      out[0] = display(blue);
      out[1] = display(green);
      out[2] = display(red);
      out[3] = 0xff;
    }
  }
  return true;
}

//! Convert a decoded picture to a BGRA texture sized for the thumbnail cache.
std::unique_ptr<CTexture> PictureToTexture(const VideoPicture& picture, const CDVDStreamInfo& hint)
{
  const unsigned int nWidth =
      std::min(picture.iDisplayWidth,
               CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_imageRes);
  double aspect =
      static_cast<double>(picture.iDisplayWidth) / static_cast<double>(picture.iDisplayHeight);
  if (hint.forced_aspect && hint.aspect != 0)
    aspect = hint.aspect;
  const auto nHeight = static_cast<unsigned int>(static_cast<double>(nWidth) / aspect);

  std::unique_ptr<CTexture> result = CTexture::CreateTexture(nWidth, nHeight);
  result->SetAlpha(false);
  result->SetOrientation(DegreeToOrientation(hint.orientation));

  uint8_t* planes[YuvImage::MAX_PLANES];
  int stride[YuvImage::MAX_PLANES];
  picture.videoBuffer->GetPlanes(planes);
  picture.videoBuffer->GetStrides(stride);

  bool converted = false;

#if LIBSWSCALE_BUILD >= AV_VERSION_INT(9, 0, 100)
  // Hades: every picture keeps the colour management, BT.601 and BT.470 system B/G primaries (DVD,
  // SD) among them: without it they are farther from the picture. Its 3D LUT is built once for a
  // run of small pictures (KeptSmallPictureContext()). A PQ or HLG picture, with BT.2020 primaries
  // or others, is tone mapped at its own size, before the scale (ToneMapThumbnail()).
  if (!converted)
  {
    const auto start = std::chrono::steady_clock::now();
    const bool hdr = picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                     picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
    AVFrame* srcFrame = av_frame_alloc();
    AVFrame* dstFrame = av_frame_alloc();
    if (srcFrame && dstFrame)
    {
      srcFrame->width = static_cast<int>(picture.iWidth);
      srcFrame->height = static_cast<int>(picture.iHeight);
      srcFrame->format = picture.videoBuffer->GetFormat();
      for (int i = 0; i < YuvImage::MAX_PLANES; i++)
      {
        srcFrame->data[i] = planes[i];
        srcFrame->linesize[i] = stride[i];
      }
      srcFrame->colorspace = picture.color_space;
      srcFrame->color_range = picture.color_range == 1 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
      srcFrame->color_primaries = picture.color_primaries;
      srcFrame->color_trc = picture.color_transfer;
      srcFrame->chroma_location = picture.chroma_position;

      if (picture.hasDisplayMetadata)
      {
        AVMasteringDisplayMetadata* mdm = av_mastering_display_metadata_create_side_data(srcFrame);
        if (mdm)
          *mdm = picture.displayMetadata;
      }
      if (picture.hasLightMetadata)
      {
        AVContentLightMetadata* clm = av_content_light_metadata_create_side_data(srcFrame);
        if (clm)
          *clm = picture.lightMetadata;
      }

      dstFrame->width = static_cast<int>(nWidth);
      dstFrame->height = static_cast<int>(nHeight);
      dstFrame->format = AV_PIX_FMT_BGRA;
      dstFrame->data[0] = result->GetPixels();
      dstFrame->linesize[0] = static_cast<int>(result->GetPitch());
      dstFrame->colorspace = AVCOL_SPC_RGB;
      dstFrame->color_range = AVCOL_RANGE_JPEG;
      dstFrame->color_primaries = AVCOL_PRI_BT709;
      dstFrame->color_trc = AVCOL_TRC_BT709;

      bool kept = false;
      const int res =
          hdr ? ToneMapThumbnail(srcFrame, dstFrame, kept)
              : ConvertInOnePass(srcFrame, dstFrame,
                                 picture.iWidth * picture.iHeight <= KEPT_PICTURE_PIXELS, kept);
      if (res < 0)
        CLog::LogF(LOGWARNING, "sws_scale_frame failed ({}), using legacy conversion", res);
      else
      {
        converted = true;
        const char* transfer = av_color_transfer_name(picture.color_transfer);
        CLog::LogF(LOGDEBUG, "{}x{} picture ({}) to {}x{}: {}, {} context, {} ms", picture.iWidth,
                   picture.iHeight, transfer ? transfer : "unknown", nWidth, nHeight,
                   hdr ? "tone mapped in three steps" : "one pass", kept ? "kept" : "new",
                   std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count());
      }
    }
    av_frame_free(&srcFrame);
    av_frame_free(&dstFrame);
  }
#endif

  // Hades: a PQ or HLG BT.2020 picture that the colour management did not convert (an swscale
  // older than 9.0.100, or a conversion that failed) is tone mapped at the size of the thumbnail,
  // rather than converted below without a tone mapping
  if (!converted && IsBT2020HDR(picture))
    converted = ToneMapToTexture(picture, planes, stride, *result);

  if (!converted)
  {
    struct SwsContext* context =
        sws_getContext(picture.iWidth, picture.iHeight, picture.videoBuffer->GetFormat(), nWidth,
                       nHeight, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);

    if (context)
    {
      // dstRange is ignored for RGB destinations; the tables drive YUV->RGB
      sws_setColorspaceDetails(context, sws_getCoefficients(picture.color_space),
                               picture.color_range == 1 ? 1 : 0,
                               sws_getCoefficients(AVCOL_SPC_BT709), 1, 0, 1 << 16, 1 << 16);
      uint8_t* src[4] = {planes[0], planes[1], planes[2], 0};
      int srcStride[] = {stride[0], stride[1], stride[2], 0};
      uint8_t* dst[] = {result->GetPixels(), 0, 0, 0};
      int dstStride[] = {static_cast<int>(result->GetPitch()), 0, 0, 0};
      const int rows = sws_scale(context, src, srcStride, 0, picture.iHeight, dst, dstStride);
      sws_freeContext(context);
      if (rows > 0)
        converted = true;
      else
        CLog::LogF(LOGWARNING, "sws_scale failed ({}), no thumbnail", rows);
    }
  }

  if (!converted)
    result.reset();

  return result;
}
} // namespace

std::unique_ptr<CTexture> CDVDFileInfo::ExtractThumbToTexture(const CFileItem& fileItem,
                                                              int chapterNumber)
{
  if (!CanExtract(fileItem))
    return {};

  const std::string redactPath = CURL::GetRedacted(fileItem.GetPath());
  auto start = std::chrono::steady_clock::now();

  CFileItem item(fileItem);
  item.SetMimeTypeForInternetFile();
  auto pInputStream = CDVDFactoryInputStream::CreateInputStream(NULL, item);
  if (!pInputStream)
  {
    CLog::Log(LOGERROR, "InputStream: Error creating stream for {}", redactPath);
    return {};
  }

  if (!pInputStream->Open())
  {
    CLog::Log(LOGERROR, "InputStream: Error opening, {}", redactPath);
    return {};
  }

  // (Hades: stopped, with Kodi closing, by StopReadings())
  std::unique_ptr<CDVDDemux> demuxer{
      CDVDFactoryDemuxer::CreateDemuxer(pInputStream, true, CancelCheck(nullptr))};
  if (!demuxer)
  {
    if (!ReadingsStopped(nullptr))
      CLog::LogF(LOGERROR, "Error creating demuxer");
    return {};
  }

  int nVideoStream = -1;
  int64_t demuxerId = -1;
  for (CDemuxStream* pStream : demuxer->GetStreams())
  {
    if (pStream)
    {
      // ignore if it's a picture attachment (e.g. jpeg artwork)
      // assume the first video stream is the one we want, ie the base layer in DV DTDL files
      if (pStream->type == StreamType::VIDEO && !(pStream->flags & AV_DISPOSITION_ATTACHED_PIC) &&
          nVideoStream == -1)
      {
        nVideoStream = pStream->uniqueId;
        demuxerId = pStream->demuxerId;
      }
      else
        demuxer->EnableStream(pStream->demuxerId, pStream->uniqueId, false);
    }
  }

  int packetsTried = 0;

  std::unique_ptr<CTexture> result{};
  if (nVideoStream != -1)
  {
    std::unique_ptr<CProcessInfo> pProcessInfo(CProcessInfo::CreateInstance());
    std::vector<AVPixelFormat> pixFmts;
    pixFmts.push_back(AV_PIX_FMT_YUV420P);
    pixFmts.push_back(AV_PIX_FMT_YUV420P10);
    pixFmts.push_back(AV_PIX_FMT_YUV422P);
    pixFmts.push_back(AV_PIX_FMT_YUV422P10);
    pixFmts.push_back(AV_PIX_FMT_YUV444P);
    pixFmts.push_back(AV_PIX_FMT_YUV444P10);
    pProcessInfo->SetPixFormats(pixFmts);

    CDVDStreamInfo hint(*demuxer->GetStream(demuxerId, nVideoStream), true);
    hint.codecOptions = CODEC_FORCE_SOFTWARE;
    // Hades: of a stream of two views (KODI::MULTIVIEW) the base view is decoded here, as it
    // always was: a thumbnail is one eye, not two pictures side by side
    hint.multiview = false;

    std::unique_ptr<CDVDVideoCodec> pVideoCodec =
        CDVDFactoryCodec::CreateVideoCodec(hint, *pProcessInfo);

    if (pVideoCodec)
    {
      // Thumbnail position: the chapter start, or one third in
      const int nTotalLen = demuxer->GetStreamLength();
      const bool seekToChapter = chapterNumber > 0 && demuxer->GetChapterCount() > 0;
      const int64_t nSeekTo =
          seekToChapter ? demuxer->GetChapterPos(chapterNumber).count() : nTotalLen / 3;

      CLog::LogF(LOGDEBUG, "seeking to pos {}ms (total: {}ms) in {}", nSeekTo, nTotalLen,
                 redactPath);

      VideoPicture picture = {};
      if (SeekAndDecodeFirstPicture(*demuxer, *pVideoCodec, nVideoStream, nSeekTo, picture,
                                    packetsTried))
        result = PictureToTexture(picture, hint);
      else
        CLog::LogF(LOGDEBUG, "decode failed in {} after {} packets.", redactPath, packetsTried);
    }
  }

  auto end = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
  CLog::LogF(LOGDEBUG, "measured {} ms to extract thumb from file <{}> in {} packets. ",
             duration.count(), redactPath, packetsTried);

  return result;
}

bool CDVDFileInfo::CanExtract(const CFileItem& fileItem)
{
  if (fileItem.IsFolder())
    return false;

  if ((URIUtils::IsPVR(fileItem.GetPath()) &&
       !PVR::UTILS::ProvidesStreamForMetaDataExtraction(fileItem)) ||
      // plugin path not fully resolved
      URIUtils::IsPlugin(fileItem.GetDynPath()) || URIUtils::IsUPnP(fileItem.GetPath()) ||
      NETWORK::IsInternetStream(fileItem) || VIDEO::IsDiscStub(fileItem) ||
      PLAYLIST::IsPlayList(fileItem))
    return false;

  // mostly can't extract from discs and files from discs.
  if (URIUtils::IsBlurayPath(fileItem.GetPath()) || VIDEO::IsBDFile(fileItem) || fileItem.IsDVD() ||
      fileItem.IsDiscImage() || VIDEO::IsDVDFile(fileItem, false, true))
    return false;

  // A resolved disc item keeps the disc file in its path while its dynpath is the bluray://
  // playlist, so the checks above (which look at one or the other) can miss it
  if (URIUtils::IsBlurayPath(fileItem.GetDynPath()) ||
      URIUtils::IsOpticalMediaFile(fileItem.GetPath()) || URIUtils::IsDiscImage(fileItem.GetPath()))
    return false;

  // ..nor from a stack still holding unresolved disc parts.
  // A stack of bluray:// playlists is extractable and DemuxerToStreamDetails() sums their durations
  if (URIUtils::IsDiscImageStack(fileItem.GetDynPath()))
    return false;

  // For HTTP/FTP we only allow extraction when on a LAN
  if (URIUtils::IsRemote(fileItem.GetPath()) && !URIUtils::IsOnLAN(fileItem.GetPath()) &&
      (URIUtils::IsFTP(fileItem.GetPath()) || URIUtils::IsHTTP(fileItem.GetPath())))
    return false;

  return true;
}

std::string CDVDFileInfo::StrmTarget(const std::string& path)
{
  if (!CFileItem(path, false).IsStrm() || URIUtils::IsPlugin(path) ||
      URIUtils::IsUPnP(path) || URIUtils::IsInternetStream(path) ||
      ((URIUtils::IsFTP(path) || URIUtils::IsHTTP(path)) && URIUtils::IsRemote(path) &&
       !URIUtils::IsOnLAN(path)))
    return {};

  PLAYLIST::CPlayListM3U strm;
  if (!strm.Load(path) || strm.size() != 1)
    return {};
  const std::shared_ptr<CFileItem> entry = strm[0];
  if (!entry)
    return {};
  // (a playlist marks every entry as playable and with its folder; any other property comes from
  // the .strm: #KODIPROP for an add-on that plays it, a start or end offset, subtitles)
  for (const auto& [key, value] : entry->GetProperties())
  {
    if (key != "IsPlayable" && key != "BasePath")
      return {};
  }
  const CFileItem target(entry->GetPath(), false);
  if (!CanExtract(target))
    return {};
  CLog::LogF(LOGDEBUG, "{} names {}, whose video is read", CURL::GetRedacted(path),
             CURL::GetRedacted(target.GetPath()));
  return target.GetPath();
}

/**
 * \brief Open the item pointed to by pItem and extract streamdetails
 * \return true if the stream details have changed
 */
bool CDVDFileInfo::GetFileStreamDetails(CFileItem* pItem,
                                        int listingFlags /* = 0 */,
                                        CStreamDetails* probed /* = nullptr */,
                                        const std::atomic<bool>* stop /* = nullptr */)
{
  if (!pItem)
    return false;

  std::string strFileNameAndPath;
  if (pItem->HasVideoInfoTag())
    strFileNameAndPath = pItem->GetVideoInfoTag()->m_strFileNameAndPath;

  if (strFileNameAndPath.empty())
    strFileNameAndPath = pItem->GetDynPath();

  // Hades: a .strm that names one file that can be read is read as that file (StrmTarget())
  std::string strmTarget;
  if (!CanExtract(*pItem))
  {
    strmTarget = StrmTarget(strFileNameAndPath);
    if (strmTarget.empty())
      return false;
  }

  std::string playablePath = strmTarget.empty() ? strFileNameAndPath : strmTarget;
  if (URIUtils::IsStack(playablePath))
    playablePath = XFILE::CStackDirectory::GetFirstStackedFile(playablePath);

  CFileItem item(playablePath, false);
  item.SetMimeTypeForInternetFile();
  auto pInputStream = CDVDFactoryInputStream::CreateInputStream(NULL, item);
  if (!pInputStream)
    return false;

  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_DVD) || !pInputStream->Open())
  {
    return false;
  }

  const std::unique_ptr<CDVDDemux> pDemuxer{
      CDVDFactoryDemuxer::CreateDemuxer(pInputStream, true, CancelCheck(stop))};
  if (!pDemuxer)
    return false;

  // Filled locally and published once, as the item may be shown while its streams are probed
  CStreamDetails details;
  const bool retVal =
      DemuxerToStreamDetails(pInputStream, pDemuxer.get(), details, strFileNameAndPath, stop);

  // Hades: a probe that was stopped has read part of the file; what it found is not the streams of
  // the file, and nothing of it is kept (the item is probed again when it is next wanted)
  if (ReadingsStopped(stop))
  {
    CLog::LogF(LOGDEBUG, "stopped while reading {}, nothing is stored",
               CURL::GetRedacted(strFileNameAndPath));
    return false;
  }

  if (probed)
    *probed = details;

  if (!pInputStream->IsStreamType(DVDSTREAM_TYPE_PVRMANAGER))
    ProcessExternalSubtitles(*pItem, details, listingFlags);

  pItem->GetVideoInfoTag()->m_streamDetails = details;

  return retVal;
}

bool CDVDFileInfo::DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                          CDVDDemux* pDemuxer,
                                          const std::vector<CStreamDetailSubtitle>& subs,
                                          CStreamDetails& details)
{
  bool result = DemuxerToStreamDetails(pInputStream, pDemuxer, details);
  for (unsigned int i = 0; i < subs.size(); i++)
  {
    CStreamDetailSubtitle* sub = new CStreamDetailSubtitle();
    sub->m_strLanguage = subs[i].m_strLanguage;
    sub->m_flags = subs[i].m_flags;
    sub->SetSource(CStreamDetail::MEDIA);
    details.AddStream(sub);
    result = true;
  }
  return result;
}

static bool GetDetailsFromFrame(CDemuxStreamVideo* stream,
                                CDVDDemux* demuxer,
                                CStreamDetailVideo& vDetail,
                                const std::atomic<bool>* stop)
{
  std::unique_ptr<CProcessInfo> processInfo(CProcessInfo::CreateInstance());
  std::vector<AVPixelFormat> pixFmts;

  pixFmts.push_back(AV_PIX_FMT_YUV420P);
  processInfo->SetPixFormats(pixFmts);

  CDVDStreamInfo hint(*stream, true);
  hint.codecOptions = CODEC_FORCE_SOFTWARE;
  // Hades: ... and so is what is read of a picture of the stream (see above)
  hint.multiview = false;

  std::unique_ptr<CDVDVideoCodec> videoCodec =
      CDVDFactoryCodec::CreateVideoCodec(hint, *processInfo);
  if (!videoCodec)
  {
    CLog::LogF(LOGERROR, "Unable to create video codec to retrieve HDR details");
    return false;
  }

  int totalLen_ms = demuxer->GetStreamLength();
  int seekTo_ms = totalLen_ms / 5;

  CLog::LogF(LOGDEBUG, "seeking to pos {} ms (total: {} ms)", seekTo_ms, totalLen_ms);

  if (!demuxer->SeekTime(static_cast<double>(seekTo_ms), true))
  {
    if (!ReadingsStopped(stop))
      CLog::LogF(LOGERROR, "Unable to seek to pos {} ms", seekTo_ms);
    return false;
  }

  CDVDVideoCodec::VCReturn decoderState = CDVDVideoCodec::VC_NONE;

  VideoPicture picture = {};

  int videoPacketsLeft = MAX_VIDEO_PACKETS;
  int64_t bytesLeft = MAX_READ_BYTES;
  bool keyFrameSeen = !demuxer->ReportsKeyFrames();

  // Hades: of a profile 7 stream, the RPU of each access unit read is read as the bridge reads it
  // before it decodes the enhancement layer (KODI::UTILS::DOLBYVISION::StreamElType())
  const bool profile7 = stream->dovi.dv_profile == 7;
  KODI::UTILS::DOLBYVISION::RpuSample rpus;
#ifdef HAVE_DVBRIDGE
  std::unique_ptr<dvbridge_residual_probe, decltype(&dvbridge_residual_probe_destroy)> probe(
      profile7 ? dvbridge_residual_probe_create(stream->extraData.GetData(),
                                                stream->extraData.GetSize())
               : nullptr,
      &dvbridge_residual_probe_destroy);
#endif

  while (videoPacketsLeft > 0 && bytesLeft > 0)
  {
    // (Hades: the demuxer stops by itself where it reads; this is for what it has in its buffers)
    if (ReadingsStopped(stop))
      return false;

    DemuxPacket* packet = demuxer->Read();

    if (!packet)
      break;

    bytesLeft -= packet->iSize;

    if (packet->iStreamId != stream->uniqueId)
    {
      // As in SeekAndDecodeFirstPicture()
      if (packet->iSize == 0)
        --videoPacketsLeft;

      CDVDDemuxUtils::FreeDemuxPacket(packet);
      continue;
    }

    --videoPacketsLeft;

#ifdef HAVE_DVBRIDGE
    if (probe)
      dvbridge_residual_probe_packet(probe.get(), packet->pData,
                                     static_cast<size_t>(std::max(packet->iSize, 0)));
#endif
    // As in SeekAndDecodeFirstPicture()
    keyFrameSeen = keyFrameSeen || packet->keyFrame;
    if (!keyFrameSeen)
    {
      CDVDDemuxUtils::FreeDemuxPacket(packet);
      continue;
    }

    videoCodec->AddData(*packet);
    CDVDDemuxUtils::FreeDemuxPacket(packet);

    decoderState = CDVDVideoCodec::VC_NONE;
    int maxSeeks = 50;
    while (maxSeeks > 0 && decoderState == CDVDVideoCodec::VC_NONE)
    {
      decoderState = videoCodec->GetPicture(&picture);
      maxSeeks--;
    }

    if (decoderState == CDVDVideoCodec::VC_PICTURE)
    {
      if (!(picture.iFlags & DVP_FLAG_DROPPED))
        break;
    }
  }

  // Hades: stopped in the last read: the details are not going to be kept, and what the next
  // lines would say of the picture is not true
  if (ReadingsStopped(stop))
    return false;

  const bool decoded =
      decoderState == CDVDVideoCodec::VC_PICTURE && !(picture.iFlags & DVP_FLAG_DROPPED);

#ifdef HAVE_DVBRIDGE
  if (probe)
  {
    // Hades: while no RPU read can carry a residual, a few access units more are read, and not
    // decoded: 48 of the stream at most, and 16 MiB of what the demuxer gives of all its streams
    // (a TrueHD track alone gives some 1200 packets a second)
    static constexpr unsigned MAX_PACKETS = 48;
    static constexpr size_t MAX_BYTES = 16 * 1024 * 1024;
    static constexpr unsigned MAX_READS = 65536;
    size_t bytes = 0;
    for (unsigned read = 0; read < MAX_READS && bytes < MAX_BYTES && !ReadingsStopped(stop); ++read)
    {
      const dvbridge_residual_counts c = dvbridge_residual_probe_counts(probe.get());
      if (c.residual > 0 || c.packets >= MAX_PACKETS)
        break;
      // (eight access units without an RPU: the RPUs are in another track, or there are none)
      if (c.packets >= 8 && c.no_residual + c.residual + c.unread == 0)
        break;
      DemuxPacket* packet = demuxer->Read();
      if (!packet)
        break;
      bytes += static_cast<size_t>(std::max(packet->iSize, 0));
      if (packet->iStreamId == stream->uniqueId && packet->iSize > 0)
        dvbridge_residual_probe_packet(probe.get(), packet->pData,
                                       static_cast<size_t>(packet->iSize));
      CDVDDemuxUtils::FreeDemuxPacket(packet);
    }
    const dvbridge_residual_counts c = dvbridge_residual_probe_counts(probe.get());
    rpus.noResidual = c.no_residual;
    rpus.residual = c.residual;
    rpus.unread = c.unread;
  }
#endif

  if (profile7)
  {
    const std::string_view pictureEl =
        decoded ? std::string_view(picture.strDVELType) : std::string_view();
    const std::string_view el = KODI::UTILS::DOLBYVISION::StreamElType(rpus, pictureEl);
    if (vDetail.m_strHdrDetail == "7")
      vDetail.m_strHdrDetail += el;
    CLog::LogF(LOGINFO,
               "Dolby Vision profile 7: the enhancement layer is {} (of the RPUs read before "
               "decoding, {} with no residual, {} that can carry one, {} unread; the decoded "
               "picture: {})",
               el.empty() ? "not known" : el, rpus.noResidual, rpus.residual, rpus.unread,
               !decoded ? "none" : pictureEl.empty() ? "says nothing" : pictureEl);
  }

  if (!decoded)
  {
    CLog::LogF(LOGERROR, "Decoder couldn't find valid picture");
    return false;
  }

  vDetail.m_strHdrType = CStreamDetails::HdrTypeToString(picture.hdrType);
  vDetail.m_strHdrTypeAlt = CStreamDetails::HdrTypeToString(picture.hdrTypeAlt);
  return true;
}

/* returns true if details have been added */
bool CDVDFileInfo::DemuxerToStreamDetails(const std::shared_ptr<CDVDInputStream>& pInputStream,
                                          CDVDDemux* pDemux,
                                          CStreamDetails& details,
                                          const std::string& path,
                                          const std::atomic<bool>* stop)
{
  bool retVal = false;
  details.Reset();

  const CURL pathToUrl(path);
  // How long the parts of a stack after the first last, which every video stream lasts too
  std::optional<int> otherPartsDuration;
  for (CDemuxStream* stream : pDemux->GetStreams())
  {
    if (stream->type == StreamType::VIDEO && !(stream->flags & AV_DISPOSITION_ATTACHED_PIC))
    {
      CStreamDetailVideo *p = new CStreamDetailVideo();
      CDemuxStreamVideo* vstream = static_cast<CDemuxStreamVideo*>(stream);
      p->m_iWidth = vstream->iWidth;
      p->m_iHeight = vstream->iHeight;
      p->m_fAspect = static_cast<float>(vstream->fAspect);
      if (p->m_fAspect == 0.0f && p->m_iHeight > 0)
        p->m_fAspect = (float)p->m_iWidth / p->m_iHeight;
      p->m_strCodec = pDemux->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      p->m_iDuration = pDemux->GetStreamLength();
      p->m_strStereoMode = vstream->stereo_mode;
      p->m_strLanguage = vstream->language.AsIso6392B();
      p->m_strHdrType = CStreamDetails::HdrTypeToString(vstream->hdr_type);
      if (vstream->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION)
      {
        p->m_strHdrDetail = vstream->dovi.dv_profile == 0
                                ? ""
                                : std::to_string(static_cast<int>(vstream->dovi.dv_profile));
        // distinguish HDR10 from HLG base
        // (Hades: of profile 10, AV1, too: "10.1", "10.4"; and of 20, MV-HEVC: "20.0", "20.4")
        if (vstream->dovi.dv_profile == 8 || vstream->dovi.dv_profile == 10 ||
            vstream->dovi.dv_profile == 20)
        {
          p->m_strHdrDetail += ".";
          p->m_strHdrDetail +=
              std::to_string(static_cast<int>(vstream->dovi.dv_bl_signal_compatibility_id));
          if (vstream->dovi.dv_bl_signal_compatibility_id == 4)
            p->m_strHdrTypeAlt = "hlg";
        }
      }
      // look for DV EL type and/or hdr10+
      if (vstream->hdr_type != StreamHdrType::HDR_TYPE_NONE &&
          vstream->hdr_type != StreamHdrType::HDR_TYPE_HLG && vstream->dovi.dv_profile != 5 &&
          vstream->dovi.dv_profile <= 10 && p->m_strHdrTypeAlt != "hlg")
      {
        if (!GetDetailsFromFrame(vstream, pDemux, *p, stop) && !ReadingsStopped(stop))
          CLog::LogF(LOGERROR, "Failed to get HDR details from frame");
      }
      p->SetSource(CStreamDetail::MEDIA);

      // stack handling
      if (URIUtils::IsStack(path))
      {
        if (!otherPartsDuration)
        {
          CFileItemList files;
          XFILE::CStackDirectory stack;
          stack.GetDirectory(pathToUrl, files);

          // skip first path as we already know the duration
          otherPartsDuration = 0;
          for (int i = 1; i < files.Size() && !ReadingsStopped(stop); i++)
          {
            int duration = 0;
            if (CDVDFileInfo::GetFileDuration(files[i]->GetDynPath(), duration, stop))
              *otherPartsDuration += duration;
          }
        }
        p->m_iDuration = p->m_iDuration + *otherPartsDuration;
      }

      // finally, calculate seconds
      if (p->m_iDuration > 0)
        p->m_iDuration = p->m_iDuration / 1000;

      details.AddStream(p);

      if (details.GetVideoHdrType(1, true).length() > 0)
      {
        // add a virtual stream for the alternate HDR type
        CStreamDetailVideo* q = new CStreamDetailVideo();
        *q = *p;
        q->m_strHdrType = q->m_strHdrTypeAlt;
        // atm we use hdrDetail only for DV
        if (q->m_strHdrType != "dolbyvision")
          q->m_strHdrDetail = "";
        if (p->m_strHdrType != "dolbyvision")
          p->m_strHdrDetail = "";
        details.AddStream(q);
      }

      retVal = true;
    }

    else if (stream->type == StreamType::AUDIO)
    {
      CStreamDetailAudio *p = new CStreamDetailAudio();
      p->m_iChannels = static_cast<CDemuxStreamAudio*>(stream)->iChannels;
      p->m_strLanguage = stream->language.AsIso6392B();
      p->m_strCodec = pDemux->GetStreamCodecName(stream->demuxerId, stream->uniqueId);
      p->m_flags = stream->flags;
      p->SetSource(CStreamDetail::MEDIA);
      details.AddStream(p);
      retVal = true;
    }

    else if (stream->type == StreamType::SUBTITLE)
    {
      CStreamDetailSubtitle *p = new CStreamDetailSubtitle();
      p->m_strLanguage = stream->language.AsIso6392B();
      p->m_flags = stream->flags;
      p->SetSource(CStreamDetail::MEDIA);
      details.AddStream(p);
      retVal = true;
    }
  }  /* for iStream */

  details.DetermineBestStreams();
#ifdef HAVE_LIBBLURAY
  // correct bluray runtime. we need the duration from the input stream, not the demuxer.
  if (pInputStream->IsStreamType(DVDSTREAM_TYPE_BLURAY))
  {
    if (std::static_pointer_cast<CDVDInputStreamBluray>(pInputStream)->GetTotalTime() > 0)
    {
      const CStreamDetailVideo* dVideo = static_cast<const CStreamDetailVideo*>(details.GetNthStream(CStreamDetail::VIDEO, 0));
      CStreamDetailVideo* detailVideo = const_cast<CStreamDetailVideo*>(dVideo);
      if (detailVideo)
        detailVideo->m_iDuration = std::static_pointer_cast<CDVDInputStreamBluray>(pInputStream)->GetTotalTime() / 1000;
    }
  }
#endif
  return retVal;
}

void CDVDFileInfo::AddExternalSubtitles(CFileItem& item,
                                        CStreamDetails streams,
                                        int listingFlags /* = 0 */)
{
  ProcessExternalSubtitles(item, streams, listingFlags);
  item.GetVideoInfoTag()->m_streamDetails = streams;
}

void CDVDFileInfo::ProcessExternalSubtitles(const CFileItem& item,
                                            CStreamDetails& details,
                                            int listingFlags /* = 0 */)
{
  std::vector<std::string> externalSubtitles;
  const std::string videoPath = item.GetSubtitleAnchorPath();

  CUtil::ScanForExternalSubtitles(videoPath, externalSubtitles,
                                  item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr,
                                  listingFlags);

  for (const auto& externalSubtitle : externalSubtitles)
  {
    // if vobsub subtitle:
    if (URIUtils::GetExtension(externalSubtitle) == ".idx")
    {
      std::string subFile;
      if (CUtil::FindVobSubPair(externalSubtitles, externalSubtitle, subFile))
        AddExternalSubtitleToDetails(videoPath, details, externalSubtitle, subFile);
    }
    else
    {
      if (!CUtil::IsVobSub(externalSubtitles, externalSubtitle))
      {
        AddExternalSubtitleToDetails(videoPath, details, externalSubtitle);
      }
    }
  }
}

bool CDVDFileInfo::AddExternalSubtitleToDetails(const std::string &path, CStreamDetails &details, const std::string& filename, const std::string& subfilename)
{
  std::string ext = URIUtils::GetExtension(filename);
  std::string vobsubfile = subfilename;
  if(ext == ".idx")
  {
    if (vobsubfile.empty())
      vobsubfile = URIUtils::ReplaceExtension(filename, ".sub");

    CDVDDemuxVobsub v;
    if (!v.Open(filename, STREAM_SOURCE_NONE, vobsubfile))
      return false;

    const ExternalStreamInfo idxInfo = CUtil::GetExternalStreamDetailsFromFilename(path, filename);

    for(CDemuxStream* stream : v.GetStreams())
    {
      CStreamDetailSubtitle *dsub = new CStreamDetailSubtitle();
      dsub->m_strLanguage = stream->language.AsIso6392B();
      // Mirror CVideoPlayer::AddSubtitleFile: a flag in the filename overrides the demuxer,
      // so the scanner and the player agree
      dsub->m_flags = static_cast<StreamFlags>(idxInfo.flag) != StreamFlags::FLAG_NONE
                          ? static_cast<StreamFlags>(idxInfo.flag)
                          : stream->flags;
      dsub->SetSource(CStreamDetail::MEDIA);
      details.AddStream(dsub);
    }
    return true;
  }
  if(ext == ".sub")
  {
    std::string strReplace(URIUtils::ReplaceExtension(filename,".idx"));
    if (XFILE::CFile::Exists(strReplace))
      return false;
  }

  CStreamDetailSubtitle *dsub = new CStreamDetailSubtitle();
  ExternalStreamInfo info = CUtil::GetExternalStreamDetailsFromFilename(path, filename);
  dsub->m_strLanguage = info.language.AsIso6392B();
  dsub->m_flags = static_cast<StreamFlags>(info.flag);
  dsub->SetSource(CStreamDetail::MEDIA);
  details.AddStream(dsub);

  return true;
}

