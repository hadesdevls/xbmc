/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecFFmpeg.h"

#include "DVDCodecs/DVDCodecs.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDStreamInfo.h"
#ifdef HAVE_LIBPOSTPROC
#include "DVDVideoPPFFmpeg.h"
#endif
#include "MultiviewPacker.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoSettings.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/CPUInfo.h"
#include "utils/DolbyVisionLibrary.h"
#include "utils/DolbyVisionRpu.h"
#include "utils/HDR10PlusVsif.h"
#include "utils/HdrColour.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#endif

#include <chrono>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#ifdef HAVE_DVBRIDGE
#include "DVPlaybackPolicy.h"
#include <cstdlib>
#include <cmath>
extern "C"
{
#include "dvbridge_fel.h"
#include "dvbridge_hdr10plus.h"
#include "dvbridge_measured.h"
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
}
#endif

extern "C" {
#include <libavcodec/defs.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/video_enc_params.h>
}

#ifndef TARGET_POSIX
#define RINT(x) ((x) >= 0 ? ((int)((x) + 0.5)) : ((int)((x) - 0.5)))
#else
#include <math.h>
#define RINT lrint
#endif

#ifdef HAVE_DVBRIDGE
namespace
{
// Consecutive Dolby Vision pictures without their RPU after which the stream leaves native output
// (a single one is not drawn; many would end in DisableNativeDVOutput(), until a later video).
constexpr unsigned int DV_MISSING_RPU_MAX = 12;
// Hades: ... where its base layer is no picture by itself (DVBRIDGE::BaseLayerNeverShown()) and an
// RPU was read before: it is composed the same way on either output, so that a gap of less than two
// seconds is not worth two changes of the output
constexpr unsigned int DV_MISSING_RPU_MAX_NEVER = 48;

// Consecutive pictures with Dolby Vision metadata after which a stream that left native output
// because the metadata was missing returns to it (2 s at 24 fps). It doubles each time the stream
// leaves native output again, up to DV_RPU_BACK_MAX (1 min at 24 fps), so that metadata that keeps
// coming and going does not switch the output back and forth.
constexpr unsigned int DV_RPU_BACK = 48;
constexpr unsigned int DV_RPU_BACK_MAX = 1440;

// Base pictures waiting for their enhancement pictures. Both layers are decoded side by side, so
// the enhancement picture of the oldest one normally arrives within a few pictures; with this many
// waiting it is late or missing. Each waiting picture holds a base-layer decoder surface and a
// VAAPI render picture (VAAPI adds as many of both for dual-layer streams, so that the
// renderer's queue stays full meanwhile).
constexpr size_t DV_EL_LATE_PENDING = 6;

// Late or missing enhancement pictures in a row after which the layer is resynchronized.
constexpr unsigned int DV_EL_LATE_RESYNC = 3;
// The same in a stream that is paired by the times of its tracks. There a picture is never
// paired with another one's enhancement picture, whatever is late, and a layer with a hole (an
// access unit without a time, and the ones that refer to it) goes on by itself at its next
// random-access picture; starting it again throws that picture away when it has just come. So
// only after four seconds of film.
constexpr unsigned int DV_EL_LATE_RESYNC_TIMED = 96;
// Hades: why the pictures that go out without their enhancement picture at the start of a stream
// do (CDVDVideoCodecFFmpeg::LogWithoutLayer())
constexpr const char* WITHOUT_LAYER_AT_START =
    "the stream started, and the layer waited for a random-access picture it can start at";
} // namespace
#endif

namespace
{
// Hades: the mark that the packet of a picture that is decoded and not presented
// (DemuxPacket::decodeOnly) gives its opaque, which the decoder hands on to the picture
// (AV_CODEC_FLAG_COPY_OPAQUE): the top bit, beside the count of doviSourceEpoch
constexpr uintptr_t DECODE_ONLY_MARK = uintptr_t{1} << (sizeof(uintptr_t) * 8 - 1);
#ifdef HAVE_DVBRIDGE
// ... and, with an enhancement layer, the number of the packet (CDVPairingTime) above that count
constexpr unsigned int PAIRING_NUMBER_SHIFT = 32;
constexpr uintptr_t EPOCH_MASK = (uintptr_t{1} << PAIRING_NUMBER_SHIFT) - 1;
static_assert(sizeof(uintptr_t) * 8 == PAIRING_NUMBER_SHIFT + CDVPairingTime::NUMBER_BITS + 1);
#endif

// Hades: the series of the NVIDIA driver that is loaded, as its module says it
// (KODI::MULTIVIEW::NvidiaDriverSeries()); nothing where none is
std::optional<int> LoadedNvidiaDriverSeries()
{
  std::ifstream file("/sys/module/nvidia/version");
  std::string version;
  if (!file || !std::getline(file, version))
    return std::nullopt;
  return KODI::MULTIVIEW::NvidiaDriverSeries(version);
}

// Hades: whether hardware decoding of HEVC is on: the settings of VAAPI, which on an NVIDIA card is
// NVDEC too (nvidia-vaapi-driver)
bool HevcHardwareAllowed()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  for (const char* name : {"videoplayer.usevaapi", "videoplayer.usevaapihevc"})
  {
    if (!settings->GetSetting(name) || !settings->GetBool(name))
      return false;
  }
  return true;
}

// Hades: a VAAPI device of the graphics card that drives the display, for the decoder of the base
// view of MV-HEVC (KODI::MULTIVIEW::HybridBase): FFmpeg opens a VA display of its own on that
// card's render node (the node the DRM PRIME decoder takes); nothing of Kodi's VAAPI decoder or
// renderer is shared. Null where there is none; node says which it is.
AVBufferRef* DisplayVaapiDevice(std::string& node)
{
#if defined(HAVE_GBM)
  auto* winSystem =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  const auto drm = winSystem ? winSystem->GetDrm() : nullptr;
  const char* path = drm ? drm->GetRenderDevicePath() : nullptr;
  if (!path)
    return nullptr;
  node = path;
  AVBufferRef* device = nullptr;
  if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, path, nullptr, 0) < 0)
    return nullptr;
  return device;
#else
  (void)node;
  return nullptr;
#endif
}

// Hades: when the graphics card's decoder gives the base view of MV-HEVC
// (videoplayer.hades3dmvcbase, KODI::MULTIVIEW::HYBRID_*)
int HybridSetting()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  constexpr const char* name = "videoplayer.hades3dmvcbase";
  return settings->GetSetting(name) ? settings->GetInt(name) : KODI::MULTIVIEW::HYBRID_DEFAULT;
}
} // namespace

enum DecoderState
{
  STATE_NONE,
  STATE_SW_SINGLE,
  STATE_HW_SINGLE,
  STATE_HW_FAILED,
  STATE_SW_MULTI
};

enum EFilterFlags {
  FILTER_NONE                =  0x0,
  FILTER_DEINTERLACE_BWDIF   =  0x1,  //< use first deinterlace mode
  FILTER_DEINTERLACE_ANY     =  0xf,  //< use any deinterlace mode
  FILTER_DEINTERLACE_FLAGGED = 0x10,  //< only deinterlace flagged frames
  FILTER_DEINTERLACE_HALFED  = 0x20,  //< do half rate deinterlacing
  FILTER_ROTATE              = 0x40,  //< rotate image according to the codec hints
};

//------------------------------------------------------------------------------
// Video Buffers
//------------------------------------------------------------------------------

class CVideoBufferFFmpeg : public CVideoBuffer
{
public:
  CVideoBufferFFmpeg(IVideoBufferPool &pool, int id);
  ~CVideoBufferFFmpeg() override;
  void GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES]) override;
  void GetStrides(int(&strides)[YuvImage::MAX_PLANES]) override;
  bool GetHalves(VideoHalves& halves) override; // (Hades)

  void SetRef(AVFrame *frame);
  void Unref();

protected:
  AVFrame* m_pFrame;
};

CVideoBufferFFmpeg::CVideoBufferFFmpeg(IVideoBufferPool &pool, int id)
: CVideoBuffer(id)
{
  m_pFrame = av_frame_alloc();
}

CVideoBufferFFmpeg::~CVideoBufferFFmpeg()
{
  av_frame_free(&m_pFrame);
}

void CVideoBufferFFmpeg::GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES])
{
  // Hades: two views still apart (CMultiviewPair): joined now, for who takes one picture
  if (CMultiviewPair* pair = CMultiviewPair::Of(m_pFrame))
  {
    int strides[YuvImage::MAX_PLANES];
    pair->GetPlanes(planes, strides);
    return;
  }
  planes[0] = m_pFrame->data[0];
  planes[1] = m_pFrame->data[1];
  planes[2] = m_pFrame->data[2];
}

void CVideoBufferFFmpeg::GetStrides(int(&strides)[YuvImage::MAX_PLANES])
{
  if (CMultiviewPair* pair = CMultiviewPair::Of(m_pFrame))
  {
    uint8_t* planes[YuvImage::MAX_PLANES];
    pair->GetPlanes(planes, strides);
    return;
  }
  strides[0] = m_pFrame->linesize[0];
  strides[1] = m_pFrame->linesize[1];
  strides[2] = m_pFrame->linesize[2];
}

bool CVideoBufferFFmpeg::GetHalves(VideoHalves& halves)
{
  const CMultiviewPair* pair = CMultiviewPair::Of(m_pFrame);
  if (!pair)
    return false;
  const AVFrame* views[2] = {&pair->Left(), &pair->Right()};
  for (int half = 0; half < 2; ++half)
    for (int plane = 0; plane < YuvImage::MAX_PLANES; ++plane)
    {
      halves.plane[half][plane] = views[half]->data[plane];
      halves.stride[half][plane] = views[half]->linesize[plane];
    }
  halves.width = static_cast<unsigned int>(views[0]->width);
  halves.height = static_cast<unsigned int>(views[0]->height);
  return true;
}

void CVideoBufferFFmpeg::SetRef(AVFrame *frame)
{
  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, frame);
  m_pixFormat = (AVPixelFormat)m_pFrame->format;
}

void CVideoBufferFFmpeg::Unref()
{
  av_frame_unref(m_pFrame);
}

//------------------------------------------------------------------------------

class CVideoBufferPoolFFmpeg : public IVideoBufferPool
{
public:
  ~CVideoBufferPoolFFmpeg() override;
  void Return(int id) override;
  CVideoBuffer* Get() override;

protected:
  CCriticalSection m_critSection;
  std::vector<CVideoBufferFFmpeg*> m_all;
  std::deque<int> m_used;
  std::deque<int> m_free;
};

CVideoBufferPoolFFmpeg::~CVideoBufferPoolFFmpeg()
{
  for (auto buf : m_all)
  {
    delete buf;
  }
}

CVideoBuffer* CVideoBufferPoolFFmpeg::Get()
{
  std::unique_lock lock(m_critSection);

  CVideoBufferFFmpeg *buf = nullptr;
  if (!m_free.empty())
  {
    int idx = m_free.front();
    m_free.pop_front();
    m_used.push_back(idx);
    buf = m_all[idx];
  }
  else
  {
    int id = m_all.size();
    buf = new CVideoBufferFFmpeg(*this, id);
    m_all.push_back(buf);
    m_used.push_back(id);
  }

  buf->Acquire(GetPtr());
  return buf;
}

void CVideoBufferPoolFFmpeg::Return(int id)
{
  std::unique_lock lock(m_critSection);

  m_all[id]->Unref();
  auto it = m_used.begin();
  while (it != m_used.end())
  {
    if (*it == id)
    {
      m_used.erase(it);
      break;
    }
    else
      ++it;
  }
  m_free.push_back(id);
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

CDVDVideoCodecFFmpeg::CDropControl::CDropControl()
{
  Reset(true);
}

void CDVDVideoCodecFFmpeg::CDropControl::Reset(bool init)
{
  m_lastPTS = AV_NOPTS_VALUE;

  if (init || m_state != VALID)
  {
    m_count = 0;
    m_diffPTS = 0;
    m_state = INIT;
  }
}

void CDVDVideoCodecFFmpeg::CDropControl::Process(int64_t pts, bool drop)
{
  if (m_state == INIT)
  {
    if (pts != AV_NOPTS_VALUE && m_lastPTS != AV_NOPTS_VALUE)
    {
      m_diffPTS += pts - m_lastPTS;
      m_count++;
    }
    if (m_count > 10)
    {
      m_diffPTS = m_diffPTS / m_count;
      if (m_diffPTS > 0)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: calculated diff time: {}",
                  m_diffPTS);
        m_state = CDropControl::VALID;
        m_count = 0;
      }
    }
  }
  // Hades: only a picture whose time and the time of the picture before it are known is compared
  // (after Reset(false), a seek, the last time is not: pts - AV_NOPTS_VALUE overflowed)
  else if (m_state == VALID && !drop && pts != AV_NOPTS_VALUE && m_lastPTS != AV_NOPTS_VALUE)
  {
    if (std::abs(pts - m_lastPTS - m_diffPTS) > m_diffPTS * 0.2)
    {
      m_count++;
      if (m_count > 5)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: lost diff");
        Reset(true);
      }
    }
    else
      m_count = 0;
  }
  m_lastPTS = pts;
}

enum AVPixelFormat CDVDVideoCodecFFmpeg::GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt)
{
  ICallbackHWAccel *cb = static_cast<ICallbackHWAccel*>(avctx->opaque);
  CDVDVideoCodecFFmpeg* ctx  = dynamic_cast<CDVDVideoCodecFFmpeg*>(cb);

  const char* pixFmtName = av_get_pix_fmt_name(*fmt);

  ctx->m_processInfo.SetVideoDimensions(avctx->coded_width, avctx->coded_height);

  // Hades: both views of MV-HEVC by NVIDIA's decoder (m_multiviewNvdec): its format, as long as
  // FFmpeg offers it. Where it no longer does, it could not start NVDEC for this stream (its
  // driver refused it, or more surfaces than the card has were needed): the stream is opened
  // again, both views decoded by the processor (GetPicture(), LeaveNvdec()).
  if (ctx->m_multiviewNvdec)
  {
    for (const AVPixelFormat* cur = fmt; *cur != AV_PIX_FMT_NONE; ++cur)
    {
      if (*cur == AV_PIX_FMT_CUDA)
      {
        const char* swName = av_get_pix_fmt_name(avctx->sw_pix_fmt);
        ctx->m_processInfo.SetVideoPixelFormat(swName ? swName : "");
        return AV_PIX_FMT_CUDA;
      }
    }
    ctx->m_multiviewNvdecLost = true;
    return avcodec_default_get_format(avctx, fmt);
  }

  // if frame threading is enabled hw accel is not allowed
  // 2nd condition:
  // fix an ffmpeg issue here, it calls us with an invalid profile
  // then a 2nd call with a valid one
  if (ctx->m_decoderState != STATE_HW_SINGLE ||
      (avctx->codec_id == AV_CODEC_ID_VC1 && avctx->profile == AV_PROFILE_UNKNOWN))
  {
    AVPixelFormat defaultFmt = avcodec_default_get_format(avctx, fmt);
    pixFmtName = av_get_pix_fmt_name(defaultFmt);
    ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
    ctx->m_processInfo.SetSwDeinterlacingMethods();
    return defaultFmt;
  }

  // FFmpeg asks again on every SPS change, even if the decoder could carry on
  if (ctx->HasHardware())
  {
    for (const AVPixelFormat* cur = fmt; *cur != AV_PIX_FMT_NONE; cur++)
    {
      if (ctx->m_pHardware->Reuse(avctx, *cur))
        return *cur;
    }
  }

  // hardware decoder de-selected, restore standard ffmpeg
  if (ctx->HasHardware())
  {
    ctx->SetHardware(nullptr);
    avctx->get_buffer2 = avcodec_default_get_buffer2;
    avctx->slice_flags = 0;
    av_buffer_unref(&avctx->hw_frames_ctx);
  }

  const AVPixelFormat * cur = fmt;
  while (*cur != AV_PIX_FMT_NONE)
  {
    pixFmtName = av_get_pix_fmt_name(*cur);

    auto hwaccels = CDVDFactoryCodec::GetHWAccels();
    for (auto &hwaccel : hwaccels)
    {
      IHardwareDecoder *pDecoder(CDVDFactoryCodec::CreateVideoCodecHWAccel(hwaccel, ctx->m_hints,
                                                                           ctx->m_processInfo, *cur));
      if (pDecoder)
      {
        if (pDecoder->Open(avctx, ctx->m_pCodecContext, *cur))
        {
          ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
          ctx->SetHardware(pDecoder);
          return *cur;
        }
        pDecoder->Release();
      }
    }
    cur++;
  }

  ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
  ctx->m_decoderState = STATE_HW_FAILED;
  return avcodec_default_get_format(avctx, fmt);
}

CDVDVideoCodecFFmpeg::CDVDVideoCodecFFmpeg(CProcessInfo& processInfo)
  : CDVDVideoCodec(processInfo),
    m_videoBufferPool(std::make_shared<CVideoBufferPoolFFmpeg>())
#ifdef HAVE_LIBPOSTPROC
    ,
    m_postProc(std::make_unique<CDVDVideoPPFFmpeg>())
#endif
{
  m_decoderState = STATE_NONE;
}

CDVDVideoCodecFFmpeg::~CDVDVideoCodecFFmpeg()
{
  Dispose();
}

bool CDVDVideoCodecFFmpeg::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  if (hints.cryptoSession)
  {
    CLog::Log(LOGERROR,"CDVDVideoCodecFFmpeg::Open() CryptoSessions unsupported!");
    return false;
  }

  m_hints = hints;
  m_options = options;
  m_inBandHdr.Reset(); // Hades: nothing is kept from one stream to the next
#ifdef HAVE_DVBRIDGE
  // The stream is set up for native output (dual-layer decoding) when a transport mode can carry
  // it, also before the output switches to that mode.
  m_dvNativeOutput = DVBRIDGE::WantsNativeOutputMode(hints);
  // ... or to be reconstructed and sent as HDR10 where native output is not to be had: its
  // pictures keep their Dolby Vision metadata, and the stream its enhancement layer. (Hades: or
  // mapped to SDR, on an output that takes no HDR10, where its base layer is no picture by itself,
  // or is HDR10 and the tone mapping method of the video is that of a reference display)
  const DVBRIDGE::ConversionTarget target =
      DVBRIDGE::ConversionTargetOf(hints, m_processInfo.GetVideoSettings().m_ToneMapMethod);
  m_dvConvert = target != DVBRIDGE::ConversionTarget::NONE;
  m_dvConvertSdr = target == DVBRIDGE::ConversionTarget::SDR;
  m_dvHdr10RefusedSeen = false;
  // ... and never natively, where the user chose another output for this video: its pictures say
  // so, and keep it while the output they were decoded for is still the one in use
  m_dvNoNative = !DVBRIDGE::NativeAllowed(DVBRIDGE::GetOutputChoice());
  // Hades: ... or the stream is sent as the HDR10+ it also is (CDVDStreamInfo::doviHdr10PlusWins,
  // videoscreen.hadesdualhdr): its pictures go to the ordinary output, with their own HDR10+ metadata
  m_dvNoNative = m_dvNoNative || hints.doviHdr10PlusWins;
  // Hades: ... or its profile does not go out natively (DVBRIDGE::NativeProfile(): profile 20, unless
  // it was tried with this display)
  m_dvProfileNotNative = !DVBRIDGE::NativeProfile(
      hints.dovi.dv_profile, hints.dovi.dv_profile == 20 && DVBRIDGE::SendsProfile20());
  m_dvNoNative = m_dvNoNative || m_dvProfileNotNative;
  // Hades: and the pictures of any stream, HDR or not, say whether the user chose to send this video
  // as SDR (OutputChoice::SDR; what an SDR picture does with it is nothing)
  m_hdrAsSdrChosen = DVBRIDGE::GetOutputChoice() == DVBRIDGE::OutputChoice::SDR;
  // Hades: a stream made Dolby Vision from its HDR10+ metadata (CDVDStreamInfo::doviFromHdr10Plus) is
  // that for native output only: elsewhere it plays as the HDR10+ stream it is, never rebuilt as HDR10
  // (it is HDR10)
  m_dvFromHdr10Plus = hints.doviFromHdr10Plus;
  // Hades: ... whose pictures without HDR10+ statistics of their own are measured from the picture
  // (CDVHdr10PlusFill), unless advancedsettings.xml says otherwise (<video><dvhdr10plusfill>)
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
    m_dvHdr10PlusFill = m_dvFromHdr10Plus && (!advanced || advanced->m_videoDVHdr10PlusFill);
  }
  // Hades: and one made Dolby Vision measured from the picture (CDVDStreamInfo::doviMeasured), the same;
  // so is a Dolby Vision stream whose base layer is HDR10, where the user chose that for this video
  // (DVBRIDGE::OutputChoice::MEASURED): its own RPU and its enhancement layer are left aside
  m_dvMeasuredInPlace = DVBRIDGE::MeasuredInPlaceOfOwn(
      DVBRIDGE::GetOutputChoice(), hints.dovi.dv_profile, hints.dovi.dv_bl_signal_compatibility_id,
      !hints.doviMeasured && !hints.doviFromHdr10Plus);
  m_dvMeasured = hints.doviMeasured || m_dvMeasuredInPlace;
  // Hades: ... an HLG one converted to PQ, only where the demuxer measured it so (a stream of HDR10
  // that
  // says it too, or one whose own metadata are measured in place, never)
  m_dvHlg = hints.doviFromHlg && hints.doviMeasured && !m_dvMeasuredInPlace;
  m_dvMeasuredPlaceholderTold = false;
  m_dvMeasuredPlaceholder.clear();
  if (m_dvMeasured)
  {
    m_dvConvert = false;
    m_dvConvertSdr = false;
  }
  if (m_dvFromHdr10Plus)
  {
    m_dvConvert = false;
    m_dvConvertSdr = false;
    if (!m_dvHdr10PlusScene)
      m_dvHdr10PlusScene = dvbridge_hdr10plus_scene_create();
  }
  dvbridge_hdr10plus_scene_reset(m_dvHdr10PlusScene);
  // Hades: single-layer Dolby Vision with its own RPU, decoded for native output or for the
  // reconstruction: where the processor decodes it, its pictures go to the bridge all the same
  m_dvCpuPictures = (m_dvNativeOutput || m_dvConvert) &&
                    DVBRIDGE::CpuPicturesEligible(hints.dovi.dv_profile, hints.dovi.el_present_flag,
                                                  !m_dvMeasured && !m_dvFromHdr10Plus);
  m_dvDecoderTold = false;
  m_dvBaseTold = false;
  // Hades: what the stream says it is, in the log without debugging, with the metadata of its
  // first picture (DVBridge) what tells a stream whose picture comes out wrong from one that
  // plays right
  if (hints.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    CLog::Log(
        LOGINFO,
        "DV: the stream says that it is Dolby Vision profile {} level {}, base layer "
        "compatibility {} (RPU: {}, enhancement layer: {}, base layer: {}); {}",
        static_cast<unsigned int>(hints.dovi.dv_profile),
        static_cast<unsigned int>(hints.dovi.dv_level),
        static_cast<unsigned int>(hints.dovi.dv_bl_signal_compatibility_id),
        hints.dovi.rpu_present_flag ? "yes" : "no", hints.dovi.el_present_flag ? "yes" : "no",
        hints.dovi.bl_present_flag ? "yes" : "no",
        hints.doviHdr10PlusWins
            ? "decoded for the ordinary output as the HDR10+ it also is: its base layer with its "
              "own HDR10+ metadata, its Dolby Vision left aside (videoscreen.hadesdualhdr, or the "
              "output chosen for this video)"
        : m_dvNativeOutput ? "decoded for native output, where an output mode can carry it"
        : m_dvConvertSdr && m_hdrAsSdrChosen
            ? "decoded to be rebuilt and mapped to SDR, as the user chose for this video "
              "(on an output that takes HDR)"
        : m_dvConvertSdr && DVBRIDGE::Stereo3DAsSdrOf(hints)
            ? "decoded to be rebuilt and mapped to SDR, as chosen for 3D video "
              "(videoscreen.hades3dcolour; the output takes HDR)"
        : m_dvConvertSdr && DVBRIDGE::BaseLayerIsNoPicture(hints.dovi.dv_profile,
                                                           hints.dovi.dv_bl_signal_compatibility_id)
            ? "decoded to be rebuilt and mapped to SDR (the output takes no HDR10, and the "
              "base layer is no picture by itself)"
        : m_dvConvertSdr ? "decoded to be rebuilt and mapped to SDR with the metadata of "
                           "each picture (the output takes no HDR10, and the tone mapping "
                           "method of the video is that of a reference display)"
        : m_hdrAsSdrChosen
            ? "decoded for the ordinary output, its base layer sent as SDR, as the user chose "
              "for this video (it is not rebuilt for SDR here: the tone mapping method of the "
              "video is not that of a reference display, or this output cannot draw it)"
        : m_dvConvert && m_dvProfileNotNative
            ? "decoded for output as HDR10 (a profile that is not sent natively; the base layer "
              "is rebuilt)"
        : m_dvConvert && m_dvNoNative ? "decoded for output as HDR10, as the user chose "
                                        "for this video"
        : m_dvConvert && DVBRIDGE::BaseLayerIsNoPicture(hints.dovi.dv_profile,
                                                        hints.dovi.dv_bl_signal_compatibility_id)
            ? "decoded for output as HDR10 where it is not sent natively (the base layer is "
              "no picture by itself: rebuilt whatever \"Dolby Vision as HDR10 when needed\" "
              "says)"
        : m_dvConvert ? "decoded for output as HDR10"
        : DVBRIDGE::BaseLayerIsNoPicture(hints.dovi.dv_profile,
                                         hints.dovi.dv_bl_signal_compatibility_id)
            ? (m_dvNoNative && !m_dvProfileNotNative
                   ? "decoded for the ordinary output, as the user chose for this "
                     "video (the base layer is no picture by itself: its colours "
                     "are wrong)"
                   : "decoded for the ordinary output (the base layer is no picture by itself, "
                     "and it cannot be rebuilt here: its colours are wrong)")
        : m_dvProfileNotNative ? "decoded for the ordinary output (a profile that is not sent "
                                 "natively)"
        : m_dvNoNative         ? "decoded for the ordinary output, as the user chose for this video"
                               : "decoded for the ordinary output");
  if (m_dvFromHdr10Plus)
    CLog::Log(LOGINFO, "DV: its Dolby Vision metadata are made from its HDR10+ metadata, picture by "
                       "picture{}{}",
              m_dvHdr10PlusFill ? "; where those have no statistics of their own, or there are "
                                  "none, measured from the picture"
                                : "",
              m_dvNativeOutput ? "" : " (not now: it is not sent natively, and plays as HDR10+)");
  if (m_dvHlg)
    CLog::Log(LOGINFO,
              "DV: this is an HLG video sent as Dolby Vision profile 8.1 (HLG as Dolby Vision, "
              "videoscreen.hadeshlgasdv): its picture is converted to PQ as the BT.2100 reference "
              "display shows HLG (1000 cd/m2, system gamma 1.2) and its Dolby Vision metadata are "
              "measured from that picture as it plays{}",
              m_dvNativeOutput ? ""
                               : " (not now: it is not sent natively, and plays as the HLG it is)");
  else if (m_dvMeasured)
    CLog::Log(LOGINFO, "DV: its Dolby Vision metadata are measured from the picture as it plays{}{}",
              m_dvMeasuredInPlace ? ", in place of its own, as the user chose for this video (its "
                                    "RPU and its enhancement layer are left aside)"
                                  : "",
              m_dvNativeOutput ? "" : " (not now: it is not sent natively, and plays as HDR10)");
#endif

  const int doviProfile = hints.dovi.dv_profile;
  m_exportDoviRpu =
      (doviProfile == 5 || doviProfile == 7 || doviProfile == 8 || doviProfile == 10) &&
      m_processInfo.WantsDolbyVisionRpu();
#ifdef HAVE_DVBRIDGE
  // (Hades: the stream's own RPU is left aside where it is measured in place of it)
  if (m_dvMeasuredInPlace)
    m_exportDoviRpu = false;
#endif
  m_av1DoviRpus.clear();
  m_av1SideRpus.clear();
  m_sideDataLast.reset();

  const AVCodec* pCodec = nullptr;

  // Hades: a stream marked as two views (H.264 MVC, MV-HEVC: see KODI::MULTIVIEW) is given to the
  // decoder that outputs both of them: for H.264 one that is not the decoder of every other H.264
  // stream and is asked for by name, for HEVC FFmpeg's own decoder with the option that asks for
  // both views (and never a hardware decoder, which would be given the slices of the second view
  // without the pictures they are predicted from). It is never used so for another stream, nor
  // for this one once it could not be had or was given up: the stream is then opened below as it
  // always was, for its base view.
  m_multiview.reset();
  const int stateBefore = m_decoderState;
  bool multiview = hints.multiview &&
                   (hints.codec == AV_CODEC_ID_H264 || hints.codec == AV_CODEC_ID_HEVC) &&
                   !m_multiviewFailed;
  // (Hades: asked of every stream that opens, so that another file forgets it)
  const bool stillSlow = StillSlow(hints);
  // Hades: the processor did not decode both views of this stream in time before: its base view at
  // once, when the stream is opened again (KODI::MULTIVIEW::SlowStream)
  if (multiview && stillSlow)
  {
    multiview = false;
    m_multiviewFailed = true;
    CServiceBroker::GetDataCacheCore().SetVideoSecondView("slow");
    CLog::Log(LOGINFO,
              "CDVDVideoCodecFFmpeg::Open() the processor did not decode both views of this "
              "stream in time earlier: its base view plays at once, in 2D (both views are tried "
              "again once another file has played)");
  }
  if (multiview)
  {
    pCodec = KODI::MULTIVIEW::DecoderOfTwoViews(hints.codec);
    if (!pCodec)
    {
      multiview = false;
      m_multiviewFailed = true;
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg::Open() the decoder of both views ({}) is not in this "
                "build: the base view of this stream plays, as before",
                MultiviewDecoderName());
    }
  }

  m_iOrientation = hints.orientation;

  m_formats.clear();
  m_formats = m_processInfo.GetPixFormats();
#if LIBAVFILTER_BUILD < AV_VERSION_INT(10, 6, 100)
  m_formats.push_back(AV_PIX_FMT_NONE); /* always add none to get a terminated list in ffmpeg world */
#endif
  m_processInfo.SetSwDeinterlacingMethods();
  m_processInfo.SetVideoInterlaced(false);

  // libdav1d av1 sw decoding is implemented as a separate decoder
  // in ffmpeg which is always found first when calling `avcodec_find_decoder`.
  // To get hwaccels we look for decoders registered for `av1` (unless sw decoding is enforced).
  // The decoder state check is needed to successfully fallback to sw decoding if
  // necessary (on retry).
  if (hints.codec == AV_CODEC_ID_AV1 && m_decoderState != STATE_HW_FAILED &&
      !(hints.codecOptions & CODEC_FORCE_SOFTWARE))
    pCodec = avcodec_find_decoder_by_name("av1");

  if (!pCodec)
    pCodec = avcodec_find_decoder(hints.codec);

  if(pCodec == NULL)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::Open() Unable to find codec {}", hints.codec);
    return false;
  }

  CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::Open() Using codec: {}",
            pCodec->long_name ? pCodec->long_name : pCodec->name);

  m_pCodecContext = avcodec_alloc_context3(pCodec);
  if (!m_pCodecContext)
    return false;

  m_pCodecContext->opaque = static_cast<ICallbackHWAccel*>(this);
  m_pCodecContext->debug = 0;
  m_pCodecContext->workaround_bugs = FF_BUG_AUTODETECT;
  m_pCodecContext->get_format = GetFormat;
  m_pCodecContext->codec_tag = hints.codec_tag;

#if LIBAVCODEC_VERSION_MAJOR >= 60
  m_pCodecContext->flags = AV_CODEC_FLAG_COPY_OPAQUE;
#endif

  // setup threading model
  m_multiviewNvdec = false;
  m_multiviewNvdecLost = false;
  if (multiview)
  {
    // Hades: both views of MV-HEVC by NVIDIA's decoder, where it can be had
    // (KODI::MULTIVIEW::NvdecForTwoViews()): FFmpeg's HEVC decoder with a CUDA device, the views
    // copied from the card and put side by side as the processor's are (ReceiveMultiviewFrame()).
    // One frame thread: NVDEC decodes, and each thread would take decode surfaces of its own.
    const KODI::MULTIVIEW::Nvdec nvdec = KODI::MULTIVIEW::NvdecForTwoViews(
        hints.codec == AV_CODEC_ID_HEVC, (hints.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
        HevcHardwareAllowed(), m_multiviewNvdecFailed, LoadedNvidiaDriverSeries());
    if (nvdec == KODI::MULTIVIEW::Nvdec::ASKED)
    {
      AVBufferRef* device = nullptr;
      const int err = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 0);
      if (err >= 0)
      {
        m_pCodecContext->hw_device_ctx = device;
        m_multiviewNvdec = true;
      }
      else
        CLog::Log(LOGINFO,
                  "CDVDVideoCodecFFmpeg::Open() NVDEC is not used for both views: the CUDA device "
                  "could not be opened ({}); the processor decodes them",
                  err);
    }
    else if (hints.codec == AV_CODEC_ID_HEVC)
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg::Open() NVDEC is not asked for both views ({}); the "
                "processor decodes them",
                KODI::MULTIVIEW::NvdecWhyNot(nvdec));

    // Hades: where NVDEC is not, the base view by the graphics card's own decoder (VAAPI) and the
    // second view by the processor (KODI::MULTIVIEW::HybridBase): FFmpeg's decoder of both views
    // with a second decoder of its own on that card's device (the option, below), whose pictures
    // it uses once they are found the same as its own
    m_multiviewHybrid = false;
    m_multiviewHybridLost = false;
    m_hybridState = {};
    // (as the setting says: by default only where the processor alone did not keep up with this
    // stream, LeaveMultiview(); the processor decodes both views of any other, as before; and not
    // where it was found to take longer, KODI::MULTIVIEW::AfterSlow())
    if (const auto kept = KeptHybrid(hints))
      m_hybridTimes = *kept;
    const bool processorSlow = m_hybridTimes.tried;
    KODI::MULTIVIEW::HybridBase hybrid = KODI::MULTIVIEW::HybridBaseForTwoViews(
        hints.codec == AV_CODEC_ID_HEVC, (hints.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
        HevcHardwareAllowed(), m_multiviewHybridFailed, m_multiviewNvdec, HybridSetting(),
        processorSlow, true, m_hybridTimes.slower);
    std::string node;
    if (hybrid == KODI::MULTIVIEW::HybridBase::ASKED)
    {
      AVBufferRef* device = DisplayVaapiDevice(node);
      if (device)
      {
        m_pCodecContext->hw_device_ctx = device;
        m_multiviewHybrid = true;
      }
      else
        hybrid = KODI::MULTIVIEW::HybridBase::NO_DEVICE;
    }
    if (hints.codec == AV_CODEC_ID_HEVC)
      CLog::Log(
          LOGINFO,
          "CDVDVideoCodecFFmpeg::Open() the graphics card's decoder for the base view: {}{}{}",
          m_multiviewHybrid ? "VAAPI on " : KODI::MULTIVIEW::HybridBaseWhyNot(hybrid),
          m_multiviewHybrid ? node : std::string(),
          !m_multiviewHybrid ? ""
          : processorSlow    ? " (playback fell behind with software decoding)"
                             : " (the setting says always)");

    // otherwise no hardware decoder gives the second view: both are decoded by the processor,
    // with threads
    // (Hades: 24 at most, KODI::MULTIVIEW::MULTIVIEW_THREADS)
    int num_threads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
    num_threads = std::max(1, std::min(num_threads, KODI::MULTIVIEW::MULTIVIEW_THREADS));
    m_pCodecContext->thread_count = m_multiviewNvdec ? 1 : num_threads;
    m_decoderState = STATE_SW_MULTI;
  }
  else if (!(hints.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    if (m_decoderState == STATE_NONE)
    {
      m_decoderState = STATE_HW_SINGLE;
    }
    else
    {
      int num_threads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
      num_threads = std::max(1, std::min(num_threads, 16));
      m_pCodecContext->thread_count = num_threads;
      m_decoderState = STATE_SW_MULTI;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - open frame threaded with {} threads",
                num_threads);
    }
  }
  else
    m_decoderState = STATE_SW_SINGLE;

  // if we don't do this, then some codecs seem to fail.
  m_pCodecContext->coded_height = hints.height;
  m_pCodecContext->coded_width = hints.width;
  m_pCodecContext->bits_per_coded_sample = hints.bitsperpixel;
  m_pCodecContext->bits_per_raw_sample = hints.bitdepth;
  // Hades: raw video opens with the range and the matrix that its container gives, as
  // avcodec_parameters_to_context() gives them: the decoder of QuickTime's 'yuv2' signals its full
  // range (and BT.601 in standard definition) only where the container says nothing
  // (ffmpeg-9982), and a range from the container is not overridden below by the decoder's
  if (hints.codec == AV_CODEC_ID_RAWVIDEO)
  {
    m_pCodecContext->color_range = hints.colorRange;
    m_pCodecContext->colorspace = hints.colorSpace;
  }

  // Hades: the decoder of both views is opened with the parameter sets of the second view
  // among those of the base view, where the private data has them in a box of their own
  // (KODI::MULTIVIEW::WithSecondViewSets() says why). Any other decoder, and this one where
  // there is nothing to add, gets the private data as it is.
  std::vector<uint8_t> secondViewSets;
  if (multiview && hints.codec == AV_CODEC_ID_H264 && hints.extradata)
    secondViewSets = KODI::MULTIVIEW::WithSecondViewSets(hints.extradata.GetData(),
                                                         hints.extradata.GetSize());
  if (!secondViewSets.empty())
  {
    m_pCodecContext->extradata =
        (uint8_t*)av_mallocz(secondViewSets.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (m_pCodecContext->extradata)
    {
      m_pCodecContext->extradata_size = static_cast<int>(secondViewSets.size());
      memcpy(m_pCodecContext->extradata, secondViewSets.data(), secondViewSets.size());
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg::Open() the parameter sets of the second view are given to "
                "the decoder with those of the base view ({} bytes of private data, {} as the "
                "file has it)",
                secondViewSets.size(), hints.extradata.GetSize());
    }
  }
  else if (hints.extradata)
  {
    m_pCodecContext->extradata =
        (uint8_t*)av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (m_pCodecContext->extradata)
    {
      m_pCodecContext->extradata_size = hints.extradata.GetSize();
      memcpy(m_pCodecContext->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
    }
  }

  // advanced setting override for skip loop filter (see avcodec.h for valid options)
  //! @todo allow per video setting?
  int iSkipLoopFilter = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iSkipLoopFilter;
  if (iSkipLoopFilter != 0)
  {
    m_pCodecContext->skip_loop_filter = static_cast<AVDiscard>(iSkipLoopFilter);
  }

  // set any special options
  for(std::vector<CDVDCodecOption>::iterator it = options.m_keys.begin(); it != options.m_keys.end(); ++it)
  {
    av_opt_set(m_pCodecContext, it->m_name.c_str(), it->m_value.c_str(), 0);
  }

  if (multiview)
  {
    // (an MV-HEVC picture may say its own eye: KODI::MULTIVIEW::EyeOfBaseView())
    m_multiview = std::make_shared<CMultiviewPacker>(
        hints.multiviewBaseRight ? KODI::MULTIVIEW::BaseEye::RIGHT : KODI::MULTIVIEW::BaseEye::LEFT,
        hints.codec == AV_CODEC_ID_HEVC);
    if (!m_multiview->IsValid())
      return OpenWithoutMultiview(hints, options, stateBefore, "there is no memory for it");
    // (Hades: put side by side by the renderer's upload where it can, in memory by who needs that)
    m_multiview->LeaveApart();
    // (Hades: Apple's spatial video: each eye moved by half its disparity adjustment)
    m_multiview->SetDisparityAdjustment(hints.multiviewDisparity);
    if (av_opt_set(m_pCodecContext, KODI::MULTIVIEW::DECODER_VIEWS_OPTION,
                   KODI::MULTIVIEW::DECODER_ALL_VIEWS, AV_OPT_SEARCH_CHILDREN) < 0)
      return OpenWithoutMultiview(hints, options, stateBefore,
                                  "it does not take the option that asks for all views");
    if (m_multiviewHybrid &&
        av_opt_set(m_pCodecContext, KODI::MULTIVIEW::BASE_LAYER_OPTION,
                   KODI::MULTIVIEW::BASE_LAYER_SEPARATE, AV_OPT_SEARCH_CHILDREN) < 0)
    {
      // (an FFmpeg without ffmpeg-9976: the processor decodes both views, as before)
      CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::Open() this FFmpeg has no decoder of the base "
                         "view of its own: the processor decodes both views");
      av_buffer_unref(&m_pCodecContext->hw_device_ctx);
      m_multiviewHybrid = false;
    }
  }

  if (avcodec_open2(m_pCodecContext, pCodec, nullptr) < 0)
  {
    if (multiview)
      return OpenWithoutMultiview(hints, options, stateBefore, "it could not be opened");
    CLog::Log(LOGDEBUG,"CDVDVideoCodecFFmpeg::Open() Unable to open codec");
    avcodec_free_context(&m_pCodecContext);
    return false;
  }
  if (multiview)
    CLog::Log(LOGINFO,
              "CDVDVideoCodecFFmpeg::Open() both views of this stream are decoded ({}, by {}) "
              "and go on as one picture, side by side; the base view is the {} eye",
              MultiviewDecoderName(),
              m_multiviewNvdec    ? "NVIDIA's decoder, NVDEC, the views copied from the card"
              : m_multiviewHybrid ? "the processor, the base view by the graphics card's decoder "
                                    "once its first pictures are found the same as the processor's"
                                  : "the processor",
              hints.multiviewBaseRight ? "right" : "left");

  m_pFrame = av_frame_alloc();
  if (!m_pFrame)
  {
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pDecodedFrame = av_frame_alloc();
  if (!m_pDecodedFrame)
  {
    av_frame_free(&m_pFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFilterFrame = av_frame_alloc();
  if (!m_pFilterFrame)
  {
    av_frame_free(&m_pFrame);
    av_frame_free(&m_pDecodedFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  UpdateName();
  const char* pixFmtName = av_get_pix_fmt_name(m_pCodecContext->pix_fmt);
  m_processInfo.SetVideoDimensions(m_pCodecContext->coded_width, m_pCodecContext->coded_height);
  m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");

  m_dropCtrl.Reset(true);
  m_eof = false;
  // Hades: an HEVC stream that goes on after its decoder was drained starts again at its last
  // random-access point, without losing a picture (CDrainRestart); not a stream of still images
  // (a packet given again is given as AddData() gives one: from FFmpeg 6 on, which has no
  // reordered_opaque)
  m_drainRestart.Configure(LIBAVCODEC_VERSION_MAJOR >= 60 &&
                               m_pCodecContext->codec_id == AV_CODEC_ID_HEVC && !m_multiview &&
                               !(hints.flags & StreamFlags::FLAG_STILL_IMAGES),
                           m_pCodecContext->extradata, m_pCodecContext->extradata_size);
#ifdef HAVE_DVBRIDGE
  if (NeedsDVEnhancement())
  {
    AVCodecParameters* parameters = avcodec_parameters_alloc();
    if (!parameters)
      return false;
    int result = avcodec_parameters_from_context(parameters, m_pCodecContext);
    if (result >= 0 && hints.doviELConfig)
    {
      AVPacketSideData* side = av_packet_side_data_new(&parameters->coded_side_data,
          &parameters->nb_coded_side_data, AV_PKT_DATA_HEVC_CONF, hints.doviELConfig.GetSize(), 0);
      if (side)
        std::memcpy(side->data, hints.doviELConfig.GetData(), hints.doviELConfig.GetSize());
      else
        result = AVERROR(ENOMEM);
    }
    if (result >= 0)
      m_dvFel = {dvbridge_fel_create(parameters, AVRational{1, AV_TIME_BASE}), dvbridge_fel_destroy};
    m_dvWithoutWhy = WITHOUT_LAYER_AT_START;
    avcodec_parameters_free(&parameters);
    // The video still plays: its base layer with the RPU, FEL pictures drawn without the residual
    // and counted.
    if (!m_dvFel)
      CLog::Log(LOGERROR, "DV FEL: the enhancement layer of this stream cannot be decoded (its "
                          "setup failed); the base layer plays without it");
  }
#endif
  return true;
}

bool CDVDVideoCodecFFmpeg::OpenWithoutMultiview(CDVDStreamInfo& hints,
                                                CDVDCodecOptions& options,
                                                int decoderState,
                                                const char* reason)
{
  CLog::Log(LOGINFO,
            "CDVDVideoCodecFFmpeg::Open() the decoder of both views ({}) is not used for this "
            "stream ({}): its base view plays, as before",
            MultiviewDecoderName(), reason);
  avcodec_free_context(&m_pCodecContext);
  m_multiview.reset();
  m_multiviewFailed = true;
  // as it was before that decoder was tried: the stream is opened as it would have been
  m_decoderState = decoderState;
  return Open(hints, options);
}

int CDVDVideoCodecFFmpeg::ReceiveMultiviewFrame(int result)
{
  // The decoder gives the two views of an access unit one after the other, as two pictures.
  // They are taken until they make one picture, so that a packet gives a picture as it does
  // with any other stream. At the end of the stream a base view that still waits for its
  // second view goes out alone.
  for (;;)
  {
    CMultiviewPacker::Result made = CMultiviewPacker::Result::NONE;
    // Hades: a view that NVDEC decoded is on the card: it is copied to memory first, with all
    // that the decoder said of it (DownloadView())
    if (result == 0 && m_pDecodedFrame->format == AV_PIX_FMT_CUDA)
    {
      const auto downloadStart = std::chrono::steady_clock::now();
      const bool downloaded = DownloadView();
      m_multiviewCopy += std::chrono::steady_clock::now() - downloadStart;
      if (!downloaded)
      {
        av_frame_unref(m_pDecodedFrame);
        m_multiview->Fail("a view could not be copied from the graphics card");
        return AVERROR(EAGAIN);
      }
    }
    // Hades: what the picture says of its base view, where the graphics card's decoder gives it
    if (result == 0 && m_multiviewHybrid && !HybridSaw(m_pDecodedFrame))
    {
      av_frame_unref(m_pDecodedFrame);
      return AVERROR(EAGAIN);
    }
    if (result == 0)
      made = m_multiview->Add(m_pDecodedFrame);
    else if (result == AVERROR_EOF)
      made = m_multiview->Flush(m_pDecodedFrame);
    else
      return result;

    if (made == CMultiviewPacker::Result::PICTURE)
    {
      // Hades: how the playback keeps up with the pictures of two views: the player asks for
      // pictures to be dropped when it falls behind (not at another speed, nor before the target
      // of a seek), which this decoder never does (SetCodecControl())
      // ... and, where the processor decodes them, by the work of the decoder since the picture
      // before, which finds a processor that cannot keep up sooner (KODI::MULTIVIEW::Worked())
      // ... and only where the decoder is what holds the playback back, by where the time since
      // the picture before went (KODI::MULTIVIEW::WhoHoldsBack()), NVDEC's too
      const auto ms = [](std::chrono::steady_clock::duration time)
      { return std::chrono::duration<double, std::milli>(time).count(); };
      const auto now = std::chrono::steady_clock::now();
      KODI::MULTIVIEW::PairTimes times;
      times.decoderMs = ms(std::exchange(m_multiviewBusy, {}));
      times.copyMs = ms(std::exchange(m_multiviewCopy, {}));
      const auto before = std::exchange(m_multiviewLast, now);
      if (before != std::chrono::steady_clock::time_point{})
        times.elapsedMs = ms(now - before);
      const int64_t pts = m_pDecodedFrame->best_effort_timestamp;
      times.videoMs = KODI::MULTIVIEW::VideoMs(std::exchange(m_multiviewLastPts, pts), pts);
      const double fps = m_hints.fpsrate > 0 && m_hints.fpsscale > 0
                             ? static_cast<double>(m_hints.fpsrate) / m_hints.fpsscale
                             : 0.0;
      m_multiview->Paced(
          (m_codecControlFlags & DVD_CODEC_CTRL_DROP_ANY) != 0,
          !(m_codecControlFlags & (DVD_CODEC_CTRL_NO_POSTPROC | DVD_CODEC_CTRL_DROP)), times,
          m_multiviewNvdec ? 0.0 : fps);
      // ... and what it is, for the player information
      if (const auto heldBy = m_multiview->HeldBack(); heldBy != m_multiviewHeldTold)
      {
        m_multiviewHeldTold = heldBy;
        CServiceBroker::GetDataCacheCore().SetVideoViewsHeldBy(KODI::MULTIVIEW::HeldByWord(heldBy));
      }
      return 0;
    }
    if (result == AVERROR_EOF)
      return result;
    // no picture could be made: the second view is given up, by the caller
    if (made == CMultiviewPacker::Result::FAILED)
      return AVERROR(EAGAIN);
    const auto receiveStart = std::chrono::steady_clock::now();
    result = avcodec_receive_frame(m_pCodecContext, m_pDecodedFrame);
    m_multiviewBusy += std::chrono::steady_clock::now() - receiveStart;
  }
}

bool CDVDVideoCodecFFmpeg::DownloadView()
{
  if (!m_viewDownload)
    m_viewDownload = av_frame_alloc();
  if (!m_viewDownload)
    return false;
  av_frame_unref(m_viewDownload);
  // (into memory of the format of the card's frames: P010 for 10 bits, NV12 for 8; the packer
  // takes either, CMultiviewPacker::Pack())
  if (av_hwframe_transfer_data(m_viewDownload, m_pDecodedFrame, 0) < 0 ||
      av_frame_copy_props(m_viewDownload, m_pDecodedFrame) < 0)
  {
    av_frame_unref(m_viewDownload);
    return false;
  }
  av_frame_unref(m_pDecodedFrame);
  av_frame_move_ref(m_pDecodedFrame, m_viewDownload);
  return true;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::LeaveNvdec(const char* reason)
{
  CLog::Log(LOGINFO,
            "CDVDVideoCodecFFmpeg: NVDEC is given up for both views of this stream ({}): the "
            "processor decodes them from here on",
            reason);
  av_frame_unref(m_pDecodedFrame);
  m_multiviewNvdecFailed = true;
  // The stream is opened again as at first, both views decoded by the processor
  // (KODI::MULTIVIEW::Nvdec::FAILED_BEFORE); where that does not keep up, the base view plays
  // alone as LeaveMultiview() has it. The player sends the packets since the last key frame again.
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

bool CDVDVideoCodecFFmpeg::HybridSaw(const AVFrame* frame)
{
  const AVDictionaryEntry* mode =
      av_dict_get(frame->metadata, KODI::MULTIVIEW::BASE_LAYER_KEY, nullptr, 0);
  const AVDictionaryEntry* error =
      av_dict_get(frame->metadata, KODI::MULTIVIEW::BASE_LAYER_ERROR_KEY, nullptr, 0);
  const AVDictionaryEntry* checks =
      av_dict_get(frame->metadata, KODI::MULTIVIEW::BASE_LAYER_CHECKS_KEY, nullptr, 0);
  switch (
      KODI::MULTIVIEW::HybridSaw(m_hybridState, mode ? mode->value : "", error ? error->value : ""))
  {
    case KODI::MULTIVIEW::HybridStep::FIRST_SEPARATE:
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg: the graphics card's decoder (VAAPI) gives the base view of "
                "this stream from here on, the processor decodes the second view: its pictures "
                "were the same as the processor's, bit for bit, in {} of them (FFmpeg compares 4 "
                "more about every 480 pictures)",
                checks ? checks->value : "?");
      UpdateName();
      return true;
    case KODI::MULTIVIEW::HybridStep::GIVEN_UP:
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg: the graphics card's decoder of the base view is not used "
                "for this stream ({}): the processor decodes both views, as before",
                error ? error->value : "");
      m_multiviewHybridFailed = true;
      return true;
    case KODI::MULTIVIEW::HybridStep::REOPEN:
      m_multiviewHybridWhy = error ? error->value : "";
      m_multiviewHybridLost = true;
      return false;
    case KODI::MULTIVIEW::HybridStep::NONE:
      break;
  }
  return true;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::LeaveHybrid()
{
  CLog::Log(LOGWARNING,
            "CDVDVideoCodecFFmpeg: the graphics card's decoder of the base view is given up for "
            "this stream ({}): the stream is opened again, the processor decoding both views from "
            "its last key frame (a picture from here on might not be the processor's own)",
            m_multiviewHybridWhy);
  av_frame_unref(m_pDecodedFrame);
  m_multiviewHybridFailed = true;
  // (KODI::MULTIVIEW::HybridBase::FAILED_BEFORE; the player sends the packets since the last key
  // frame again)
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

const char* CDVDVideoCodecFFmpeg::MultiviewDecoderName() const
{
  return m_hints.codec == AV_CODEC_ID_HEVC ? KODI::MULTIVIEW::HEVC_DECODER_NAME
                                           : KODI::MULTIVIEW::DECODER_NAME;
}

namespace
{
// Hades: the stream whose two views the processor did not decode in time (KODI::MULTIVIEW::SlowStream)
std::mutex g_slowLock;
KODI::MULTIVIEW::SlowStream g_slow;
// Hades: ... and the one that did not keep up with the processor alone or with the graphics card's
// decoder for the base view, and what each took, so that it opens again as was decided while its
// file plays (KODI::MULTIVIEW::AfterSlow())
KODI::MULTIVIEW::SlowStream g_hybrid;
KODI::MULTIVIEW::HybridTimes g_hybridTimes;
} // namespace

bool CDVDVideoCodecFFmpeg::StillSlow(const CDVDStreamInfo& hints)
{
  std::unique_lock lock(g_slowLock);
  // (another file forgets it: KODI::MULTIVIEW::SlowStream)
  if (g_slow.file != hints.filename)
    g_slow = {};
  return KODI::MULTIVIEW::StillSlow(g_slow, hints.filename, hints.width, hints.height);
}

std::optional<KODI::MULTIVIEW::HybridTimes> CDVDVideoCodecFFmpeg::KeptHybrid(
    const CDVDStreamInfo& hints)
{
  std::unique_lock lock(g_slowLock);
  if (g_hybrid.file != hints.filename)
    g_hybrid = {};
  if (!KODI::MULTIVIEW::StillSlow(g_hybrid, hints.filename, hints.width, hints.height))
    return std::nullopt;
  return g_hybridTimes;
}

void CDVDVideoCodecFFmpeg::KeepHybrid(const CDVDStreamInfo& hints,
                                      const KODI::MULTIVIEW::HybridTimes& times)
{
  std::unique_lock lock(g_slowLock);
  g_hybrid = {hints.filename, hints.width, hints.height};
  g_hybridTimes = times;
}

void CDVDVideoCodecFFmpeg::KeepSlow(const CDVDStreamInfo& hints)
{
  std::unique_lock lock(g_slowLock);
  g_slow = {hints.filename, hints.width, hints.height};
}

KODI::MULTIVIEW::HybridBase CDVDVideoCodecFFmpeg::HybridWouldBe() const
{
  const KODI::MULTIVIEW::HybridBase wouldBe = KODI::MULTIVIEW::HybridBaseForTwoViews(
      m_hints.codec == AV_CODEC_ID_HEVC, (m_hints.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
      HevcHardwareAllowed(), m_multiviewHybridFailed, false, HybridSetting(), true, true,
      m_hybridTimes.slower);
  if (wouldBe != KODI::MULTIVIEW::HybridBase::ASKED)
    return wouldBe;
  // (only where the display's card has a VAAPI device, as Open() would ask it: an NVIDIA card whose
  // NVDEC was refused for this stream has none, and opening the stream again for it would only
  // measure the processor once more before 2D; the device is let go at once)
  std::string node;
  AVBufferRef* device = DisplayVaapiDevice(node);
  if (!device)
  {
    CLog::Log(LOGINFO,
              "CDVDVideoCodecFFmpeg: the graphics card's decoder for the base view is not asked: {}",
              KODI::MULTIVIEW::HybridBaseWhyNot(KODI::MULTIVIEW::HybridBase::NO_DEVICE));
    return KODI::MULTIVIEW::HybridBase::NO_DEVICE;
  }
  av_buffer_unref(&device);
  return wouldBe;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::LeaveMultiview()
{
  // Hades: where NVDEC gave the views and they could not be had (not for slowness: the processor
  // would be slower), the processor tries them before the base view plays alone
  if (m_multiviewNvdec && !m_multiview->Slow())
    return LeaveNvdec(m_multiview->Reason());
  // Hades: the two views were not decoded in time: the graphics card's decoder for the base view
  // where it can be had and was not tried for this stream, or the processor alone again where the
  // card took longer, before the base view plays alone (KODI::MULTIVIEW::AfterSlow())
  if (m_multiview->Slow() && !m_multiviewNvdec)
  {
    // (given up before one of its pictures was used, the processor decoded both views)
    const bool withCard = m_multiviewHybrid && !m_hybridState.givenUp;
    const KODI::MULTIVIEW::WhenSlow next = KODI::MULTIVIEW::AfterSlow(
        m_hybridTimes, withCard, m_multiview->SlowMs(),
        withCard || m_hybridTimes.tried ? KODI::MULTIVIEW::HybridBase::FAILED_BEFORE
                                        : HybridWouldBe());
    KeepHybrid(m_hints, m_hybridTimes);
    if (m_hybridTimes.cardMs > 0.0)
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg: a picture of both views kept the player waiting {:.2f} ms "
                "with the graphics card's decoder for the base view and {} with the processor alone",
                m_hybridTimes.cardMs,
                m_hybridTimes.processorMs > 0.0
                    ? StringUtils::Format("{:.2f} ms", m_hybridTimes.processorMs)
                    : std::string("a time not measured"));
    if (next != KODI::MULTIVIEW::WhenSlow::BASE_VIEW)
    {
      CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg: {}: the stream is opened again {}",
                m_multiview->Reason(),
                next == KODI::MULTIVIEW::WhenSlow::WITH_CARD
                    ? "with the graphics card's decoder for the base view and the processor for the "
                      "second; where that does not keep up either, what each took decides"
                    : "with the processor alone for both views, as before the graphics card's "
                      "decoder was asked; where that does not keep up, its base view plays alone");
      av_frame_unref(m_pDecodedFrame);
      m_decoderState = STATE_NONE;
      return VC_REOPEN;
    }
  }
  CLog::Log(LOGINFO,
            "CDVDVideoCodecFFmpeg: the decoder of both views is given up for this stream ({}): "
            "its base view plays, as before",
            m_multiview->Reason());
  // Hades: ... in 2D; the player information says why where the processor did not keep up, and
  // the stream plays its base view at once if it is opened again while this file plays
  if (m_multiview->Slow())
  {
    CServiceBroker::GetDataCacheCore().SetVideoSecondView("slow");
    KeepSlow(m_hints);
  }
  av_frame_unref(m_pDecodedFrame);
  m_multiviewFailed = true;
  // The stream is opened again as at first: with the decoder of every other stream, and with
  // hardware decoding where there is. The player sends the packets since the last key frame
  // again (VC_REOPEN).
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

void CDVDVideoCodecFFmpeg::Dispose()
{
  if (m_multiview)
  {
    CLog::Log(LOGINFO,
              "CDVDVideoCodecFFmpeg: of this stream of two views, {} pictures went out with both "
              "views and {} with the base view alone; {} second views came without their base "
              "view and were not shown",
              m_multiview->Paired(), m_multiview->Alone(), m_multiview->Unshown());
    m_multiview.reset();
  }
#ifdef HAVE_DVBRIDGE
  // The pictures that went out without their enhancement picture took the metadata of their own
  // enhancement access unit where the module knew it (Hades); the others kept the metadata carried
  // with their base picture, which in such a stream is the one of a neighbouring picture.
  // Hades: (a run of pictures without the layer that the end of the video ends)
  LogWithoutLayer("until the video ended");
  const unsigned int ownRpu = dvbridge_fel_own_rpus(m_dvFel.get());
  if (m_dvLayerRpu || ownRpu)
    CLog::Log(LOGINFO,
              "DV FEL: {} pictures took the Dolby Vision metadata of their enhancement access "
              "unit, another than the one carried with their base picture ({} were paired with "
              "their enhancement picture); {} pictures went out without their enhancement "
              "picture, {} of them with the metadata of their own enhancement access unit and the "
              "others with the one carried with their base picture",
              m_dvLayerRpu, m_dvPaired, m_dvUnpaired, ownRpu);
  if (const unsigned int ranked = dvbridge_fel_ranked(m_dvFel.get()))
    CLog::Log(LOGINFO,
              "DV FEL: by picture order, the layer started {} times at a random-access picture of "
              "its own, whose place was counted from one of the base layer",
              ranked);
  if (const unsigned int untimed = dvbridge_fel_untimed(m_dvFel.get()))
    CLog::Log(LOGINFO,
              "DV FEL: {} enhancement access units came without their presentation time in a "
              "stream of two tracks and were not decoded",
              untimed);
  unsigned int ambiguous = 0;
  if (const unsigned int missing = dvbridge_fel_passed(m_dvFel.get(), &ambiguous);
      missing || ambiguous)
    CLog::Log(LOGINFO,
              "DV FEL: by the times of the two tracks, {} base pictures went out without the "
              "layer because their enhancement picture was not decoded, and {} because they "
              "are presented before the start time of the file",
              missing, ambiguous);
  // Hades: the enhancement layer not decoded while the RPUs said that it carries no residual (MEL)
  dvbridge_fel_layer_skip skip{};
  dvbridge_fel_layer_skip_counts(m_dvFel.get(), &skip);
  if (skip.not_decoded || skip.kept)
    CLog::Log(LOGINFO,
              "DV FEL: {} enhancement access units were decoded and {} were not; {} pictures "
              "went out without their enhancement picture, whose RPU says that it carries no "
              "residual (MEL), and {} without it though their RPU can carry one, while the layer "
              "waited for a random-access picture to start at again; the layer stopped {} times "
              "and started again {} times{}{}",
              skip.decoded, skip.not_decoded, skip.not_needed, skip.wanted, skip.stops,
              skip.resumes, skip.kept ? "; it is decoded for good in this stream: " : "",
              skip.kept ? skip.kept : "");
  // Hades: the RPUs of the stream: those whose metadata depends on earlier ones (which the decoder of the layer may not
  // have seen), the paired pictures that took the base decoder's reading of the RPU of their access unit because their
  // own decoder gave none, those whose RPU the two decoders read differently, and the RPUs that the base decoder could
  // not read
  dvbridge_fel_rpus rpus{};
  dvbridge_fel_rpu_counts(m_dvFel.get(), &rpus);
  if (rpus.read)
    CLog::Log(LOGINFO,
              "DV FEL: {} RPUs read, {} of them using a mapping an earlier one sent and {} with compressed "
              "metadata; {} paired pictures took the base decoder's reading of the RPU of their enhancement access "
              "unit (its decoder gave none) and {} could not; {} were read differently by the two decoders; {} "
              "RPUs the base decoder could not read",
              rpus.read, rpus.use_prev, rpus.compressed, rpus.layer_from_base, rpus.layer_none,
              rpus.layer_differ, rpus.lost);
  // Hades: the surfaces of the enhancement layer: the most that its decoder, the module's queue and the pictures on
  // their way to the screen held at once, of what pool, and how many pictures of the layer found none free (each
  // time the layer started again, and the line of the resynchronization says why)
  dvbridge_fel_surfaces surfaces{};
  dvbridge_fel_surface_counts(m_dvFel.get(), &surfaces);
  if (surfaces.peak || surfaces.none_free || surfaces.uncounted)
    CLog::Log(LOGINFO,
              "DV FEL: {} {} surfaces of the enhancement layer were held at once ({}{}, at most {}); {} "
              "enhancement access units waited for one to be given back, and {} pictures of the layer found none "
              "free{}{}",
              surfaces.uncounted ? "at least" : "at most", surfaces.peak,
              surfaces.pool ? "of the fixed pool of its decoder, " : "its decoder's pool grows as they are needed",
              surfaces.pool ? std::to_string(surfaces.pool) : std::string(), surfaces.limit, surfaces.waits,
              surfaces.none_free, surfaces.uncounted ? "; some pictures could not be counted" : "",
              surfaces.synced
                  ? StringUtils::Format("; {} calls to vaSyncSurface before reuse took more than 0.1 ms",
                                        surfaces.synced)
                  : std::string());
  dvbridge_fel_sync syncErrors{};
  dvbridge_fel_sync_counts(m_dvFel.get(), &syncErrors);
  if (syncErrors.decode_errors)
    CLog::Log(LOGWARNING, "DV FEL: vaSyncSurface before reuse reported decode errors = {}",
              syncErrors.decode_errors);
  if (syncErrors.other_errors)
    CLog::Log(LOGWARNING,
              "DV FEL: vaSyncSurface before reuse reported other errors = {}, last status = {}",
              syncErrors.other_errors, syncErrors.last_other);
  m_dvNotDecoded = 0;
  m_dvNotDecodedLogged = false;
  m_dvDecodedAgain = 0;
  m_dvPaired = 0;
  m_dvLayerRpu = 0;
  m_dvLayerOwnRpu = 0;
  m_dvLayerNoRpu = 0;
  m_dvUnpaired = 0;
  m_dvPending.clear();
  m_dvFel.reset();
  m_dvFailed = false;
  m_dvWithoutLayer = 0;
  m_dvWithoutLogs = 0;
  m_dvWithoutWhy = WITHOUT_LAYER_AT_START;
  m_dvResyncs = 0;
  m_dvLayerEnded = false;
  m_dvOrderLogged = false;
  m_dvLatePlaces = 0;
  m_dvOrdinary = false;
  m_dvMissingRpu = 0;
  m_dvRpuRead = false;
  m_dvLastOwn.Reset();
  m_dvWithoutOwn.Reset();
  m_dvPresentRpu = 0;
  m_dvLate = 0;
  m_dvLateInRow = 0;
  m_dvSoftware = false;
  m_dvCpuPictures = false;
  m_dvRpuBack = DV_RPU_BACK;
  m_dvRpuReturns = 0;
  m_dvBackAfterReset = false;
  m_dvNativeOutput = false;
  m_dvConvert = false;
  m_dvConvertSdr = false;
  m_dvNoNative = false;
  m_dvProfileNotNative = false;
  m_hdrAsSdrChosen = false;
  m_dvFromHdr10Plus = false;
  m_dvHdr10PlusFill = false;
  dvbridge_hdr10plus_scene_destroy(m_dvHdr10PlusScene);
  m_dvHdr10PlusScene = nullptr;
  m_dvMeasured = false;
  m_dvHlg = false;
  m_dvMeasuredInPlace = false;
  m_dvMeasuredPlaceholder.clear();
#endif
  m_hdr10PlusGap.Reset(); // Hades
  m_hdr10PlusHold.Flush(); // Hades
  m_inBandHdr.Reset(); // Hades
  av_frame_free(&m_pFrame);
  av_frame_free(&m_pDecodedFrame);
  av_frame_free(&m_pFilterFrame);
  av_frame_free(&m_viewDownload); // Hades
  m_multiviewNvdec = false; // Hades (m_multiviewNvdecFailed outlives it)
  m_multiviewNvdecLost = false;
  m_multiviewHybrid = false; // Hades (m_multiviewHybridFailed outlives it)
  m_multiviewHybridLost = false;
  m_hybridState = {};
  avcodec_free_context(&m_pCodecContext);

  if (m_pHardware)
  {
    m_pHardware->Release();
    m_pHardware = nullptr;
  }

  FilterClose();
}

void CDVDVideoCodecFFmpeg::SetFilters()
{
  // ask codec to do deinterlacing if possible
  EINTERLACEMETHOD mInt = m_processInfo.GetVideoSettings().m_InterlaceMethod;

  if (!m_processInfo.Supports(mInt))
    mInt = m_processInfo.GetFallbackDeintMethod();

  unsigned int filters = 0;

  if (mInt != VS_INTERLACEMETHOD_NONE && m_interlaced)
  {
    if (mInt == VS_INTERLACEMETHOD_DEINTERLACE)
      filters = FILTER_DEINTERLACE_ANY;
    else if (mInt == VS_INTERLACEMETHOD_DEINTERLACE_HALF)
      filters = FILTER_DEINTERLACE_ANY | FILTER_DEINTERLACE_HALFED;

    if (filters)
      filters |= FILTER_DEINTERLACE_FLAGGED;
  }

  if (m_codecControlFlags & DVD_CODEC_CTRL_ROTATE)
    filters |= FILTER_ROTATE;

  m_filters_next.clear();

  if (filters & FILTER_ROTATE)
  {
    switch(m_iOrientation)
    {
      case 90:
        m_filters_next += "transpose=1";
        break;
      case 180:
        m_filters_next += "vflip,hflip";
        break;
      case 270:
        m_filters_next += "transpose=2";
        break;
      default:
        break;
      }
  }

  if (filters & FILTER_DEINTERLACE_BWDIF)
  {
    if (filters & FILTER_DEINTERLACE_HALFED)
      m_filters_next = "bwdif=0:-1";
    else
      m_filters_next = "bwdif=1:-1";

    if (filters & FILTER_DEINTERLACE_FLAGGED)
      m_filters_next += ":1";
  }

  // Hades: a film whose pictures are in the fields of interlaced video, or repeated in its frames
  // (FieldCadence.h, told by the demuxer before playback): its graph puts each picture back
  // together, for the whole stream (whatever each frame says), and deinterlaces only a frame whose
  // fields no weave makes whole. Not where the deinterlacing is off for this video.
  const std::string film = KODI::FIELDCADENCE::GraphOf(m_hints.filmCadence);
  if (!film.empty() && mInt != VS_INTERLACEMETHOD_NONE)
    m_filters_next = m_filters_next.empty() || (filters & FILTER_DEINTERLACE_BWDIF)
                         ? film
                         : film + "," + m_filters_next;
}

void CDVDVideoCodecFFmpeg::UpdateName()
{
  if(m_pCodecContext->codec->name)
    m_name = std::string("ff-") + m_pCodecContext->codec->name;
  else
    m_name = "ffmpeg";

  if(m_pHardware)
    m_name += "-" + m_pHardware->Name();
  // Hades: both views of MV-HEVC by NVDEC (the player information says hardware)
  if (m_multiviewNvdec)
    m_name += "-nvdec";
  // Hades: the base view by the graphics card's decoder, the second by the processor, once its
  // pictures are used (HybridSaw()); the player information says both
  if (m_multiviewHybrid && m_hybridState.separate && !m_hybridState.givenUp)
    m_name += "-vaapi+cpu";

  m_processInfo.SetVideoDecoderName(m_name, m_pHardware || m_multiviewNvdec);

  CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - Updated codec: {}", m_name);
}

#if LIBAVCODEC_VERSION_MAJOR < 60
union pts_union
{
  double pts_d;
  int64_t pts_i;
};

static int64_t pts_dtoi(double pts)
{
  pts_union u;
  u.pts_d = pts;
  return u.pts_i;
}
#endif

bool CDVDVideoCodecFFmpeg::AddData(const DemuxPacket &packet)
{
  if (!m_pCodecContext)
    return true;

  if (!packet.pData)
    return true;

#ifdef HAVE_DVBRIDGE
  // Hades: the video of the pictures from here on, taken with the first packet after the decoder was opened
  // or reset by the player. The player opens the next video (NewVideo()) after it flushed this stream, and
  // its packets come after that, in order: a picture of the video before keeps the number of its video,
  // also when it is drawn after the next one opened (dvbridge_cm40_video_of())
  if (!m_dvVideoTaken)
  {
    m_dvVideo = DVBRIDGE::VideoNumber();
    m_dvVideoTaken = true;
  }
#endif

  // Hades: a packet that comes after the decoder was drained in the middle of the stream (the
  // stream had run dry: CVideoPlayerVideo::Process()) waits until the decoder has given every
  // picture it held, and the decoder then starts again at the last random-access point, with the
  // packets since then given to it again, so that no picture is lost (CDrainRestart)
  const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
  const CDrainRestart::Arrival arrival = m_drainRestart.Arrived(nowMs);
  if (const std::string note = m_drainRestart.Note(); !note.empty())
    CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg: {}", note);
  if (arrival == CDrainRestart::Arrival::WAIT)
    return false;
  if (arrival == CDrainRestart::Arrival::RESTART)
    RestartAfterDrain();

  if (m_eof)
  {
    ResetWithin();
  }

  // Hades: the packets given again go first, one at a time as the decoder takes them; the packet
  // that came comes again meanwhile
  if (m_drainRestart.HasAgain())
  {
    CDrainRestart::Kept& again = m_drainRestart.Again();
    if (!SendPacket(again.packet, again.info))
      m_drainRestart.GivenAgain();
    return false;
  }

#if LIBAVCODEC_VERSION_MAJOR < 60
  m_pCodecContext->reordered_opaque = pts_dtoi(packet.pts);
#endif

  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  avpkt->data = packet.pData;
  avpkt->size = packet.iSize;
  avpkt->dts = (packet.dts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.dts / DVD_TIME_BASE * AV_TIME_BASE);
  avpkt->pts = (packet.pts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.pts / DVD_TIME_BASE * AV_TIME_BASE);
  avpkt->side_data = static_cast<AVPacketSideData*>(packet.pSideData);
  avpkt->side_data_elems = packet.iSideDataElems;
  // Hades: the demuxer's key flag, from which the decoders of formats without a frame type of
  // their own take their key frames (without it no picture of theirs was ever shown here) and by
  // which some decode a key packet (DemuxPacket::keyFrame)
  if (packet.keyFrame)
    avpkt->flags |= AV_PKT_FLAG_KEY;

  // Hades: the times as the demuxer gave them: what the player took off is put back, and where it does
  // not know them yet the packet has them
  const auto demuxed = [&packet](double time, double unsure)
  {
    const double given = time != DVD_NOPTS_VALUE ? time + packet.m_ptsOffset : unsure;
    return given == DVD_NOPTS_VALUE
               ? AV_NOPTS_VALUE
               : static_cast<int64_t>(std::llround(given / DVD_TIME_BASE * AV_TIME_BASE));
  };
  const bool sendAgain = SendPacket(
      avpkt, {packet.dts, packet.m_ptsOffset, packet.recoveryPoint, packet.decodeOnly,
              demuxed(packet.pts, packet.unsurePts), demuxed(packet.dts, packet.unsureDts)});

  //! @todo: properly handle avpkt side_data. this works around our improper use of the side_data
  // as we pass pointers to ffmpeg allocated memory for the side_data. we should really be allocating
  // and storing our own AVPacket. This will require some extensive changes.
  av_buffer_unref(&avpkt->buf);
  av_free(avpkt);

  // try again
  return !sendAgain;
}

// Hades: what AddData() did with each packet, also with one that the decoder is given again after a
// drain (CDrainRestart: a copy of the packet as it was given, with what came with it). Returns
// whether the packet is to be sent again (the decoder did not take it).
bool CDVDVideoCodecFFmpeg::SendPacket(AVPacket* avpkt, const CDrainRestart::Info& info)
{
  if (info.recoveryPoint)
    m_started = true;

  m_dts = info.dts;

#ifdef HAVE_DVBRIDGE
  if (m_dvFel)
  {
    // The time of an enhancement picture is the time of the packet that carried it plus a
    // difference, or that of a base picture of another packet. The player moves the times of
    // the packets where those of the stream jump (it joins the next clip of a disc to its
    // clock), and takes them away while it is not sure of a jump. So the two are paired by
    // the times of the demuxer (CDVPairingTime), whatever the player does to them: the
    // decoder hands the number of each packet on to its picture (AV_CODEC_FLAG_COPY_OPAQUE,
    // doviPairingTime), and with it how often the player moved the times (doviSourceEpoch). A
    // packet that is sent again comes here again with the same times.
    if (m_dvPtsOffsetKnown && info.ptsOffset != m_dvPtsOffset)
      ++m_dvEpoch;
    m_dvPtsOffset = info.ptsOffset;
    m_dvPtsOffsetKnown = true;
    m_dvPairing.Next(info.demuxPts, info.demuxDts);
    avpkt->opaque = reinterpret_cast<void*>(
        (static_cast<uintptr_t>(m_dvPairing.Number()) << PAIRING_NUMBER_SHIFT) |
        (m_dvEpoch & EPOCH_MASK));
    // where the 0 is that the demuxer makes of every time before the start of a file, which is
    // not the time of one picture
    dvbridge_fel_time_zero(m_dvFel.get(), m_dvPairing.Zero());
  }
#endif
  // Hades: the picture of a packet that is decoded and not presented (DemuxPacket::decodeOnly)
  // takes a mark through the decoder to its picture (AV_CODEC_FLAG_COPY_OPAQUE), beside the count
  // of doviSourceEpoch; GetPictureCommon() reads it and GetPicture() leaves the picture out
  {
    uintptr_t opaque = reinterpret_cast<uintptr_t>(avpkt->opaque) & ~DECODE_ONLY_MARK;
    if (info.decodeOnly)
      opaque |= DECODE_ONLY_MARK;
    avpkt->opaque = reinterpret_cast<void*>(opaque);
  }
  // FFmpeg doesn't export the AV1 RPU, so keep it for the frame with the same pts
  if (m_exportDoviRpu && m_hints.codec == AV_CODEC_ID_AV1 && avpkt->pts != AV_NOPTS_VALUE)
  {
    std::vector<uint8_t> rpu = KODI::UTILS::DOLBYVISION::ExtractAv1Rpu(avpkt->data, avpkt->size);
    if (!rpu.empty())
    {
      m_av1DoviRpus[avpkt->pts] = std::move(rpu);
      if (m_av1DoviRpus.size() > 64)
        m_av1DoviRpus.erase(m_av1DoviRpus.begin());
    }
  }

  // Hades: the Dolby Vision RPU of an AV1 temporal unit for Player.Process(video.sidedata): only
  // while that is read, and only a walk over the OBUs of the packet
  if (m_hints.codec == AV_CODEC_ID_AV1 && avpkt->pts != AV_NOPTS_VALUE && m_hints.dovi.dv_profile &&
      KODI::UTILS::SIDEDATA::CSideData::Get().Wanted())
  {
    auto t35 = KODI::UTILS::SIDEDATA::Av1DoviT35(avpkt->data, avpkt->size);
    if (!t35.empty())
    {
      m_av1SideRpus[avpkt->pts] = std::move(t35);
      if (m_av1SideRpus.size() > 64)
        m_av1SideRpus.erase(m_av1SideRpus.begin());
    }
  }

  // Hades: the time in the decoder of both views (CMultiviewPacker::Paced())
  const bool timed = m_multiview != nullptr;
  const auto sendStart =
      timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  int ret = avcodec_send_packet(m_pCodecContext, avpkt);
  if (timed)
    m_multiviewBusy += std::chrono::steady_clock::now() - sendStart;

  // Whether Kodi sends this packet again (false below): on EAGAIN, and on a hardware decoder
  // without free surfaces.
  bool sendAgain = ret == AVERROR(EAGAIN);
  // error
  if (ret && !sendAgain)
  {
    // handle VC_NOBUFFER error for hw accel
    if (m_pHardware)
    {
      int result = m_pHardware->Check(m_pCodecContext);
      if (result == VC_NOBUFFER)
      {
        sendAgain = true;
      }
    }
  }

  // Hades: the decoder of both views is given up when it takes nothing of the stream
  if (m_multiview && !sendAgain)
    m_multiview->Sent(ret != 0);

#ifdef HAVE_DVBRIDGE
  // Submit the enhancement layer once for each base packet the decoder took, also when it
  // reported an error for it (it may still output a picture, which then waits for its
  // enhancement picture); a packet that Kodi sends again is submitted then.
  if (!sendAgain && m_dvFel)
  {
    // (by its time for the pairing, and not by the one it is shown at)
    const int64_t shown = std::exchange(avpkt->pts, m_dvPairing.Time());
    if (!m_dvSoftware && !dvbridge_fel_submit(m_dvFel.get(), avpkt))
      m_dvFailed = true;
    avpkt->pts = shown;
    m_dvPairing.Taken();
  }
  // Hades: (where a file joined two clips whose layers had not the same number of pictures)
  if (dvbridge_fel_lateness late{};
      m_dvFel && (dvbridge_fel_late(m_dvFel.get(), &late), late.places != m_dvLatePlaces))
  {
    m_dvLatePlaces = late.places;
    CLog::Log(LOGINFO,
              "DV FEL: from {:.3f} s on, the enhancement layer of this stream comes {} packets "
              "after the base pictures it belongs to ({} of its access units repeated a picture); "
              "each one is paired with its own, by picture order count",
              static_cast<double>(late.last_pts - m_dvPairing.Zero()) / AV_TIME_BASE,
              dvbridge_fel_late(m_dvFel.get(), nullptr), late.repeated);
  }
#endif

  // Hades: what the decoder took is kept from its last random-access point on, with the time that
  // its picture comes out with (as GetPictureCommon() makes it of best_effort_timestamp, which is
  // the packet's pts)
  if (!ret)
    m_drainRestart.Taken(*avpkt, info,
                         avpkt->pts == AV_NOPTS_VALUE
                             ? DVD_NOPTS_VALUE
                             : static_cast<double>(avpkt->pts) * DVD_TIME_BASE / AV_TIME_BASE);

  // try again
  if (sendAgain)
  {
    return true;
  }

  m_iLastKeyframe++;
  // put a limit on convergence count to avoid huge mem usage on streams without keyframes
  if (m_iLastKeyframe > 300)
    m_iLastKeyframe = 300;

  m_startedInput = true;

  return false;
}

// Hades: the decoder was drained in the middle of the stream, has given every picture it held, and
// the stream goes on: it starts again at the last random-access point, with the packets since then
// (CDrainRestart). It is reset as after a seek to that point (with the enhancement layer of Dolby
// Vision FEL, which starts again at the same packet), and the pictures that those packets make are
// left out (GetPicture()): they went out before.
void CDVDVideoCodecFFmpeg::RestartAfterDrain()
{
  std::deque<CDrainRestart::Kept> kept = m_drainRestart.TakeKept();
  const double accessTime = m_drainRestart.AccessTime();
  const size_t count = kept.size();
  ResetWithin();
  m_drainRestart.GiveAgain(std::move(kept));
  const unsigned restarts = m_drainRestart.Restarts();
  if (restarts <= 10 || restarts % 100 == 0)
    CLog::Log(LOGINFO,
              "CDVDVideoCodecFFmpeg: the stream goes on after its decoder was drained (it had run "
              "dry); the decoder starts again at its random-access point of {:.3f} s, with the {} "
              "packets since then given again, whose pictures went out before and are left out, "
              "so that no picture is lost{} (restart {} of this stream)",
              accessTime / DVD_TIME_BASE, count,
#ifdef HAVE_DVBRIDGE
              m_dvFel ? "; the Dolby Vision enhancement layer starts again with it" : "",
#else
              "",
#endif
              restarts);
}

#ifdef HAVE_DVBRIDGE
void CDVDVideoCodecFFmpeg::ResyncDVEnhancement(const char* reason)
{
  // The enhancement layer is never given up: it starts again at the next random-access point
  // common to both layers (in a stream of two tracks, which says when each enhancement picture
  // is presented, at the next one of the layer), as after a seek, for as long as the stream
  // plays. Until then the base pictures go out without it (dvbridge draws them without the FEL
  // residual and counts them), and a base picture is never paired with a neighbouring
  // enhancement surface.
  ++m_dvResyncs;
  if (m_dvResyncs <= 5 || m_dvResyncs % 100 == 0)
    CLog::Log(LOGWARNING, "DV FEL: resynchronizing the enhancement layer ({}); resync {}",
              reason, m_dvResyncs);
  // (Hades: what the pictures that go out without the layer from here on go out without it for;
  // the reason is the module's, which its reset may take away)
  LogWithoutLayer("until the layer was resynchronized");
  m_dvWithoutWhy = std::string("the layer was resynchronized (") + reason +
                   ") and waited for a random-access picture it can start at";
  dvbridge_fel_reset(m_dvFel.get());
  m_dvFailed = false;
  m_dvLateInRow = 0;
}

// Hades: the base pictures that went out without their enhancement picture since the layer last
// paired one (each one is a picture without the FEL residual), from when, why (what was so when
// the first of them went out), and what ended the run (until): one line, so that an ordinary log
// says what a seek, a drain or a resynchronization cost. Before, only a run that ended with a
// paired picture was said, and a reset (a seek) in between took the count away.
void CDVDVideoCodecFFmpeg::LogWithoutLayer(const char* until)
{
  if (!m_dvWithoutLayer)
    return;
  if (++m_dvWithoutLogs <= 10 || m_dvWithoutLogs % 100 == 0)
    CLog::Log(LOGINFO,
              "DV FEL: {} base pictures went out without their enhancement picture, from {:.3f} s, "
              "{}: {} ({} enhancement packets passed over while the layer waited for a picture to "
              "start at){}",
              m_dvWithoutLayer,
              m_dvWithoutFrom == AV_NOPTS_VALUE
                  ? 0.0
                  : static_cast<double>(m_dvWithoutFrom) / AV_TIME_BASE,
              until, m_dvWithoutRun, dvbridge_fel_preroll_packets(m_dvFel.get()),
              m_dvWithoutLogs > 10 ? StringUtils::Format(" ({} such runs so far)", m_dvWithoutLogs)
                                   : std::string());
  m_dvWithoutLayer = 0;
}

void CDVDVideoCodecFFmpeg::UseLayerDVMetadata(VideoPicture& base,
                                              const AVFrame* enhancement,
                                              bool decoded)
{
  // An RPU travels in the access unit of an enhancement picture and is the metadata of that
  // picture. FFmpeg's base-layer decoder attaches it to the base picture of the same packet,
  // which is another picture when the two layers are coded in different picture order: then the
  // metadata of this picture is the one its enhancement picture brings. The rule is
  // dvbridge_fel_picture_metadata(). Equal coded units need the same interpretation
  // as well when an earlier packet supplies part of their metadata.
  // (Hades: also when that enhancement picture was not decoded, decoded false: the module gives
  // what it would have brought.)
  if (decoded)
    ++m_dvPaired;
  const AVFrameSideData* coded = nullptr;
  const AVFrameSideData* parsed = nullptr;
  bool take = dvbridge_fel_picture_metadata(
      m_dvFel.get(), enhancement, base.doviRpu.Data(), base.doviRpu.Size(),
      base.doviMetadata.Data(), base.doviMetadata.Size(), &coded, &parsed);
  // (Hades: an RPU that FFmpeg did not read is none of the picture's own: its decoder attached the
  // metadata of the last one it read, DVBRIDGE::CodedRpuRead())
  if (coded && !DVBRIDGE::CodedRpuRead(coded->data, coded->size))
  {
    coded = parsed = nullptr;
    take = false;
  }
  // Once: the base pictures bring RPUs and, after two seconds of film, no enhancement picture
  // has brought one. FFmpeg's decoder never takes the first unit of a packet as an RPU, and an
  // RPU that comes before the enhancement units is the first unit of what the layer gets.
  constexpr unsigned int WITHOUT_RPU_LOGGED = 48;
  if (coded)
    ++m_dvLayerOwnRpu;
  else if (base.doviRpu.Size() && !m_dvLayerOwnRpu && ++m_dvLayerNoRpu == WITHOUT_RPU_LOGGED)
    CLog::Log(LOGINFO,
              "DV FEL: the enhancement pictures of this stream bring no Dolby Vision metadata "
              "(RPU) of their own (it comes before the enhancement units in their access units, "
              "or it is not there); each picture keeps the one carried with its base picture");
  if (!take)
    return;
  CDVMetadataBuffer metadata;
  if (!metadata.Assign(parsed->data, parsed->size, parsed->buf))
    return;
  base.doviMetadata = metadata;
  base.doviRpu.Assign(coded->data, coded->size);
  base.doviRpuRepeated = false;
  if (!m_dvLayerRpu++)
    CLog::Log(LOGINFO,
              "DV FEL: the Dolby Vision metadata (RPU) of this stream is not carried with the "
              "base pictures it describes (first at {:.3f} s); each picture takes the one of "
              "its enhancement picture",
              static_cast<double>(base.doviSourcePts) / AV_TIME_BASE);
}

// Hades: the Dolby Vision metadata of a picture of a stream made Dolby Vision from its HDR10+ metadata
// (CDVDStreamInfo::doviFromHdr10Plus, CDVHdr10Plus), from that picture's own HDR10+ metadata and the
// static metadata of the stream (dvbridge_hdr10plus_next()): made once a scene (as hdr10plus_tool tells
// the scenes of HDR10+), the first picture of a scene with a scene refresh. A picture without HDR10+
// metadata of its own, with metadata from which no level 1 block can be made, or without the luminance
// of its mastering display, gets the metadata made last as a repeated RPU, as FFmpeg's HEVC decoder
// gives the last RPU to a picture without one: it counts as a picture without metadata
// (CheckNativeDVPicture()), and a stretch of them goes to the ordinary output. Hades: that, where
// advancedsettings.xml turns it off (m_dvHdr10PlusFill) or the measurement cannot be had
// (DVBRIDGE::Hdr10PlusFillFor()); by default such a picture is measured by
// the window system (doviMeasured, doviHdr10Plus: CDVHdr10PlusFill), which writes into those
// metadata (or, where none were made yet, those of its static metadata,
// dvbridge_measured_placeholder()) the level 1 block of its scene, and it counts as a picture
// with metadata: the display stays in Dolby Vision.
void CDVDVideoCodecFFmpeg::MakeHdr10PlusMetadata(VideoPicture* picture)
{
  const AVFrameSideData* sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
  const auto* hdr10plus = sd && sd->size >= sizeof(AVDynamicHDRPlus)
                              ? reinterpret_cast<const AVDynamicHDRPlus*>(sd->data)
                              : nullptr;
  size_t size = 0;
  bool repeated = false;
  unsigned int of = 0;
  const AVDOVIMetadata* made = dvbridge_hdr10plus_next_of(
      m_dvHdr10PlusScene, hdr10plus, picture->hasDisplayMetadata ? &picture->displayMetadata : nullptr,
      picture->hasLightMetadata ? &picture->lightMetadata : nullptr, &size, &repeated, &of);
  const bool own = (of & DVBRIDGE_HDR10PLUS_KIND) == DVBRIDGE_HDR10PLUS_OWN;
  // Hades: not where the measurement cannot be had (asked for each picture: it is known only once
  // the window system tried to set it up): then as before the filling
  const bool fillOn =
      DVBRIDGE::Hdr10PlusFillFor(m_dvHdr10PlusFill, DVBRIDGE::MeasurementUnavailable());
  const bool fill = fillOn && !own;
  picture->doviMeasured = false;
  picture->doviHdr10Plus = 0;
  if (made && picture->doviMetadata.Assign(reinterpret_cast<const uint8_t*>(made), size))
    picture->doviRpuRepeated = repeated && !fill;
  else if (fill)
  {
    // (nothing made of HDR10+ statistics yet: the metadata of its static metadata, measured)
    if (m_dvMeasuredPlaceholder.empty() && picture->hasDisplayMetadata &&
        picture->displayMetadata.has_luminance)
    {
      AVDOVIMetadata* placeholder = dvbridge_measured_placeholder(
          &picture->displayMetadata, picture->hasLightMetadata ? &picture->lightMetadata : nullptr,
          &size);
      if (placeholder)
        m_dvMeasuredPlaceholder.assign(reinterpret_cast<const uint8_t*>(placeholder),
                                       reinterpret_cast<const uint8_t*>(placeholder) + size);
      av_free(placeholder);
    }
    if (!m_dvMeasuredPlaceholder.empty())
      picture->doviMetadata.Assign(m_dvMeasuredPlaceholder.data(), m_dvMeasuredPlaceholder.size());
  }
  if (fillOn && picture->doviMetadata.Data())
  {
    picture->doviHdr10Plus = of;
    picture->doviMeasured = fill;
  }
}

// Hades: the metadata of a picture of HDR10 measured as Dolby Vision as it leaves the decoder: profile
// 8.1 over the picture, the mastering display as the source range, level 1 from the static metadata
// (dvbridge_measured_placeholder()). The window system makes its level 1, level 5 and scene refresh
// from what it measures when the picture is presented (VideoPicture::doviMeasured). Without the
// luminance of the mastering display there are none: the picture goes to the ordinary output.
void CDVDVideoCodecFFmpeg::MakeMeasuredMetadata(VideoPicture* picture)
{
  // Hades: an HLG video has no mastering display to take the source range from: that of the BT.2100
  // reference display, 1000 cd/m2, which its picture is made for
  if (m_dvHlg && m_dvMeasuredPlaceholder.empty())
  {
    size_t size = 0;
    AVDOVIMetadata* made = dvbridge_measured_placeholder_hlg(&size);
    if (made)
      m_dvMeasuredPlaceholder.assign(reinterpret_cast<const uint8_t*>(made),
                                     reinterpret_cast<const uint8_t*>(made) + size);
    av_free(made);
  }
  else if (m_dvMeasuredPlaceholder.empty() && picture->hasDisplayMetadata &&
           picture->displayMetadata.has_luminance)
  {
    size_t size = 0;
    AVDOVIMetadata* made = dvbridge_measured_placeholder(
        &picture->displayMetadata, picture->hasLightMetadata ? &picture->lightMetadata : nullptr, &size);
    if (made)
      m_dvMeasuredPlaceholder.assign(reinterpret_cast<const uint8_t*>(made),
                                     reinterpret_cast<const uint8_t*>(made) + size);
    av_free(made);
  }
  if (!m_dvMeasuredPlaceholder.empty() &&
      picture->doviMetadata.Assign(m_dvMeasuredPlaceholder.data(), m_dvMeasuredPlaceholder.size()))
    picture->doviMeasured = true;
  // Hades: measured in place of the stream's own metadata, as the user chose, and it cannot be
  // (a stream whose HDR10 says nothing of its mastering display): said once; its pictures go to the
  // ordinary output, as its HDR10 base layer
  else if (m_dvMeasuredInPlace && !m_dvMeasuredPlaceholderTold)
  {
    m_dvMeasuredPlaceholderTold = true;
    CLog::Log(LOGWARNING, "DV: this video cannot be measured as Dolby Vision as the user chose: its "
                          "HDR10 does not say the luminance of its mastering display; it plays as "
                          "its HDR10 base layer");
  }
}

// Hades: a picture whose base layer is no picture by itself (profiles 5, 10.0 and 20.0) and whose metadata
// (RPU) have been missing for a while: composed with the curves and the matrices of the last picture
// that had them, or as IPT-PQ-c2 is where none of the stream had, and with nothing of a scene
void CDVDVideoCodecFFmpeg::ComposeWithoutOwnMetadata(VideoPicture* picture)
{
  if (!m_dvWithoutOwn.Data())
  {
    size_t size = m_dvLastOwn.Size();
    AVDOVIMetadata* made =
        m_dvLastOwn.Data()
            ? dvbridge_without_scene(reinterpret_cast<const AVDOVIMetadata*>(m_dvLastOwn.Data()), size)
            : nullptr;
    if (!made)
      made = dvbridge_ipt_placeholder(
          picture->hasDisplayMetadata ? &picture->displayMetadata : nullptr,
          picture->hasLightMetadata ? &picture->lightMetadata : nullptr,
          m_hints.dovi.dv_profile == 20, &size);
    if (made)
      m_dvWithoutOwn.Assign(reinterpret_cast<const uint8_t*>(made), size);
    av_free(made);
  }
  if (!m_dvWithoutOwn.Data())
    return;
  picture->doviMetadata = m_dvWithoutOwn;
  picture->doviRpuRepeated = true;
}

void CDVDVideoCodecFFmpeg::CheckNativeDVPicture(VideoPicture* picture)
{
  // Hades: an HLG picture that is not to go out natively (no native output was had for the video)
  // is
  // the ordinary HLG picture it is: no Dolby Vision metadata, the HLG type (the output signals HLG
  // from its transfer), as if the setting were off. The same where the metadata are missing, below.
  if (m_dvHlg && picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && !m_dvNativeOutput)
  {
    picture->doviMetadata.Reset();
    picture->doviMeasured = false;
    picture->doviBaseTransfer = DVBRIDGE::BASE_LAYER_PQ;
    picture->hdrType = StreamHdrType::HDR_TYPE_HLG;
    return;
  }
  if (!(m_dvNativeOutput || m_dvConvert) ||
      picture->hdrType != StreamHdrType::HDR_TYPE_DOLBYVISION)
    return;
  // Hades: whether its pictures come from VAAPI, which native output and the reconstruction need
  // (VAAPI off in the settings, or one that could not decode the stream, leaves them to Kodi's
  // ordinary output): told once each time the stream opens, with its first picture
  if (!m_dvDecoderTold)
  {
    m_dvDecoderTold = true;
    DVBRIDGE::DecoderTook(m_pHardware != nullptr, picture->doviFromCpu, m_hints);
  }
  // Hades: a base layer that is no picture by itself is never shown as it is: what its ordinary
  // output shows is that picture composed (DVBRIDGE::BaseLayerNeverShown())
  m_dvRpuRead = m_dvRpuRead || picture->doviMetadata.Data() != nullptr;
  picture->doviBaseNever = DVBRIDGE::BaseLayerNeverShown(
      m_hints.dovi.dv_profile, m_hints.dovi.dv_bl_signal_compatibility_id, m_dvRpuRead,
      picture->color_space == AVCOL_SPC_BT2020_NCL &&
          picture->color_transfer == AVCOL_TRC_SMPTE2084 && picture->color_range != 1);
  const bool own = picture->doviMetadata.Data() != nullptr && !picture->doviRpuRepeated;
  if (picture->doviBaseNever && own)
  {
    m_dvLastOwn = picture->doviMetadata;
    m_dvWithoutOwn.Reset();
  }
  // Pictures without Dolby Vision metadata cannot be drawn natively (a single one is only not
  // drawn). When the metadata stays missing, this stream uses the ordinary output, and it
  // returns to native output as soon as the metadata is steadily back. Native output is not
  // disabled. A picture that carries the previous RPU again (its access unit had
  // none) is still drawn with it, but counts as missing: a stretch without RPUs must not go on
  // with stale metadata.
  if (!own)
  {
    const unsigned int most = picture->doviBaseNever && m_dvLastOwn.Data()
                                  ? DV_MISSING_RPU_MAX_NEVER
                                  : DV_MISSING_RPU_MAX;
    m_dvPresentRpu = 0;
    if (!m_dvOrdinary && ++m_dvMissingRpu == most)
    {
      CLog::Log(LOGWARNING,
                "DV: {} consecutive pictures came without their own Dolby Vision metadata (RPU); "
                "ordinary output until the metadata is back{}",
                most,
                !picture->doviBaseNever ? ""
                : m_dvLastOwn.Data()
                    ? ": the base layer is no picture by itself, and it is composed as the last "
                      "one that had its metadata (its colours are approximate)"
                    : ": the base layer is no picture by itself, none of this stream had them, and "
                      "it is composed as IPT-PQ-c2 (its colours are approximate)");
      if (m_dvRpuReturns)
        m_dvRpuBack = std::min(m_dvRpuBack * 2, DV_RPU_BACK_MAX);
      m_dvOrdinary = true;
      DVBRIDGE::MetadataMissing(true, picture->doviBaseNever);
    }
  }
  else
  {
    m_dvMissingRpu = 0;
    const unsigned int back =
        DVBRIDGE::RpuBackNeeded(m_dvRpuBack, DV_RPU_BACK, m_dvBackAfterReset);
    if (m_dvOrdinary && ++m_dvPresentRpu == back)
    {
      CLog::Log(LOGINFO, "DV: Dolby Vision metadata is back ({} consecutive pictures); {} again",
                back,
                m_dvNativeOutput ? "native output"
                : m_dvConvertSdr ? "reconstructed and mapped to SDR"
                                 : "reconstructed for HDR10");
      ++m_dvRpuReturns;
      m_dvOrdinary = false;
      m_dvBackAfterReset = false;
      DVBRIDGE::MetadataMissing(false, picture->doviBaseNever);
    }
  }
  // Hades: ... whose ordinary output is that it is rebuilt, as where native output is not to be had.
  // The first pictures without metadata of their own keep those of the last one, which FFmpeg gives
  // them (none after a seek), or are not drawn where none ever came; from then on what those say of
  // their scene is left out: it is another one by now
  if (picture->doviBaseNever)
  {
    if (!own && (m_dvOrdinary || m_dvMissingRpu >= DV_MISSING_RPU_MAX ||
                 (m_dvLastOwn.Data() && !picture->doviMetadata.Data())))
      ComposeWithoutOwnMetadata(picture);
    if (m_dvOrdinary && m_dvConvert)
      picture->doviNoNative = true;
    return;
  }
  if (!m_dvOrdinary)
    return;
  // The Dolby Vision metadata goes, and the changed hdrType makes RenderManager reconfigure the
  // renderer, which then selects the ordinary output of the base layer.
  picture->doviMetadata.Reset();
  picture->doviEnhancement.reset();
  picture->doviLayerNotDecoded = false;
  // (Hades: an HLG picture is HLG again, as plain)
  if (m_dvHlg)
  {
    picture->doviMeasured = false;
    picture->doviBaseTransfer = DVBRIDGE::BASE_LAYER_PQ;
  }
  if (picture->color_transfer == AVCOL_TRC_SMPTE2084)
    picture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
  else if (picture->color_transfer == AVCOL_TRC_ARIB_STD_B67)
    picture->hdrType = StreamHdrType::HDR_TYPE_HLG;
  else
    picture->hdrType = StreamHdrType::HDR_TYPE_NONE;
}
#endif

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPicture(VideoPicture* pVideoPicture)
{
  VCReturn result;
  // Hades: a picture of a packet given again after a drain went out before: it is left out
  // (CDrainRestart), and the next one is asked for
  for (;;)
  {
#ifdef HAVE_DVBRIDGE
    result = GetPairedPicture(pVideoPicture);
#else
    result = GetBasePicture(pVideoPicture);
#endif
    if (result == VC_EOF)
      m_drainRestart.Ended();
    if (result != VC_PICTURE)
      break;
    const bool wentOut =
        pVideoPicture->pts != DVD_NOPTS_VALUE && m_drainRestart.Drop(pVideoPicture->pts);
    // Hades: and a picture that is decoded for the ones after it and not presented (a Blu-ray
    // picture before the IN time of its play item: DemuxPacket::decodeOnly) is left out too
    if (!wentOut && !pVideoPicture->decodeOnly)
      break;
    if (!wentOut && (++m_decodeOnlyLeftOut <= 3 || m_decodeOnlyLeftOut % 100 == 0))
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg: the picture at {:.3f} s was decoded for the pictures after "
                "it and is not presented: it is before the IN time of its Blu-ray play item ({} so "
                "far)",
                pVideoPicture->pts / DVD_TIME_BASE, m_decodeOnlyLeftOut);
#ifdef HAVE_DVBRIDGE
    // (the counts of the enhancement layer are of the pictures that go out)
    if (m_dvFel && !pVideoPicture->doviLayerNotDecoded)
    {
      if (pVideoPicture->doviEnhancement)
        m_dvPaired -= m_dvPaired > 0;
      else
      {
        m_dvUnpaired -= m_dvUnpaired > 0;
        m_dvWithoutLayer -= m_dvWithoutLayer > 0;
      }
    }
#endif
    pVideoPicture->Reset();
  }
#ifdef HAVE_DVBRIDGE
  if (result == VC_PICTURE)
    CheckNativeDVPicture(pVideoPicture);
#endif
  // Hades: a stream that was announced as one picture of two views, and whose base view alone
  // is decoded (the decoder of both views could not be had, or was given up): its pictures say
  // that they are no such picture, so that nothing takes a half of them for an eye.
  if (result == VC_PICTURE && m_multiviewFailed && m_hints.multiview)
    pVideoPicture->stereoMode = KODI::MULTIVIEW::BASE_ONLY_STEREO_MODE;
  return result;
}

#ifdef HAVE_DVBRIDGE
void CDVDVideoCodecFFmpeg::CheckDVBaseLayer(VideoPicture* picture,
                                            const AVDOVIRpuDataHeader& header,
                                            const AVDOVIColorMetadata& color)
{
  const bool pq = DVBRIDGE::RpuDeclaresPq(color.signal_eotf, color.signal_eotf_param0,
                                          color.signal_eotf_param1, color.signal_eotf_param2,
                                          color.signal_bit_depth, header.vdr_bit_depth);
  picture->doviBaseRefused = !DVBRIDGE::BaseLayerComposable(picture->doviBaseTransfer, pq);
  if (picture->doviBaseRefused)
    DVBRIDGE::BaseLayerRefused();
  // what the RPU of the stream declares, in the log without debugging: once each time the stream
  // opens, and again when it changes from one to the other
  if (m_dvBaseTold && m_dvBaseDeclaredPq == pq)
    return;
  m_dvBaseTold = true;
  m_dvBaseDeclaredPq = pq;
  if (pq)
    CLog::Log(LOGINFO,
              "DVBridge: the base layer of this stream is in HLG (Dolby Vision profile 8.4, 10.4 "
              "or 20.4), and its RPU declares its HDR picture in SMPTE ST 2084 at {} bits: it is "
              "composed as ETSI GS CCM 001 composes a base layer in ST 2084 (the reshaping of the "
              "RPU takes the HLG signal there)",
              static_cast<int>(header.vdr_bit_depth));
  else
    CLog::Log(
        LOGWARNING,
        "DVBridge: the base layer of this stream is in HLG (Dolby Vision profile 8.4, 10.4 "
        "or 20.4), and its RPU does not declare its HDR picture in SMPTE ST 2084 (signal_eotf {} "
        "with parameters {} {} {}, signal_bit_depth {}, vdr_bit_depth {}): ETSI GS CCM 001 "
        "does not say how such a picture is composed, so it is neither sent as native Dolby "
        "Vision nor reconstructed for output as HDR10; it plays as Kodi plays HLG",
        color.signal_eotf, color.signal_eotf_param0, color.signal_eotf_param1,
        color.signal_eotf_param2, static_cast<int>(color.signal_bit_depth),
        static_cast<int>(header.vdr_bit_depth));
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPairedPicture(VideoPicture* pVideoPicture)
{
  if (m_dvFel)
  {
    if (m_dvFailed || dvbridge_fel_failed(m_dvFel.get()))
      ResyncDVEnhancement(dvbridge_fel_reason(m_dvFel.get()));
    // baseEnded: the base layer reached its end and the enhancement layer is drained, so nothing
    // more can pair with a waiting base picture.
    auto emit = [&](bool baseEnded) -> VCReturn
    {
      if (m_dvPending.empty())
        return VC_NONE;
      auto& base = m_dvPending.front();
      AVFrame* enhancement = nullptr;
      // A base picture whose packet had no time in the stream cannot be paired (what the decoder
      // makes up for it is the time of another picture as likely as not), nor one of a packet from
      // before a flush, and a base layer decoded in software has no enhancement layer (it needs
      // VAAPI): the picture goes out without it.
      const bool timed = dvbridge_fel_timed(m_dvFel.get());
      const bool pairable = !m_dvSoftware && base->doviPairingTime != AV_NOPTS_VALUE;
      int result =
          pairable ? dvbridge_fel_take(m_dvFel.get(), base->doviPairingTime, &enhancement) : 2;
      // Hades: the picture has the metadata of its own enhancement access unit (answer 4)
      bool layerMetadata = false;
      if (result == 3)
      {
        // Hades: its enhancement picture was not decoded: the RPUs of the stream say that the
        // layer carries no residual (MEL), and the picture is the same without it
        // (dvbridge_mel.h). It goes out without it, marked so for the renderer, which draws it as
        // a picture whose layer is not drawn, and for the player information; with the metadata
        // that its enhancement picture would have brought (the frame carries it).
        if (!m_dvNotDecodedLogged)
        {
          m_dvNotDecodedLogged = true;
          CLog::Log(LOGINFO,
                    "DV FEL: enhancement layer not decoded: MEL (from {:.3f} s its RPUs say that "
                    "it carries no residual; it is decoded again from its next random-access "
                    "picture when one says that it can)",
                    static_cast<double>(base->doviSourcePts) / AV_TIME_BASE);
        }
        ++m_dvNotDecoded;
        m_dvLateInRow = 0;
        LogWithoutLayer("until the layer stopped being decoded (MEL)");
        UseLayerDVMetadata(*base, enhancement, false);
        av_frame_free(&enhancement);
        base->doviLayerNotDecoded = true;
        pVideoPicture->CopyRef(*base);
        m_dvPending.pop_front();
        return VC_PICTURE;
      }
      if (result == 4)
      {
        // Hades: its enhancement access unit was not decoded though its RPU can carry a residual:
        // the layer, not decoded, waited for a random-access picture to start at again, or this
        // is a leading picture of the one it started at (dvbridge_mel.h). It goes out without the
        // layer, as one whose enhancement picture is missing, with the metadata that picture
        // would have brought.
        // (Hades: and so does a picture whose enhancement picture does not come, when the module
        // knows its enhancement access unit: the layer waits for a picture to start at, the picture
        // is a leading picture of the one it started at, or its enhancement picture was not decoded.)
        UseLayerDVMetadata(*base, enhancement, false);
        av_frame_free(&enhancement);
        layerMetadata = true;
        result = 2;
      }
      // Hades: why a picture goes out without its enhancement picture, for the log (LogWithoutLayer())
      bool late = false;
      if (result == 0 && baseEnded)
        result = 2;
      else if (result == 0 && m_dvPending.size() >= DV_EL_LATE_PENDING)
      {
        late = true;
        // The enhancement picture of the oldest base picture is late or missing (a damaged or
        // absent enhancement access unit, pictures that do not pair). The base picture goes out
        // without it instead of holding decoder surfaces until the video stops; if that keeps
        // happening, the layer is resynchronized.
        ++m_dvLate;
        if (++m_dvLateInRow >= (timed ? DV_EL_LATE_RESYNC_TIMED : DV_EL_LATE_RESYNC))
          ResyncDVEnhancement("enhancement pictures are late or missing");
        else if (m_dvLate <= 5 || m_dvLate % 100 == 0)
          CLog::Log(LOGWARNING,
                    "DV FEL: an enhancement picture is late or missing; its base picture is shown "
                    "without it ({} so far)",
                    m_dvLate);
        result = 2;
      }
      if (result < 0 && dvbridge_fel_exhausted(m_dvFel.get()))
      {
        // The enhancement layer ended before the base layer: its last pictures go out without it.
        if (!m_dvLayerEnded)
          CLog::Log(LOGINFO, "DV FEL: the enhancement layer ended before the base layer; its "
                             "last pictures are shown without it");
        m_dvLayerEnded = true;
        result = 2;
      }
      else if (result < 0)
      {
        ResyncDVEnhancement(dvbridge_fel_failed(m_dvFel.get())
                                ? dvbridge_fel_reason(m_dvFel.get())
                                : "an enhancement picture is missing");
        result = 2;
      }
      if (result == 2)
      {
        // No enhancement picture for it (the layer resynchronizes, or a seek landed before the
        // next random-access point that the layer starts at): it goes out without the layer
        // instead of stopping the video. dvbridge draws it without the FEL residual, counted.
        constexpr unsigned int WITHOUT_LAYER_LOGGED = 240;
        // Hades: from when, and why, this run of pictures without the layer (LogWithoutLayer())
        if (++m_dvWithoutLayer == 1)
        {
          m_dvWithoutFrom = base->doviSourcePts;
          m_dvWithoutRun =
              !pairable ? std::string("the picture could not be paired by its time")
              : late    ? std::string("its enhancement picture was late or missing")
              : m_drainRestart.Draining()
                  ? std::string("the decoders were drained (the stream had run dry), and its "
                                "enhancement picture did not come out of the layer's decoder")
              : m_dvLayerEnded ? std::string("the enhancement layer ended before the base layer")
                               : m_dvWithoutWhy;
        }
        if (m_dvWithoutLayer == WITHOUT_LAYER_LOGGED)
        {
          // Hades: and what the layer met meanwhile, which says why it did not start
          dvbridge_fel_wait wait{};
          dvbridge_fel_wait_counts(m_dvFel.get(), &wait);
          CLog::Log(LOGINFO,
                    "DV FEL: {} base pictures in a row without their enhancement picture ({} "
                    "enhancement packets passed over while the layer waited for a picture it "
                    "can start at: {} could not be read, {} were random-access pictures of the "
                    "layer; {} random-access pictures of the base layer came, {} pictures of the "
                    "layer were placed by counting from one and {} of those counts given up)",
                    WITHOUT_LAYER_LOGGED, dvbridge_fel_preroll_packets(m_dvFel.get()),
                    wait.unreadable, wait.layer_keys, wait.base_keys, wait.counted, wait.given_up);
        }
        // Hades: one that goes out without it for a reason of its own here (late, the base layer
        // ended, the layer starts again) takes the metadata of its own enhancement access unit too,
        // when the module knows it; otherwise it keeps the one carried with it, as before. Not one
        // that could not be paired: its time is not known to be its own.
        if (!layerMetadata && pairable)
        {
          AVFrame* own = nullptr;
          if (dvbridge_fel_layer_rpu(m_dvFel.get(), base->doviPairingTime, &own) == 1)
            UseLayerDVMetadata(*base, own, false);
          av_frame_free(&own);
        }
        ++m_dvUnpaired;
        pVideoPicture->CopyRef(*base);
        m_dvPending.pop_front();
        return VC_PICTURE;
      }
      if (!result)
        return VC_NONE;
      m_dvLateInRow = 0;
      if (m_dvNotDecoded)
      {
        // Hades: the layer is decoded again (an RPU said that it can carry a residual)
        if (++m_dvDecodedAgain <= 5 || m_dvDecodedAgain % 100 == 0)
          CLog::Log(LOGINFO,
                    "DV FEL: the enhancement layer is decoded again after {} pictures for which it "
                    "was not (MEL); {} so far",
                    m_dvNotDecoded, m_dvDecodedAgain);
        m_dvNotDecoded = 0;
      }
      if (m_dvWithoutLayer)
      {
        LogWithoutLayer("until the layer paired one again");
        m_dvWithoutWhy = "its enhancement access unit was not decoded, or its picture did not come "
                         "out of the layer's decoder";
      }
      int64_t firstMismatch = 0;
      if (!m_dvOrderLogged && dvbridge_fel_order_mismatches(m_dvFel.get(), &firstMismatch))
      {
        m_dvOrderLogged = true;
        CLog::Log(LOGINFO,
                  "DV FEL: the base and enhancement layers are coded in different picture order "
                  "(first at {:.3f} s); frames are paired by {}",
                  static_cast<double>(firstMismatch) / AV_TIME_BASE,
                  timed ? "the presentation times of the two tracks" : "picture order count");
      }
      UseLayerDVMetadata(*base, enhancement);
      CDVPairingTime::Paired(*enhancement, base->doviSourcePts);
      base->doviEnhancement = {enhancement, [](AVFrame* f) { av_frame_free(&f); }};
      pVideoPicture->CopyRef(*base);
      m_dvPending.pop_front();
      return VC_PICTURE;
    };
    VCReturn paired = emit(false);
    if (paired != VC_NONE)
      return paired;
    auto base = std::make_shared<VideoPicture>();
    base->Reset();
    VCReturn result = GetBasePicture(base.get());
    if (result == VC_PICTURE)
    {
      if (!m_pCodecContext->hw_frames_ctx && !m_dvSoftware)
      {
        CLog::Log(LOGWARNING, "DV FEL: the base layer is decoded in software; the enhancement "
                              "layer needs VAAPI and is not decoded");
        m_dvSoftware = true;
      }
      // Hades: that it came (a picture that waits for the RPU it brought waits no longer than that),
      // and its RPU and metadata, for a picture whose enhancement access unit brought the same RPU
      // and was not decoded (MEL), or whose enhancement picture does not come
      // (Hades: and whether it came with its coded RPU, which FFmpeg attaches only with an RPU it read)
      if (base->doviPairingTime != AV_NOPTS_VALUE)
      {
        if (m_dvSoftware)
          dvbridge_fel_base_picture(m_dvFel.get(), base->doviPairingTime);
        else
          dvbridge_fel_base_picture_rpu(m_dvFel.get(), base->doviPairingTime,
                                        base->doviRpu.Size() > 0);
        if (base->doviRpu.Size() && base->doviMetadata.Data())
          dvbridge_fel_base_metadata(m_dvFel.get(), base->doviPairingTime, base->doviRpu.Data(),
                                     base->doviRpu.Size(), base->doviMetadata.Data(),
                                     base->doviMetadata.Size());
      }
      m_dvPending.push_back(std::move(base));
    }
    // The base picture is kept whatever happens to the enhancement decoder: a failure only
    // resynchronizes the layer.
    if (m_pCodecContext->hw_frames_ctx && !m_dvSoftware)
    {
      auto* frames = reinterpret_cast<AVHWFramesContext*>(m_pCodecContext->hw_frames_ctx->data);
      NoteDVDevice(frames->device_ref);
      if (!dvbridge_fel_device(m_dvFel.get(), frames->device_ref, result == VC_PICTURE))
        ResyncDVEnhancement(dvbridge_fel_reason(m_dvFel.get()));
    }
    // (Hades: once the base decoder has been sent its end, which it is when it is drained and has no
    // picture ready, and not before: until then the base layer can go on, and so can the layer)
    if (result == VC_EOF || m_drainRestart.Draining())
      if (!m_dvSoftware && !dvbridge_fel_drain(m_dvFel.get()))
        ResyncDVEnhancement(dvbridge_fel_reason(m_dvFel.get()));
    // At the end of the base layer every waiting picture goes out, so VC_EOF only follows once
    // none is left.
    paired = emit(result == VC_EOF);
    if (paired != VC_NONE)
      return paired;
    return result == VC_PICTURE ? VC_BUFFER : result;
  }
  return GetBasePicture(pVideoPicture);
}

void CDVDVideoCodecFFmpeg::NoteDVDevice(const AVBufferRef* device)
{
  // Hades: Kodi makes a VAAPI device context for each decoder it opens, and opens one each time
  // the base decoder asks for its format again (a new sequence of other parameters). The
  // enhancement module is given the device context of the base decoder with each picture: the
  // log says when that is another one than the module was given before, and whether it is of the
  // same display (what the module does with it, its own lines say).
  if (!device || !device->data)
    return;
  const auto* context = reinterpret_cast<const AVHWDeviceContext*>(device->data);
  const void* display = nullptr;
  if (context->type == AV_HWDEVICE_TYPE_VAAPI && context->hwctx)
    display = static_cast<const AVVAAPIDeviceContext*>(context->hwctx)->display;
  if (m_dvDeviceOf != m_dvFel.get())
  {
    // the first one of this enhancement module (a stream opened)
    m_dvDeviceOf = m_dvFel.get();
    m_dvDevices = 0;
  }
  else if (device->data != m_dvDevice)
  {
    ++m_dvDevices;
    if (m_dvDevices <= 5 || m_dvDevices % 100 == 0)
      CLog::Log(LOGINFO,
                "DV FEL: the base decoder is on another VAAPI device context, of {} display ({} "
                "of this stream)",
                display && display == m_dvDisplay ? "the same" : "another", m_dvDevices);
  }
  m_dvDevice = device->data;
  m_dvDisplay = display;
}
#endif

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetBasePicture(VideoPicture* pVideoPicture)
{
  if (!m_startedInput)
  {
    return VC_BUFFER;
  }
  else if (m_eof)
  {
    return VC_EOF;
  }

  // handle hw accelerators first, they may have frames ready
  if (m_pHardware)
  {
    int flags = m_codecControlFlags;
    flags &= ~DVD_CODEC_CTRL_DRAIN;
    m_pHardware->SetCodecControl(flags);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, nullptr);
    if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }
    else if (ret == VC_BUFFER)
      ;
    else if (ret == VC_FATAL)
      return HandleHwFatal();
    else
      return ret;
  }
  else if (m_pFilterGraph && !m_filterEof)
  {
    CDVDVideoCodec::VCReturn ret = FilterProcess(nullptr);
    if (ret == VC_PICTURE)
    {
      if (!SetPictureParams(pVideoPicture))
        return VC_ERROR;
      return VC_PICTURE;
    }
    else if (ret == VC_BUFFER)
      ;
    else
      return ret;
  }

  // process ffmpeg
  if (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN)
  {
    // Hades: the decoder is sent its end: it takes no packet until it is flushed (CDrainRestart)
    m_drainRestart.Drained();
    AVPacket* avpkt = av_packet_alloc();
    if (!avpkt)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
                strerror(errno));
      return VC_ERROR;
    }
    avpkt->data = nullptr;
    avpkt->size = 0;
    avpkt->dts = AV_NOPTS_VALUE;
    avpkt->pts = AV_NOPTS_VALUE;
    avcodec_send_packet(m_pCodecContext, avpkt);

    av_packet_free(&avpkt);
  }

  const auto receiveStart = std::chrono::steady_clock::now();
  int ret = avcodec_receive_frame(m_pCodecContext, m_pDecodedFrame);
  if (m_multiview)
    m_multiviewBusy += std::chrono::steady_clock::now() - receiveStart;

  // Hades: the two views of an access unit come as two pictures and go on as one. A stream
  // that this cannot be done for goes back to the decoder of every other stream (not at its
  // end, where nothing is left to decode another way).
  if (m_multiview)
  {
    ret = ReceiveMultiviewFrame(ret);
    if (m_multiviewNvdecLost)
      return LeaveNvdec("FFmpeg could not start it for this stream: its driver refused it, or it "
                        "needs more decode surfaces than the card has");
    if (m_multiviewHybridLost)
      return LeaveHybrid();
    if (ret != AVERROR_EOF && m_multiview->GivenUp())
      return LeaveMultiview();
  }

  if (m_decoderState == STATE_HW_FAILED && !m_pHardware)
    return VC_REOPEN;

  if(m_iLastKeyframe < m_pCodecContext->has_b_frames + 2)
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;

  if (ret == AVERROR_EOF)
  {
    // next drain hw accel or filter
    if (m_pHardware)
    {
      int flags = m_codecControlFlags;
      flags |= DVD_CODEC_CTRL_DRAIN;
      m_pHardware->SetCodecControl(flags);
      int ret = m_pHardware->Decode(m_pCodecContext, nullptr);
      if (ret == VC_PICTURE)
      {
        if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
        {
          m_hwFailedCount = 0;
          return VC_PICTURE;
        }
        else
          return VC_ERROR;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof hw accel");
        return VC_EOF;
      }
    }
    else if (m_pFilterGraph && !m_filterEof)
    {
      int ret = FilterProcess(nullptr);
      if (ret == VC_PICTURE)
      {
        if (!SetPictureParams(pVideoPicture))
          return VC_ERROR;
        else
          return VC_PICTURE;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof filter");
        return VC_EOF;
      }
    }
    else
    {
      m_eof = true;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof");
      return VC_EOF;
    }
  }
  else if (ret == AVERROR(EAGAIN))
  {
    return VC_BUFFER;
  }
  else if (ret)
  {
    CLog::Log(LOGERROR, "{} - avcodec_receive_frame returned failure", __FUNCTION__);
    return VC_ERROR;
  }

  // here we got a frame
  int64_t framePTS = m_pDecodedFrame->best_effort_timestamp;

  if (m_pCodecContext->skip_frame > AVDISCARD_DEFAULT)
  {
    if (m_dropCtrl.m_state == CDropControl::VALID &&
        m_dropCtrl.m_lastPTS != AV_NOPTS_VALUE &&
        framePTS != AV_NOPTS_VALUE &&
        framePTS > (m_dropCtrl.m_lastPTS + m_dropCtrl.m_diffPTS * 1.5))
    {
      m_droppedFrames++;
      if (m_interlaced)
        m_droppedFrames++;
    }
  }
  m_dropCtrl.Process(framePTS, m_pCodecContext->skip_frame > AVDISCARD_DEFAULT);

  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_KEY)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  // AV1 with keyframe-filtering=2 encodes hidden keyframes (show_frame=0) that
  // are decoded but never output. The first visible frame is INTER, not KEY.
  // The decoder only outputs frames with valid references, so trust it.
  else if (m_pCodecContext->codec_id == AV_CODEC_ID_AV1 && !m_started)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_INTERLACED)
    m_interlaced = true;
  else
    m_interlaced = false;

  if (!m_processInfo.GetVideoInterlaced() && m_interlaced)
    m_processInfo.SetVideoInterlaced(m_interlaced);

  if (!m_started)
  {
    int frames = 300;
    if (m_dropCtrl.m_state == CDropControl::VALID)
      frames = static_cast<int>(6000000 / m_dropCtrl.m_diffPTS);
    if (m_iLastKeyframe >= frames && m_pDecodedFrame->pict_type == AV_PICTURE_TYPE_I)
    {
      m_started = true;
    }
    else
    {
      av_frame_unref(m_pDecodedFrame);
      return VC_BUFFER;
    }
  }

  // push the frame to hw decoder for further processing
  if (m_pHardware)
  {
    av_frame_unref(m_pFrame);
    av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, m_pFrame);
    if (ret == VC_FLUSHED)
    {
      ResetWithin();
      return ret;
    }
    else if (ret == VC_FATAL)
    {
      return HandleHwFatal();
    }
    else if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }

    return ret;
  }
  // process filters for sw decoding
  else
  {
    SetFilters();

    // (Hades: the picture of two views is of the format the packer made it in, which for views
    // copied from NVDEC is not the decoder's)
    const AVPixelFormat pictureFormat = m_multiview
                                            ? static_cast<AVPixelFormat>(m_pDecodedFrame->format)
                                            : m_pCodecContext->pix_fmt;
    bool need_scale = std::ranges::find(m_formats, pictureFormat) == m_formats.end();

    // Hades: a filter graph is set up from what the decoder context says, and the picture of
    // two views is twice as wide as that. A stream whose pictures need one (deinterlacing,
    // rotation, a pixel format that the renderer does not take) gives its second view up, and
    // its base view goes through the graph as before.
    if (m_multiview && (need_scale || !m_filters_next.empty()))
    {
      m_multiview->Fail("its pictures need a filter: deinterlacing, rotation or another pixel "
                        "format");
      return LeaveMultiview();
    }

    bool need_reopen = false;
    if (m_filters != m_filters_next)
      need_reopen = true;

    if (!m_filters_next.empty() && m_filterEof)
      need_reopen = true;

    if (m_pFilterIn)
    {
      if (m_pFilterIn->outputs[0]->format != m_pCodecContext->pix_fmt ||
          m_pFilterIn->outputs[0]->w != m_pCodecContext->width ||
          m_pFilterIn->outputs[0]->h != m_pCodecContext->height)
        need_reopen = true;
    }

    // try to setup new filters
    if (need_reopen || (need_scale && m_pFilterGraph == nullptr))
    {
      m_filters = m_filters_next;

      if (FilterOpen(m_filters, need_scale) < 0)
        FilterClose();
    }

    if (m_pFilterGraph && !m_filterEof)
    {
      // (Hades: whether the film's cadence holds, for the log: FieldCadence.h)
      if (m_filmGraph)
        WatchFilmCadence(*m_pDecodedFrame);
      CDVDVideoCodec::VCReturn ret = FilterProcess(m_pDecodedFrame);
      if (ret != VC_PICTURE)
        return VC_NONE;
    }
    else
    {
      av_frame_unref(m_pFrame);
      av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    }

    if (!SetPictureParams(pVideoPicture))
      return VC_ERROR;
    else
      return VC_PICTURE;
  }

  return VC_NONE;
}

bool CDVDVideoCodecFFmpeg::SetPictureParams(VideoPicture* pVideoPicture)
{
  if (!GetPictureCommon(pVideoPicture))
    return false;

#ifdef HAVE_DVBRIDGE
  // Hades: a picture that the processor decoded, of single-layer Dolby Vision (m_dvCpuPictures), in
  // 10-bit 4:2:0 as it came from the decoder: the bridge takes it from the renderer's planes. (One
  // that a filter made, or of another format, is not: it plays as Kodi plays it.)
  pVideoPicture->doviFromCpu = m_dvCpuPictures && m_pFrame->format == AV_PIX_FMT_YUV420P10 &&
                               pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
#endif
  // (Hades: the picture of two views that are still apart has its planes in them)
  pVideoPicture->iFlags |=
      m_pFrame->data[0] || CMultiviewPair::Of(m_pFrame) ? 0 : DVP_FLAG_DROPPED;
  // Hades: a picture of a film that its graph put back together (FieldCadence.h): it goes at the
  // pace of the film (VideoPlayerVideo)
  if (m_filmGraph && m_pFilterGraph)
    pVideoPicture->iFlags |= DVP_FLAG_FILM;

  if (pVideoPicture->videoBuffer)
    pVideoPicture->videoBuffer->Release();
  pVideoPicture->videoBuffer = nullptr;

  CVideoBufferFFmpeg *buffer = dynamic_cast<CVideoBufferFFmpeg*>(m_videoBufferPool->Get());
  buffer->SetRef(m_pFrame);
  pVideoPicture->videoBuffer = buffer;

  if (m_postProc && m_processInfo.GetVideoSettings().m_PostProcess)
  {
    m_postProc->SetType(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoPPFFmpegPostProc,
        false);
    m_postProc->Process(pVideoPicture);
  }

  return true;
}

void CDVDVideoCodecFFmpeg::ResetWithin()
{
#ifdef HAVE_DVBRIDGE
  const bool taken = m_dvVideoTaken;
#endif
  Reset();
#ifdef HAVE_DVBRIDGE
  m_dvVideoTaken = taken;
#endif
}

void CDVDVideoCodecFFmpeg::Reset()
{
  // Hades: nothing kept for a restart after a drain is of use after a flush (RestartAfterDrain()
  // takes what it gives again out before)
  m_drainRestart.Reset();
#ifdef HAVE_DVBRIDGE
  // (Hades: a reset by the player, a seek or another video: the next packet takes the video again)
  m_dvVideoTaken = false;
  // (Hades: base pictures that went out without the layer since it last paired, which the reset
  // leaves where they are: said here, else nothing would say it)
  LogWithoutLayer("until the decoders were reset (a seek, or a restart of the stream)");
  m_dvWithoutWhy = "the decoders were reset (a seek, or a restart of the stream), and the layer "
                   "waited for a random-access picture it can start at";
  m_dvPending.clear();
  dvbridge_fel_reset(m_dvFel.get());
  dvbridge_fel_base_flushed(m_dvFel.get());
  m_dvFailed = false;
  // A picture of a packet from before the flush is not paired by times with what comes after
  // it, should a decoder still give one (a hardware decoder stops waiting for its pictures
  // after a while).
  ++m_dvEpoch;
  m_dvPairing.Flush();
  m_dvPtsOffsetKnown = false;
  m_dvWithoutLayer = 0;
  m_dvLayerEnded = false;
  m_dvMissingRpu = 0;
  m_dvPresentRpu = 0;
  // (Hades: a stream on the ordinary output since its metadata went missing returns with the
  // pictures of a first return: DVBRIDGE::RpuBackNeeded())
  m_dvBackAfterReset = m_dvOrdinary;
  m_dvLateInRow = 0;
  // (Hades: the first picture after it refreshes the scene, and none gets metadata from before)
  dvbridge_hdr10plus_scene_reset(m_dvHdr10PlusScene);
#endif
  m_hdr10PlusGap.Flush(); // Hades
  m_hdr10PlusHold.Flush(); // Hades
  m_started = false;
  m_startedInput = false;
  m_interlaced = false;
  m_decoderPts = DVD_NOPTS_VALUE;
  m_skippedDeint = 0;
  m_droppedFrames = 0;
  m_eof = false;
  m_iLastKeyframe = m_pCodecContext->has_b_frames;
  avcodec_flush_buffers(m_pCodecContext);
  av_frame_unref(m_pFrame);
  if (m_multiview)
  {
    // Hades: ... which the player also does when the picture fell so far behind that the sound ran
    // out: what was found of the pace until then stands (KODI::MULTIVIEW::PaceAfterFlush())
    m_multiview->Reset((m_codecControlFlags & DVD_CODEC_CTRL_DROP_ANY) != 0);
    m_multiviewLast = {};
    m_multiviewLastPts = AV_NOPTS_VALUE;
  }

  if (m_pHardware)
    m_pHardware->Reset();

  m_av1DoviRpus.clear();
  m_av1SideRpus.clear();
  m_sideDataLast.reset();

  m_filters = "";
  FilterClose();
  m_dropCtrl.Reset(false);
}

void CDVDVideoCodecFFmpeg::Reopen()
{
  // Hades: the same stream goes on: what it carried in band is still its static metadata
  const auto inBandHdr = m_inBandHdr;
  Dispose();
  if (!Open(m_hints, m_options))
  {
    Dispose();
  }
  else
  {
    m_inBandHdr = inBandHdr;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::HandleHwFatal()
{
  m_hwFailedCount++;
  CLog::Log(LOGWARNING,
            "CDVDVideoCodecFFmpeg::{} - hw decode failure {} (consecutive), retrying hardware",
            __FUNCTION__, m_hwFailedCount);
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

std::shared_ptr<const KODI::UTILS::SIDEDATA::Snapshot> CDVDVideoCodecFFmpeg::BuildSideData(
    const VideoPicture& picture)
{
  using namespace KODI::UTILS::SIDEDATA;
  auto snapshot = std::make_shared<Snapshot>();
  if (m_hints.dovi.dv_profile)
    snapshot->doviConfig = SerializeDoviConfig(m_hints.dovi);
  // a Dolby Vision stream whose enhancement layer rides in the same track, or in a second one
  if (m_hints.dovi.el_present_flag)
    snapshot->structure = m_hints.doviELConfig ? "dt-dl" : "st-dl";
  if (m_hints.codec == AV_CODEC_ID_AV1)
  {
    const auto it = m_av1SideRpus.find(m_pFrame->pts);
    if (it != m_av1SideRpus.end())
    {
      snapshot->doviRpu = it->second;
      m_av1SideRpus.erase(m_av1SideRpus.begin(), std::next(it));
    }
  }
  else if (const AVFrameSideData* rpu =
               av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
           rpu && rpu->size > 0)
    snapshot->doviRpu = HevcRpuNal(rpu->data, rpu->size);
  if (const AVFrameSideData* plus =
          av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
      plus && plus->size >= sizeof(AVDynamicHDRPlus))
  {
    // (FFmpeg writes the payload from the application mode on: the T.35 header goes in front)
    uint8_t* payload = nullptr;
    size_t size = 0;
    if (av_dynamic_hdr_plus_to_t35(reinterpret_cast<const AVDynamicHDRPlus*>(plus->data), &payload,
                                   &size) >= 0 &&
        payload)
    {
      snapshot->hdr10Plus = {0xb5, 0x00, 0x3c, 0x00, 0x01, 0x04};
      snapshot->hdr10Plus.insert(snapshot->hdr10Plus.end(), payload, payload + size);
    }
    av_freep(&payload);
  }
  if (picture.hasDisplayMetadata)
    snapshot->mdcv = SerializeMastering(picture.displayMetadata);
  if (picture.hasLightMetadata)
    snapshot->cll = SerializeContentLight(picture.lightMetadata);
#ifdef HAVE_DVBRIDGE
  // what Hades makes of the stream before the display sees it: a Dolby Vision video rebuilt as
  // HDR10 or SDR, or Dolby Vision made of HDR10+ or of the picture
  if (m_dvConvert || m_dvFromHdr10Plus || m_dvMeasured)
    snapshot->flags = {"converted"};
#endif
  if (m_sideDataLast)
    snapshot->Inherit(*m_sideDataLast);
  m_sideDataLast = snapshot;
  return snapshot;
}

bool CDVDVideoCodecFFmpeg::GetPictureCommon(VideoPicture* pVideoPicture)
{
  if (!m_pFrame)
    return false;

  pVideoPicture->iWidth = m_pFrame->width;
  pVideoPicture->iHeight = m_pFrame->height;

  /* crop of 10 pixels if demuxer asked it */
  if(m_pCodecContext->coded_width  && m_pCodecContext->coded_width  < (int)pVideoPicture->iWidth
                                   && m_pCodecContext->coded_width  > (int)pVideoPicture->iWidth  - 10)
    pVideoPicture->iWidth = m_pCodecContext->coded_width;

  if(m_pCodecContext->coded_height && m_pCodecContext->coded_height < (int)pVideoPicture->iHeight
                                   && m_pCodecContext->coded_height > (int)pVideoPicture->iHeight - 10)
    pVideoPicture->iHeight = m_pCodecContext->coded_height;

  double aspect_ratio;

  /* use variable in the frame */
  AVRational pixel_aspect = m_pFrame->sample_aspect_ratio;

  if (pixel_aspect.num == 0)
    aspect_ratio = 0;
  else
    aspect_ratio = av_q2d(pixel_aspect) * pVideoPicture->iWidth / pVideoPicture->iHeight;

  if (aspect_ratio <= 0.0)
    aspect_ratio = static_cast<double>(pVideoPicture->iWidth) / pVideoPicture->iHeight;

  if (m_DAR != aspect_ratio)
  {
    m_DAR = aspect_ratio;
    m_processInfo.SetVideoDAR(static_cast<float>(m_DAR));
  }

  /* XXX: we suppose the screen has a 1.0 pixel ratio */ // CDVDVideo will compensate it.
  pVideoPicture->iDisplayHeight = pVideoPicture->iHeight;
  pVideoPicture->iDisplayWidth = static_cast<int>(RINT(pVideoPicture->iHeight * aspect_ratio));
  if (pVideoPicture->iDisplayWidth > pVideoPicture->iWidth)
  {
    pVideoPicture->iDisplayWidth  = pVideoPicture->iWidth;
    pVideoPicture->iDisplayHeight = static_cast<int>(RINT(pVideoPicture->iWidth / aspect_ratio));
  }


  pVideoPicture->pts = DVD_NOPTS_VALUE;

  AVDictionaryEntry * entry = av_dict_get(m_pFrame->metadata, "stereo_mode", NULL, 0);
  if(entry && entry->value)
  {
    pVideoPicture->stereoMode = (const char*)entry->value;
  }
  else
    pVideoPicture->stereoMode.clear();

  pVideoPicture->iRepeatPicture = 0.5 * m_pFrame->repeat_pict;
  pVideoPicture->iFlags = 0;
  pVideoPicture->iFlags |= m_pFrame->flags & AV_FRAME_FLAG_INTERLACED ? DVP_FLAG_INTERLACED : 0;
  pVideoPicture->iFlags |=
      m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST ? DVP_FLAG_TOP_FIELD_FIRST : 0;

  if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
  {
    pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
  }

  // sw_pix_fmt is unset for a decoder that allocates its own frames, since it reaches neither
  // place libavcodec assigns it. Fall back to the frame, which is the picture actually handed to
  // the renderer, but never to a hardware surface, which describes no layout.
  pVideoPicture->pixelFormat = m_pCodecContext->sw_pix_fmt;
  // Hades: the picture of two views is in the format that the packer made (P010 from NVDEC goes
  // into planar 10 bits)
  if (m_multiview)
    pVideoPicture->pixelFormat = AV_PIX_FMT_NONE;
  if (pVideoPicture->pixelFormat == AV_PIX_FMT_NONE)
  {
    const auto frameFormat = static_cast<AVPixelFormat>(m_pFrame->format);
    const AVPixFmtDescriptor* frameDesc = av_pix_fmt_desc_get(frameFormat);
    if (frameDesc && !(frameDesc->flags & AV_PIX_FMT_FLAG_HWACCEL))
    {
      pVideoPicture->pixelFormat = frameFormat;
    }
  }

  pVideoPicture->chroma_position = m_pCodecContext->chroma_sample_location;
  pVideoPicture->color_primaries = m_pCodecContext->color_primaries == AVCOL_PRI_UNSPECIFIED ? m_hints.colorPrimaries : m_pCodecContext->color_primaries;
  pVideoPicture->m_originalColorPrimaries = pVideoPicture->color_primaries;
  pVideoPicture->color_transfer = m_pCodecContext->color_trc == AVCOL_TRC_UNSPECIFIED ? m_hints.colorTransferCharacteristic : m_pCodecContext->color_trc;
  pVideoPicture->color_space = m_pCodecContext->colorspace == AVCOL_SPC_UNSPECIFIED ? m_hints.colorSpace : m_pCodecContext->colorspace;
  // Hades: a PQ or HLG picture that does not say its primaries or its matrix (InferHdrColour())
  if (KODI::UTILS::InferHdrColour(pVideoPicture->color_transfer, pVideoPicture->color_primaries,
                                  pVideoPicture->color_space))
    pVideoPicture->m_originalColorPrimaries = pVideoPicture->color_primaries;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pVideoPicture->pixelFormat);
  pVideoPicture->colorBits = desc ? desc->comp[0].depth : 8;

  AVColorRange range = m_hints.colorRange;
  if (m_pCodecContext->color_range == AVCOL_RANGE_JPEG ||
    m_pCodecContext->pix_fmt == AV_PIX_FMT_YUVJ420P)
    range = AVCOL_RANGE_JPEG;
  else if (range == AVCOL_RANGE_UNSPECIFIED)
    range = m_pCodecContext->color_range;

  pVideoPicture->color_range = VideoPicture::IsFullRange(range, pVideoPicture->pixelFormat);

  //! @todo: ffmpeg doesn't seem like they know how they want to handle this.
  // av_frame_get_qp_table is deprecated but there doesn't seem to be a valid
  // replacement. the following is basically what av_frame_get_qp_table does
  // internally so we can avoid the deprecation warning however it may still
  // break in the future because some definitions are guarded and may be removed.

  pVideoPicture->qp_table = nullptr;
  pVideoPicture->qstride = 0;
  pVideoPicture->qscale_type = 0;

  // (Hades: or the type of its transfer, where the stream says nothing of HDR: HdrTypeOfPicture())
  pVideoPicture->hdrType = KODI::UTILS::HdrTypeOfPicture(
      m_hints.hdrType, m_hints.colorTransferCharacteristic, m_hints.dovi.dv_profile,
      pVideoPicture->color_transfer);
  // Hades: what this picture is, not what one before it was: the other HDR type (HDR10+ of a
  // Dolby Vision picture, below) and the layer of its Dolby Vision are set only where the picture
  // has them, and the player gives the same VideoPicture for every picture it decodes
  pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  pVideoPicture->strDVELType.clear();
#ifdef HAVE_DVBRIDGE
  // Hades: Dolby Vision made from HDR10+ or measured is that for native output only (Open())
  if ((m_dvFromHdr10Plus || m_dvMeasured) && !m_dvNativeOutput)
    pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
#endif

#if defined(TARGET_DARWIN_TVOS)
  // Adaptive manifests may omit HDR signaling even when the decoded HEVC
  // picture identifies an HDR10/HLG base layer. A Dolby Vision fallback is
  // valid only when its profile and compatibility ID say so explicitly.
  if ((pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE ||
       pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION) &&
      pVideoPicture->color_primaries == AVCOL_PRI_BT2020)
  {
    const bool noDolbyVision =
        pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE && m_hints.dovi.dv_profile == 0;
    if (pVideoPicture->color_transfer == AVCOL_TRC_SMPTE2084 &&
        (noDolbyVision || m_hints.HasHDR10DolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
    else if (pVideoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67 &&
             (noDolbyVision || m_hints.HasHLGDolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HLG;
  }
#endif

  AVFrameSideData* sd;

  // https://github.com/FFmpeg/FFmpeg/blob/991d417692/doc/APIchanges#L18-L20
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_VIDEO_ENC_PARAMS);
  if (sd)
  {
    unsigned int mb_h = (m_pFrame->height + 15) / 16;
    unsigned int mb_w = (m_pFrame->width + 15) / 16;
    unsigned int nb_mb = mb_h * mb_w;
    unsigned int block_idx;

    auto par = reinterpret_cast<AVVideoEncParams*>(sd->data);
    if (par->type == AV_VIDEO_ENC_PARAMS_MPEG2 && (par->nb_blocks == 0 || par->nb_blocks == nb_mb))
    {
      pVideoPicture->qstride = mb_w;
      pVideoPicture->qscale_type = par->type;
      pVideoPicture->qp_table = static_cast<int8_t*>(av_malloc(nb_mb));
      for (block_idx = 0; block_idx < nb_mb; block_idx++)
      {
        AVVideoBlockParams* b = av_video_enc_params_block(par, block_idx);
        pVideoPicture->qp_table[block_idx] = par->qp + b->delta_qp;
      }
    }
  }

  pVideoPicture->pict_type = m_pFrame->pict_type;

  // metadata
  // Hades: what the picture carries in band, else the last that the stream carried in band with the
  // same transfer function, else the container's (HdrStaticMetadata.h). The static metadata of
  // HDR10 describes the whole stream, but an encoder may carry its SEI only on the first IRAP
  // picture: a later picture without it compared as another format (VideoPicture::IsSameParams()),
  // and the renderer was made again, which changes what the display is told in the middle of the
  // video, and ends native Dolby Vision output and starts it again. (Kept so for the streams set up
  // for native output or for the reconstruction before; for every stream now.)
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
  pVideoPicture->hasDisplayMetadata = m_inBandHdr.Display(
      sd ? reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data) : nullptr,
      pVideoPicture->color_transfer, m_hints.masteringMetadata.get(),
      pVideoPicture->displayMetadata);
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  pVideoPicture->hasLightMetadata =
      m_inBandHdr.Light(sd ? reinterpret_cast<const AVContentLightMetadata*>(sd->data) : nullptr,
                        pVideoPicture->color_transfer, m_hints.contentLightMetadata.get(),
                        pVideoPicture->lightMetadata);

  pVideoPicture->doviMetadata.Reset();
#ifdef HAVE_DVBRIDGE
  // The frame's own pts is that of its packet; best_effort_timestamp can switch to the dts on
  // timestamp faults.
  pVideoPicture->doviSourcePts = m_pFrame->pts != AV_NOPTS_VALUE
                                     ? m_pFrame->pts
                                     : m_pFrame->best_effort_timestamp;
  const uintptr_t mark = reinterpret_cast<uintptr_t>(m_pFrame->opaque) & ~DECODE_ONLY_MARK;
  pVideoPicture->doviSourceEpoch = mark & EPOCH_MASK;
  pVideoPicture->doviPairingTime = m_dvPairing.TimeOf(mark >> PAIRING_NUMBER_SHIFT);
  pVideoPicture->doviVideo = m_dvVideo;
  pVideoPicture->doviConvert = m_dvConvert;
  pVideoPicture->doviBaseIsPicture = DVBRIDGE::BaseLayerIsKnownPicture(
      m_hints.dovi.dv_profile, m_hints.dovi.dv_bl_signal_compatibility_id);
  pVideoPicture->doviBaseTransfer =
      m_dvHlg ? DVBRIDGE::BASE_LAYER_HLG_TO_PQ
              : DVBRIDGE::BaseLayerTransferOf(m_hints.dovi.dv_profile,
                                              m_hints.dovi.dv_bl_signal_compatibility_id);
  pVideoPicture->doviBaseRefused = false;
  // Hades: the output did not take HDR10 for a picture of this stream rebuilt for it: its target is
  // decided again, once, with the output that cannot take HDR10 (DVBRIDGE::ConversionHdr10Refused()):
  // SDR where the stream can be rebuilt for it, else given up as before
  if (m_dvConvert && !m_dvConvertSdr && !m_dvHdr10RefusedSeen &&
      DVBRIDGE::ConversionHdr10WasRefused())
  {
    m_dvHdr10RefusedSeen = true;
    if (DVBRIDGE::ConversionTargetOf(m_hints, m_processInfo.GetVideoSettings().m_ToneMapMethod) ==
        DVBRIDGE::ConversionTarget::SDR)
    {
      m_dvConvertSdr = true;
      CLog::Log(LOGINFO, "DV: the output did not take HDR10: this stream is rebuilt and mapped to "
                         "SDR from this picture on");
    }
    else
      DVBRIDGE::ConversionFailed("the output did not take HDR10, and this stream is not rebuilt "
                                 "for SDR",
                                 DVBRIDGE::ConversionGiveUpCause::OUTPUT);
  }
  pVideoPicture->doviConvertSdr = m_dvConvertSdr;
  pVideoPicture->doviNoNative = m_dvNoNative;
  pVideoPicture->hdrAsSdrChosen = m_hdrAsSdrChosen;
  pVideoPicture->doviRpuRepeated = false;
  pVideoPicture->doviHdr10Plus = 0;
  pVideoPicture->doviFromCpu = false;
  pVideoPicture->doviRpu.Reset();
#else
  pVideoPicture->doviSourcePts = m_pFrame->best_effort_timestamp;
#endif
  // Hades: a picture of a packet that is decoded and not presented (SendPacket())
  pVideoPicture->decodeOnly =
      (reinterpret_cast<uintptr_t>(m_pFrame->opaque) & DECODE_ONLY_MARK) != 0;
  pVideoPicture->doviRpuNal.reset();
  if (m_exportDoviRpu)
  {
    std::vector<uint8_t> rpu;
    if (m_hints.codec == AV_CODEC_ID_AV1)
    {
      const auto it = m_av1DoviRpus.find(m_pFrame->pts);
      if (it != m_av1DoviRpus.end())
      {
        rpu = std::move(it->second);
        m_av1DoviRpus.erase(m_av1DoviRpus.begin(), std::next(it));
      }
    }
    else
    {
      sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
      if (sd && sd->size > 0)
        rpu = KODI::UTILS::DOLBYVISION::HevcRpuToNal(sd->data, sd->size);
    }

    if (!rpu.empty())
      pVideoPicture->doviRpuNal = std::make_shared<DoviRpu>(DoviRpu{
          m_hints.dovi.dv_profile, m_hints.dovi.dv_bl_signal_compatibility_id, std::move(rpu)});
  }

  if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_METADATA);
#ifdef HAVE_DVBRIDGE
    // (Hades: measured in place of the stream's own metadata: they are not taken)
    if (m_dvMeasuredInPlace)
      sd = nullptr;
#endif
    if (sd)
    {
      if (!pVideoPicture->doviMetadata.Assign(sd->data, sd->size, sd->buf))
        CLog::Log(LOGWARNING, "Unable to retain Dolby Vision picture metadata");
#ifdef HAVE_DVBRIDGE
      // FFmpeg's HEVC decoder attaches the last parsed RPU again to a picture whose access unit
      // carried none; only the raw RPU buffer, attached with a parsed RPU, tells them apart. It
      // is kept while an enhancement layer is decoded: the enhancement picture paired with this
      // one may bring another RPU (UseLayerDVMetadata()). An AV1 picture never comes with that
      // buffer, and its metadata is always its own (DVBRIDGE::RpuRepeated()).
      const AVFrameSideData* coded =
          av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
      // (Hades: one that FFmpeg did not read came with the metadata of the last one it read:
      // DVBRIDGE::CodedRpuRead())
      if (coded && !DVBRIDGE::CodedRpuRead(coded->data, coded->size))
        coded = nullptr;
      pVideoPicture->doviRpuRepeated = DVBRIDGE::RpuRepeated(
          m_pCodecContext->codec_id == AV_CODEC_ID_HEVC, coded != nullptr);
      if (coded && m_dvFel && !m_dvSoftware)
        pVideoPicture->doviRpu.Assign(coded->data, coded->size);
#endif
      AVDOVIMetadata* dovi = (AVDOVIMetadata*)sd->data;
      const AVDOVIRpuDataHeader* hdr = av_dovi_get_header(dovi);
      const AVDOVIDataMapping* mapping = av_dovi_get_mapping(dovi);
#ifdef HAVE_DVBRIDGE
      // Hades: a base layer in HLG (profile 8.4) is composed where this picture's RPU declares its
      // HDR picture in SMPTE ST 2084, and refused otherwise (DVBRIDGE::BaseLayerComposable())
      if (pVideoPicture->doviBaseTransfer == DVBRIDGE::BASE_LAYER_HLG && hdr)
        CheckDVBaseLayer(pVideoPicture, *hdr, *av_dovi_get_color(dovi));
#endif

      // Hades: whether the picture has a residual, by the rule that draws it (the bridge's and
      // libplacebo's): the denominator of the RPU's own coefficients, not always 23, and a residual
      // that the RPU disables is none (MEL). Only the library reads it, for a profile 7 stream.
      pVideoPicture->strDVELType = std::string(KODI::UTILS::DOLBYVISION::ElType(hdr, mapping));
    }
#ifdef HAVE_DVBRIDGE
    // Hades: made from the picture's own HDR10+ metadata (FFmpeg makes none of an RPU there is not)
    else if (m_dvFromHdr10Plus)
      MakeHdr10PlusMetadata(pVideoPicture);
    else if (m_dvMeasured)
      MakeMeasuredMetadata(pVideoPicture);
#endif
  }

  pVideoPicture->hdr10PlusVsif.reset();
  std::optional<KODI::UTILS::HDR10PLUS::Payload> hdr10Plus;
  const char* hdr10PlusRefused = nullptr; // Hades: why its InfoFrame cannot carry them
#ifdef HAVE_DVBRIDGE
  const AVDynamicHDRPlus* hdr10PlusOwn = nullptr; // Hades: for the mapping to the display
#endif
  if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
      pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
    if (sd)
    {
      // Hades: the HDR10+ InfoFrame of this picture, from its own metadata
      if (sd->size >= sizeof(AVDynamicHDRPlus))
        hdr10Plus = KODI::UTILS::HDR10PLUS::MakeVsif(
            *reinterpret_cast<const AVDynamicHDRPlus*>(sd->data), &hdr10PlusRefused);
#ifdef HAVE_DVBRIDGE
      if (sd->size >= sizeof(AVDynamicHDRPlus))
        hdr10PlusOwn = reinterpret_cast<const AVDynamicHDRPlus*>(sd->data);
#endif
      if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10)
        pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
      else
        pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
    }
  }
  // Hades: over fewer than 12 pictures in a row without it, the InfoFrame of the last one
  pVideoPicture->hdr10PlusVsif = m_hdr10PlusGap.Picture(hdr10Plus, hdr10PlusRefused);
  if (!m_hdr10PlusGap.Message().empty())
    CLog::Log(LOGINFO, "HDR10+: {}", m_hdr10PlusGap.Message());
#ifdef HAVE_DVBRIDGE
  // Hades: ... and its metadata, for its mapping to the display by the bridge and the log (the same
  // gap: CMetadataHold), and whether its Dolby Vision is made from them
  pVideoPicture->hdr10PlusDynamic = m_hdr10PlusHold.Picture(hdr10PlusOwn);
  pVideoPicture->doviFromHdr10Plus = m_dvFromHdr10Plus;
#endif

  // Hades: Player.Process(video.sidedata), only while something reads it
  pVideoPicture->sideData.reset();
  if (KODI::UTILS::SIDEDATA::CSideData::Get().Wanted())
    pVideoPicture->sideData = BuildSideData(*pVideoPicture);

  if (pVideoPicture->iRepeatPicture)
    pVideoPicture->dts = DVD_NOPTS_VALUE;
  else
    pVideoPicture->dts = m_dts;

  m_dts = DVD_NOPTS_VALUE;

  int64_t bpts = m_pFrame->best_effort_timestamp;
  if (bpts != AV_NOPTS_VALUE)
  {
    pVideoPicture->pts = (double)bpts * DVD_TIME_BASE / AV_TIME_BASE;
    if (pVideoPicture->pts == m_decoderPts)
    {
      pVideoPicture->iRepeatPicture = -0.5;
      pVideoPicture->pts = DVD_NOPTS_VALUE;
      pVideoPicture->dts = DVD_NOPTS_VALUE;
    }
  }
  else
    pVideoPicture->pts = DVD_NOPTS_VALUE;

  if (pVideoPicture->pts != DVD_NOPTS_VALUE)
    m_decoderPts = pVideoPicture->pts;
  // Hades: a picture made from a packet given again after a drain is told by the mark its packet
  // carried (CDrainRestart: GetPicture() leaves it out)
  if (pVideoPicture->pts != DVD_NOPTS_VALUE)
    m_drainRestart.Decoded(m_pFrame->opaque_ref, pVideoPicture->pts);

  if (m_requestSkipDeint)
  {
    pVideoPicture->iFlags |= DVD_CODEC_CTRL_SKIPDEINT;
    m_skippedDeint++;
  }

  m_requestSkipDeint = false;
  pVideoPicture->iFlags |= m_codecControlFlags;

  if (pVideoPicture->color_primaries == AVCOL_PRI_UNSPECIFIED)
  {
    if (pVideoPicture->iDisplayWidth > 1024 || pVideoPicture->iDisplayHeight >= 600)
      pVideoPicture->color_primaries = AVCOL_PRI_BT709;
    else
      pVideoPicture->color_primaries = AVCOL_PRI_BT470BG;
  }

  return true;
}

int CDVDVideoCodecFFmpeg::FilterOpen(const std::string& filters, bool scale)
{
  int result;

  if (m_pFilterGraph)
    FilterClose();

  if (filters.empty() && !scale)
    return 0;

  if (m_pHardware)
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecFFmpeg::FilterOpen - skipped opening filters on hardware decode");
    return 0;
  }

  if (!((m_pFilterGraph = avfilter_graph_alloc())))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - unable to alloc filter graph");
    return -1;
  }

  const AVFilter* srcFilter = avfilter_get_by_name("buffer");
  const AVFilter* outFilter = avfilter_get_by_name("buffersink"); // should be last filter in the graph for now

  std::string args = StringUtils::Format(
      "video_size={}x{}:pix_fmt={}:time_base={}/{}:pixel_aspect={}/{}", m_pCodecContext->width,
      m_pCodecContext->height, m_pCodecContext->pix_fmt,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.num : 1,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.den : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.num : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.den : 1);
  // Hades: the graph of a film in its fields (SetFilters()) also takes the rate of the coded
  // frames, which decimate needs; the pictures that come out of it are the film's
  const std::string film = KODI::FIELDCADENCE::GraphOf(m_hints.filmCadence);
  m_filmGraph = !film.empty() && filters.starts_with(film);
  if (m_filmGraph)
    args += KODI::FIELDCADENCE::FrameRateArgument(
        m_hints.codedFpsRate > 0 ? m_hints.codedFpsRate : m_pCodecContext->framerate.num,
        m_hints.codedFpsRate > 0 ? m_hints.codedFpsScale : m_pCodecContext->framerate.den);

  if (!((m_pFilterOut = avfilter_graph_alloc_filter(m_pFilterGraph, outFilter, "out"))))
  {
    CLog::LogF(LOGERROR, "unable to alloc filter out");
    return -1;
  }

#if LIBAVFILTER_BUILD >= AV_VERSION_INT(10, 6, 100)
  if ((result = av_opt_set_array(m_pFilterOut, "pixel_formats", AV_OPT_SEARCH_CHILDREN, 0,
                                 m_formats.size(), AV_OPT_TYPE_PIXEL_FMT, m_formats.data())) < 0)
#else
  if ((result = av_opt_set_int_list(m_pFilterOut, "pix_fmts", m_formats.data(), AV_PIX_FMT_NONE,
                                    AV_OPT_SEARCH_CHILDREN)) < 0)
#endif
  {
    CLog::LogF(LOGERROR, "failed setting pix formats");
    return result;
  }

  if ((result = avfilter_init_str(m_pFilterOut, nullptr) < 0))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_init_str: out");
    avfilter_free(m_pFilterOut);
    return result;
  }

  if ((result = avfilter_graph_create_filter(&m_pFilterIn, srcFilter, "src", args.c_str(), NULL,
                                             m_pFilterGraph)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_create_filter: src");
    return result;
  }

  if (!filters.empty())
  {
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs  = avfilter_inout_alloc();

    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_pFilterIn;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_pFilterOut;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    result = avfilter_graph_parse_ptr(m_pFilterGraph, m_filters.c_str(), &inputs, &outputs, NULL);
    avfilter_inout_free(&outputs);
    avfilter_inout_free(&inputs);

    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_parse");
      return result;
    }

    if (filters.compare(0,5,"bwdif") == 0)
    {
      m_processInfo.SetVideoDeintMethod(filters);
    }
    else if (m_filmGraph)
    {
      // (Hades: what the player information shows, and the log says once)
      m_processInfo.SetVideoDeintMethod(KODI::FIELDCADENCE::MethodOf(m_hints.filmCadence));
      m_filmWatch = std::make_unique<KODI::FIELDCADENCE::CCadenceWatch>(m_hints.filmCadence);
      m_filmBefore.clear();
      m_filmWatchLines = 0;
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg::FilterOpen - a {}: its pictures are put back together "
                "({}), with the arguments {}",
                KODI::FIELDCADENCE::NameOf(m_hints.filmCadence), filters, args);
    }
    else
    {
      m_processInfo.SetVideoDeintMethod("none");
    }
  }
  else
  {
    if ((result = avfilter_link(m_pFilterIn, 0, m_pFilterOut, 0)) < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_link");
      return result;
    }

    m_processInfo.SetVideoDeintMethod("none");
  }

  if ((result = avfilter_graph_config(m_pFilterGraph,  nullptr)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_config");
    return result;
  }

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    char* graphDump = avfilter_graph_dump(m_pFilterGraph, nullptr);
    if (graphDump)
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::FilterOpen - Final filter graph:\n{}", graphDump);
      av_freep(&graphDump);
    }
  }

  m_filterEof = false;
  return result;
}

void CDVDVideoCodecFFmpeg::FilterClose()
{
  if (m_pFilterGraph)
  {
    CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecFFmpeg::FilterClose - Freeing filter graph");
    // (Hades: what the graph of a film in its fields did: 4 pictures out of 5 frames in 3:2, 5 out
    // of 6 for 25 in 30, as many as went in for 2:2; and in how many windows of 2 s the cadence
    // was not there)
    if (m_filmGraph && m_filmIn > 0)
      CLog::Log(LOGINFO,
                "CDVDVideoCodecFFmpeg::FilterClose - the graph of a {}: {} coded frames in, {} "
                "pictures of the film out; the cadence missing in {} of {} windows of {} frames",
                KODI::FIELDCADENCE::NameOf(m_hints.filmCadence), m_filmIn, m_filmOut,
                m_filmWatch ? m_filmWatch->WindowsAgainst() : 0,
                m_filmWatch ? m_filmWatch->Windows() : 0,
                KODI::FIELDCADENCE::CCadenceWatch::WINDOW);
    m_filmIn = 0;
    m_filmOut = 0;
    m_filmGraph = false;
    m_filmWatch.reset();
    m_filmBefore.clear();
    avfilter_graph_free(&m_pFilterGraph);

    // Disposed by above code
    m_pFilterIn = nullptr;
    m_pFilterOut = nullptr;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::FilterProcess(AVFrame* frame)
{
  int result;

  if (frame || (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN))
  {
    m_filmIn += frame != nullptr;
    result = av_buffersrc_add_frame(m_pFilterIn, frame);
    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersrc_add_frame");
      return VC_ERROR;
    }
  }

  result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);

  if (result  == AVERROR(EAGAIN))
    return VC_BUFFER;
  else if (result == AVERROR_EOF)
  {
    result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);
    m_filterEof = true;
    if (result < 0)
      return VC_BUFFER;
  }
  else if (result < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersink_get_frame");
    return VC_ERROR;
  }

  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, m_pFilterFrame);
  ++m_filmOut;

  return VC_PICTURE;
}

// Hades: the picture that goes into the graph of a film in its fields, against the one before it
// (KODI::FIELDCADENCE::CCadenceWatch): where the film's cadence breaks for longer than a cut (video
// in the title) and where it comes back is said in the log, the first 20 times
void CDVDVideoCodecFFmpeg::WatchFilmCadence(const AVFrame& frame)
{
  using namespace KODI::FIELDCADENCE;
  static constexpr int MAX_LINES = 20;
  if (!m_filmWatch || !frame.data[0] || frame.width < 16 || frame.height < 16 ||
      av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format)) == nullptr ||
      av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format))->comp[0].depth != 8)
    return;
  const size_t size = static_cast<size_t>(frame.width) * frame.height;
  const bool interlaced = (frame.flags & AV_FRAME_FLAG_INTERLACED) != 0;
  const bool topFirst = !interlaced || (frame.flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) != 0;
  if (m_filmBefore.size() == size)
  {
    const Plane before{m_filmBefore.data(), frame.width, frame.width, frame.height};
    const Plane now{frame.data[0], frame.linesize[0], frame.width, frame.height};
    const int change = m_filmWatch->Add(LabelOf(Measure(before, now, topFirst), interlaced));
    if (change != 0 && m_filmWatchLines < MAX_LINES)
    {
      ++m_filmWatchLines;
      const double seconds = frame.best_effort_timestamp != AV_NOPTS_VALUE
                                 ? static_cast<double>(frame.best_effort_timestamp) / AV_TIME_BASE
                                 : -1.0;
      if (change < 0)
        CLog::Log(LOGINFO,
                  "CDVDVideoCodecFFmpeg - the cadence of the {} stopped at {:.1f} s (video, or a "
                  "stretch edited as video): its frames are deinterlaced one by one, at the "
                  "film's rate",
                  NameOf(m_hints.filmCadence), seconds);
      else
        CLog::Log(LOGINFO,
                  "CDVDVideoCodecFFmpeg - the cadence of the {} is back at {:.1f} s: its pictures "
                  "are put back together again",
                  NameOf(m_hints.filmCadence), seconds);
    }
  }
  m_filmBefore.resize(size);
  for (int y = 0; y < frame.height; ++y)
    std::copy(frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0],
              frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0] + frame.width,
              m_filmBefore.data() + static_cast<size_t>(y) * frame.width);
}

unsigned CDVDVideoCodecFFmpeg::GetConvergeCount()
{
  return m_iLastKeyframe;
}

double CDVDVideoCodecFFmpeg::GetDeclaredFrameRate()
{
  // VideoPlayer never sets it: what the decoder read from the bitstream, or nothing
  if (!m_pCodecContext || m_pCodecContext->framerate.num <= 0 ||
      m_pCodecContext->framerate.den <= 0)
    return 0.0;
  return av_q2d(m_pCodecContext->framerate);
}

unsigned CDVDVideoCodecFFmpeg::GetAllowedReferences()
{
  if(m_pHardware)
    return m_pHardware->GetAllowedReferences();
  else
    return 0;
}

unsigned CDVDVideoCodecFFmpeg::GetLookAheadReferences()
{
  return m_pHardware ? m_pHardware->GetLookAheadReferences() : 0;
}

bool CDVDVideoCodecFFmpeg::GetCodecStats(double &pts, int &droppedFrames, int &skippedPics)
{
  if (m_decoderPts != DVD_NOPTS_VALUE)
    pts = m_decoderPts;
  else
    pts = m_dts;

  if (m_droppedFrames)
    droppedFrames = m_droppedFrames;
  else
    droppedFrames = -1;
  m_droppedFrames = 0;

  if (m_skippedDeint)
    skippedPics = m_skippedDeint;
  else
    skippedPics = -1;
  m_skippedDeint = 0;

  return true;
}

void CDVDVideoCodecFFmpeg::SetCodecControl(int flags)
{
  m_codecControlFlags = flags;

  if (m_pCodecContext)
  {
    bool bDrop = (flags & DVD_CODEC_CTRL_DROP_ANY) != 0;
    if (bDrop && m_pHardware && m_pHardware->CanSkipDeint())
    {
      m_requestSkipDeint = true;
      bDrop = false;
    }
    else
      m_requestSkipDeint = false;

    // Hades: the decoder of both views is never asked to skip pictures. A packet may hold the
    // second view of one access unit and the base view of the next (some Matroska files have
    // them so), and the request holds for a packet: one view of an access unit is skipped
    // without the other, and the decoder then gives a second view with the base view of
    // another time, under the time of that one. A player that is late drops pictures after
    // they are decoded instead.
    if (m_multiview)
      bDrop = false;

    if (bDrop)
    {
      m_pCodecContext->skip_frame = AVDISCARD_NONREF;
      m_pCodecContext->skip_idct = AVDISCARD_NONREF;
      m_pCodecContext->skip_loop_filter = AVDISCARD_NONREF;
    }
    else
    {
      m_pCodecContext->skip_frame = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_idct = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_loop_filter = AVDISCARD_DEFAULT;
    }
  }

  if (m_pHardware)
    m_pHardware->SetCodecControl(flags);
}

void CDVDVideoCodecFFmpeg::SetHardware(IHardwareDecoder* hardware)
{
  if (m_pHardware)
    m_pHardware->Release();
  m_pHardware = hardware;
  UpdateName();
}

IHardwareDecoder* CDVDVideoCodecFFmpeg::GetHWAccel()
{
  return m_pHardware;
}
