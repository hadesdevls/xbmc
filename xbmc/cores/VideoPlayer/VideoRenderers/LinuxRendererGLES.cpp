/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LinuxRendererGLES.h"

#include "FieldShader.h"
#include "HalvesUploadGLES.h"
#include "RenderFactory.h"
#include "ServiceBroker.h"
#include "VideoShaders/FilterExtent.h"
#include "VideoShaders/VideoFilterShaderGLES.h"
#include "VideoShaders/YUV2RGBShaderGLES.h"
#include "VideoShaders/dither.h"
#include "application/Application.h"
#include "cores/IPlayer.h"
#include "guilib/Texture.h"
#include "network/ProjectorFeed.h"
#include "rendering/OutputFramebuffer.h"
#include "rendering/GLExtensions.h"
#include "rendering/MatrixGL.h"
#include "rendering/capture/CaptureOwnSize.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/MediaSettings.h"
#include "settings/PictureDefaultsSetting.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/GLUtils.h"
#include "utils/HDRUtils.h"
#include "utils/MathUtils.h"
#include "utils/SdrWide.h"
#include "utils/Stereo3DVideo.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "HadesScopesGL.h"
#include "HadesScopesService.h"
#include "HwDecRender/DVViewGeometry.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "dvbridge_hdr10plus.h"
#include "dvbridge_upscale.h"
#include "utils/HDR10PlusVsif.h"
#include "windowing/gbm/DisplayLut.h"
#include "windowing/gbm/LinkDither.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

#include <algorithm>
#include <chrono>
#include <cmath>

extern "C"
{
#include "dvbridge_lut.h"
#include "dvbridge_lut_atlas.h"
#include "dvbridge_lut_glsl.h"
}
#endif

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#if defined(HAS_EGL)
#include <EGL/egl.h>
#endif

using namespace Shaders;
using namespace Shaders::GLES;

namespace
{
// Hades: GL_EXT_disjoint_timer_query, for the GPU time of the pictures drawn with a chroma filter of
// more than one sample (CLinuxRendererGLES::ChromaTimerMark()); null where the GL has none, and not usable where the
// GPU's timestamps have no bits (GL_QUERY_COUNTER_BITS_EXT 0: its queries give no time)
struct ChromaTimerQueries
{
  PFNGLGENQUERIESEXTPROC gen = nullptr;
  PFNGLDELETEQUERIESEXTPROC del = nullptr;
  PFNGLQUERYCOUNTEREXTPROC counter = nullptr;
  PFNGLGETQUERYOBJECTUIVEXTPROC getUiv = nullptr;
  PFNGLGETQUERYOBJECTUI64VEXTPROC getUi64v = nullptr;
  int bits = 0;
  //! why it is not usable, for the log
  const char* absent = "no GL_EXT_disjoint_timer_query";
  bool Usable() const { return gen && del && counter && getUiv && getUi64v && bits > 0; }
};

const ChromaTimerQueries& ChromaQueries()
{
  static const ChromaTimerQueries queries = []
  {
    ChromaTimerQueries q;
#if defined(HAS_EGL) && defined(GL_TIMESTAMP_EXT)
    if (const auto* renderSystem = CServiceBroker::GetRenderSystem();
        renderSystem && renderSystem->IsExtSupported("GL_EXT_disjoint_timer_query"))
    {
      q.gen = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
      q.del = reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
      q.counter =
          reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
      q.getUiv = reinterpret_cast<PFNGLGETQUERYOBJECTUIVEXTPROC>(
          eglGetProcAddress("glGetQueryObjectuivEXT"));
      q.getUi64v = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(
          eglGetProcAddress("glGetQueryObjectui64vEXT"));
#if defined(GL_QUERY_COUNTER_BITS_EXT)
      if (const auto getQueryiv =
              reinterpret_cast<PFNGLGETQUERYIVEXTPROC>(eglGetProcAddress("glGetQueryivEXT")))
      {
        while (glGetError() != GL_NO_ERROR)
          ;
        GLint bits = 0;
        getQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
        q.bits = glGetError() == GL_NO_ERROR ? std::max(0, static_cast<int>(bits)) : 0;
      }
#endif
      q.absent = q.bits > 0 ? "" : "the GPU's timestamps have no bits (GL_QUERY_COUNTER_BITS_EXT 0)";
    }
#endif
    return q;
  }();
  return queries;
}

#ifdef HAVE_DVBRIDGE
// Hades: the video that a picture is of, by the number it was decoded with (that of now where it has none)
unsigned int VideoOf(const VideoPicture& picture)
{
  return picture.doviVideo ? picture.doviVideo : DVBRIDGE::VideoNumber();
}

// Hades: an SDR picture that goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo) is drawn into
// the framebuffer that the window system gives for it, under their GUI
// (CWinSystemGbmGLESContext::BeginDVMenusSdrVideo()), and the framebuffer of the GUI is bound again after it
class CDVMenusSdrTarget
{
public:
  explicit CDVMenusSdrTarget(bool wanted)
  {
    if (!wanted)
      return;
    m_window =
        dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
    m_bound = m_window && m_window->BeginDVMenusSdrVideo();
  }
  ~CDVMenusSdrTarget()
  {
    if (m_bound)
      m_window->EndDVMenusSdrVideo();
  }
  CDVMenusSdrTarget(const CDVMenusSdrTarget&) = delete;
  CDVMenusSdrTarget& operator=(const CDVMenusSdrTarget&) = delete;

private:
  KODI::WINDOWING::GBM::CWinSystemGbmGLESContext* m_window = nullptr;
  bool m_bound = false;
};

// Hades: an SDR picture that goes out in HDR10 (videoscreen.hadessdrashdr10) is drawn into the same framebuffer, and
// converted into the one bound before as its pass ends (CWinSystemGbmGLESContext::EndSdrAsHdr10Video())
class CSdrAsHdr10Target
{
public:
  explicit CSdrAsHdr10Target(bool wanted)
  {
    if (!wanted)
      return;
    m_window =
        dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
    m_bound = m_window && m_window->BeginSdrAsHdr10Video();
  }
  ~CSdrAsHdr10Target()
  {
    if (m_bound)
      m_window->EndSdrAsHdr10Video();
  }
  CSdrAsHdr10Target(const CSdrAsHdr10Target&) = delete;
  CSdrAsHdr10Target& operator=(const CSdrAsHdr10Target&) = delete;

  bool Bound() const { return m_bound; }

private:
  KODI::WINDOWING::GBM::CWinSystemGbmGLESContext* m_window = nullptr;
  bool m_bound = false;
};
#endif
} // namespace

CLinuxRendererGLES::CLinuxRendererGLES()
{
  m_format = AV_PIX_FMT_NONE;

  m_fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();
  m_fullRangeOrdinary = m_fullRange;

  m_renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
#if defined(GL_ES_VERSION_3_0)
  if (m_renderSystem)
  {
    unsigned int major = 0;
    unsigned int minor = 0;
    m_renderSystem->GetRenderVersion(major, minor);
    m_planarR8 = major >= 3;
  }
#endif

  std::tie(m_useDithering, m_ditherDepth) = CServiceBroker::GetWinSystem()->GetDitherSettings();
  if (m_useDithering)
  {
    if (m_renderSystem && !CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_norm16))
    {
      CLog::Log(LOGWARNING,
                "GLES: dithering requested but GL_EXT_texture_norm16 not supported, disabling");
      m_useDithering = false;
    }
    else
    {
#if defined(GL_R16_EXT)
      glGenTextures(1, &m_ditherTex);
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D, m_ditherTex);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R16_EXT, dither_size, dither_size, 0, GL_RED,
                   GL_UNSIGNED_SHORT, dither_matrix);
      glActiveTexture(GL_TEXTURE0);
      if (m_ditherDepth == 0)
        CLog::Log(LOGDEBUG, "GLES: dithering auto");
      else
        CLog::Log(LOGDEBUG, "GLES: dithering enabled, depth={}", m_ditherDepth);
#else
      // GL_EXT_texture_norm16 not exposed by this GL header (e.g. iOS):
      // no 16-bit single-channel format available for the dither texture.
      CLog::Log(LOGWARNING, "GLES: GL_R16_EXT undefined at build time; dithering disabled");
      m_useDithering = false;
#endif
    }
  }

#if defined(GL_ES_VERSION_3_0)
  int32_t intermediatePrecision = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERPRECISION);
  if (intermediatePrecision == 16)
  {
    m_intermediateFormat = GL_RGBA16F;
    m_intermediateType = GL_FLOAT;
  }
  else if (intermediatePrecision == 10)
  {
    m_intermediateFormat = GL_RGB10_A2;
    m_intermediateType = GL_UNSIGNED_INT_2_10_10_10_REV;
  }
  CLog::Log(LOGDEBUG, "GLES: HQ scaler precision={}, intermediate format={:#x}",
            intermediatePrecision, static_cast<unsigned>(m_intermediateFormat));
#endif

#if defined (GL_UNPACK_ROW_LENGTH_EXT)
  if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_unpack_subimage))
  {
    m_pixelStoreKey = GL_UNPACK_ROW_LENGTH_EXT;
  }
#endif
#ifdef HAVE_DVBRIDGE
  m_userDithering = m_useDithering;
#endif
}

CLinuxRendererGLES::~CLinuxRendererGLES()
{
  UnInit();

  ReleaseShaders();
  ReleaseChromaTimers();

  if (m_ditherTex)
    glDeleteTextures(1, &m_ditherTex);

  free(m_planeBuffer);
  m_planeBuffer = nullptr;
}

CBaseRenderer* CLinuxRendererGLES::Create(CVideoBuffer *buffer)
{
  return new CLinuxRendererGLES();
}

bool CLinuxRendererGLES::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CLinuxRendererGLES::Create);
  return true;
}

bool CLinuxRendererGLES::ValidateRenderTarget()
{
  if (!m_bValidated)
  {
    // function pointer for texture might change in
    // call to LoadShaders
    glFinish();

    for (int i = 0 ; i < NUM_BUFFERS ; i++)
    {
      DeleteTexture(i);
    }

    // trigger update of video filters
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;

#ifdef HAVE_DVBRIDGE
    // Hades: the 3D LUT of the display taken before the shaders are made, so that they are made once, with it or
    // without it (Lut3dTake())
    Lut3dTake();
#endif
    // create the yuv textures
    UpdateVideoFilter();
    LoadShaders();

    if (m_renderMethod < 0)
    {
      return false;
    }

    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      CreateTexture(i);
    }

    m_bValidated = true;

    return true;
  }

  return false;
}

#ifdef HAVE_DVBRIDGE
void CLinuxRendererGLES::DiscardConvertedPicture()
{
  m_scaledFrame.reset();
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    window->DiscardConvertedPicture();
}
#endif

bool CLinuxRendererGLES::Configure(const VideoPicture &picture, float fps, unsigned int orientation)
{
  // Hades: the rate, for the upscaler of videos above 30 frames per second (UpscaleMethod())
  m_upscaleConfigFps.store(fps, std::memory_order_relaxed);
  auto colorimetry = KODI::UTILS::GetColorimetry(picture);
  bool inferred = (picture.color_space == AVCOL_SPC_UNSPECIFIED);
  CLog::Log(LOGDEBUG,
            "LinuxRendererGLES::Configure: fps: {:0.3f}, {}x{}, colorimetry: {}{}, {}bit, {} range",
            fps, picture.iWidth, picture.iHeight, KODI::UTILS::ColorimetryToString(colorimetry),
            inferred ? " (inferred)" : "", picture.colorBits,
            picture.color_range == 1 ? "full" : "limited");
  m_format = picture.videoBuffer->GetFormat();
  // Hades: SDR in BT.2020 is decided again for this configuration (SdrWideConfigure()); a native
  // Dolby Vision output, which returns before that, has the GUI composite set up for itself
  const bool sdrWideWas = std::exchange(m_sdrWide, false);
#ifdef HAVE_DVBRIDGE
  // Hades: the line of the log on the HDR10+ tone curve, once a video (TellHdr10Plus())
  m_hdr10PlusTold = false;
  m_hdr10PlusUnqueued = 0;
  m_conversionVideo = 0;
  DiscardConvertedPicture();
#endif

  // CPU-upload renderer: HWACCEL pix_fmts (e.g. AV_PIX_FMT_DRM_PRIME) have no host planes.
  if (GetShaderFormat() == SHADER_NONE)
  {
    CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: refusing unsupported pix_fmt {}",
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format));
    return false;
  }

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;
  // Hades: a video (or another configuration of it) starts from no bar for its subtitles (SubtitleBars.h)
  m_subtitleBars.Reset();
  m_subtitleBarsTop.Reset();

  // The stereo mode is what makes ManageRenderArea() take one half of a stereoscopic frame for
  // each eye. The OpenGL renderer sets the same flags.
  m_iFlags =
      GetFlagsChromaPosition(picture.chroma_position) | GetFlagsStereoMode(picture.stereoMode);

  m_srcPrimaries = picture.color_primaries;
  m_srcColorBits = picture.colorBits;
  m_srcFullRange = picture.color_range == 1;
  m_toneMap = false;
  // Hades: the chroma of this video, where it places its samples: from Lanczos 3 again (or the level
  // that advancedsettings.xml forces), said in the log once its shaders are made (LoadShaders())
  m_chromaLocation = picture.chroma_position;
#ifdef HAVE_DVBRIDGE
  // Hades: where the graphics do not keep up, a higher clock of the GPU goes before what the pictures have
  if (auto* window =
          dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
  {
    using From = KODI::WINDOWING::GBM::GPUPOWER::PaceReport::From;
    m_chroma.AskBefore(window->ClockBefore(From::CHROMA));
    m_extras.AskBefore(window->ClockBefore(From::EXTRAS));
  }
#endif
  m_chroma.Start(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoChromaStep,
                 ChromaMeasure());
  m_chromaTold = false;
  m_chromaTimed = 0;
  m_chromaSumMs = 0;
#ifdef HAVE_DVBRIDGE
  // Hades: and what its pictures have besides, whatever was taken back before
  m_chroma.WantEdges(ChromaEdgesAsked(DVBRIDGE::VideoNumber()) && !m_chromaEdgesFailed);
  m_extras.Start(ChromaMeasure());
  m_bandsWhy.reset();
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    window->PictureExtrasStart();
  // Hades: decided again below (WantsUpscale()); not for native Dolby Vision, which returns before it
  m_upscaled = false;
#endif

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  m_bConfigured = true;
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  m_scalingMethod = m_videoSettings.m_ScalingMethod;

  // Ensure that textures are recreated and rendering starts only after the 1st
  // frame is loaded after every call to Configure().
  m_bValidated = false;

  // Hades: the container of an HDR picture mapped to SDR (videoscreen.hadessdrhdrgamut), asked before the bridge's
  // mapping is taken: the bridge maps into it (SdrWideConfigure() sets the output up for it below)
  std::string sdrMappedWhy;
  // (Hades: of a 3D video, in the gamut that the choice for 3D video may ask for: KODI::UTILS::STEREO3D)
  const int sdrMapped =
      KODI::UTILS::SDRWIDE::MappedCandidate(picture.color_transfer)
          ? CServiceBroker::GetWinSystem()->SdrMappedContainer(
                &sdrMappedWhy, KODI::UTILS::STEREO3D::PackingOf(picture.stereoMode) !=
                                   KODI::UTILS::STEREO3D::Packing::NONE)
          : 0;
  // Hades: ... and that of an SDR video (videoscreen.hadessdrgamut), where it is asked for and taken
  std::string sdrPlainWhy;
  const int sdrPlain = KODI::UTILS::SDRWIDE::PlainCandidate(picture.color_transfer)
                           ? CServiceBroker::GetWinSystem()->SdrVideoContainer(&sdrPlainWhy)
                           : 0;
#ifdef HAVE_DVBRIDGE
  // Decided before the output transition: SetVideoOutput() chooses the 8-bit transport format
  // only for a picture that this renderer draws natively.
  auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (dvWindow)
  {
    m_dvOutputRestores = dvWindow->DVOutputRestores();
    const bool native = WantsDVBridge(picture);
    // Hades: ... and what it is: HDR over the tunnel, or Dolby Vision (decided again below, with
    // the
    // same answer: what changes it is a failure, which ends the tunnel)
    m_hdr10Tunnel = native && dvWindow->Hdr10TunnelWanted(picture);
    // Hades: a picture that the processor decoded, of single-layer Dolby Vision: whether the bridge
    // takes it from the planes of this renderer, once each time the renderer is configured
    if (picture.doviFromCpu)
    {
      const char* why = DVCpuWhyNot(picture);
      if (why)
        CLog::Log(
            LOGWARNING,
            "DVBridge: a Dolby Vision picture that the processor decoded ({}x{}) cannot go to "
            "the bridge from the planes of Kodi's renderer: {}; it plays as Kodi plays it",
            picture.iWidth, picture.iHeight, why);
      else
        CLog::Log(
            LOGINFO,
            "DVBridge: Dolby Vision pictures that the processor decoded ({}x{}, 10-bit 4:2:0) "
            "go to the bridge from the three planes that Kodi's renderer uploads, as they are "
            "(no copy): {}",
            picture.iWidth, picture.iHeight,
            native ? "drawn natively"
                   : "for native output when the output allows it, else for the reconstruction");
    }
    dvWindow->SetDVBridgeRendererNative(native);
    // Hades: an SDR picture that goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo): drawn
    // under their GUI (RenderUpdate()) and converted with it; asked before the output transition, which takes it
    // or ends the menus
    dvWindow->PrepareSdrAction(picture);
    m_sdrInMenus = !native && dvWindow->SdrInDVMenus(picture);
    dvWindow->AskDVMenusSdr(m_sdrInMenus);
    // Hades: ... and how Dolby Vision Low-Latency maps its pictures to the display, where it is that
    // (from the static metadata of the picture: the gamut of its mastering display)
    m_dvLowLatency = native && dvWindow->NativeDVLowLatency();
    if (m_dvLowLatency)
      dvWindow->TakeDVLowLatencyMapping(picture);
  }
  else
    m_dvLowLatency = false;
  // Hades: a Dolby Vision picture that is not drawn natively and is reconstructed for output as
  // HDR10. The output is set up for what is sent (PQ in BT.2020, 10 bits, the static metadata of
  // the picture); from there on it is Kodi's ordinary HDR10 output. Or, on an output that takes no
  // HDR10, one whose base layer is no picture by itself (Hades: or is HDR10, profiles 7 and 8.1,
  // with the tone mapping method of a reference display), mapped to SDR: the output is set up for
  // an SDR picture of BT.709 (at the depth of the stream, as Kodi sets it up for its base layer),
  // and from there on it is Kodi's ordinary SDR output.
  VideoPicture hdr10;
  bool convert = WantsDVConversion(picture);
  m_dvConvertMapped = false;
  m_dvConvertBaseMapped = false;
  const bool sdr = convert && picture.doviConvertSdr;
  if (convert)
  {
    // Hades: mapped to the display where the settings say so (always, to SDR); taken here, for
    // what the output is told and for how the pictures are drawn until the renderer is configured
    // again
    const dvbridge_hdr10_mapping mapping =
        dvWindow->TakeDVConversionMapping(picture, sdr, false, LibplaceboKneeWanted(), sdrMapped);
    m_dvConvertDescribed = CDVBridgeGLES::ConversionOutput(picture, hdr10, &mapping);
    // Hades: its gamut mapping table made ahead, while the first picture is decoded
    dvWindow->DVConversionAhead(true);
    m_dvConvertMapped = mapping.enabled;
    // Hades: ... and to SDR, whether the bridge can map its base layer there, for a picture that
    // cannot be reconstructed
    m_dvConvertBaseMapped =
        sdr && DVBRIDGE::WantsPlainMapping(&picture, m_videoSettings.m_ToneMapMethod);
  }
  // Hades: or an HDR10 or HLG picture that is not reconstructed, on an output that takes no HDR,
  // where the tone mapping method of the video is that of a reference display: mapped to SDR by
  // the bridge, as profile 5 is (the output set up the same way: an SDR picture of BT.709). Kodi's
  // own methods are drawn as they always were.
  bool plain = !convert && dvWindow && !WantsDVBridge(picture) && WantsPlainMapping(picture);
  if (plain)
  {
    dvWindow->TakeDVConversionMapping(picture, true, true, LibplaceboKneeWanted(), sdrMapped);
    CDVBridgeGLES::ConversionOutputSdr(picture, hdr10);
    dvWindow->DVConversionAhead(false);
  }
  // Hades: or an HDR10 or HDR10+ picture adapted to the display (videoscreen.hadeshdr10adapt),
  // drawn the same way to its peak, on an output that takes HDR10: set up for HDR10 told that peak
  bool adapt = !convert && !plain && dvWindow && !WantsDVBridge(picture) && WantsHdr10Adapt(picture);
  if (adapt)
  {
    const dvbridge_hdr10_mapping mapping = dvWindow->TakeHdr10AdaptMapping(picture);
    adapt = CDVBridgeGLES::ConversionOutputAdapted(picture, hdr10, mapping);
    if (adapt)
      dvWindow->DVConversionAhead(false);
    if (!adapt)
      DVBRIDGE::PlainMappingFailed("no mapping to the display could be made of it");
  }
  plain = plain || adapt;
  // Hades: or an SDR picture that goes out in HDR10 (videoscreen.hadessdrashdr10), but where it goes out in Dolby
  // Vision with the menus: the output is set up for HDR10, told what that picture is
  bool sdrAsHdr10 = !convert && !plain && dvWindow && !m_sdrInMenus && !WantsDVBridge(picture) &&
                    dvWindow->SdrAsHdr10Wanted(picture, fps);
  if (sdrAsHdr10)
    dvWindow->SdrAsHdr10Picture(picture, hdr10);
  // Hades: or a picture that the bridge draws as it is, with an upscaler (WantsUpscale()): the output
  // is set up for the picture itself, as Kodi sets it up (whether its HDR goes out as HDR is known
  // below, with SetHDR())
  const char* upscaleWhy = nullptr;
  const bool upscaleAsked = !convert && !plain && dvWindow && WantsUpscale(picture, &upscaleWhy);
  m_upscaleAsked = upscaleAsked;
  m_upscaleMethodAsked = UpscaleMethod(picture);
  const VideoPicture& output = convert || plain || sdrAsHdr10 ? hdr10 : picture;
#else
  const VideoPicture& output = picture;
#endif

  if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&output))
  {
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
#ifdef HAVE_DVBRIDGE
    // Fail closed: keep the video on the ordinary output rather than unconfigured.
    if (dvWindow && WantsDVBridge(picture))
    {
      // (Hades: HDR over the tunnel that fails is that which is turned off, not Dolby Vision)
      if (m_hdr10Tunnel)
        dvWindow->DisableHdr10Tunnel("the output mode for HDR over the tunnel could not be set");
      else
        dvWindow->DisableNativeDVOutput("the Dolby Vision output mode could not be set");
      // No renderer draws natively: a captured output is restored by the window system.
      dvWindow->SetDVBridgeRendererNative(false);
      if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
        CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
    }
#endif
  }

  CServiceBroker::GetWinSystem()->SetColorimetry(&output);

#ifdef HAVE_DVBRIDGE
  // Hades: ... taken, or not (the menus ended: the ordinary output, as before); in full range, as the GUI is
  // drawn under the composite, which encodes the range of the output (IsGuiComposite())
  m_sdrInMenus = m_sdrInMenus && dvWindow && dvWindow->DVMenusCarrySdr();
  if (dvWindow)
    dvWindow->OfferSdrAction(picture, m_sdrInMenus);
  m_fullRange = m_sdrInMenus || m_fullRangeOrdinary;
  m_dvConvert = false;
  m_dvConvertSdr = false;
  m_dvRequested = WantsDVBridge(picture);
  if (m_dvRequested)
  {
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    // Hades: what the video says of itself, for the player information (SetHDR() is not given a
    // picture for native Dolby Vision, but for HDR over the tunnel)
    if (window)
      window->NoteSourceColour(&picture);
    m_passthroughHDR = false;
    m_hdr10Tunnel = m_hdr10Tunnel && window && window->Hdr10TunnelWanted(picture);
    m_hdrFboActive = window && window->BeginDVBridge(m_hdr10Tunnel, picture.color_transfer);
    // Hades: HDR over the tunnel: the output carries the HDR metadata of the stream (the kernel
    // requires
    // it: HDR_OUTPUT_METADATA is not set to 0 as it is for Dolby Vision), and the HDR10+ InfoFrame
    // goes
    // with each frame as for any HDR video (RenderUpdate()); an output that takes no HDR signalling
    // for this picture is no output for it: the ordinary one
    bool tunnelNoHdr = false;
    if (m_hdrFboActive && m_hdr10Tunnel)
    {
      m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
      if (!m_passthroughHDR)
      {
        tunnelNoHdr = true;
        m_hdrFboActive = false;
        CLog::Log(LOGERROR,
                  "DVBridge: the output took no HDR signalling for this picture: no HDR over "
                  "the tunnel for it");
      }
    }
    if (m_hdrFboActive)
    {
      // Hades (V11): the upscaler of the video for native Dolby Vision, where it is one that the bridge takes
      // for it (WantsNativeUpscale()); none (OFF) else, so that no upscaler of a video before is left. The
      // window system draws the pictures with it that are drawn larger than they are (NativeUpscaler()).
      if (window)
      {
        // (Hades, 2.0: what it is handed over with, for a change of the settings while the video plays:
        // FollowNativeUpscaler())
        m_upscaleSettingsAsked = UpscaleSettings(VideoOf(picture));
        m_upscalePicture.SetParams(picture);
        const char* nativeWhy = nullptr;
        const bool nativeUp = WantsNativeUpscale(picture, &nativeWhy);
        KODI::UPSCALER::From from = KODI::UPSCALER::From::HD;
        const int method = UpscaleMethod(picture, &from);
        m_upscaleMethodAsked = method;
        window->TakeUpscaler(nativeUp ? method : KODI::UPSCALER::OFF, method, from, picture, false, false,
                             nativeWhy, !m_hdr10Tunnel, true);
      }
      LogPictureSettings(picture, true, false);
      return true;
    }
    // Fail closed: play through the ordinary output rather than leaving the renderer
    // unconfigured, which froze the picture while the audio went on.
    CLog::Log(LOGERROR, "DVBridge: native output initialization rejected; using the ordinary output");
    if (window)
    {
      if (m_hdr10Tunnel)
        window->DisableHdr10Tunnel(tunnelNoHdr ? "the output took no HDR signalling for the picture"
                                               : "the output for HDR over the tunnel was rejected",
                                   window->DVBeginRejectedCode());
      else
        window->DisableNativeDVOutput("native output initialization was rejected",
                                      window->DVBeginRejectedCode());
      window->SetDVBridgeRendererNative(false);
    }
    m_hdr10Tunnel = false;
    m_passthroughHDR = false;
    m_dvRequested = false;
    m_hdrFboActive = false;
    // Replace the 8-bit transport configuration with the ordinary one.
    if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
      CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
  }
#endif

  m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&output);
#ifdef HAVE_DVBRIDGE
  // Hades: ... an SDR picture in HDR10: only with the display told so and the GUI composited into PQ, exactly (the
  // conversion of the picture is that of the GUI). Fail closed: anything else sends it in SDR, as without the setting
  if (sdrAsHdr10 && !(m_passthroughHDR &&
                      CServiceBroker::GetWinSystem()->SetGuiCompositing(AVCOL_TRC_SMPTE2084) &&
                      dvWindow->SdrAsHdr10Begin(picture, fps)))
  {
    dvWindow->SdrAsHdr10Failed("the output did not take HDR10 for it, or this GPU does not convert it exactly");
    sdrAsHdr10 = false;
    CServiceBroker::GetWinSystem()->SetGuiCompositing(0);
    if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
      CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
    CServiceBroker::GetWinSystem()->SetColorimetry(&picture);
    m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
  }
  // (the renderer draws the SDR picture as ever, in full range: there is no HDR of its own to pass through)
  m_sdrAsHdr10 = sdrAsHdr10;
  if (sdrAsHdr10)
  {
    m_passthroughHDR = false;
    m_fullRange = true;
  }
  // Fail closed: a reconstructed picture does not go out without HDR signalling, nor one mapped to
  // SDR with it (SetHDR() takes PQ and HLG pictures only: an SDR one gives none). The video plays
  // as Kodi plays it, through the output of its own picture.
  if (convert && m_passthroughHDR == sdr)
  {
    // (Hades: a picture rebuilt for HDR10 that the output did not take is rebuilt for SDR from the
    // next pictures on, where that can be: a base layer that is no picture by itself would else be
    // drawn by Kodi's shaders in false colours for the rest of the video)
    if (sdr)
      DVBRIDGE::ConversionFailed("the output took HDR signalling for a picture mapped to SDR",
                                 DVBRIDGE::ConversionGiveUpCause::OUTPUT);
    else
      DVBRIDGE::ConversionHdr10Refused("the output did not take HDR10");
    convert = false;
    if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
      CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
    CServiceBroker::GetWinSystem()->SetColorimetry(&picture);
    m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
  }
  // Fail closed: an HDR picture mapped to SDR does not go out with HDR signalling either (Hades:
  // and one adapted to the display does not go out without it)
  if (plain && m_passthroughHDR != adapt)
  {
    DVBRIDGE::PlainMappingFailed(adapt ? "the output did not take HDR10 for a picture adapted to "
                                         "the display"
                                       : "the output took HDR signalling for a picture mapped to SDR");
    adapt = false;
    plain = false;
    if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
      CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
    CServiceBroker::GetWinSystem()->SetColorimetry(&picture);
    m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
  }
  // Hades: the display is told the colours as they are drawn (KODI::UTILS::DrawnColorSpace()). The
  // colorimetry set above is that of the matrix of the picture; without HDR passthrough the shaders
  // draw a BT.2020 picture in BT.709 (an SDR one in BT.2020, an HLG one, a PQ one with the tone
  // mapping off), and the display was told BT.2020 for it.
  {
    const VideoPicture& told = convert || plain ? hdr10 : picture;
    if (!m_passthroughHDR && !sdrAsHdr10 &&
        (told.color_space == AVCOL_SPC_BT2020_NCL || told.color_space == AVCOL_SPC_BT2020_CL))
    {
      VideoPicture drawn{};
      drawn.color_space = KODI::UTILS::DrawnColorSpace(told.color_space, m_passthroughHDR);
      drawn.iWidth = told.iWidth;
      drawn.iHeight = told.iHeight;
      CServiceBroker::GetWinSystem()->SetColorimetry(&drawn);
    }
  }
  // Hades: the player information tells what the video says of itself, which SetHDR() took from the
  // picture made for the output (HDR10 or SDR of BT.709 for Dolby Vision reconstructed, SDR for an
  // HDR10 or HLG picture mapped to SDR, the peak told for one adapted to the display): it is told of
  // the picture of the video
  if (convert || plain || sdrAsHdr10)
    dvWindow->NoteSourceColour(&picture);
  m_plainMap = plain;
  m_plainAdapt = plain && adapt;
  // Hades: ... and mapped by its own scene, measured on the pictures queued for the display, as
  // AddVideoPicture() measures them (GetRenderInfo(): the render manager queues more of them where
  // the decoder keeps them, SceneAhead.h)
  m_sceneMapped = plain && dvWindow->SceneMappingWanted() &&
                  picture.color_transfer == AVCOL_TRC_SMPTE2084 && !picture.hdr10PlusDynamic;
  m_plainGiveUp.Reset();
  // Hades: drawn as it is with the upscaler: an SDR picture, or an HDR one whose HDR goes out as HDR
  // (one that Kodi tone maps with its own shaders keeps Kodi's way). The window system is told the
  // upscaler of this video, which the pictures that the bridge maps take as well; none (OFF) where
  // neither is drawn by the bridge, and then every picture is drawn as before.
  if (dvWindow)
  {
    const bool hdr = picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                     picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
    m_upscaled = upscaleAsked && (!hdr || m_passthroughHDR);
    if (upscaleAsked && !m_upscaled)
      upscaleWhy = "its HDR is tone mapped by Kodi's own shaders here, not passed through";
    // (a picture that the bridge maps, or rebuilds from Dolby Vision: with the upscaler where its
    // shaders run at this size)
    const bool mappedUp = (plain || convert) && WantsMappedUpscale(picture, &upscaleWhy);
    m_upscaleMappedAsked = mappedUp;
    KODI::UPSCALER::From from = KODI::UPSCALER::From::HD;
    const int method = UpscaleMethod(picture, &from);
    dvWindow->TakeUpscaler(m_upscaled || mappedUp ? method : KODI::UPSCALER::OFF, method, from,
                           picture, m_upscaled, mappedUp, upscaleWhy, convert);
    m_upscaleGiveUp.Reset();
  }
  if (convert || plain || m_upscaled)
    m_conversionVideo = picture.doviVideo ? picture.doviVideo : DVBRIDGE::VideoNumber();
  m_dvConvert = convert;
  m_dvConvertSdr = convert && sdr;
  m_dvLibplaceboKnee = LibplaceboKneeWanted();
  m_dvConvertGiveUp.Reset();
  const int transfer = convert ? hdr10.color_transfer : picture.color_transfer;
#else
  const int transfer = picture.color_transfer;
#endif
  CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: HDR passthrough: {}",
            m_passthroughHDR ? "on" : "off");

  m_hdrFboActive =
      m_passthroughHDR && CServiceBroker::GetWinSystem()->SetGuiCompositing(transfer);
#ifdef HAVE_DVBRIDGE
  m_hdrFboActive = m_hdrFboActive || sdrAsHdr10; // (Hades: set up above)
#endif
  if (m_passthroughHDR && !m_hdrFboActive)
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: HDR passthrough active but GUI "
                          "compositing not supported by windowing system");

  // Hades: an SDR picture of BT.2020 primaries that goes out as Kodi's ordinary output (not one
  // rebuilt from Dolby Vision or mapped by the bridge, which is another picture) may go out in
  // BT.2020 as it is (KODI::UTILS::SDRWIDE)
#ifdef HAVE_DVBRIDGE
  const bool ordinaryOutput = !convert && !plain;
  // Hades: an HDR picture that the bridge maps to SDR (Dolby Vision rebuilt for SDR, or HDR10, HDR10+ or HLG mapped)
  const bool bridgeSdr = (convert && sdr) || (m_plainMap && !m_plainAdapt);
#else
  const bool ordinaryOutput = true;
  const bool bridgeSdr = false;
#endif
  // ... or that Kodi's shaders draw in SDR: PQ of BT.2020 that they tone map, HLG (whose signal is SDR's below its
  // reference white: BT.2100's compatible display)
  const bool kodiSdr = ordinaryOutput && !m_passthroughHDR && !m_hdrFboActive &&
                       ((picture.color_transfer == AVCOL_TRC_SMPTE2084 &&
                         picture.color_primaries == AVCOL_PRI_BT2020 &&
                         m_videoSettings.m_ToneMapMethod != VS_TONEMAPMETHOD_OFF) ||
                        picture.color_transfer == AVCOL_TRC_ARIB_STD_B67);
  const bool mappedSdr = bridgeSdr || kodiSdr;
  if (mappedSdr && !sdrMappedWhy.empty())
    CLog::Log(LOGINFO,
              "SDR output gamut: this HDR video ({}x{}) mapped to SDR goes out in BT.709, as Kodi "
              "sends SDR: {}",
              picture.iWidth, picture.iHeight, sdrMappedWhy);
  if (!sdrPlainWhy.empty() && ordinaryOutput && !m_passthroughHDR && !m_hdrFboActive && !m_sdrInMenus)
    CLog::Log(LOGINFO,
              "SDR output gamut: this SDR video ({}x{}) goes out in BT.709, as Kodi sends SDR: {}",
              picture.iWidth, picture.iHeight, sdrPlainWhy);
  if (!SdrWideConfigure(picture, ordinaryOutput && !m_passthroughHDR && !m_hdrFboActive, sdrWideWas,
                        mappedSdr, sdrMapped, sdrPlain))
  {
#ifdef HAVE_DVBRIDGE
    // (the bridge mapped into the container that could not be set up: into BT.709 again, as Kodi sends SDR)
    if (bridgeSdr && dvWindow)
    {
      dvWindow->TakeDVConversionMapping(picture, true, !convert, LibplaceboKneeWanted(), 0);
      dvWindow->DVConversionAhead(convert);
    }
#endif
  }

#ifdef HAVE_DVBRIDGE
  // Hades: a 3D video: what it goes out as, and why (KODI::UTILS::STEREO3D)
  TellStereoVideo(picture, transfer);
  LogPictureSettings(picture, false, convert && !sdr, mappedSdr);
#else
  LogPictureSettings(picture, false, false, mappedSdr);
#endif
  return true;
}

void CLinuxRendererGLES::SubtitleBarsTick(int index)
{
  // Hades: subtitles in the black bars (SubtitleBars.h). Check the subtitle and projector settings
  // once a second. With no user of the bars, release them. The luma plane of the picture about
  // to be drawn (one sample a texel: not packed 4:2:2) is measured twice a second at most and read
  // back at a later frame (SubtitleBarsGLES.h); a measurement read back goes to the bar of the video.
  const auto now = std::chrono::steady_clock::now();
  if (now - m_barsSettingRead >= std::chrono::seconds(1))
  {
    m_barsSettingRead = now;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    // (Hades: or inside the picture, just above the bar: the bar is found the same way; 2.0, one
    // setting for the two)
    namespace BARS = KODI::SUBTITLES::BARS;
    const BARS::Mode mode =
        BARS::ModeOf(settings ? settings->GetInt(CSettings::SETTING_SUBTITLES_HADESBARS) : 0);
    const bool inBars = mode == BARS::Mode::IN_BAR;
    const bool inPicture = mode == BARS::Mode::IN_PICTURE;
    const bool on = inBars || inPicture;
    m_subtitleBarsOn = on;
    m_subtitlesInPicture = inPicture;
    // (Hades, 3.0: or the shape of the user's screen, which the film without its bars goes into)
    const bool shape = CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any();
    m_barsMeasure.SetPeriod(shape ? BARS::CBarsMeasureGLES::PERIOD_SHAPE : BARS::CBarsMeasureGLES::PERIOD);
    m_barsForPlayback = on || PROJECTOR::BarsWanted() || shape;
  }
  // The analyzer shares the measurement, never the subtitle setting. Drop its request
  // on the next picture without waiting for the settings poll or interrupting other users.
  bool measured = m_barsForPlayback || m_bitmapAreaWanted;
#ifdef HAVE_DVBRIDGE
  measured = measured || HADES_SCOPES::IsActive();
#endif
  if (measured != m_barsMeasured)
  {
    m_barsMeasured = measured;
    // SetPictureL5Bars has already started a fresh bitmap request and
    // may have taken the first frame's metadata in this same pass.
    if (!m_bitmapAreaWanted)
    {
      m_subtitleBars.Reset();
      m_subtitleBarsTop.Reset();
    }
    if (!measured)
      m_barsMeasure.Release();
  }
  if (!m_barsMeasured || m_textureTarget != GL_TEXTURE_2D || index < 0 || index >= NUM_BUFFERS)
    return;
  const CPictureBuffer& buf = m_buffers[index];
  const CYuvPlane& luma = buf.fields[FIELD_FULL][0];
  if (!luma.id || luma.pixpertex_x != 1 || luma.pixpertex_y != 1)
    return;
  // (the texture of a plane of more than 8 bits holds its codes as Kodi's shaders read them:
  // CConvertMatrix scales such a texture by 65535 / (2^bits - 1); limited range is black at 16/255)
  const float scale = buf.m_srcTextureBits > 8
                          ? 65535.0f / static_cast<float>((1 << buf.m_srcTextureBits) - 1)
                          : 1.0f;
  const float black = buf.m_srcFullRange ? 0.0f : 16.0f / 255.0f;
  KODI::SUBTITLES::BARS::Measure measure;
  KODI::SUBTITLES::BARS::Measure measureTop; // (Hades: the bar above the picture)
  if (m_barsMeasure.Tick(luma.id, luma.texwidth, luma.texheight, static_cast<int>(m_sourceWidth),
                         static_cast<int>(m_sourceHeight), scale, black, measure,
                         &measureTop))
  {
    const double seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
    m_subtitleBars.Measured(measure, seconds);
    m_subtitleBarsTop.Measured(measureTop, seconds);
  }
}

void CLinuxRendererGLES::LogPictureSettings(const VideoPicture& picture,
                                            bool nativeDV,
                                            bool dvAsHdr10,
                                            bool asSdr)
{
  // Hades: the settings that change the picture of this video from the film (settings/
  // PictureDefaults.h), said in kodi.log when it is set up, so that a diagnostic report has them at
  // its top; once for each kind of video and value of the line (a video set up again with the same
  // settings says nothing new). The renderer of the native output sends HDR10 and HLG videos as Dolby
  // Vision too (they are named so).
  namespace PIC = KODI::SETTINGS::PICTURE;
  std::string source;
  switch (picture.hdrType)
  {
    case StreamHdrType::HDR_TYPE_DOLBYVISION:
      source = "dolbyvision";
      break;
    case StreamHdrType::HDR_TYPE_HDR10:
      source = "hdr10";
      break;
    case StreamHdrType::HDR_TYPE_HDR10PLUS:
      source = "hdr10plus";
      break;
    case StreamHdrType::HDR_TYPE_HLG:
      source = "hlg";
      break;
    default:
      return;
  }
  // (Hades: an HDR picture mapped to SDR here names none; a setting that makes a video Dolby Vision
  // only where it did, as the player information says it: PIC::ScopeOf())
  std::string origin;
  bool automatic = true;
#ifdef HAVE_DVBRIDGE
  origin = DVBRIDGE::MadeDolbyVisionFromNow();
  automatic = DVBRIDGE::GetOutputChoice() == DVBRIDGE::OutputChoice::AUTOMATIC;
#endif
  const unsigned scope = PIC::ScopeOf(source,
                                      nativeDV    ? "native"
                                      : dvAsHdr10 ? "hdr10"
                                                  : "",
                                      nativeDV ? "dv"
                                      : asSdr  ? "sdr"
                                               : "",
                                      origin, automatic);
  if (!scope)
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // (Hades: with the values that the picture profile of the video gives some of them:
  // settings/HadesProfilesKodi.h)
  unsigned int video = 0;
#ifdef HAVE_DVBRIDGE
  video = picture.doviVideo ? picture.doviVideo : DVBRIDGE::VideoNumber();
#endif
  const std::vector<PIC::Changed> changed =
      PIC::ChangedFor(scope,
                      [&settings, video](const char* id) -> std::optional<PIC::Value>
                      {
                        const auto s = settings ? settings->GetSetting(id) : nullptr;
                        if (!s)
                          return std::nullopt;
                        return KODI::SETTINGS::PROFILES::EffectiveValueOf(*s, video);
                      });
  const std::string line = PIC::LogLine(PIC::KindName(scope), changed);
  static std::map<unsigned, std::string> said; // (the thread that configures the renderer)
  if (said[scope] == line)
    return;
  said[scope] = line;
  CLog::Log(changed.empty() ? LOGINFO : LOGWARNING, "{}", line);
}

AVColorPrimaries CLinuxRendererGLES::DrawnPrimaries() const
{
  // (Hades: an HDR picture mapped to SDR in a wide container, or an SDR video in the one asked for: drawn in that
  // container)
  if (m_sdrWide && (m_sdrWideMapped || m_sdrWidePlain) && !m_passthroughHDR)
    return KODI::UTILS::SDRWIDE::Primaries(
        static_cast<KODI::UTILS::SDRWIDE::Container>(m_sdrContainer));
  return m_passthroughHDR || m_sdrWide ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709;
}

bool CLinuxRendererGLES::SdrWideConfigure(const VideoPicture& picture,
                                          bool ordinary,
                                          bool wasOn,
                                          bool mapped,
                                          int mappedContainer,
                                          int plainContainer)
{
  namespace SDRWIDE = KODI::UTILS::SDRWIDE;
  bool setUp = true;
  m_sdrWide = false;
  m_sdrWideMapped = false;
  m_sdrWidePlain = false;
  m_sdrContainer = 0;
  if (mapped && mappedContainer != 0)
  {
    // Hades: an HDR picture mapped to SDR, in the container asked for (videoscreen.hadessdrhdrgamut)
    const auto container = static_cast<SDRWIDE::Container>(mappedContainer);
    const std::string why =
        CServiceBroker::GetWinSystem()->SetSdrWide(&picture, mappedContainer, true);
    m_sdrWide = why.empty();
    setUp = m_sdrWide;
    if (m_sdrWide)
    {
      m_sdrWideMapped = true;
      m_sdrContainer = mappedContainer;
      CLog::Log(LOGINFO,
                "SDR output gamut: this HDR video ({}x{}) mapped to SDR goes out in {}: mapped "
                "into it, the display told {}, and the GUI and the subtitles converted to {} over "
                "it (videoscreen.hadessdrhdrgamut)",
                picture.iWidth, picture.iHeight, SDRWIDE::ContainerName(container),
                SDRWIDE::ContainerName(container), SDRWIDE::ContainerName(container));
    }
    else
      CLog::Log(
          LOGWARNING,
          "SDR output gamut: this HDR video ({}x{}) mapped to SDR goes out in BT.709, as Kodi "
          "sends SDR, not in {}: {}",
          picture.iWidth, picture.iHeight, SDRWIDE::ContainerName(container), why);
  }
  else if (ordinary && plainContainer != 0 && SDRWIDE::PlainCandidate(picture.color_transfer))
  {
    // Hades: an SDR video, in the container asked for (videoscreen.hadessdrgamut): drawn into it by Kodi's shaders
    // (DrawnPrimaries()), its colours as they are; one of BT.2020 primaries as it is, whatever
    // videoscreen.hadessdrbt2020 says
    const auto container = static_cast<SDRWIDE::Container>(plainContainer);
    const std::string why =
        CServiceBroker::GetWinSystem()->SetSdrWide(&picture, plainContainer, true);
    m_sdrWide = why.empty();
    if (m_sdrWide)
    {
      m_sdrWidePlain = true;
      m_sdrContainer = plainContainer;
      CLog::Log(LOGINFO,
                "SDR output gamut: this SDR video ({}x{}, primaries {}) goes out in {}: its colours "
                "placed as they are inside it (ITU-R BT.2087), the display told {}, and the GUI and "
                "the subtitles converted to {} over it (videoscreen.hadessdrgamut)",
                picture.iWidth, picture.iHeight, av_color_primaries_name(picture.color_primaries)
                                                     ? av_color_primaries_name(picture.color_primaries)
                                                     : "unknown",
                SDRWIDE::ContainerName(container), SDRWIDE::ContainerName(container),
                SDRWIDE::ContainerName(container));
    }
    else
      CLog::Log(LOGINFO,
                "SDR output gamut: this SDR video ({}x{}) goes out in BT.709, as Kodi sends SDR, "
                "not in {}: {}",
                picture.iWidth, picture.iHeight, SDRWIDE::ContainerName(container), why);
  }
  else if (ordinary && SDRWIDE::Candidate(picture.color_primaries, picture.color_transfer))
  {
    const std::string why = CServiceBroker::GetWinSystem()->SetSdrWide(&picture);
    m_sdrWide = why.empty();
    if (m_sdrWide)
      CLog::Log(LOGINFO,
                "SDR in BT.2020: this video ({}x{}, SDR of BT.2020 primaries) goes out in BT.2020 "
                "as it is: drawn in its own primaries, the display told BT.2020, and the GUI and "
                "the subtitles converted to BT.2020 over it (ITU-R BT.2087)",
                picture.iWidth, picture.iHeight);
    else
      CLog::Log(LOGINFO,
                "SDR in BT.2020: this video ({}x{}, SDR of BT.2020 primaries) is drawn in BT.709, "
                "as Kodi draws it: {}",
                picture.iWidth, picture.iHeight, why);
  }
  // the composite of the configuration before ends, where this one does not take it over
  if (wasOn && !m_sdrWide && !m_hdrFboActive)
    CServiceBroker::GetWinSystem()->SetSdrWide(nullptr);
  return setUp;
}

void CLinuxRendererGLES::SdrWideEnd(const char* why, AVColorSpace colSpace)
{
  // (Hades: the container it was in: BT.2020, or that of an HDR picture mapped to SDR)
  const char* const container =
      m_sdrWideMapped || m_sdrWidePlain
          ? KODI::UTILS::SDRWIDE::ContainerName(
                static_cast<KODI::UTILS::SDRWIDE::Container>(m_sdrContainer))
          : "BT.2020";
  m_sdrWide = false;
  m_sdrWideMapped = false;
  m_sdrWidePlain = false;
  m_sdrContainer = 0;
  m_reloadShaders = true;
  CServiceBroker::GetWinSystem()->SetSdrWide(nullptr);
  VideoPicture drawn{};
  drawn.color_space = KODI::UTILS::DrawnColorSpace(colSpace, m_passthroughHDR);
  drawn.iWidth = m_sourceWidth;
  drawn.iHeight = m_sourceHeight;
  CServiceBroker::GetWinSystem()->SetColorimetry(&drawn);
  CLog::Log(LOGWARNING,
            "SDR in {}: {}: the video is drawn in BT.709 from the next frame, and the display "
            "is told so",
            container, why);
}

bool CLinuxRendererGLES::ConfigChanged(const VideoPicture &picture)
{
#ifdef HAVE_DVBRIDGE
  if (DVBridgeConfigChanged(picture))
    return true;
#endif
  if (picture.videoBuffer->GetFormat() != m_format)
  {
    return true;
  }

  return false;
}

bool CLinuxRendererGLES::SupportsLiveHDRMetadata() const
{
#ifdef HAVE_DVBRIDGE
  // Hades: only a picture that goes out as it is (DrawFrame()). Native Dolby Vision, HDR over the
  // tunnel, and what the bridge rebuilds or maps are set up from the mastering display.
  if (m_dvRequested || m_dvConvert || m_plainMap)
    return false;
#endif
  return m_passthroughHDR && CServiceBroker::GetWinSystem()->SupportsLiveHDRMetadata();
}

#ifdef HAVE_DVBRIDGE
bool CLinuxRendererGLES::WantsDVBridge(const VideoPicture& picture) const
{
  const bool asked =
      KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::DVBridgeRequested(&picture);
  m_dvAsked = asked;
  return asked && CanRenderDVBridge(picture);
}

bool CLinuxRendererGLES::DVBridgeConfigChanged(const VideoPicture& picture) const
{
  // Native output follows what the pictures ask for and what this renderer can draw now. It
  // starts with a picture that asks for it: the first pictures may come without their RPU, or
  // the output may switch to a transport mode after the renderer was configured. It ends when
  // the output mode, the geometry (zoom, stretch, shift) or a disable after a failure no longer
  // allows it; that is not a failure, and native output starts again when they allow it. A
  // picture without Dolby Vision metadata is only not drawn and does not end it: the decoder
  // moves a stream whose metadata stays missing to the ordinary output by changing its hdrType.
  // The conditions change only with the mode, the view settings or a failure (which disables
  // native output until a later video: nothing enables it again during a video), so this cannot
  // alternate from picture to picture.
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // The output was restored after an earlier failure, over the output state that this renderer
  // had set (HDR signalling, GUI compositing, output depth): it is configured again.
  if (window && window->DVOutputRestores() != m_dvOutputRestores)
    return true;
  // Hades: output as HDR10 of the reconstructed picture starts or ends with this picture, by
  // what changes only with the display, the settings, the view or a failure (not with a picture
  // that comes without metadata, which is only not reconstructed); and once more when the
  // renderer was configured with a picture without metadata and one with it comes, for the
  // static metadata of the output.
  // (Hades: and when what it is reconstructed for, HDR10 or SDR, is not what the renderer was
  // configured for: a stream opened again for another output)
  // (Hades: and when an HDR picture that is not reconstructed starts or stops being mapped to SDR
  // by the bridge: the method of the video, the output, or a failure)
  if (!m_dvRequested)
    return WantsDVBridge(picture) || WantsDVConversion(picture) != m_dvConvert ||
           // The same pass can produce SDR or adapted HDR10. Its target
           // selects both the mapping and the signal sent to the display.
           (!m_dvConvert &&
            (m_plainMap && !m_plainAdapt
                 ? !WantsPlainMapping(picture)
                 : WantsPlainMapping(picture) || WantsHdr10Adapt(picture) != m_plainMap)) ||
           (m_dvConvert && picture.doviConvertSdr != m_dvConvertSdr) ||
           (m_dvConvert && !m_dvConvertDescribed && picture.doviMetadata.Data() != nullptr) ||
           // (Hades: and when the knee of the BT.2390 curve of a mapping to SDR is no longer the
           // one the method of the video asks for: the method changed while it plays)
           (((m_dvConvert && m_dvConvertSdr) || (m_plainMap && !m_plainAdapt)) &&
            LibplaceboKneeWanted() != m_dvLibplaceboKnee) ||
           // (Hades: and when the picture starts or stops being drawn with an upscaler, or with
           // another one: the settings, the place on the screen, or a failure; WantsUpscale(),
           // WantsMappedUpscale())
           WantsUpscale(picture) != m_upscaleAsked ||
           UpscaleMethod(picture) != m_upscaleMethodAsked ||
           ((m_plainMap || m_dvConvert) && WantsMappedUpscale(picture) != m_upscaleMappedAsked) ||
           // (Hades: and when an SDR picture starts or stops going out in Dolby Vision with the menus: they
           // start, end, or carry it; videoscreen.hadesdvsdrvideo)
           (window && window->SdrInDVMenus(picture)) != m_sdrInMenus ||
           // (Hades: and when it is no longer to go out in HDR10, or is now that the menus in Dolby Vision do not
           // carry it: videoscreen.hadessdrashdr10, decided once a video but for a failure)
           (window && !m_sdrInMenus &&
            window->SdrAsHdr10Wanted(picture, m_upscaleConfigFps.load(std::memory_order_relaxed))) != m_sdrAsHdr10;
  // Hades: and when the first picture comes for which the user chose another output for the
  // video (VideoPicture::doviNoNative: the video stream was opened again for it)
  // Hades: HDR over the tunnel ends when the verdict of its rule is no (a failure, the setting, the
  // mode)
  if (m_hdr10Tunnel)
  {
    // (the decision keeps what it asked of the display: it is not a change of the window system's
    // state
    // that this question makes)
    auto* decider = const_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(window);
    return !decider || !decider->Hdr10TunnelWanted(picture) || !CanRenderDVBridge(picture);
  }
  // (Hades, 2.0: a change of the upscaler settings is none of these: it is handed over while the output stays as it
  // is, FollowNativeUpscaler(); a configuration again would end the native output and begin it again)
  return !window || !window->SupportsNativeDVOutput() || picture.doviNoNative ||
         !CanRenderDVBridge(picture);
}

bool CLinuxRendererGLES::WantsDVConversion(const VideoPicture& picture) const
{
  // The picture first: one of a stream that is not reconstructed (any video that is not Dolby
  // Vision, among others) does not come to the question of native output, which it never came
  // to before.
  if (!DVBRIDGE::WantsConversion(&picture, m_videoSettings.m_ToneMapMethod) ||
      !CanConvertDV(picture))
    return false;
  // Not a picture that is drawn natively, nor one that would be if it had its metadata (the
  // first pictures of a stream may come without it): in an output mode in which native output
  // is to be had, nothing is sent as HDR10 on the way to it. (In another mode it is: a video
  // that starts in a window, or with a GUI that is not 3840x2160, is HDR10 until the mode for
  // native output comes, as the base layer of any other stream is shown until then.)
  const auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // (never natively when the user chose another output for the video: VideoPicture::doviNoNative)
  return window && !(window->SupportsNativeDVOutput() && !picture.doviNoNative &&
                     CanRenderDVBridge(picture));
}

bool CLinuxRendererGLES::LibplaceboKneeWanted() const
{
  return m_videoSettings.m_ToneMapMethod == VS_TONEMAPMETHOD_BT2390_LIBPLACEBO;
}

bool CLinuxRendererGLES::WantsPlainMapping(const VideoPicture& picture) const
{
  // (not a picture that is reconstructed: WantsDVConversion())
  return DVBRIDGE::WantsPlainMapping(&picture, m_videoSettings.m_ToneMapMethod) &&
         CanConvertDV(picture) && !WantsDVConversion(picture);
}

bool CLinuxRendererGLES::WantsHdr10Adapt(const VideoPicture& picture) const
{
  // (not a picture that is reconstructed, nor one mapped to SDR)
  return DVBRIDGE::WantsHdr10Adapt(&picture) && CanConvertDV(picture) &&
         !WantsDVConversion(picture) && !WantsPlainMapping(picture);
}

bool CLinuxRendererGLES::DVConversionShowsBase(int idx) const
{
  const CPictureBuffer& buf = m_buffers[idx];
  return DVBRIDGE::ConversionShowsBase(buf.doviBaseIsPicture,
                                       buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084,
                                       buf.m_srcPrimaries == AVCOL_PRI_BT2020, m_dvConvertMapped,
                                       m_dvConvertBaseMapped);
}

std::string CLinuxRendererGLES::DVConversionFailure(bool field) const
{
  if (field)
    return DVBRIDGE::RendererFailureReason(true, "");
  std::string why = "its pictures could not be reconstructed";
  std::string last = m_dvConvertWhy ? m_dvConvertWhy : "";
  if (last.empty())
    if (const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      last = window->DVConversionWhy();
  if (!last.empty())
    why += " (" + last + ")";
  return why;
}
#endif

#ifdef HAVE_DVBRIDGE
// Hades: DVGeometry() and ManageRenderArea() were CRendererVAAPIGLES's; they are the same for a
// picture that the processor decoded, which this renderer draws natively from its own planes
// (DVCpuPicture()).
bool CLinuxRendererGLES::DVGeometry(dvbridge_geometry& geometry) const
{
  // Native output draws the whole picture, at its own aspect ratio, inside the 3840x2160
  // raster. Hades: zoom (a cropped source), stretching, pixels that are not square or a shift out
  // of the raster draw the part of the picture that Kodi shows where Kodi draws it, natively too
  // (a view in the geometry: DVBRIDGE::ViewGeometry()); they kept the ordinary output.
  // Hades: in a window of 1920x1080 that native output may go out in, that is the raster.
  const DVBRIDGE::RasterSize raster = DVBRIDGE::RasterNow();
  if (m_sourceWidth == 0 || m_sourceHeight == 0 ||
      !DVBRIDGE::SourceFitsRaster(static_cast<int>(m_sourceWidth),
                                  static_cast<int>(m_sourceHeight)))
    return false;
  const double aspect = static_cast<double>(m_sourceHeight) / m_sourceWidth;
  if (m_sourceRect.x1 != 0 || m_sourceRect.y1 != 0 || m_sourceRect.Width() != m_sourceWidth ||
      m_sourceRect.Height() != m_sourceHeight || m_destRect.x1 < -0.5f || m_destRect.y1 < -0.5f ||
      m_destRect.x2 > raster.width + 0.5f || m_destRect.y2 > raster.height + 0.5f ||
      std::abs(static_cast<double>(m_destRect.Width()) * aspect -
               static_cast<double>(m_destRect.Height())) > 1.5)
    return DVBRIDGE::ViewGeometry(static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight),
                                  m_sourceRect.x1, m_sourceRect.y1, m_sourceRect.x2,
                                  m_sourceRect.y2, m_destRect.x1, m_destRect.y1, m_destRect.x2,
                                  m_destRect.y2, geometry, raster.width, raster.height);
  // The 4:2:2 transport needs an even horizontal position and width (for example a 3586-pixel
  // wide picture pillarboxed at x = 127): move each side inwards to an even column, at most one
  // pixel, and take the height from that width, centred where Kodi placed the picture.
  const int left =
      std::clamp(2 * static_cast<int>(std::ceil(m_destRect.x1 / 2.0f - 0.01f)), 0, raster.width);
  const int right =
      std::clamp(2 * static_cast<int>(std::floor(m_destRect.x2 / 2.0f + 0.01f)), 0, raster.width);
  const int width = right - left;
  if (width <= 0)
    return false;
  const int height = std::min(raster.height, static_cast<int>(std::lround(width * aspect)));
  if (height <= 0)
    return false;
  const int top =
      std::clamp(static_cast<int>(std::lround(
                     static_cast<double>(m_destRect.y1 + m_destRect.y2) / 2.0 - height / 2.0)),
                 0, raster.height - height);
  // (no view: the whole picture, as before)
  geometry = {
      static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight), left, top, width, height,
      {0.0f, 0.0f, 0.0f, 0.0f}};
  return true;
}

bool CLinuxRendererGLES::SmallerNotSmooth() const
{
  const auto* window =
      dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->DVSmallerNotSmooth();
}

void CLinuxRendererGLES::ManageRenderArea()
{
  CBaseRenderer::ManageRenderArea();
  dvbridge_geometry geometry{};
  // Hades: never while the window is split between the eyes (KODI::UTILS::STEREO3D::NativeOutputTakes()):
  // native Dolby Vision and HDR over the tunnel end, and start again when it is not (DVBridgeConfigChanged())
  const bool split = !KODI::UTILS::STEREO3D::NativeOutputTakes(
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode());
  m_dvGeometryUsable = !split && DVGeometry(geometry);
  // Hades: for the upscalers (WantsUpscale(), on the player thread): the size the picture is drawn at, the largest of
  // those drawn lately (2.0: a skin can draw the video at two sizes in a frame, KODI::UPSCALER::CDrawnSize)
  m_upscaleDrawn.Drawn(m_destRect.Width(), m_destRect.Height(),
                       std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count());
  m_upscaleDestWidth = m_upscaleDrawn.Width();
  m_upscaleDestHeight = m_upscaleDrawn.Height();
  // Hades: for the player information, when it is a view setting of the user (zoom, stretch,
  // shift) that keeps a picture that asks for native Dolby Vision output on the ordinary
  // output. Not when the geometry is not usable with the view as it comes (a stream whose
  // pixels are not square), and not for a rotation, which may be the stream's own.
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
  {
    const CDisplaySettings& view = CDisplaySettings::GetInstance();
    const bool changed = view.GetZoomAmount() != 1.0f || view.GetVerticalShift() != 0.0f ||
                         view.GetPixelRatio() != 1.0f || view.IsNonLinearStretched();
    window->SetDVBridgeViewKeepsOrdinary(m_dvAsked && !m_dvGeometryUsable && changed);
    // (Hades: ... and when it is the window split between the eyes)
    window->SetDVBridgeSplitKeepsOrdinary(m_dvAsked && split);
  }
}

const char* CLinuxRendererGLES::DVCpuWhyNot(const VideoPicture& picture) const
{
  if (!picture.doviFromCpu || !picture.videoBuffer)
    return "";
  // The planes that CreatePlanarYUVTexture() makes for 10-bit 4:2:0: three GL_R16 textures of the
  // sizes of the picture's planes (the luma, then each chroma plane at half of them), into which
  // UploadPlanarYUVTexture() copies the decoder's samples as they are (the 10 bits at the bottom).
  // dvbridge_gl_frame_import() takes that as DVBRIDGE_YUV420P10, a chroma plane of (width + 1) / 2
  // samples: the renderer makes width / 2, so the picture is of even sizes. 3840x2160 at most, as
  // for a VAAPI surface.
  if (picture.videoBuffer->GetFormat() != AV_PIX_FMT_YUV420P10)
    return "its pixel format is not 10-bit 4:2:0";
  // (Hades: a picture of a 3D video whose views lie side by side or one above the other is drawn a view at a time:
  // each view within that size, KODI::UTILS::STEREO3D::ViewsFit())
  const auto packing = KODI::UTILS::STEREO3D::PackingOf(picture.stereoMode);
  if (picture.iWidth < 2 || picture.iHeight < 2 ||
      (!DVBRIDGE::SourceFitsRaster(static_cast<int>(picture.iWidth),
                                   static_cast<int>(picture.iHeight)) &&
       !KODI::UTILS::STEREO3D::ViewsFit(packing, static_cast<int>(picture.iWidth),
                                        static_cast<int>(picture.iHeight),
                                        DVBRIDGE::SOURCE_MAX_WIDTH, DVBRIDGE::SOURCE_MAX_HEIGHT)))
    return packing == KODI::UTILS::STEREO3D::Packing::NONE
               ? "it is larger than 4096x2304"
               : "it is larger than 4096x2304, and so are its views (or they are of odd sizes)";
  if (picture.iWidth % 2 || picture.iHeight % 2)
    return "it is of an odd width or height";
  if (m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return "it is rotated";
#if !defined(GL_R16_EXT)
  return "this build has no 16-bit textures (GL_R16_EXT)";
#else
  return nullptr;
#endif
}

bool CLinuxRendererGLES::CanRenderDVBridge(const VideoPicture& picture) const
{
  // Called on the player thread: the geometry itself is computed by the render thread.
  return DVCpuPicture(picture) && m_dvGeometryUsable;
}

bool CLinuxRendererGLES::CanConvertDV(const VideoPicture& picture) const
{
  // (the place and size on the screen are free, as for a VAAPI surface:
  // CRendererVAAPIGLES::CanConvertDV())
  return DVCpuPicture(picture);
}

bool CLinuxRendererGLES::DVCpuPlanes(int idx, dvbridge_gl_plane planes[3])
{
  if (idx < 0 || idx >= NUM_BUFFERS || !m_buffers[idx].doviFromCpu ||
      m_format != AV_PIX_FMT_YUV420P10 || m_textureTarget != GL_TEXTURE_2D ||
      m_renderOrientation != 0 || !UploadTexture(idx))
    return false;
  const CPictureBuffer& buffer = m_buffers[idx];
  if (buffer.image.bpp != 2)
    return false;
  for (int p = 0; p < 3; ++p)
  {
    const CYuvPlane& plane = buffer.fields[FIELD_FULL][p];
    if (!plane.id)
      return false;
    planes[p] = {plane.id, static_cast<int>(plane.texwidth), static_cast<int>(plane.texheight)};
  }
  return true;
}

bool CLinuxRendererGLES::DVCpuRejected(const char* stage)
{
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                       .count();
  if (m_dvCpuRejected.Record(now))
    CLog::Log(LOGERROR,
              "DVBridge: a picture that the processor decoded is not usable stage={} failures={} "
              "format={} source={}x{} orientation={}",
              stage, m_dvCpuRejected.Count(),
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format), m_sourceWidth,
              m_sourceHeight, m_renderOrientation);
  return false;
}

bool CLinuxRendererGLES::RenderDVBridge(int idx)
{
  // Hades: a picture that the processor decoded (the base renderer has no other that the bridge
  // takes), drawn as CRendererVAAPIGLES::RenderDVBridge() draws a VAAPI surface: its three planes
  // in place of the two of P010
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return DVCpuRejected("window");
  auto& buffer = m_buffers[idx];
  if (!buffer.doviMetadata.Data() || buffer.doviPts == DVD_NOPTS_VALUE)
    return DVCpuRejected("dolby-vision-metadata");
  CDVBridgeGLES::Layer layer{};
  if (!DVCpuPlanes(idx, layer.planes))
    return DVCpuRejected("planes");
  layer.layout = DVBRIDGE_YUV420P10;
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.baseTransfer = buffer.doviBaseTransfer;
  layer.video = buffer.doviVideo;
  layer.pts = buffer.doviPts;
  layer.duration = buffer.doviDuration;
  // Hades: the picture's own HDR10+ metadata, where its Dolby Vision is made from them (Low-Latency)
  DVHdr10Plus(idx, layer.hdr10plus);
  // Hades: Dolby Vision metadata that Hades made (from HDR10+, or measured), not an RPU of the video
  layer.ownMetadata = buffer.doviFromHdr10Plus || buffer.doviMeasured;
  layer.fit = NativeFit();
  dvbridge_geometry geometry{};
  if (!DVGeometry(geometry))
    return DVCpuRejected("geometry");
  const bool prepared = window->RenderDVBridge(
      layer, buffer.doviEnhancement.get(), buffer.doviMetadata, geometry, buffer.doviSerial,
      buffer.doviLayerNotDecoded, buffer.doviMeasured, buffer.doviHdr10Plus);
  if (prepared && m_dvCpuRejected.Count())
    m_dvCpuRejected.Reset();
  return prepared;
}

int CLinuxRendererGLES::RenderDVConversion(int idx)
{
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  CDVBridgeGLES::Layer layer{};
  if (!window || !DVCpuPlanes(idx, layer.planes))
  {
    m_dvConvertWhy = "its decoded picture could not be given to the bridge";
    return -1;
  }
  auto& buffer = m_buffers[idx];
  layer.layout = DVBRIDGE_YUV420P10;
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.baseTransfer = buffer.doviBaseTransfer;
  layer.video = buffer.doviVideo;
  // (Hades: a picture of a 3D video, drawn a view at a time)
  layer.stereo = StereoPacking();
  // A picture without a time has no enhancement picture either (they are paired by it)
  const bool timed = buffer.doviPts != DVD_NOPTS_VALUE;
  layer.pts = timed ? buffer.doviPts : 0.0;
  return window->RenderDVConversion(layer, timed ? buffer.doviEnhancement.get() : nullptr,
                                    buffer.doviMetadata, m_sourceRect, m_destRect,
                                    buffer.doviSerial, timed && buffer.doviLayerNotDecoded,
                                    buffer.doviEpoch, DVConversionShowsBase(idx), timed);
}

int CLinuxRendererGLES::RenderPlainMapping(int idx)
{
  // Hades: the base layer of such a picture mapped to SDR where it cannot be reconstructed
  // (m_dvConvertBaseMapped), as CRendererVAAPIGLES::RenderPlainMapping() maps a VAAPI surface.
  // Nothing else of the processor's goes this way: the pictures of a video that is not Dolby Vision
  // are drawn as Kodi draws them.
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  CDVBridgeGLES::Layer layer{};
  if (!window || !DVCpuPlanes(idx, layer.planes))
    return -1;
  const auto& buffer = m_buffers[idx];
  layer.layout = DVBRIDGE_YUV420P10;
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.video = buffer.doviVideo;
  // (Hades: a picture of a 3D video, drawn a view at a time)
  layer.stereo = StereoPacking();
  // ... and its colour: its transfer, range and HDR10 metadata (0 where not known)
  dvbridge_plain plain{};
  plain.hlg = buffer.m_srcColTransfer == AVCOL_TRC_ARIB_STD_B67;
  plain.full_range = buffer.m_srcFullRange;
  if (buffer.hasDisplayMetadata && buffer.displayMetadata.has_luminance &&
      buffer.displayMetadata.max_luminance.den && buffer.displayMetadata.min_luminance.den)
  {
    plain.max_luma = static_cast<float>(av_q2d(buffer.displayMetadata.max_luminance));
    plain.min_luma = static_cast<float>(av_q2d(buffer.displayMetadata.min_luminance));
  }
  if (buffer.hasLightMetadata)
  {
    plain.max_cll = static_cast<float>(buffer.lightMetadata.MaxCLL);
    plain.max_fall = static_cast<float>(buffer.lightMetadata.MaxFALL);
  }
  // Hades: ... and its HDR10+ metadata, which guide the mapping where it has them
  PlainHdr10Plus(buffer.hdr10PlusDynamic, buffer.m_srcColTransfer, plain);
  return window->RenderPlainMapping(layer, plain, m_sourceRect, m_destRect, buffer.doviSerial);
}

void CLinuxRendererGLES::PlainHdr10Plus(const std::shared_ptr<const AVDynamicHDRPlus>& metadata,
                                        AVColorTransferCharacteristic transfer,
                                        dvbridge_plain& plain,
                                        const char** curveWhy)
{
  plain.hdr10plus = {};
  if (curveWhy)
    *curveWhy = nullptr;
  // (a PQ picture only: HDR10+ is of SMPTE ST 2084)
  if (!metadata || transfer != AVCOL_TRC_SMPTE2084)
    return;
  dvbridge_hdr10plus_plain(metadata.get(), &plain.hdr10plus, nullptr, curveWhy);
}

void CLinuxRendererGLES::DVHdr10Plus(int idx, dvbridge_plain_hdr10plus& out) const
{
  out = {};
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;
  const CPictureBuffer& buffer = m_buffers[idx];
  // (the metadata of each picture as the decoder holds them: its own, or those of the last one over a gap of a
  // few pictures without, CMetadataHold)
  const AVDynamicHDRPlus* metadata = KODI::UTILS::HDR10PLUS::ForDolbyVision(
      buffer.doviFromHdr10Plus, buffer.m_srcColTransfer, buffer.hdr10PlusDynamic.get());
  if (metadata)
    dvbridge_hdr10plus_plain(metadata, &out, nullptr, nullptr);
}

void CLinuxRendererGLES::TellHdr10Plus(int index)
{
  namespace H = KODI::UTILS::HDR10PLUS;
  if (m_hdr10PlusTold || index < 0 || index >= NUM_BUFFERS)
    return;
  const CPictureBuffer& buffer = m_buffers[index];
  if (!buffer.hdr10PlusDynamic || buffer.m_srcColTransfer != AVCOL_TRC_SMPTE2084)
    return;
  const H::Curve curve = H::CurveOf(*buffer.hdr10PlusDynamic);
  // (the first picture that carries a curve, or the display its metadata are for)
  if (!curve.curve && !(curve.target > 0))
    return;
  const char* refused = nullptr;
  H::CurveWay way;
  if (m_plainMap)
  {
    dvbridge_plain plain{};
    PlainHdr10Plus(buffer.hdr10PlusDynamic, buffer.m_srcColTransfer, plain, &refused);
    // (no statistics at all: the static metadata map it; the curve is not used either)
    if (!plain.hdr10plus.present && curve.curve)
      refused = "its HDR10+ statistics give no scene to map from";
    way = H::CurveWay::MAPPED;
  }
  else if (m_dvRequested && !m_hdr10Tunnel)
  {
    // (Dolby Vision of its own, with HDR10+ beside it: its HDR10+ are left aside, said elsewhere)
    if (!buffer.doviFromHdr10Plus)
    {
      m_hdr10PlusTold = true;
      return;
    }
    way = H::CurveWay::DOLBY_VISION;
    // Hades: in Low-Latency Hades maps the picture: by the curve, where the bridge takes it (DVHdr10Plus())
    if (m_dvLowLatency)
    {
      dvbridge_plain plain{};
      PlainHdr10Plus(buffer.hdr10PlusDynamic, buffer.m_srcColTransfer, plain, &refused);
      if (!plain.hdr10plus.present && curve.curve)
        refused = "its HDR10+ statistics give no scene to map from";
      way = H::CurveWay::LOW_LATENCY;
    }
  }
  else if (m_dvConvert)
  {
    m_hdr10PlusTold = true; // (a picture rebuilt from its own Dolby Vision)
    return;
  }
  else if (m_passthroughHDR)
  {
    // (SetHDR10Plus() queued this frame's InfoFrame, or for a tunnel the last flip carried one.
    // It may hold the first ones while the mode of the video goes out: not sent is said only after a
    // second of frames that queued none)
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (buffer.hdrFrame.plus && window && window->Hdr10PlusInfoFrameQueued())
      way = H::CurveWay::INFOFRAME;
    else if (buffer.hdrFrame.plus && ++m_hdr10PlusUnqueued < 24)
      return;
    else
      way = H::CurveWay::STATIC_ONLY;
  }
  else
    way = H::CurveWay::KODI_SDR;
  m_hdr10PlusTold = true;
  const std::string text = H::CurveTold(curve, way, refused);
  if (!text.empty())
    CLog::Log(LOGINFO, "{}", text);
}

// Hades: the upscalers (UpscalerChoice.h, dvbridge_upscale.h)
int CLinuxRendererGLES::UpscaleMethod(const VideoPicture& picture, KODI::UPSCALER::From* from) const
{
  namespace U = KODI::UPSCALER;
  return U::Choose(UpscaleSettings(VideoOf(picture)), static_cast<int>(picture.iWidth), static_cast<int>(picture.iHeight),
                   U::PlayingAnimation().load(std::memory_order_relaxed), UpscaleFps(), from);
}

KODI::UPSCALER::Settings CLinuxRendererGLES::UpscaleSettings(unsigned int video) const
{
  // (no settings: all off, as by default)
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return {};
  return KODI::UPSCALER::SettingsBy(
      [&](const char* id)
      {
        const auto profile = KODI::SETTINGS::PROFILES::Override(id, video);
        return profile ? *profile : settings->GetInt(id);
      });
}

float CLinuxRendererGLES::UpscaleFps() const
{
  // (the rate that the render manager gives later, or the one of Configure() until it does)
  return m_fps > 0.0f ? m_fps : m_upscaleConfigFps.load(std::memory_order_relaxed);
}

bool CLinuxRendererGLES::WantsUpscale(const VideoPicture& picture, const char** why) const
{
  if (why)
    *why = nullptr;
  if (UpscaleMethod(picture) == KODI::UPSCALER::OFF)
    return false;
  const auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const char* no = nullptr;
  // (the first of these that holds is the reason given)
  if (!window || !window->UpscalerUsable())
    no = "it failed or was too slow earlier in this video";
  else if (WantsDVBridge(picture))
    no = "the picture goes out as native Dolby Vision, which is rebuilt as the specification says";
  // (Hades: an SDR picture that goes out in Dolby Vision with the menus is drawn under their GUI; the upscaler
  // draws into the window only)
  else if (window->SdrInDVMenus(picture))
    no = "the SDR picture goes out in Dolby Vision with the menus, drawn under their GUI";
  else if (WantsDVConversion(picture) || WantsPlainMapping(picture) || WantsHdr10Adapt(picture))
    no = nullptr; // (rebuilt or mapped by the bridge, which draws it with the upscaler: not this way,
                  // WantsMappedUpscale())
  else if (!KODI::UPSCALER::ShadersRun(UpscaleMethod(picture), static_cast<float>(picture.iWidth),
                                       static_cast<float>(picture.iHeight), m_upscaleDestWidth,
                                       m_upscaleDestHeight))
    no = KODI::UPSCALER::NOT_LARGE_ENOUGH;
  else if (picture.iFlags & DVP_FLAG_INTERLACED)
    no = "the picture is interlaced";
  else if (!picture.stereoMode.empty() && picture.stereoMode != "mono")
    no = "the picture is 3D";
  else if (m_videoSettings.m_Brightness != 50.0f || m_videoSettings.m_Contrast != 50.0f)
    no = "Kodi's brightness or contrast of the video is not at its middle";
  else if (!CanUpscale(picture))
    no =
        "this renderer cannot give the bridge the planes of this picture (a 4:2:2 or 4:4:4 one, an "
        "8-bit one without OpenGL ES 3, or a rotated one)";
  else
    return !(WantsPlainMapping(picture) || WantsHdr10Adapt(picture));
  if (why)
    *why = no;
  return false;
}

bool CLinuxRendererGLES::WantsMappedUpscale(const VideoPicture& picture, const char** why) const
{
  if (why)
    *why = nullptr;
  const int method = UpscaleMethod(picture);
  if (method == KODI::UPSCALER::OFF)
    return false;
  const auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const char* no = nullptr;
  if (!window || !window->UpscalerUsable())
    no = "it failed or was too slow earlier in this video";
  // Hades: Dolby Vision rebuilt as HDR10 or SDR: its shaders read the luma composed by the composer of
  // ETSI GS CCM 001; libplacebo's reshaping composes it after the stage where they read it, from the
  // luma of the base layer (the bridge would not show such a picture: dvbridge_render_set_upscaler())
  else if (WantsDVConversion(picture) && !window->ConversionComposesCCM())
    no = "the picture is Dolby Vision composed by libplacebo's reshaping (the setting of the "
         "composer), after the stage where the upscaler's shaders read its luma";
  // Hades: ... and only with the upscalers that, measured, took its pictures no further from the
  // original than the bridge's own scaling (dvbridge_upscale_for_dolby_vision())
  else if (WantsDVConversion(picture) && !dvbridge_upscale_for_dolby_vision(method))
    no = "measured on Dolby Vision pictures, it takes Dolby Vision further from the original than "
         "the bridge's own scaling (for Dolby Vision: RAVU lite, FSRCNNX x2 16-0-4-1 or ArtCNN "
         "C4F16)";
  // Hades: ... and, for a video that counts as animation, only the one that took Dolby Vision animation nearer
  // on average and no visibly further in any picture measured (dvbridge_upscale_for_dolby_vision_animation():
  // FSRCNNX x2 16-0-4-1)
  else if (WantsDVConversion(picture) &&
           KODI::UPSCALER::PlayingAnimation().load(std::memory_order_relaxed) &&
           !dvbridge_upscale_for_dolby_vision_animation(method))
    no = "measured on Dolby Vision animation, it takes some pictures further from the original than the "
         "bridge's own scaling (for Dolby Vision animation: FSRCNNX x2 16-0-4-1)";
  else if (!KODI::UPSCALER::ShadersRun(method, static_cast<float>(picture.iWidth),
                                       static_cast<float>(picture.iHeight), m_upscaleDestWidth,
                                       m_upscaleDestHeight))
    no = KODI::UPSCALER::NOT_LARGE_ENOUGH;
  else
    return true;
  if (why)
    *why = no;
  return false;
}

bool CLinuxRendererGLES::WantsNativeUpscale(const VideoPicture& picture, const char** why, int method) const
{
  if (why)
    *why = nullptr;
  if (method == KODI::UPSCALER::OFF)
    return false;
  const auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const char* no = nullptr;
  if (!window || !window->UpscalerUsable())
    no = "it failed or was too slow earlier in this video";
  // (HDR over the tunnel of Dolby Vision is mapped by the display, and the bridge draws it at its place
  // without an upscaler)
  else if (m_hdr10Tunnel)
    no = "the picture is HDR sent over the tunnel of Dolby Vision";
  // Hades: only the upscalers that, measured, took Dolby Vision no further from the original than the bridge's
  // own scaling (dvbridge_upscale_for_dolby_vision(); for native output, in the composer's representation
  // as the display decodes it)
  else if (!dvbridge_upscale_for_dolby_vision(method))
    no = "measured on Dolby Vision pictures, it takes Dolby Vision further from the original than "
         "the bridge's own scaling (for Dolby Vision: RAVU lite, FSRCNNX x2 16-0-4-1 or ArtCNN "
         "C4F16)";
  // Hades: ... and, for a video that counts as animation, only the one that took Dolby Vision animation nearer
  // on average and no visibly further in any picture measured (dvbridge_upscale_for_dolby_vision_animation():
  // FSRCNNX x2 16-0-4-1)
  else if (KODI::UPSCALER::PlayingAnimation().load(std::memory_order_relaxed) &&
           !dvbridge_upscale_for_dolby_vision_animation(method))
    no = "measured on Dolby Vision animation, it takes some pictures further from the original than the "
         "bridge's own scaling (for Dolby Vision animation: FSRCNNX x2 16-0-4-1)";
  else if (!picture.stereoMode.empty() && picture.stereoMode != "mono")
    no = "the picture is 3D";
  else
    return true;
  if (why)
    *why = no;
  return false;
}

bool CLinuxRendererGLES::WantsNativeUpscale(const VideoPicture& picture, const char** why) const
{
  return WantsNativeUpscale(picture, why, UpscaleMethod(picture));
}

void CLinuxRendererGLES::FollowNativeUpscaler()
{
  namespace U = KODI::UPSCALER;
  const U::Settings now = UpscaleSettings(VideoOf(m_upscalePicture));
  U::From from = U::From::HD;
  const int method = U::ChangedForVideo(
      m_upscaleSettingsAsked, m_upscaleMethodAsked.load(std::memory_order_relaxed), now,
      static_cast<int>(m_upscalePicture.iWidth), static_cast<int>(m_upscalePicture.iHeight),
      U::PlayingAnimation().load(std::memory_order_relaxed), UpscaleFps(), &from);
  m_upscaleSettingsAsked = now;
  if (method < 0)
    return;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return;
  const char* why = nullptr;
  const bool up = WantsNativeUpscale(m_upscalePicture, &why, method);
  CLog::Log(LOGINFO, "Upscaler: the settings changed while this video goes out natively: the upscaler that they "
                     "give it is handed over for its next picture, the output as it is");
  m_upscaleMethodAsked = method;
  // (as Configure() hands it over: HDR over the tunnel takes none, WantsNativeUpscale())
  window->TakeUpscaler(up ? method : U::OFF, method, from, m_upscalePicture, false, false, why, !m_hdr10Tunnel,
                       true);
}

bool CLinuxRendererGLES::CanUpscale(const VideoPicture& picture) const
{
  // the three planes that the renderer uploads for a 10-bit 4:2:0 picture of the processor, as for
  // Dolby Vision of the processor (DVCpuWhyNot(), without asking that it is Dolby Vision); Hades: or
  // for an 8-bit one, in GL_R8 textures (CreatePlanarYUVTexture(): libplacebo cannot take GL_LUMINANCE
  // and GL_ALPHA), which is every 8-bit video where Kodi decodes on the processor: all of it on NVIDIA
  const AVPixelFormat format =
      picture.videoBuffer ? picture.videoBuffer->GetFormat() : AV_PIX_FMT_NONE;
  return (format == AV_PIX_FMT_YUV420P10 || (format == AV_PIX_FMT_YUV420P && m_planarR8)) &&
         picture.iWidth >= 2 && picture.iHeight >= 2 && !(picture.iWidth % 2) &&
         !(picture.iHeight % 2) &&
         DVBRIDGE::SourceFitsRaster(static_cast<int>(picture.iWidth),
                                    static_cast<int>(picture.iHeight)) &&
         m_textureTarget == GL_TEXTURE_2D && m_renderOrientation == 0;
}

void CLinuxRendererGLES::UpscaleColourOf(int idx, dvbridge_plain& plain) const
{
  plain = {};
  const CPictureBuffer& buffer = m_buffers[idx];
  plain.full_range = buffer.m_srcFullRange;
  const AVColorTransferCharacteristic transfer = buffer.m_srcColTransfer;
  if (transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67)
  {
    // an HDR picture, passed through: as RenderPlainMapping() takes it, without its HDR10+ (it is not
    // mapped)
    plain.hlg = transfer == AVCOL_TRC_ARIB_STD_B67;
    if (buffer.hasDisplayMetadata && buffer.displayMetadata.has_luminance &&
        buffer.displayMetadata.max_luminance.den && buffer.displayMetadata.min_luminance.den)
    {
      plain.max_luma = static_cast<float>(av_q2d(buffer.displayMetadata.max_luminance));
      plain.min_luma = static_cast<float>(av_q2d(buffer.displayMetadata.min_luminance));
    }
    if (buffer.hasLightMetadata)
    {
      plain.max_cll = static_cast<float>(buffer.lightMetadata.MaxCLL);
      plain.max_fall = static_cast<float>(buffer.lightMetadata.MaxFALL);
    }
    return;
  }
  // an SDR picture: its matrix as Kodi's shaders take it (CYUV2RGB shaders, SetColParams(): an
  // unspecified one by the size of the picture) and its primaries (CConvertMatrix: unspecified is
  // BT.709); the bridge draws it in the container of the output, converting other primaries as
  // Kodi's shaders do
  AVColorSpace space = buffer.m_srcColSpace;
  if (space == AVCOL_SPC_UNSPECIFIED)
    space = m_sourceWidth > 1024 || m_sourceHeight >= 600 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
  switch (space)
  {
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_SMPTE240M:
      plain.sdr = DVBRIDGE_PLAIN_SDR_BT601;
      break;
    case AVCOL_SPC_BT2020_NCL:
      plain.sdr = DVBRIDGE_PLAIN_SDR_BT2020;
      break;
    default:
      plain.sdr = DVBRIDGE_PLAIN_SDR_BT709;
      break;
  }
  switch (buffer.m_srcPrimaries)
  {
    case AVCOL_PRI_BT470BG:
      plain.sdr_primaries = DVBRIDGE_PLAIN_PRIM_BT601_625;
      break;
    case AVCOL_PRI_SMPTE170M:
    case AVCOL_PRI_SMPTE240M:
      plain.sdr_primaries = DVBRIDGE_PLAIN_PRIM_BT601_525;
      break;
    case AVCOL_PRI_BT2020:
      plain.sdr_primaries = DVBRIDGE_PLAIN_PRIM_BT2020;
      break;
    default:
      plain.sdr_primaries = DVBRIDGE_PLAIN_PRIM_BT709;
      break;
  }
  // Hades: SDR of BT.2020 sent in BT.2020 (SdrWideConfigure(): the display is told BT.2020): the bridge draws it in
  // that container, as Kodi's shaders do then; it drew BT.709 for a display told BT.2020 (the colours taken into
  // BT.709 and shown as BT.2020: too saturated). (An HDR picture mapped to SDR in a container is not drawn here.)
  // (2.0: and so an SDR video in the container that videoscreen.hadessdrgamut asks for, BT.2020 only)
  if (m_sdrWide && !m_sdrWideMapped)
    plain.sdr_container = DVBRIDGE_PLAIN_PRIM_BT2020;
}

int CLinuxRendererGLES::RenderUpscaled(int idx)
{
  // a 4:2:0 picture of the processor: its three planes (DVCpuPlanes() without asking that it is Dolby
  // Vision), of 10 bits in GL_R16 textures or of 8 bits in GL_R8 ones (CanUpscale())
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const bool eight = m_format == AV_PIX_FMT_YUV420P;
  if (!window || idx < 0 || idx >= NUM_BUFFERS ||
      (m_format != AV_PIX_FMT_YUV420P10 && !(eight && m_planarR8)) ||
      m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0 || !UploadTexture(idx))
    return -1;
  const CPictureBuffer& buffer = m_buffers[idx];
  if (buffer.image.bpp != (eight ? 1 : 2))
    return -1;
  CDVBridgeGLES::Layer layer{};
  for (int p = 0; p < 3; ++p)
  {
    const CYuvPlane& plane = buffer.fields[FIELD_FULL][p];
    if (!plane.id)
      return -1;
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                       static_cast<int>(plane.texheight)};
  }
  layer.layout = eight ? DVBRIDGE_YUV420P : DVBRIDGE_YUV420P10;
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.video = buffer.doviVideo;
  dvbridge_plain plain{};
  UpscaleColourOf(idx, plain);
  // (Hades: with its bands smoothed, where they are: BandsForBridge())
  return window->RenderUpscaled(layer, plain, m_sourceRect, m_destRect, buffer.doviSerial, BandsForBridge(idx));
}

// Hades: the 3D LUT of the display for the pictures that this renderer draws itself (windowing/gbm/DisplayLut.h,
// VideoShaders/Lut3dGLES.h)
bool CLinuxRendererGLES::Lut3dTable(const dvbridge_lut* lut, std::string& why)
{
  // once for each LUT, a part in each frame (LUT_PART_BYTES at most) and straight from the LUT
  // (no copy of it is made): the pictures go without it until all of it is there, and the player information says it
  // is loading
  if (!(m_lut3d.Started() && lut == m_lut3dOf && lut->pl.signature == m_lut3dSig))
  {
    m_lut3d.Release();
    m_lut3dOf = nullptr;
    m_lut3dSig = 0;
    GLint maxSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
    char atlasWhy[256] = {};
    dvbridge_lut_atlas layout{};
    if (!dvbridge_lut_atlas_layout(lut, maxSize, &layout, atlasWhy, sizeof(atlasWhy)))
      why = atlasWhy;
    else if (m_lut3d.Begin(layout.width, layout.height, why) &&
             (!layout.curve_size ||
              m_lut3d.PutCurve(lut->curve, layout.curve_size, layout.curve_width, layout.curve_height, why)))
    {
      // (its 1D LUT, where it has one, on the GPU at once: 768 KB at most)
      std::copy(std::begin(layout.curve), std::end(layout.curve), m_lut3d.m_curve);
      std::copy(std::begin(layout.grid), std::end(layout.grid), m_lut3d.m_grid);
      std::copy(std::begin(layout.in), std::end(layout.in), m_lut3d.m_in);
      std::copy(std::begin(layout.shaper), std::end(layout.shaper), m_lut3d.m_shaper);
      std::copy(std::begin(layout.out), std::end(layout.out), m_lut3d.m_out);
      m_lut3dSize = layout.size;
      m_lut3dCols = layout.cols;
      m_lut3dWidth = layout.width;
      m_lut3dHeight = layout.height;
      m_lut3dOf = lut;
      m_lut3dSig = lut->pl.signature;
      m_lut3dPart = 0;
      m_lut3dFrames = 0;
      m_lut3dMs = 0;
    }
  }
  if (m_lut3d.Started() && !m_lut3d.Valid())
  {
    // the next slices of blue, each straight from the LUT
    const auto start = std::chrono::steady_clock::now();
    dvbridge_lut_atlas layout{};
    layout.size = m_lut3dSize;
    layout.cols = m_lut3dCols;
    const int n = m_lut3dSize;
    const size_t slice = static_cast<size_t>(n) * static_cast<size_t>(n) * 3 * sizeof(float);
    size_t put = 0;
    while (m_lut3dPart < n && (put == 0 || put + slice <= LUT_PART_BYTES))
    {
      int x0 = 0, y0 = 0;
      dvbridge_lut_atlas_slice(&layout, m_lut3dPart, &x0, &y0);
      if (!m_lut3d.Put(dvbridge_lut_atlas_slice_data(lut, m_lut3dPart), x0, y0, n, n, why))
        break;
      put += slice;
      ++m_lut3dPart;
    }
    ++m_lut3dFrames;
    m_lut3dMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (m_lut3d.Started() && m_lut3dPart == n)
    {
      m_lut3d.Ready();
      CLog::Log(LOGINFO,
                "3D LUT: the table of {} points a side on the GPU for Kodi's renderer in {} frames ({:.0f} ms in all, "
                "{} MB at most a frame): {}x{} texels of 32-bit floats ({} MB), {} slices a row{}",
                n, m_lut3dFrames, m_lut3dMs, LUT_PART_BYTES >> 20, m_lut3dWidth, m_lut3dHeight,
                m_lut3d.Bytes() >> 20, m_lut3dCols,
                m_lut3d.HasCurve()
                    ? StringUtils::Format(", and its 1D LUT of {} points before it",
                                          static_cast<int>(m_lut3d.m_curve[0]) + 1)
                    : std::string());
    }
    else if (m_lut3d.Started())
      m_lut3dPending = true;
  }
  return m_lut3d.Started();
}

void CLinuxRendererGLES::Lut3dTake()
{
  m_lut3dTaken = false;
  m_lut3dRefused = false;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // a picture drawn elsewhere than into the window (a capture: a screenshot, a measure of the picture) takes no LUT,
  // as the bridges draw none there (they draw into the window alone), and nothing is said of it
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  // (the window: the framebuffer that stands for it, KODI::RENDERING::OutputFramebuffer())
  // (Hades: an SDR picture that goes out inside HDR10 or Dolby Vision is drawn into the framebuffer that is converted
  // into it, and takes only the colour that the user gives the film: the rest is of the SDR of the display)
  const bool inHdr = m_sdrAsHdr10 || m_sdrInMenus;
  if (!window || (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()) &&
                  !(inHdr && window->SdrPictureInHdr())))
  {
    m_lut3d.SetSignal(!m_fullRange, false);
    return;
  }
  m_lut3dTaken = true;
  // what the picture goes out as: HDR passed through to the display, which maps it (none); anything else that this
  // renderer draws goes out as SDR (an SDR video, HDR tone mapped by Kodi's shaders, HLG drawn as SDR), in the
  // primaries that the shaders draw it in (BT.709, or the BT.2020 or wider container of an SDR output)
  namespace LUT = KODI::WINDOWING::GBM::DISPLAY_LUT;
  LUT::Gamut gamut = LUT::GAMUT_BT709;
  switch (DrawnPrimaries())
  {
    case AVCOL_PRI_BT2020:
      gamut = LUT::GAMUT_BT2020;
      break;
    case AVCOL_PRI_SMPTE432:
      gamut = LUT::GAMUT_P3_D65;
      break;
    default:
      break;
  }
  const dvbridge_lut_chain* steps = window->LutFor(inHdr              ? LUT::Output::SDR_IN_HDR
                                                   : m_passthroughHDR ? LUT::Output::KODI_HDR
                                                                      : LUT::Output::KODI_SDR,
                                                   gamut, m_iYUVRenderBuffer >= 0 ? m_buffers[m_iYUVRenderBuffer].doviVideo : 0);
  dvbridge_lut_chain now = steps ? *steps : dvbridge_lut_chain{};
  // the 3D LUT of the display, where there is one of a table or a curve, by its own shader; the rest by the others
  const dvbridge_lut* lut = dvbridge_lut_glsl_plain_file(&now) ? now.part[DVBRIDGE_LUT_PART_FILE] : nullptr;
  // (one that this GPU did not take is not tried again until another one is chosen: drawn without it, and said)
  if (lut && lut == m_lut3dFailedOf && lut->pl.signature == m_lut3dFailedSig)
  {
    m_lut3dRefused = true;
    lut = nullptr;
  }
  m_lut3dPending = false;
  std::string why;
  if (lut && !Lut3dTable(lut, why))
  {
    CLog::Log(LOGWARNING, "3D LUT: Kodi's renderer cannot apply it: {}; the pictures are drawn without it", why);
    m_lut3dFailedOf = lut;
    m_lut3dFailedSig = lut->pl.signature;
    m_lut3dRefused = true;
    m_lut3dOf = nullptr;
    m_lut3dSig = 0;
    lut = nullptr;
  }
  if (!lut && m_lut3d.Started())
  {
    m_lut3d.Release();
    m_lut3dOf = nullptr;
    m_lut3dSig = 0;
  }
  // (until all of its table is there, the rest goes without it)
  if (dvbridge_lut_glsl_plain_file(&now) && !(lut && m_lut3d.Valid()))
    now.part[DVBRIDGE_LUT_PART_FILE] = nullptr;
  GLint maxSize = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
  if (const uint64_t signature = dvbridge_lut_chain_signature(&now);
      signature && signature == m_lut3dFailedShape)
  {
    m_lut3dRefused = true;
    now = {};
  }
  if (!m_lut3d.TakeSteps(&now, maxSize, LUT_PART_BYTES, why))
  {
    CLog::Log(LOGWARNING, "Picture by hand: Kodi's renderer cannot apply it: {}; the pictures are drawn without it", why);
    m_lut3dFailedShape = dvbridge_lut_chain_signature(&now);
    m_lut3dRefused = true;
    now = {};
  }
  m_lut3dSteps = dvbridge_lut_chain_signature(&now);
  m_lut3dPending = m_lut3dPending || m_lut3d.StepsPending();
  // (a shader that this GPU did not make is not tried again with other values of the same steps)
  uint64_t shape = m_lut3d.Shape();
  if (shape && shape == m_lut3dFailedShape)
  {
    m_lut3dRefused = true;
    shape = 0;
  }
  // (Hades: made again for each shape: a LUT that takes the place of another in one frame changes the shaders where one
  // has a 1D LUT and the other none)
  const bool want = shape != 0;
  // Hades: a picture that the LUT changes is dithered where it goes into a window of 8 bits, as the bridge's copy
  // dithers the pictures it maps (dvbridge_gl_pack.c): its values fall between the codes of the window, and rounded a
  // slow gradient through a calibration is up to 0.38 of a code off over a block of 16 pixels, in bands (dithered:
  // 0.02). Where Kodi's own dither is on (videoscreen.dither), Kodi's dither does it; where it is off, Kodi's ordered
  // dither is put in the shaders of the LUT alone, at 8 bits (a window of more bits is left as it is)
  bool lutDither = false;
  // (Hades: not in a picture that is sharpened, which the copy that sharpens it dithers: m_sharpTarget)
  if (want && !m_useDithering && !m_sharpTarget)
  {
    GLint redBits = 0;
    glGetIntegerv(GL_RED_BITS, &redBits);
    lutDither = redBits == 8 && LutDitherTexture();
  }
  // the shaders made again with it or without it where it comes or goes (the setting, the LUT of another display, the
  // video going out as HDR), the scaler of a second pass too: once, as for a change of the scaling method
  if (want != m_lut3dShaders || shape != m_lut3dShape || lutDither != m_lutDither)
  {
    m_lut3dShaders = want;
    m_lut3dShape = shape;
    m_lutDither = lutDither;
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
    CLog::Log(LOGDEBUG, "3D LUT: the shaders of Kodi's renderer are made again {} it", want ? "with" : "without");
  }
  m_lut3d.SetSignal(!m_fullRange, want);
  m_lut3d.SetFrom(window->LutHalf() ? 0.5f * (m_destRect.x1 + m_destRect.x2) : 0.0f);
}

void CLinuxRendererGLES::Lut3dDrawn()
{
  if (!m_lut3dTaken)
    return;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return;
  // the shader that wrote the picture to the window: the scaler of a second pass, or the YUV shader of the picture
  // or of its field
  bool applied = false;
  if (m_lut3dShaders && m_lut3d.Shape() != 0)
  {
    if (m_renderQuality == RQ_MULTIPASS)
      applied = m_pVideoFilterShader && m_pVideoFilterShader->HasLut3d();
    else
    {
      // (the shader that RenderSinglePass() drew with)
      const BaseYUV2RGBGLSLShader* shader = KODI::FIELD_SHADER::Drawing<BaseYUV2RGBGLSLShader>(
          m_currentField != FIELD_FULL, m_pYUVProgShader, m_pYUVBobShader);
      applied = shader && shader->HasLut3d();
    }
  }
  // (a LUT that the window system gave and that is not applied: this GPU did not take it)
  bool failed = m_lut3dRefused;
  if (m_lut3dShaders && !applied && !failed)
  {
    Lut3dShaderFailed("the shader that drew the picture");
    failed = true;
  }
  window->LutDrawn(true, applied, failed, m_lut3dPending);
}

bool CLinuxRendererGLES::ChromaEdgesAsked(unsigned int video) const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return false;
  constexpr auto id = CSettings::SETTING_VIDEOSCREEN_HADESCHROMAEDGES;
  return KODI::SETTINGS::PROFILES::Override(id, video).value_or(settings->GetBool(id) ? 1 : 0) != 0;
}

int CLinuxRendererGLES::Stretch43()
{
  m_stretch43 = KODI::SETTINGS::PROFILES::Override(CSettings::SETTING_VIDEOPLAYER_STRETCH43, DVBRIDGE::VideoNumber())
                    .value_or(CBaseRenderer::Stretch43());
  return m_stretch43;
}

void CLinuxRendererGLES::ExtrasTake(int index, bool field)
{
  namespace PE = KODI::PICTURE_EXTRAS;
  namespace PROFILES = KODI::SETTINGS::PROFILES;
  // a picture drawn elsewhere than into the window (a capture) changes nothing (Lut3dTake())
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  if (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()))
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const CPictureBuffer& buf = m_buffers[index];
  const unsigned int video = buf.doviVideo ? buf.doviVideo : DVBRIDGE::VideoNumber();
  // how a 4:3 video fills the screen, where its picture profile or the setting changed (Stretch43() keeps what is used)
  if (const int before = m_stretch43; m_videoSettings.m_ViewMode == ViewModeNormal && Stretch43() != before)
    SetViewMode(ViewModeNormal);
  // from how much larger on Kodi's good scalers draw it, changed as well: the scaler is chosen again
  if (m_scalersFrom >= 0 && ScalersFrom() != m_scalersFrom)
  {
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  }

  // the pictures that the shaders of this renderer draw (the others are the bridge's: PictureSharpness()), but for one
  // that its curve stretches, which the upscaler does not draw (Render())
  const double stretch = StretchNow();
  const bool ours = !m_dvRequested && !m_dvConvert && !m_plainMap && (!m_upscaled || stretch != 1.0);
  const bool upscaled = m_upscaled && !ours && !m_dvRequested && !m_dvConvert && !m_plainMap;

  // the bands of an 8-bit SDR video
  PE::BandsFacts facts;
  facts.setting = PROFILES::Override(CSettings::SETTING_VIDEOSCREEN_HADESDEBAND, video)
                      .value_or(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDEBAND));
  facts.hdr = m_dvRequested || m_dvConvert || m_plainMap || m_passthroughHDR ||
              buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 || buf.m_srcColTransfer == AVCOL_TRC_ARIB_STD_B67;
  facts.field = field;
  HADES_SCOPES::InputSource in;
  if (facts.setting != 0 && !facts.hdr && m_textureTarget == GL_TEXTURE_2D && ScopesPlanes(in))
  {
    facts.planes = true;
    facts.depth = in.format.depth;
  }
  facts.failed = m_extrasGl && m_extrasGl->SmoothFailed();
  facts.slow = m_extras.Out(PE::Extra::BANDS) ||
               (upscaled && window && window->PictureExtraOut(PE::Extra::BANDS));
  // (what it is drawn into, asked only where the rest holds: the framebuffers of an SDR picture in the menus of Dolby
  // Vision or in HDR10 have 10 bits, whatever the window has; the bridge dithers what it writes in 8 by itself)
  facts.deep = true;
  bool eight = false;
  if (PE::Decide(facts) == PE::BandsWhy::USE && !m_sdrAsHdr10 && !m_sdrInMenus)
  {
    GLint redBits = 0;
    glGetIntegerv(GL_RED_BITS, &redBits);
    eight = redBits <= 8;
    facts.deep = !eight;
    facts.dither = eight && (upscaled || LutDitherTexture());
  }
  const PE::BandsWhy why = PE::Decide(facts);
  const bool bands = why == PE::BandsWhy::USE;

  // the sharpness: the video's own, or that of its picture profile
  const float strength =
      m_dvRequested ? 0.0f
                    : PE::Sharpness(m_videoSettings.m_Sharpness,
                                    PROFILES::Override(CSettings::SETTING_VIDEOSCREEN_HADESSHARPNESS, video),
                                    PROFILES::COMPARE::Active());
  // the edges of the chroma: cleaned in the shaders of this renderer (ChromaStepDown.h) and in the bridge's
  const bool edges = ChromaEdgesAsked(video);
  if (window)
    window->PictureSharpness(ours ? 0.0f : strength, edges);
  const KODI::CHROMA::Drawn chromaWas = m_chroma.Level();
  m_chroma.WantEdges(edges && !m_chromaEdgesFailed);
  if (m_chroma.Level() != chromaWas)
  {
    m_chromaTold = false;
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  }
  const bool failed = m_extrasGl && m_extrasGl->SharpenFailed();
  m_sharpness = strength;
  const bool sharp = ours && strength > 0.0f && !failed && !m_extras.Out(PE::Extra::SHARPNESS);
  // (3.0: and the colour that the user gave the film, the last to go)
  m_extras.Has(bands && ours, sharp, ours && window && window->HandColour() && !m_extras.Out(PE::Extra::COLOUR));

  // the shaders made again where it changes what they write: their dither goes where the picture is sharpened, whose
  // copy puts it, and comes where the bands of one are smoothed into the 8 bits of the window
  const bool bandsDither = bands && ours && eight && !sharp && !m_userDithering;
  const bool dithering = m_userDithering && !sharp;
  if (bandsDither != m_bandsDither || dithering != m_useDithering ||
      ((dithering || m_linkDither) && bands != m_bandsOn))
  {
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  }
  m_bandsOn = bands;
  m_bandsDither = bandsDither;
  m_sharpTarget = sharp;
  m_useDithering = dithering;

  if (m_bandsWhy != why)
  {
    // (off, or not asked about: nothing is said of a video that has none, but for one that had)
    const bool plain = why == PE::BandsWhy::OFF || why == PE::BandsWhy::HDR || why == PE::BandsWhy::DEPTH;
    if (!plain || (m_bandsWhy && *m_bandsWhy == PE::BandsWhy::USE))
      CLog::Log(LOGINFO, "Bands: {}{}", why == PE::BandsWhy::USE ? "" : "not smoothed: ",
                PE::WhyText(why));
    m_bandsWhy = why;
  }
  std::string told;
  if (m_dvRequested && m_videoSettings.m_Sharpness > 0.0f)
    told = "not sharpened: the video goes out as native Dolby Vision, bit for bit as the specification says";
  else if (failed && strength > 0.0f && ours)
    told = "not sharpened: this GPU does not take the copy that does it";
  else if (strength > 0.0f && !m_extras.Out(PE::Extra::SHARPNESS))
    told = "sharpened, as asked for, in the copy that writes it to the window";
  if (told != m_sharpTold)
  {
    if (!told.empty() || !m_sharpTold.empty())
      CLog::Log(LOGINFO, "Picture: {}", told.empty() ? "not sharpened any more" : told);
    m_sharpTold = told;
  }

  // what the player information says of all of it
  if (!window)
    return;
  const auto taken = [window](PE::Extra extra) { return window->PictureExtraOut(extra); };
  PE::Told info;
  info.bands = why;
  info.stretched = ours && stretch != 1.0;
  info.sharpness = m_dvRequested ? std::max(m_videoSettings.m_Sharpness, 0.0f) : strength;
  if (info.sharpness > 0.0f)
    info.sharpened = m_dvRequested ? PE::Shown::NATIVE_DV
                     : failed && ours ? PE::Shown::FAILED
                     : (ours ? m_extras.Out(PE::Extra::SHARPNESS) : taken(PE::Extra::SHARPNESS)) ? PE::Shown::SLOW
                                                                                                 : PE::Shown::ON;
  // (Dolby Vision, native or rebuilt: its chroma is scaled up as its specification says)
  if (edges && !m_dvRequested && !m_dvConvert && Chroma420())
  {
    if (!ours)
      info.edges = taken(PE::Extra::BANDS) || taken(PE::Extra::SHARPNESS) ? PE::Shown::SLOW : PE::Shown::ON;
    else if (m_scalingMethod != VS_SCALINGMETHOD_NEAREST)
      info.edges = m_chroma.Edges() ? PE::Shown::ON : m_chromaEdgesFailed ? PE::Shown::FAILED : PE::Shown::SLOW;
  }
  window->PictureExtrasTold(info);
}

bool CLinuxRendererGLES::BandsDraw(int index)
{
  m_bandsIndex = -1;
  if (!m_bandsOn || !m_extrasIn || m_currentField != FIELD_FULL)
    return false;
  const CPictureBuffer& buf = m_buffers[index];
  const CYuvPlane* planes = buf.fields[FIELD_FULL];
  HADES_SCOPES::InputSource in;
  if (!planes[0].id || !planes[1].id || !ScopesPlanes(in) || (in.planar && !planes[2].id))
    return false;
  if (!m_extrasGl)
    m_extrasGl = std::make_unique<KODI::PICTURE_EXTRAS::CExtrasGLES>();
  std::array<KODI::PICTURE_EXTRAS::CExtrasGLES::Plane, 3> from{};
  for (int p = 0; p < (in.planar ? 3 : 2); ++p)
    from[p] = {planes[p].id, static_cast<int>(planes[p].texwidth), static_cast<int>(planes[p].texheight)};
  if (!m_extrasGl->Smooth(buf.repeatSerial, static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight), from,
                          in.planar, in.crAlpha))
    return false;
  m_bandsIndex = index;
  return true;
}

void CLinuxRendererGLES::BindSmoothed(int index) const
{
  if (index != m_bandsIndex || !m_extrasGl || !m_extrasGl->Has(m_buffers[index].repeatSerial))
    return;
  // read as the picture's own are: UpdateVideoFilter() and the renderer of the decoder set those (nearest for the
  // luma of one pass with the scaling method Nearest, else linear, always at the centres of the samples in the first of
  // two); SetChroma() sets the chroma of the filters of more than one sample after this
  const GLint filter = m_renderQuality == RQ_SINGLEPASS && m_scalingMethod == VS_SCALINGMETHOD_NEAREST
                           ? GL_NEAREST
                           : GL_LINEAR;
  for (int p = 0; p < 3; ++p)
  {
    glActiveTexture(GL_TEXTURE0 + p);
    glBindTexture(GL_TEXTURE_2D, m_extrasGl->Smoothed(p).texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  }
  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();
}

std::function<void(CDVBridgeGLES::Layer&)> CLinuxRendererGLES::BandsForBridge(int index)
{
  if (!m_bandsOn)
    return {};
  return [this, index](CDVBridgeGLES::Layer& layer)
  {
    if (!BandsDraw(index))
      return;
    // (each as the bridge had it: the size, and Cb and Cr of two planes in the red and the green of the second)
    for (int p = 0; p < 3; ++p)
      if (layer.planes[p].texture)
        layer.planes[p] = {m_extrasGl->Smoothed(p).texture, m_extrasGl->Smoothed(p).width,
                           m_extrasGl->Smoothed(p).height};
  };
}

bool CLinuxRendererGLES::SharpBegin(int index)
{
  if (!m_sharpTarget || !m_extrasIn)
    return false;
  // (the shaders and the framebuffer of the first pass made before: making one binds the window)
  CheckVideoParameters(index);
  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(m_currentField);
  }
  if (m_renderQuality == RQ_MULTIPASS && !m_fbo.fbo.IsValid())
    return false;
  if (!m_extrasGl)
    m_extrasGl = std::make_unique<KODI::PICTURE_EXTRAS::CExtrasGLES>();
  glGetIntegerv(GL_RED_BITS, &m_windowRedBits);
  return m_extrasGl->Begin();
}

bool CLinuxRendererGLES::SharpEnd()
{
  namespace PE = KODI::PICTURE_EXTRAS;
  // where the quad of the picture is in the window (RenderFromFBO(), RenderSinglePass())
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  float x[4];
  float y[4];
  for (int i = 0; i < 4; ++i)
  {
    float z = 0.0f;
    if (!CMatrixGL::Project(m_rotatedDestCoords[i].x, m_rotatedDestCoords[i].y, 0.0f, glMatrixModview.Get(),
                            glMatrixProject.Get(), viewport, &x[i], &y[i], &z))
      x[i] = y[i] = std::numeric_limits<float>::quiet_NaN();
  }
  const AVColorPrimaries drawn = DrawnPrimaries();
  const auto luma = PE::Luma(m_passthroughHDR || drawn == AVCOL_PRI_BT2020 ? PE::Primaries::BT2020
                             : drawn == AVCOL_PRI_SMPTE432                 ? PE::Primaries::P3_D65
                                                                          : PE::Primaries::BT709);
  // the levels of the dither that Kodi's shaders left to this copy (an SDR picture for the menus of Dolby Vision or for
  // HDR10 goes into 10 bits, which nothing drops)
  float levels = 0.0f;
  if (!m_sdrAsHdr10 && !m_sdrInMenus)
    levels = PE::SharpenedLevels(m_sharpLink ? KODI::WINDOWING::GBM::LINK_DITHER::Quant() : 0.0f, m_userDithering,
                                 m_ditherDepth, CServiceBroker::GetWinSystem()->IsHDRDisplay(), m_windowRedBits);
  return m_extrasGl->End(x, y, m_sharpness, luma, levels);
}

void CLinuxRendererGLES::ExtraTaken(KODI::PICTURE_EXTRAS::Extra extra, const std::string& measured) const
{
  CLog::Log(LOGINFO, "Picture: the graphics do not keep up: {} for the rest of this video ({})",
            extra == KODI::PICTURE_EXTRAS::Extra::BANDS       ? "its bands are not smoothed"
            : extra == KODI::PICTURE_EXTRAS::Extra::SHARPNESS ? "it is not sharpened"
                                                              : "it goes without the colour set by hand",
            measured);
  if (extra == KODI::PICTURE_EXTRAS::Extra::COLOUR)
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
      window->HandColourTooSlow();
}

double CLinuxRendererGLES::StretchNow()
{
  namespace PE = KODI::PICTURE_EXTRAS;
  const auto& display = CDisplaySettings::GetInstance();
  const float ratio = display.GetPixelRatio();
  if (!PE::Stretches(display.IsNonLinearStretched(), ratio))
    return 1.0;
  return PE::StretchOf(
      ratio, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoNonLinStretchRatio);
}

void CLinuxRendererGLES::DrawStretched(GLint vertexLoc,
                                       const GLfloat (*corners)[3],
                                       const GLint* coordLocs,
                                       const GLfloat (*coords)[4][2],
                                       int count) const
{
  using KODI::PICTURE_EXTRAS::STRETCH_STEPS;
  using KODI::PICTURE_EXTRAS::StretchedAt;
  constexpr int VERTICES = (STRETCH_STEPS + 1) * 2;
  std::array<std::array<GLfloat, 3>, VERTICES> places;
  std::array<std::array<std::array<GLfloat, 2>, VERTICES>, 3> from;
  const auto between = [](double a, double b, double t) { return static_cast<GLfloat>(a + (b - a) * t); };
  for (int s = 0; s <= STRETCH_STEPS; ++s)
  {
    // (the corners: 0 and 1 the ends of one edge, 3 and 2 those of the other, from the left of the picture to its right)
    const double at = static_cast<double>(s) / STRETCH_STEPS;
    const double read = StretchedAt(at, m_stretch);
    for (int e = 0; e < 2; ++e)
    {
      const int a = e == 0 ? 0 : 3;
      const int b = e == 0 ? 1 : 2;
      for (int c = 0; c < 3; ++c)
        places[2 * s + e][c] =
            between(static_cast<double>(corners[a][c]), static_cast<double>(corners[b][c]), at);
      for (int t = 0; t < count; ++t)
        for (int c = 0; c < 2; ++c)
          from[t][2 * s + e][c] =
              between(static_cast<double>(coords[t][a][c]), static_cast<double>(coords[t][b][c]), read);
    }
  }
  glVertexAttribPointer(vertexLoc, 3, GL_FLOAT, 0, 0, places.data());
  for (int t = 0; t < count; ++t)
    glVertexAttribPointer(coordLocs[t], 2, GL_FLOAT, 0, 0, from[t].data());
  glDrawArrays(GL_TRIANGLE_STRIP, 0, VERTICES);
}

void CLinuxRendererGLES::LinkDitherTake()
{
  namespace LD = KODI::WINDOWING::GBM::LINK_DITHER;
  // a picture drawn elsewhere than into the window (a capture) changes nothing (Lut3dTake())
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  if (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()))
    return;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const bool says = window && window->LinkDitherTo8();
  // (the depth of the window asked only where the rest holds)
  GLint redBits = 0;
  if (says && m_passthroughHDR)
    glGetIntegerv(GL_RED_BITS, &redBits);
  bool want = LD::Renderer(says, m_passthroughHDR, redBits, m_userDithering, m_ditherDepth);
  // Hades: ... and SDR whose picture has values between the codes of 8 bits (its bands smoothed, or sharpened), where it
  // goes out into the window and the link drops them. Without those, SDR goes out as before.
  if (!want && window && !m_passthroughHDR && (m_bandsOn || m_sharpTarget) && !m_sdrAsHdr10 &&
      !m_sdrInMenus && (!m_userDithering || m_ditherDepth == 0))
  {
    glGetIntegerv(GL_RED_BITS, &redBits);
    want = redBits == LD::WINDOW_BITS && window->SdrLinkDropsTo8();
  }
  // Hades: of a picture that is sharpened, by the copy that sharpens it (SharpEnd())
  m_sharpLink = want && m_sharpTarget;
  want = want && !m_sharpTarget && LutDitherTexture();
  if (want == m_linkDither)
    return;
  m_linkDither = want;
  // the shaders made again with it or without it, the scaler of a second pass too (as for the LUT)
  m_reloadShaders = true;
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  CLog::Log(LOGINFO, "GLES: the shaders are made again {} Kodi's dither into the 8 bits of the link",
            want ? "with" : "without");
}

bool CLinuxRendererGLES::LutDitherTexture()
{
  // the texture of Kodi's dither, as the constructor makes it where videoscreen.dither is on
  if (m_ditherTex)
    return true;
#if defined(GL_R16_EXT)
  if (!CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_norm16))
    return false;
  glGenTextures(1, &m_ditherTex);
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, m_ditherTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R16_EXT, dither_size, dither_size, 0, GL_RED, GL_UNSIGNED_SHORT,
               dither_matrix);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glActiveTexture(GL_TEXTURE0);
  CLog::Log(LOGINFO, "GLES: Kodi's ordered dither is at hand for pictures whose values fall between the codes of 8 bits");
  return true;
#else
  return false;
#endif
}

const CLut3dGLES* CLinuxRendererGLES::Lut3dShaders() const
{
  return m_lut3dShaders && m_lut3d.Shape() != 0 ? &m_lut3d : nullptr;
}

void CLinuxRendererGLES::Lut3dShaderFailed(const char* which)
{
  // once for each LUT: drawn without it from the next picture on, until another one is chosen (Lut3dTake())
  // (Hades: with other steps besides it, all of them: another value of one is the same shader)
  if (m_lut3dShape > 2)
  {
    if (std::exchange(m_lut3dFailedShape, m_lut3dShape) == m_lut3dShape)
      return;
  }
  else if (m_lut3dFailedOf == m_lut3dOf && m_lut3dFailedSig == m_lut3dSig)
    return;
  else
  {
    m_lut3dFailedOf = m_lut3dOf;
    m_lut3dFailedSig = m_lut3dSig;
  }
  CLog::Log(LOGWARNING,
            "3D LUT: {} could not be made with it on this GPU (the log of the shader is above): the pictures are "
            "drawn without it",
            which);
}
#endif

int CLinuxRendererGLES::NextYUVTexture()
{
  return (m_iYUVRenderBuffer + 1) % m_NumYUVBuffers;
}

void CLinuxRendererGLES::AddVideoPicture(const VideoPicture &picture, int index)
{
  CPictureBuffer &buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();
  buf.loaded = false;
  buf.repeatSerial = ++m_repeatSerials;
  buf.doviMetadata = picture.doviMetadata;
#ifdef HAVE_DVBRIDGE
  buf.doviEnhancement = picture.doviEnhancement;
  buf.doviLayerNotDecoded = picture.doviLayerNotDecoded;
  buf.doviChroma = picture.chroma_position;
  buf.doviEpoch = picture.doviSourceEpoch;
  buf.doviVideo = picture.doviVideo;
  buf.doviBaseIsPicture = picture.doviBaseIsPicture;
  buf.doviBaseNever = picture.doviBaseNever;
  buf.doviBaseTransfer = picture.doviBaseTransfer;
#endif
  buf.doviPts = picture.doviSourcePts == AV_NOPTS_VALUE ? DVD_NOPTS_VALUE :
                  static_cast<double>(picture.doviSourcePts);
#ifdef HAVE_DVBRIDGE
  // Hades: counted for the whole process, not for this renderer: the window system tells by it
  // whether the picture that a frame draws is the one that is on the screen, which an earlier
  // renderer may have drawn (CWinSystemGbmGLESContext::RenderDVBridge())
  static std::atomic<unsigned int> serials{0};
  unsigned int serial = ++serials;
  if (serial == 0)
    serial = ++serials;
  buf.doviSerial = serial;
  // Hades: one that cannot be rebuilt has the picture before it shown again: that one is then kept
  if (m_dvConvert && dvbridge_map_color_refused(picture.doviMetadata.Data(), picture.doviMetadata.Size()))
    CDVBridgeGLES::ConversionWillRefuse(serial);
  // (DVD_TIME_BASE units, which are those of doviSourcePts: microseconds)
  buf.doviDuration = picture.iDuration > 0 ? picture.iDuration : 0.0;
  buf.doviMeasured = picture.doviMeasured;
  buf.doviMeasureQueued = false;
  buf.doviHdr10Plus = picture.doviHdr10Plus;
  buf.doviFromCpu = picture.doviFromCpu;
  buf.hdr10PlusDynamic = picture.hdr10PlusDynamic;
  buf.doviFromHdr10Plus = picture.doviFromHdr10Plus;
  // Hades: a PQ picture that the bridge maps by its own scene, measured (videoscreen.hadeshdr10scenes):
  // not one with HDR10+ statistics, which guide its mapping instead
  buf.scenePts = picture.pts;
  buf.sceneMeasureQueued = false;
  {
    const auto* window = m_plainMap ? dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
                                          CServiceBroker::GetWinSystem())
                                    : nullptr;
    buf.sceneMeasured = window && window->SceneMappingWanted() &&
                        picture.color_transfer == AVCOL_TRC_SMPTE2084 &&
                        !picture.hdr10PlusDynamic && picture.pts != DVD_NOPTS_VALUE;
  }
#endif
  buf.m_srcPrimaries = picture.color_primaries;
  buf.m_srcColSpace = picture.color_space;
  buf.m_srcColTransfer = picture.color_transfer;
  buf.m_srcFullRange = picture.color_range == 1;
  buf.m_srcBits = picture.colorBits;

  buf.hasDisplayMetadata = picture.hasDisplayMetadata;
  buf.displayMetadata = picture.displayMetadata;
  buf.lightMetadata = picture.lightMetadata;
  buf.hdrFrame = {KODI::WINDOWING::HDRLight::Of(picture), picture.hdr10PlusVsif};
  // Hades: of this picture, also where it has none (the buffer may hold the flag of an earlier
  // picture), as the Windows renderers take it (CRenderBuffer::AppendPicture())
  buf.hasLightMetadata = picture.hasLightMetadata && picture.lightMetadata.MaxCLL;
}

void CLinuxRendererGLES::ReleaseBuffer(int idx)
{
  CPictureBuffer &buf = m_buffers[idx];
  buf.doviMetadata.Reset();
#ifdef HAVE_DVBRIDGE
  buf.doviEnhancement.reset();
  buf.doviLayerNotDecoded = false;
  buf.doviDuration = 0.0;
  buf.hdr10PlusDynamic.reset();
#endif
  buf.doviPts = DVD_NOPTS_VALUE;
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

void CLinuxRendererGLES::CalculateTextureSourceRects(int source, int num_planes)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  // calculate the source rectangle
  for(int field = 0; field < 3; field++)
  {
    for(int plane = 0; plane < num_planes; plane++)
    {
      CYuvPlane& p = buf.fields[field][plane];

      p.rect = m_sourceRect;
      p.width  = im->width;
      p.height = im->height;

      if(field != FIELD_FULL)
      {
        // correct for field offsets and chroma offsets
        float offset_y = 0.5;
        if(plane != 0)
        {
          offset_y += 0.5f;
        }

        if(field == FIELD_BOT)
        {
          offset_y *= -1;
        }

        p.rect.y1 += offset_y;
        p.rect.y2 += offset_y;

        // half the height if this is a field
        p.height  *= 0.5f;
        p.rect.y1 *= 0.5f;
        p.rect.y2 *= 0.5f;
      }

      if(plane != 0)
      {
        p.width   /= 1 << im->cshift_x;
        p.height  /= 1 << im->cshift_y;

        p.rect.x1 /= 1 << im->cshift_x;
        p.rect.x2 /= 1 << im->cshift_x;
        p.rect.y1 /= 1 << im->cshift_y;
        p.rect.y2 /= 1 << im->cshift_y;
      }

      // protect against division by zero
      if (p.texheight == 0 || p.texwidth == 0 ||
          p.pixpertex_x == 0 || p.pixpertex_y == 0)
      {
        continue;
      }

      p.height  /= p.pixpertex_y;
      p.rect.y1 /= p.pixpertex_y;
      p.rect.y2 /= p.pixpertex_y;
      p.width   /= p.pixpertex_x;
      p.rect.x1 /= p.pixpertex_x;
      p.rect.x2 /= p.pixpertex_x;

      if (m_textureTarget == GL_TEXTURE_2D)
      {
        p.height  /= p.texheight;
        p.rect.y1 /= p.texheight;
        p.rect.y2 /= p.texheight;
        p.width   /= p.texwidth;
        p.rect.x1 /= p.texwidth;
        p.rect.x2 /= p.texwidth;
      }
    }
  }
}

void CLinuxRendererGLES::LoadPlane(CYuvPlane& plane, int type,
                                   unsigned width, unsigned height,
                                   int stride, int bpp, void* data)
{
  const GLvoid *pixelData = data;
  int bps = bpp * KODI::UTILS::GL::glFormatElementByteCount(type);

  glBindTexture(m_textureTarget, plane.id);

  bool pixelStoreChanged = false;
  if (stride != static_cast<int>(width * bps))
  {
    if (m_pixelStoreKey > 0)
    {
      pixelStoreChanged = true;
      glPixelStorei(m_pixelStoreKey, stride / bps);
    }
    else
    {
      size_t planeSize = width * height * bps;
      if (m_planeBufferSize < planeSize)
      {
        m_planeBuffer = static_cast<unsigned char*>(realloc(m_planeBuffer, planeSize));
        m_planeBufferSize = planeSize;
      }

      unsigned char *src(static_cast<unsigned char*>(data)),
                    *dst(m_planeBuffer);

      for (unsigned int y = 0; y < height; ++y, src += stride, dst += width * bps)
        memcpy(dst, src, width * bps);

      pixelData = m_planeBuffer;
    }
  }
  GLenum datatype = (bpp == 2) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
  glTexSubImage2D(m_textureTarget, 0, 0, 0, width, height, type, datatype, pixelData);

  if (m_pixelStoreKey > 0 && pixelStoreChanged)
    glPixelStorei(m_pixelStoreKey, 0);

  // check if we need to load any border pixels
  if (height < plane.texheight)
  {
    glTexSubImage2D(m_textureTarget, 0, 0, height, width, 1, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + stride * (height - 1));
  }

  if (width  < plane.texwidth)
  {
    glTexSubImage2D(m_textureTarget, 0, width, 0, 1, height, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + bps * (width - 1));
  }

  glBindTexture(m_textureTarget, 0);
}

bool CLinuxRendererGLES::Flush(bool saveBuffers)
{
  glFinish();

  // When asked to save buffers, leave the currently held textures/picture
  // references alone so the renderer can keep presenting the last frame.
  if (!saveBuffers)
  {
    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      DeleteTexture(i);
    }

    m_iYUVRenderBuffer = 0;
#ifdef HAVE_DVBRIDGE
    DiscardConvertedPicture();
#endif

    // Only invalidate the render target when we actually tore the buffers
    // down above.
    m_bValidated = false;
  }

  glFinish();
  m_fbo.fbo.Cleanup();
  // Hades: what a showing kept is not shown again (KODI::REPEAT)
  m_repeatCopy.Reset();
  m_repeatCadence.Reset();

  return saveBuffers;
}

void CLinuxRendererGLES::Update()
{
  if (!m_bConfigured)
  {
    return;
  }

  ManageRenderArea();
  ValidateRenderTarget();
}

void CLinuxRendererGLES::ClearBackBuffer()
{
  //set the entire backbuffer to black
  //if we do a two pass render, we have to draw a quad. else we might occlude OSD elements.
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_ALL_BACK_TO_FRONT)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0xff000000);
  }
  else
  {
    ClearBackBufferQuad();
  }
}

void CLinuxRendererGLES::ClearBackBufferQuad()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());
  struct Svertex
  {
    float x, y;
  };

  std::vector<Svertex> vertices{
      {windowRect.x1, windowRect.y2 * 2},
      {windowRect.x1, windowRect.y1},
      {windowRect.x2 * 2, windowRect.y1},
  };

  glDisable(GL_BLEND);

  m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint posLoc = m_renderSystem->GUIShaderGetPos();
  GLint uniCol = m_renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  GLuint vertexVBO;
  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, vertices.size());

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  m_renderSystem->DisableGUIShader();
}

void CLinuxRendererGLES::DrawBlackBars()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  auto quads = windowRect.SubtractRect(m_destRect);

  struct Svertex
  {
    float x, y;
  };

  std::vector<Svertex> vertices(6 * quads.size());

  GLubyte count = 0;
  for (const auto& quad : quads)
  {
    vertices[count + 1].x = quad.x1;
    vertices[count + 1].y = quad.y1;

    vertices[count + 0].x = vertices[count + 5].x = quad.x1;
    vertices[count + 0].y = vertices[count + 5].y = quad.y2;

    vertices[count + 2].x = vertices[count + 3].x = quad.x2;
    vertices[count + 2].y = vertices[count + 3].y = quad.y1;

    vertices[count + 4].x = quad.x2;
    vertices[count + 4].y = quad.y2;

    count += 6;
  }

  glDisable(GL_BLEND);

  CRenderSystemGLES* renderSystem =
      dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  if (!renderSystem)
    return;

  renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint posLoc = renderSystem->GUIShaderGetPos();
  GLint uniCol = renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  GLuint vertexVBO;
  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, vertices.size());

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  renderSystem->DisableGUIShader();
}

double CLinuxRendererGLES::MasteringPeak() const
{
  if (m_iYUVRenderBuffer < 0 || m_iYUVRenderBuffer >= NUM_BUFFERS)
    return 0.0;
  const CPictureBuffer& buffer = m_buffers[m_iYUVRenderBuffer];
  return buffer.hasDisplayMetadata && buffer.displayMetadata.has_luminance && buffer.displayMetadata.max_luminance.den
             ? av_q2d(buffer.displayMetadata.max_luminance)
             : 0.0;
}

void CLinuxRendererGLES::RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  if (!m_bConfigured || index < 0 || index >= NUM_BUFFERS)
    return;
#ifdef HAVE_DVBRIDGE
  // Starting the next movie does not retire the queued pictures of this one.
  // Once that movie has reached the renderer, a late picture of an older movie
  // must not replace it, even on the path that falls back to Kodi's shaders.
  if (m_conversionVideo && m_buffers[index].doviVideo != m_conversionVideo)
  {
    const unsigned int video = m_buffers[index].doviVideo ? m_buffers[index].doviVideo
                                                         : DVBRIDGE::VideoNumber();
    if (video && video - m_conversionVideo > ~0u / 2)
      return;
    if (video)
      m_conversionVideo = video;
  }
#endif
  m_iYUVRenderBuffer = index;

#ifdef HAVE_DVBRIDGE
  // Hades: what the picture has besides being drawn as it is (PictureExtras.h)
  ExtrasTake(index, (flags & (RENDER_FLAG_TOP | RENDER_FLAG_BOT)) != 0);
  // Hades (2.0): Kodi's dither into the 8 bits that an Intel link carries of HDR (LinkDither.h)
  LinkDitherTake();
  // Hades: an SDR picture that goes out in Dolby Vision with the menus: into the framebuffer under their GUI
  const CDVMenusSdrTarget sdrTarget(m_sdrInMenus && IsGuiLayer());
#endif

  // if its first pass, just init textures and return
  if (ValidateRenderTarget())
  {
    if (clear)
    {
      ClearBackBuffer();
      CServiceBroker::GetWinSystem()->SetHDR10Plus(std::nullopt);
    }

    return;
  }

  if (!IsGuiLayer())
  {
    RenderUpdateVideo(clear, flags, alpha);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
  {
    return;
  }

  ManageRenderArea();

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
    {
      ClearBackBuffer();
    }
  }

  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
    }
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(1.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(1.0f);
    }
  }

  DrawFrame(flags, index, clear);

  VerifyGLState();
  glEnable(GL_BLEND);
}

// Both the GUI pass and the separate video pass come here. A capture does not.
void CLinuxRendererGLES::DrawFrame(unsigned int flags, int index, bool clear)
{
#ifdef HAVE_DVBRIDGE
  m_hdrDraw = HDRDraw::CURRENT;
  // Hades: for the output: with what the picture has besides (ExtrasTake())
  m_extrasIn = true;
#endif
  const bool rendered = Render(flags, index);
#ifdef HAVE_DVBRIDGE
  m_extrasIn = false;
#endif
  if (!rendered)
  {
    if (clear)
    {
      ClearBackBuffer();
      CServiceBroker::GetWinSystem()->SetHDR10Plus(std::nullopt);
    }
    return;
  }

  auto* window = CServiceBroker::GetWinSystem();
  const auto& frame = m_buffers[index].hdrFrame;
#ifdef HAVE_DVBRIDGE
  if (m_hdrDraw == HDRDraw::REBUILT)
    return; // the window system sent the packet of the reconstruction it copied
  if (m_dvConvert || (m_plainAdapt && !m_dvRequested))
    window->SetHDR10Plus(std::nullopt); // base fallback or a picture mapped for the display
  else if (m_dvRequested)
  {
    if (m_hdr10Tunnel && m_passthroughHDR)
      window->SetHDRFrame(frame);
    else
      window->SetHDR10Plus(std::nullopt);
  }
  else if (m_hdrDraw == HDRDraw::SCALE_REPEAT)
  {
    if (m_passthroughHDR && m_scaledFrame)
      window->SetHDRFrame(*m_scaledFrame);
    else
      window->SetHDR10Plus(std::nullopt);
    return;
  }
  else
#endif
  if (m_passthroughHDR)
    window->SetHDRFrame(frame);
  else
    window->SetHDR10Plus(std::nullopt);
#ifdef HAVE_DVBRIDGE
  TellHdr10Plus(index);
#endif
}

void CLinuxRendererGLES::RenderUpdateVideo(bool clear, unsigned int flags, unsigned int alpha)
{
  if (!m_bConfigured)
    return;

  if (IsGuiLayer())
    return;

  int index = m_iYUVRenderBuffer;
  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
    return;

  ManageRenderArea();

#ifdef HAVE_DVBRIDGE
  // Hades: an SDR picture that goes out in HDR10: into a framebuffer of its own, converted into this one as the pass
  // ends. Where it cannot be, nothing of it is drawn: SDR taken for PQ would be far too bright. It goes out in SDR
  // from its next picture (SdrAsHdr10Failed())
  const CSdrAsHdr10Target sdrTarget(m_sdrAsHdr10);
  if (m_sdrAsHdr10 && !sdrTarget.Bound())
    return;
#endif

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
      ClearBackBuffer();
  }

  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(1.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(1.0f);
  }

  DrawFrame(flags, index, clear);

  VerifyGLState();
  glEnable(GL_BLEND);
}

void CLinuxRendererGLES::UpdateVideoFilter()
{
  CRect srcRect;
  CRect dstRect;
  CRect viewRect;
  GetVideoRect(srcRect, dstRect, viewRect);

  // TODO: ValidateRenderTarget runs before the display resolution is established
  // (the WHITELIST/resolution ADJUST happens ~500ms after the first RenderUpdate).
  // This causes UpdateVideoFilter to be called with a 0x0 viewport. The proper fix
  // is in CRenderManager to defer rendering until the resolution is ready.
  if (viewRect.Height() == 0 || viewRect.Width() == 0)
    return;

  // TODO: GL also checks nonLinStretchChanged and cmsChanged in the early exit
  // and the reload check below. Add when non-linear stretch and CMS are ported to GLES.
  if (m_scalingMethodGui == m_videoSettings.m_ScalingMethod &&
      viewRect.Height() == m_lastViewRect.Height() && viewRect.Width() == m_lastViewRect.Width() &&
      srcRect.Height() == m_lastSourceRect.Height() && srcRect.Width() == m_lastSourceRect.Width())
  {
    return;
  }

  // Viewport-only change doesn't need shader reload -- only method changes do
  // (Hades: told below, by the method used: "Auto" was compared here with the one it had chosen, which it
  // never is, and each change of zoom loaded the shaders again)
  const ESCALINGMETHOD previousMethod = m_scalingMethod;
  m_scalersFrom = ScalersFrom();
  m_scalingMethodGui = m_videoSettings.m_ScalingMethod;
  m_scalingMethod = m_scalingMethodGui;
  m_lastViewRect = viewRect;
  m_lastSourceRect = srcRect;

  if(!Supports(m_scalingMethod))
  {
    CLog::Log(LOGWARNING,
              "CLinuxRendererGLES::UpdateVideoFilter - chosen scaling method {}, is not supported "
              "by renderer",
              m_scalingMethod);
    m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  m_fbo.fbo.Cleanup();
  // Hades: a showing kept was drawn with the scaler that goes (KODI::REPEAT)
  m_repeatCopy.Reset();

  VerifyGLState();

  if (m_scalingMethod == VS_SCALINGMETHOD_AUTO)
  {
    bool scaleSD = m_sourceHeight < 720 && m_sourceWidth < 1280;
    bool scaleUp =
        (int)m_sourceHeight < m_viewRect.Height() && (int)m_sourceWidth < m_viewRect.Width();
    bool scaleFps =
        m_fps <
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAutoScaleMaxFps +
            0.01f;

    if (Supports(VS_SCALINGMETHOD_LANCZOS3_FAST) && scaleSD && scaleUp && scaleFps)
      m_scalingMethod = VS_SCALINGMETHOD_LANCZOS3_FAST;
    else
      m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_scalingMethod != previousMethod)
    m_reloadShaders = true;

  switch (m_scalingMethod)
  {
  case VS_SCALINGMETHOD_NEAREST:
  case VS_SCALINGMETHOD_LINEAR:
  {
    // TODO: GL creates DefaultFilterShader here (or StretchFilterShader for
    // non-linear stretch). Add when non-linear stretch is ported to GLES.
    SetTextureFilter(m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR);
    m_renderQuality = RQ_SINGLEPASS;
    return;
  }
  case VS_SCALINGMETHOD_LANCZOS3_FAST:
  case VS_SCALINGMETHOD_SPLINE36_FAST:
  {
    // On GLES 3.1+, FAST scalers use a single-pass combined YUV+convolution shader
    // (YUV2RGBFilterShader with textureGather). On lower versions, fall through to
    // multi-pass FBO path. Matches GL 4.0+ single-pass / GL <4.0 multi-pass pattern.
    // On GLES, VAAPI maps to SHADER_NV12_RRG (GL maps it to SHADER_NV12).
    // Only patterns the filter shader implements may pass: >8-bit planar
    // (XBMC_YV12_HI) has no sampling block there and takes the multipass path.
    EShaderFormat fmt = GetShaderFormat();
    if (fmt == SHADER_NV12 || fmt == SHADER_NV12_RRG || fmt == SHADER_YV12)
    {
      uint32_t major, minor;
      m_renderSystem->GetRenderVersion(major, minor);
      if (major >= 3 && minor >= 1)
      {
        SetTextureFilter(GL_LINEAR);
        m_renderQuality = RQ_SINGLEPASS;
        return;
      }
    }

    [[fallthrough]];
  }

  case VS_SCALINGMETHOD_LANCZOS2:
  case VS_SCALINGMETHOD_SPLINE36:
  case VS_SCALINGMETHOD_LANCZOS3:
  case VS_SCALINGMETHOD_CUBIC_B_SPLINE:
  case VS_SCALINGMETHOD_CUBIC_MITCHELL:
  case VS_SCALINGMETHOD_CUBIC_CATMULL:
  case VS_SCALINGMETHOD_CUBIC_0_075:
  case VS_SCALINGMETHOD_CUBIC_0_1:
  {
    if (m_renderMethod & RENDER_GLSL)
    {
      if (!m_fbo.fbo.Initialize())
      {
        CLog::Log(LOGERROR, "GLES: Error initializing FBO");
        break;
      }

      // m_intermediateFormat and m_intermediateType are set in the constructor from
      // hqscalerprecision setting. Try requested format first, fall back to GL_RGBA
      // if unsupported (e.g. GLES 2.0 context where GL_RGB10_A2 / GL_RGBA16F are
      // not available).
      if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                            m_intermediateFormat, m_intermediateType, GL_NEAREST))
      {
        if (m_intermediateFormat != GL_RGBA)
        {
          m_intermediateFormat = GL_RGBA;
          m_intermediateType = GL_UNSIGNED_BYTE;
          if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                                GL_RGBA))
          {
            CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
            break;
          }
        }
        else
        {
          CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
          break;
        }
      }
    }

    // TODO: GL also passes m_nonLinStretch, m_intermediateGammaCorrection.
    // Add when non-linear stretch and gamma correction are ported to GLES.
    bool useDither = m_useDithering;
#ifdef HAVE_DVBRIDGE
    // Hades: the scaler of the second pass writes the picture to the window: the 3D LUT of the display goes there
    // (Lut3dTake()); made again without it where the GPU does not make it with it
    const CLut3dGLES* lut3d = Lut3dShaders();
    // (and dithered into an 8-bit window where Kodi's own dither is off: m_lutDither, Lut3dTake())
    // (and into the 8 bits of an Intel link: m_linkDither, LinkDitherTake())
    // (Hades: and of a picture whose bands are smoothed: m_bandsDither, ExtrasTake())
    useDither = m_useDithering || (m_lutDither && lut3d) || m_linkDither || m_bandsDither;
    m_pVideoFilterShader = new ConvolutionFilterShader(m_scalingMethod, useDither, lut3d);
    bool filterMade = m_pVideoFilterShader->CompileAndLink();
    if (!filterMade && lut3d)
    {
      delete m_pVideoFilterShader;
      m_pVideoFilterShader =
          new ConvolutionFilterShader(m_scalingMethod, m_useDithering || m_linkDither || m_bandsDither);
      filterMade = m_pVideoFilterShader->CompileAndLink();
      useDither = m_useDithering || m_linkDither || m_bandsDither;
      // (where it is made without the LUT, the LUT was why)
      if (filterMade)
        Lut3dShaderFailed("the scaler of the second pass");
    }
#else
    m_pVideoFilterShader = new ConvolutionFilterShader(m_scalingMethod, m_useDithering);
    const bool filterMade = m_pVideoFilterShader->CompileAndLink();
#endif
    if (!filterMade)
    {
      CLog::Log(LOGERROR, "GLES: Error compiling and linking video filter shader");
      break;
    }

    if (useDither && m_ditherTex)
    {
      bool ditherActive = true;
      unsigned int effectiveDitherDepth = m_ditherDepth;
      // Hades: the dither of the LUT alone (Kodi's off): into the 8 bits of the window
      if (!m_useDithering)
        effectiveDitherDepth = 8;
      else if (m_ditherDepth == 0)
      {
        GLint redBits = 0;
        glGetIntegerv(GL_RED_BITS, &redBits);
        // Use framebuffer depth on HDR displays; assume 8-bit on SDR displays
        // since the CRTC or display will truncate to 8-bit regardless of BO depth.
        if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
          effectiveDitherDepth = (redBits > 0) ? redBits : 8;
        else
          effectiveDitherDepth = 8;

        float scaleFactor = ScalingAboveThreshold();
        bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
        ditherActive = (m_srcFullRange != m_fullRange) || m_srcColorBits > effectiveDitherDepth ||
                       m_toneMap || downscaling;
#ifdef HAVE_DVBRIDGE
        // Hades: and the 3D LUT of the display where this pass applies it: its values fall between the codes of the
        // window (a slow gradient through a calibration, rounded to 8 bits: up to 0.38 of a code off over a block of
        // 16 pixels, in bands; dithered: 0.02)
        ditherActive = ditherActive || m_pVideoFilterShader->HasLut3d();
        // Hades: and a picture whose bands are smoothed
        ditherActive = ditherActive || m_bandsOn;
#endif
      }
      float ditherQuant = 0.0f;
#ifdef HAVE_DVBRIDGE
      // Hades (2.0): into the 8 bits of an Intel link, in the scale of its pipe (LinkDither.h)
      if (m_linkDither)
      {
        ditherActive = true;
        effectiveDitherDepth = 8;
        ditherQuant = KODI::WINDOWING::GBM::LINK_DITHER::Quant();
      }
#endif
      static_cast<ConvolutionFilterShader*>(m_pVideoFilterShader)
          ->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth, dither_size,
                              ditherQuant);
    }

    CLog::Log(LOGINFO, "GLES: FBO intermediate format {:#x}",
              static_cast<unsigned>(m_intermediateFormat));
    CLog::Log(LOGINFO, "GLES: Selecting multi pass rendering");
    SetTextureFilter(GL_LINEAR);
    m_renderQuality = RQ_MULTIPASS;
      return;
  }
  case VS_SCALINGMETHOD_BICUBIC_SOFTWARE:
  case VS_SCALINGMETHOD_LANCZOS_SOFTWARE:
  case VS_SCALINGMETHOD_SINC_SOFTWARE:
  case VS_SCALINGMETHOD_SINC8:
  {
    CLog::Log(LOGERROR, "GLES: TODO: This scaler has not yet been implemented");
    break;
  }
  default:
    break;
  }

  CLog::Log(LOGERROR, "GLES: Falling back to bilinear due to failure to init scaler");
  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  m_fbo.fbo.Cleanup();

  m_pVideoFilterShader = new DefaultFilterShader();
  if (!m_pVideoFilterShader->CompileAndLink())
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::UpdateVideoFilter: Error compiling and linking "
                        "default video filter shader");
  }

  SetTextureFilter(GL_LINEAR);
  m_renderQuality = RQ_SINGLEPASS;
}

void CLinuxRendererGLES::LoadShaders(int field)
{
  m_reloadShaders = false;
  // Hades: a showing kept was drawn with the shaders that go (KODI::REPEAT)
  m_repeatCopy.Reset();

  if (!LoadShadersHook())
  {
    int requestedMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
    CLog::Log(LOGDEBUG, "GLES: Requested render method: {}", requestedMethod);

    ReleaseShaders();

    switch(requestedMethod)
    {
      case RENDER_METHOD_AUTO:
      case RENDER_METHOD_GLSL:
      {
        // Try GLSL shaders if supported and user requested auto or GLSL.
        if (glCreateProgram())
        {
          // Auto dithering (depth=0): decide per-video whether dithering is beneficial.
          // Shaders are always compiled with XBMC_DITHER when the setting is on.
          // The m_ditherEnabled uniform controls whether the shader applies dithering.
          bool ditherActive = true;
          unsigned int effectiveDitherDepth = m_ditherDepth;
          // Hades: the 3D LUT of the display where this pass applies it (UpdateVideoFilter() for a second pass), and
          // its dither into an 8-bit window where Kodi's own dither is off (m_lutDither, Lut3dTake())
          bool lutDithered = false;
          // Hades (2.0): ... and Kodi's dither into the 8 bits of an Intel link where this pass writes the picture to
          // the window (m_linkDither, LinkDitherTake(); a second pass has it in its own shader: UpdateVideoFilter())
          bool linkDithered = false;
#ifdef HAVE_DVBRIDGE
          lutDithered = m_renderQuality != RQ_MULTIPASS && Lut3dShaders() != nullptr;
          linkDithered = m_linkDither && m_renderQuality != RQ_MULTIPASS;
          // Hades: ... or of a picture whose bands are smoothed, into a window of 8 bits (m_bandsDither, ExtrasTake())
          linkDithered = linkDithered || (m_bandsDither && m_renderQuality != RQ_MULTIPASS);
#endif
          const bool useDither = m_useDithering || (m_lutDither && lutDithered) || linkDithered;
          if (!m_useDithering)
            effectiveDitherDepth = 8;
          else if (m_ditherDepth == 0 && m_ditherTex)
          {
            GLint redBits = 0;
            glGetIntegerv(GL_RED_BITS, &redBits);
            if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
              effectiveDitherDepth = (redBits > 0) ? redBits : 8;
            else
              effectiveDitherDepth = 8;

            float scaleFactor = ScalingAboveThreshold();
            bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
            ditherActive = (m_srcFullRange != m_fullRange) ||
                           m_srcColorBits > effectiveDitherDepth || m_toneMap || downscaling;
            // Hades: and the 3D LUT of the display where this pass applies it
            ditherActive = ditherActive || lutDithered;
#ifdef HAVE_DVBRIDGE
            // Hades: and a picture whose bands are smoothed
            ditherActive = ditherActive || (m_bandsOn && m_renderQuality != RQ_MULTIPASS);
#endif

            CLog::Log(LOGDEBUG,
                      "GLES: auto dither {} (depth={}, source={}bit, "
                      "rangeMismatch={}, toneMap={}, downscaling={}, lut3d={})",
                      ditherActive ? "on" : "off", effectiveDitherDepth, m_srcColorBits,
                      m_srcFullRange != m_fullRange, m_toneMap, downscaling, lutDithered);
          }
          float ditherQuant = 0.0f;
#ifdef HAVE_DVBRIDGE
          // Hades (2.0): into the 8 bits of an Intel link, in the scale of its pipe (LinkDither.h)
          if (m_linkDither && linkDithered)
          {
            ditherActive = true;
            effectiveDitherDepth = 8;
            ditherQuant = KODI::WINDOWING::GBM::LINK_DITHER::Quant();
          }
#endif

          EShaderFormat shaderFormat = GetShaderFormat();
          m_toneMapMethod = m_videoSettings.m_ToneMapMethod;
          // Hades: the chroma filter of this video's progressive pictures (the bob shader of
          // interlaced fields keeps Kodi's own sampling)
          const KODI::CHROMA::Drawn chroma = ChromaFilter();
          // Hades: the 3D LUT of the display (Lut3dTake()), in the shader that writes the picture to the window: the
          // YUV shader where the picture is drawn in one pass (a second pass, Kodi's scalers but the fast ones of
          // GLES 3.1, has it in its own shader: UpdateVideoFilter()). A shader that the GPU makes only without it is
          // made without it, and the LUT is not tried again (Lut3dShaderFailed()): never a video without a picture
          const CLut3dGLES* lut3d = nullptr;
#ifdef HAVE_DVBRIDGE
          if (m_renderQuality != RQ_MULTIPASS)
            lut3d = Lut3dShaders();
#endif

          // Try single-pass filter shader for FAST scalers on GLES 3.1+
          if (m_renderQuality == RQ_SINGLEPASS &&
              (m_scalingMethod == VS_SCALINGMETHOD_LANCZOS3_FAST ||
               m_scalingMethod == VS_SCALINGMETHOD_SPLINE36_FAST))
          {
            m_pYUVProgShader = new YUV2RGBFilterShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                                       m_toneMap, m_toneMapMethod, m_scalingMethod,
                                                       useDither, chroma, lut3d);
            // TODO: GL gates this on !m_cmsOn. Add when CMS is ported to GLES.
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);

            CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader with filter");

            bool filterMade = m_pYUVProgShader->CompileAndLink();
#ifdef HAVE_DVBRIDGE
            if (!filterMade && lut3d)
            {
              delete m_pYUVProgShader;
              m_pYUVProgShader = new YUV2RGBFilterShader(
                  shaderFormat, DrawnPrimaries(), m_srcPrimaries, m_toneMap, m_toneMapMethod,
                  m_scalingMethod, m_useDithering || linkDithered, chroma);
              m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);
              filterMade = m_pYUVProgShader->CompileAndLink();
              if (filterMade)
              {
                Lut3dShaderFailed("the YUV shader with the fast scaler of GLES 3.1");
                lut3d = nullptr;
              }
            }
#endif
            if (filterMade)
            {
              if ((m_useDithering || (useDither && lut3d) || linkDithered) && m_ditherTex)
                m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                    dither_size, ditherQuant);
              TellChroma(m_pYUVProgShader->Chroma());
              m_renderMethod = RENDER_GLSL;
              UpdateVideoFilter();
              break;
            }
            else
            {
              CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
              delete m_pYUVProgShader;
              m_pYUVProgShader = nullptr;
            }
          }

          // Fall back to regular progressive shader
          m_pYUVProgShader =
              new YUV2RGBProgressiveShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                           m_toneMap, m_toneMapMethod, useDither, chroma, lut3d);
          m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);
          bool progressiveMade = m_pYUVProgShader->CompileAndLink();
#ifdef HAVE_DVBRIDGE
          // Hades: ... made without the 3D LUT where it is not made with it (before the chroma is stepped down: a
          // LUT that the GPU does not take is no reason to draw the chroma another way)
          if (!progressiveMade && lut3d)
          {
            delete m_pYUVProgShader;
            m_pYUVProgShader =
                new YUV2RGBProgressiveShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                             m_toneMap, m_toneMapMethod,
                                             m_useDithering || linkDithered, chroma);
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);
            progressiveMade = m_pYUVProgShader->CompileAndLink();
            if (progressiveMade)
            {
              Lut3dShaderFailed("the YUV shader");
              lut3d = nullptr;
            }
          }
#endif
#ifdef HAVE_DVBRIDGE
          // Hades: ... or without its edges cleaned, where that is what it does not take
          if (!progressiveMade && m_pYUVProgShader->Chroma().edges)
          {
            CLog::Log(LOGWARNING, "Chroma: the shader with {} could not be made on this GPU; it is made without that",
                      KODI::CHROMA::Name(m_pYUVProgShader->Chroma()));
            m_chromaEdgesFailed = true;
            m_chroma.WantEdges(false);
            delete m_pYUVProgShader;
            m_pYUVProgShader =
                new YUV2RGBProgressiveShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                             m_toneMap, m_toneMapMethod, useDither, ChromaFilter(), lut3d);
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);
            progressiveMade = m_pYUVProgShader->CompileAndLink();
          }
#endif
          // Hades: a chroma filter that this GPU's compiler does not take leaves the video with the
          // samples where the video places them (or, failing that, Kodi's own way): never without a
          // picture, and from then on that level for the video
          for (KODI::CHROMA::Filter fewer :
               {KODI::CHROMA::Filter::SITED, KODI::CHROMA::Filter::KODI})
          {
            const KODI::CHROMA::Filter had = m_pYUVProgShader->ChromaFilter();
            if (progressiveMade || had == KODI::CHROMA::Filter::KODI ||
                static_cast<int>(had) >= static_cast<int>(fewer))
              continue;
            CLog::Log(LOGWARNING,
                      "Chroma: the shader with {} could not be made on this GPU; the chroma of this "
                      "video is drawn with {}",
                      KODI::CHROMA::Name(had), KODI::CHROMA::Name(fewer));
            delete m_pYUVProgShader;
            m_pYUVProgShader =
                new YUV2RGBProgressiveShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                             m_toneMap, m_toneMapMethod, useDither, fewer, lut3d);
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);
            progressiveMade = m_pYUVProgShader->CompileAndLink();
            m_chroma.Start(static_cast<int>(fewer));
            m_chromaTold = true; // (the line above says how it is drawn)
          }

          CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader");
          if (progressiveMade)
            TellChroma(m_pYUVProgShader->Chroma());

          m_pYUVBobShader = new YUV2RGBBobShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries,
                                                 m_toneMap, m_toneMapMethod, useDither, lut3d);
          m_pYUVBobShader->SetConvertFullColorRange(m_fullRange);
          bool bobMade = progressiveMade && m_pYUVBobShader->CompileAndLink();
#ifdef HAVE_DVBRIDGE
          // Hades: ... the fields of an interlaced video likewise
          if (progressiveMade && !bobMade && lut3d)
          {
            delete m_pYUVBobShader;
            m_pYUVBobShader =
                new YUV2RGBBobShader(shaderFormat, DrawnPrimaries(), m_srcPrimaries, m_toneMap,
                                     m_toneMapMethod, m_useDithering || linkDithered);
            m_pYUVBobShader->SetConvertFullColorRange(m_fullRange);
            bobMade = m_pYUVBobShader->CompileAndLink();
            if (bobMade)
              Lut3dShaderFailed("the YUV shader of the fields of an interlaced video");
          }
#endif

          if (bobMade)
          {
            // (Hades: the dither of the LUT alone only in shaders that have the LUT; a shader made without it has none)
            if ((m_useDithering || (useDither && lut3d) || linkDithered) && m_ditherTex)
            {
              m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                  dither_size, ditherQuant);
              m_pYUVBobShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                 dither_size, ditherQuant);
            }
            m_renderMethod = RENDER_GLSL;
            UpdateVideoFilter();
            break;
          }
          else
          {
            ReleaseShaders();
            CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
            m_renderMethod = -1;
            break;
          }
        }

        break;
      }
      default:
      {
        m_renderMethod = -1 ;
        CLog::Log(LOGERROR, "GLES: render method not supported");
      }
    }
  }
}

void CLinuxRendererGLES::ReleaseShaders()
{
  if (m_pYUVProgShader)
  {
    delete m_pYUVProgShader;
    m_pYUVProgShader = nullptr;
  }

  if (m_pYUVBobShader)
  {
    delete m_pYUVBobShader;
    m_pYUVBobShader = nullptr;
  }
}

void CLinuxRendererGLES::UnInit()
{
  CLog::Log(LOGDEBUG, "LinuxRendererGLES: Cleaning up GLES resources");
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  glFinish();
  m_barsMeasure.Release(); // (Hades: SubtitleBarsGLES.h)

#ifdef HAVE_DVBRIDGE
  // (first: the end of the native output publishes the player information once more)
  m_dvAsked = false;
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
  {
    window->SetDVBridgeViewKeepsOrdinary(false);
    window->SetDVBridgeSplitKeepsOrdinary(false);
  }
  if (m_dvRequested)
  {
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (window && !window->EndDVBridgeAfterVideo())
    {
      // The window system retries the restoration once no renderer draws natively.
      CLog::Log(LOGERROR, "DVBridge: cannot restore output during renderer teardown");
      window->SetDVBridgeRendererNative(false);
      return;
    }
    m_dvRequested = false;
  }
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
  {
    window->SetDVBridgeRendererNative(false);
    window->EndDVConversion();
  }
  m_dvConvert = false;
  m_dvConvertSdr = false;
  m_plainMap = false;
  // Hades: the table of the 3D LUT let go (the shaders are made again when the renderer is validated again)
  m_lut3d.Release();
  m_lut3dShaders = false;
  m_lut3d.ReleaseSteps();
  m_lut3dShape = 0;
  m_lutDither = false;
  m_lut3dOf = nullptr;
  m_lut3dSig = 0;
  m_extrasGl.reset();
#endif

  // YUV textures
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }

  if (m_bConfigured)
  {
    m_hdrFboActive = false;
    m_sdrAsHdr10 = false;
    m_sdrWide = false; // (Hades: its composite ends with the line below)
    CServiceBroker::GetWinSystem()->SetGuiCompositing(false);
    CServiceBroker::GetWinSystem()->SetHDR(nullptr);
    m_passthroughHDR = false;
    CServiceBroker::GetWinSystem()->SetColorimetry(nullptr);
    CServiceBroker::GetWinSystem()->SetVideoOutput(nullptr);
  }

  // cleanup framebuffer object if it was in use
  m_fbo.fbo.Cleanup();
  // Hades: and the copy of a showing (KODI::REPEAT)
  m_repeatCopy.Release();
  m_repeatCopy.Reset();
  m_repeatCadence.Reset();
  m_bValidated = false;
  m_bConfigured = false;
}

bool CLinuxRendererGLES::CreateTexture(int index)
{
  if (m_format == AV_PIX_FMT_NV12)
    return CreateNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    return CreatePackedYUVTexture(index);
  else
    return CreatePlanarYUVTexture(index);
}

void CLinuxRendererGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (m_format == AV_PIX_FMT_NV12)
    DeleteNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    DeletePackedYUVTexture(index);
  else
    DeletePlanarYUVTexture(index);
}

bool CLinuxRendererGLES::UploadTexture(int index)
{
  if (!m_buffers[index].videoBuffer)
  {
    return false;
  }

  if (m_buffers[index].loaded)
  {
    // ManageRenderArea() moves the source rectangle between the two eyes of a stereoscopic
    // source, which are drawn from the same buffer: the rectangles of its planes follow
    CalculateTextureSourceRects(index, 3);
    return true;
  }

  bool ret{false};

  YuvImage &dst = m_buffers[index].image;
  // Hades: two views that are still where the decoder wrote them go each to its half of the
  // textures, which are then the same as with both joined in memory first (HalvesUploadGLES.h)
  VideoHalves halves;
  const bool apart = m_buffers[index].videoBuffer->GetHalves(halves);
  if (apart && UploadHalves(index, halves))
  {
    m_buffers[index].loaded = true;
    return true;
  }
  m_buffers[index].videoBuffer->GetPlanes(dst.plane);
  m_buffers[index].videoBuffer->GetStrides(dst.stride);
  if (apart && !dst.plane[0]) // (no memory for the picture of both)
    return false;

  if (m_format == AV_PIX_FMT_NV12)
  {
    ret = UploadNV12Texture(index);
  }
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
  {
    ret = UploadPackedYUVTexture(index);
  }
  else
  {
    // default to planar YUV texture handlers
    ret = UploadPlanarYUVTexture(index);
  }

  if (ret)
  {
    m_buffers[index].loaded = true;
  }

  return ret;
}

bool CLinuxRendererGLES::Render(unsigned int flags, int index)
{
  // Hades: drawn by Kodi's own shaders, whole, or not (CaptureVideoOwnSize()): set where it is
  m_ownDrawn = -1;
#ifdef HAVE_DVBRIDGE
  // Hades: the stretch of the view mode, of this drawing alone (one of CaptureVideoOwnSize() is as the video has it)
  struct Stretched
  {
    explicit Stretched(double& value) : value(value) { value = StretchNow(); }
    ~Stretched() { value = 1.0; }
    double& value;
  } stretched(m_stretch);
  m_bandsIndex = -1;
#endif

  // obtain current field, if interlaced
  if( flags & RENDER_FLAG_TOP)
  {
    m_currentField = FIELD_TOP;
  }
  else if (flags & RENDER_FLAG_BOT)
  {
    m_currentField = FIELD_BOT;
  }
  else
  {
    m_currentField = FIELD_FULL;
  }

  // call texture load function
  if (!UploadTexture(index))
  {
    return false;
  }
  // Hades: subtitles in the black bars: the picture measured (SubtitleBarsTick())
  if (m_currentField == FIELD_FULL)
    SubtitleBarsTick(index);

#ifdef HAVE_DVBRIDGE
  if (m_dvConvert)
  {
    // Hades: reconstructed, for output as HDR10 or mapped to SDR. A picture that cannot be
    // reconstructed shows the last one that was, whole, in the same run of the stream
    // (DVBRIDGE::ConversionRepeats()); where none can stand in for it, its base layer by Kodi's
    // own way below, where that is the picture that the output is set up for
    // (DVConversionShowsBase(): not profile 5), else no video. (Hades: mapped to SDR, its base
    // layer mapped there by the bridge, as a picture of the stream is when it is not
    // reconstructed: m_dvConvertBaseMapped, profiles 7 and 8.1; where that cannot be drawn either,
    // Kodi's own way.)
    // After two seconds of film of those, this video plays as Kodi plays it
    // (ConfigChanged() then has the renderer configured for that). The same picture drawn again
    // (paused) is tried again, and counts once. (Hades: a frame with nothing to draw into the
    // window, DVBRIDGE::CONVERSION_NOT_ASKED, does not count: DVBRIDGE::ConversionGiveUpCount.)
    // (Hades: a field of a picture whose base layer is no picture by itself is rebuilt whole:
    // DVBRIDGE::ConversionDrawsWhole())
    const bool whole = DVBRIDGE::ConversionDrawsWhole(m_currentField != FIELD_FULL,
                                                      m_buffers[index].doviBaseIsPicture);
    m_dvConvertWhy = nullptr;
    const int drawn = whole ? RenderDVConversion(index) : -1;
    if (drawn >= 0 && m_passthroughHDR && !m_dvConvertSdr && StereoPacking() == 0)
      m_hdrDraw = HDRDraw::REBUILT;
    if (m_dvConvertGiveUp.Drawn(drawn, m_buffers[index].doviSerial))
      DVBRIDGE::ConversionFailed(DVConversionFailure(!whole).c_str(),
                                 DVBRIDGE::ConversionGiveUpCause::PICTURES);
    if (drawn >= 0 || !DVConversionShowsBase(index))
    {
      AfterRenderHook(index);
      return drawn >= 0;
    }
    if (m_dvConvertSdr && m_currentField == FIELD_FULL && RenderPlainMapping(index) >= 0)
    {
      AfterRenderHook(index);
      return true;
    }
  }
  // Hades: the reconstruction was given up in this video and its base layer is no picture by itself
  // (DVBRIDGE::ConversionGivenUpOf()): the video is stopping, and a renderer configured without the
  // bridge meanwhile (Configure(): the output did not take the signalling of the picture rebuilt)
  // does not draw that base layer in the wrong colours
  else if (DVBRIDGE::ConversionWithheld())
  {
    AfterRenderHook(index);
    return false;
  }
  // Hades: neither rebuilt nor sent natively, and its base layer is never shown by itself: nothing
  // below draws it, in false colours (DVBRIDGE::BaseLayerNeverShown()). A picture that came without
  // its metadata is counted by the decoder; one that has them, here
  if (m_buffers[index].doviBaseNever && (!m_dvRequested || m_hdr10Tunnel))
  {
    if (m_buffers[index].doviMetadata.Data() &&
        m_dvConvertGiveUp.Drawn(-1, m_buffers[index].doviSerial))
      DVBRIDGE::ConversionFailed(DVConversionFailure(false).c_str(),
                                 DVBRIDGE::ConversionGiveUpCause::PICTURES);
    AfterRenderHook(index);
    return false;
  }
  if (m_plainMap)
  {
    // Hades: mapped to SDR by the bridge. A picture that cannot be mapped shows the last one that
    // was, or where there is none Kodi's own tone mapping of it below (Hable); after two seconds
    // of film of those, this video plays as Kodi plays it (ConfigChanged()). One drawn again
    // (paused) counts once. A view outside the window or a capture says nothing about the GPU.
    const int drawn = m_currentField == FIELD_FULL ? RenderPlainMapping(index) : -1;
    if (m_plainGiveUp.Drawn(drawn, m_buffers[index].doviSerial))
      DVBRIDGE::PlainMappingFailed(DVBRIDGE::RendererFailureReason(
          m_currentField != FIELD_FULL, "its pictures could not be mapped"));
    if (drawn >= 0)
    {
      AfterRenderHook(index);
      return true;
    }
  }
  if (m_upscaled && m_stretch != 1.0 && !m_stretchTold)
  {
    m_stretchTold = true;
    CLog::Log(LOGINFO, "Upscaler: not used while the view mode stretches the edges of the picture more than its "
                       "middle: Kodi's scaler draws it, along that curve");
  }
  if (m_upscaled && m_stretch == 1.0)
  {
    // Hades: drawn as it is with the upscaler, by the bridge. A picture that cannot be shows the last
    // one that was, or where there is none Kodi's own way below; after two seconds of film of those,
    // this video goes on in Kodi's way (DVBRIDGE::UpscalerFailed(), ConfigChanged()). One drawn again
    // (paused) counts once. A view outside the window or a capture says nothing about the GPU.
    const int drawn = m_currentField == FIELD_FULL ? RenderUpscaled(index) : -1;
    if (drawn == 1 && m_passthroughHDR)
      m_scaledFrame = m_buffers[index].hdrFrame;
    if (m_upscaleGiveUp.Drawn(drawn, m_buffers[index].doviSerial))
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
              CServiceBroker::GetWinSystem()))
        window->DisableUpscaler(DVBRIDGE::RendererFailureReason(
            m_currentField != FIELD_FULL, "its pictures could not be drawn with it"));
    if (drawn >= 0)
    {
      if (drawn == 0)
        m_hdrDraw = HDRDraw::SCALE_REPEAT;
      AfterRenderHook(index);
      return true;
    }
  }
  if (m_dvRequested)
  {
    // (Hades, 2.0: a change of the upscaler settings while it plays, handed over with the output as it is)
    FollowNativeUpscaler();
    // (Hades: HDR over the tunnel draws the picture as it is: no metadata, nothing of Dolby Vision)
    const bool rendered = m_currentField == FIELD_FULL &&
                          (m_hdr10Tunnel ? RenderHdr10Tunnel(index) >= 0 : RenderDVBridge(index));
    // A frame the bridge could not prepare counts towards the fallback; a prepared one is
    // counted when it is presented.
    if (!rendered)
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
              CServiceBroker::GetWinSystem()))
        window->DVBridgeFrameShown(false, m_buffers[index].doviPts,
                                   m_hdr10Tunnel ? m_buffers[index].doviSerial : 0);
    AfterRenderHook(index);
    return rendered;
  }
  // Only the fallback calls this. An ordinary Kodi video never has to look up the bridge.
  if (m_dvConvert || m_plainMap || m_upscaled)
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      window->ClearConversionInfo();
#endif
  if (RenderHook(index))
  {
    ;
  }
  else if (m_renderMethod & RENDER_GLSL)
  {
#ifdef HAVE_DVBRIDGE
    // Hades: the planes of this picture, measured by the video analyser while it is open (its input:
    // TapScopesInput()), before it is drawn; nothing of them changes
    if (HADES_SCOPES::IsActive() && m_currentField == FIELD_FULL)
      TapScopesInput(index);
    // Hades: the 3D LUT of the display for this picture, and the shaders with it or without it (before the scaler of
    // a second pass is made: it may be the shader that applies it)
    Lut3dTake();
#endif
    UpdateVideoFilter();
    // Hades: a picture of the two passes shown again with nothing changed is copied from what its last
    // showing drew, the same bytes (KODI::REPEAT, RepeatKeyOf()), where the framebuffer of the first pass
    // still has that picture (CaptureVideoOwnSize() reads it); what a showing draws is kept where the
    // picture is shown again or the one before it was
    KODI::REPEAT::RepeatKey repeatKey;
    const bool repeatable = m_renderQuality == RQ_MULTIPASS && RepeatKeyOf(index, repeatKey);
    const bool repeatKeep = repeatable && m_repeatCadence.Keep(repeatKey.picture);
    const bool repeated =
        repeatable && m_repeatFboPicture == repeatKey.picture && m_repeatCopy.Restore(repeatKey);
    if (repeated && !m_repeatTold)
    {
      m_repeatTold = true;
      CLog::Log(LOGINFO,
                "GLES: a picture shown again with nothing changed is copied from its last showing "
                "({}x{} pixels), not drawn again by the two passes",
                repeatKey.rect[2] - repeatKey.rect[0], repeatKey.rect[3] - repeatKey.rect[1]);
    }
    // Hades: the GPU time of a progressive picture drawn with a chroma filter of more than one
    // sample, for its step-down (what came back of the pictures before it, first); not of a copy
    ChromaTimerCollect();
    bool chromaTimed = !repeated && m_currentField == FIELD_FULL && m_chroma.Timing() &&
                       m_pYUVProgShader && m_pYUVProgShader->Chroma() == m_chroma.Level();
#ifdef HAVE_DVBRIDGE
    // Hades: a picture that has more than what the video carries (PictureExtras.h) is timed for that, not for the
    // chroma, and with all of it; not one that is shown again, whose bands are smoothed already
    const bool extras = m_extrasIn && !repeated && m_extras.Any();
    const bool extrasNew = extras && m_extrasPicture != m_buffers[index].repeatSerial;
    if (extras)
      m_extrasPicture = m_buffers[index].repeatSerial;
    chromaTimed = extras ? extrasNew && m_extras.Timing() : chromaTimed;
    if (chromaTimed)
      ChromaTimerMark(true, extras ? m_extras.Generation() : 0);
    // Hades: its bands smoothed in planes of its own, and drawn into a framebuffer of its own where it is sharpened
    if (!repeated)
      BandsDraw(index);
    const bool sharpened = !repeated && SharpBegin(index);
#else
    if (chromaTimed)
      ChromaTimerMark(true);
#endif
    const auto draw = [&]()
    {
      switch(m_renderQuality)
      {
      case RQ_LOW:
      case RQ_SINGLEPASS:
      {
        RenderSinglePass(index, m_currentField);
        VerifyGLState();
        break;
      }
      case RQ_MULTIPASS:
      {
        if (repeated)
        {
          // (the state that the two passes leave, RenderFromFBO(); the viewport and the scissor box as the
          // first pass leaves them were set by RepeatKeyOf())
          glActiveTexture(GL_TEXTURE0);
          glBindTexture(GL_TEXTURE_2D, 0);
          glUseProgram(0);
          break;
        }
        RenderToFBO(index, m_currentField);
        RenderFromFBO();
        VerifyGLState();
        m_repeatFboPicture = repeatable ? repeatKey.picture : 0;
        break;
      }
      default:
        break;
      }
    };
    draw();
#ifdef HAVE_DVBRIDGE
    // Hades: ... and copied from there, sharpened; where the GPU does not do it, drawn as it is
    if (sharpened && !SharpEnd())
      draw();
#endif
    // Hades: a picture drawn whole by these shaders, which give it at its own size for a capture of
    // the video (CaptureVideoOwnSize())
    if (m_currentField == FIELD_FULL &&
        (m_renderQuality == RQ_LOW || m_renderQuality == RQ_SINGLEPASS ||
         m_renderQuality == RQ_MULTIPASS))
    {
      m_ownDrawn = index;
      m_ownDrawnMultiPass = m_renderQuality == RQ_MULTIPASS;
    }
    if (chromaTimed)
      ChromaTimerMark(false);
    // Hades: what a showing that can be copied drew, kept for the next where it is likely to be shown again
    // (after the GPU time of the chroma is measured: the copy is not the chroma's) (KODI::REPEAT)
    if (repeatable && !repeated)
    {
      if (repeatKeep)
        m_repeatCopy.Keep(repeatKey);
      else
        m_repeatCopy.Drop();
    }
#ifdef HAVE_DVBRIDGE
    // Hades: ... or, on a GPU without a timer, the refresh that the commit of this pass makes or misses with it
    // (CFlipChain), told with its level
    // (or with what it has besides: EXTRAS_TAG and the generation that is measured)
    if (extras ? extrasNew && m_extras.CountingRefreshes()
               : !repeated && m_currentField == FIELD_FULL && m_chroma.CountingRefreshes() && m_pYUVProgShader &&
                     m_pYUVProgShader->Chroma() == m_chroma.Level())
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
              CServiceBroker::GetWinSystem()))
        window->KodiPictureDrawn(extras ? EXTRAS_TAG + static_cast<int>(m_extras.Generation())
                                        : m_chroma.Tag());
#endif
#ifdef HAVE_DVBRIDGE
    // Hades: ... and whether it was applied, for kodi.log and the player information
    Lut3dDrawn();
#endif
  }
  else
  {
    return false;
  }

  AfterRenderHook(index);
  return true;
}

void CLinuxRendererGLES::RenderSinglePass(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(field);
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();
#ifdef HAVE_DVBRIDGE
  // Hades: or those with its bands smoothed
  if (field == FIELD_FULL)
    BindSmoothed(index);
#endif

  // (Hades: the shader that Lut3dDrawn() names)
  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader =
      KODI::FIELD_SHADER::Drawing<Shaders::GLES::BaseYUV2RGBGLSLShader>(
          field != FIELD_FULL, m_pYUVProgShader, m_pYUVBobShader);

  pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  SetChroma(pYUVShader, planes[1].texwidth, planes[1].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
#ifdef HAVE_DVBRIDGE
  m_lut3d.SetCodeBits(pYUVShader->CodeBits());
#endif
  pYUVShader->Enable();

  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat m_vert[4][3];
  GLfloat m_tex[3][4][2];

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, m_vert);
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, 0, m_tex[0]);
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, 0, m_tex[1]);
  glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, 0, m_tex[2]);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  glEnableVertexAttribArray(Vloc);

  // Setup vertex position values
  for(int i = 0; i < 4; i++)
  {
    m_vert[i][0] = m_rotatedDestCoords[i].x;
    m_vert[i][1] = m_rotatedDestCoords[i].y;
    m_vert[i][2] = 0.0f;// set z to 0
  }

  // Setup texture coordinates
  for (int i = 0; i < 3; i++)
  {
    m_tex[i][0][0] = m_tex[i][3][0] = planes[i].rect.x1;
    m_tex[i][0][1] = m_tex[i][1][1] = planes[i].rect.y1;
    m_tex[i][1][0] = m_tex[i][2][0] = planes[i].rect.x2;
    m_tex[i][2][1] = m_tex[i][3][1] = planes[i].rect.y2;
  }

#ifdef HAVE_DVBRIDGE
  // Hades: along the curve of the stretch, where the view mode has it
  if (m_stretch != 1.0)
  {
    const GLint coords[3] = {Yloc, Uloc, Vloc};
    DrawStretched(vertLoc, m_vert, coords, m_tex, 3);
  }
  else
#endif
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);

  VerifyGLState();

  pYUVShader->Disable();
  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  VerifyGLState();
}

bool CLinuxRendererGLES::RepeatKeyOf(int index, KODI::REPEAT::RepeatKey& key)
{
  const CPictureBuffer& buf = m_buffers[index];
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  // a whole picture, into the window, opaque, in 2D, on OpenGL ES 3 (glBlitFramebuffer())
  if (m_currentField != FIELD_FULL || buf.repeatSerial == 0 || !m_pYUVProgShader || !m_pYUVProgShader->OK() ||
      !m_pVideoFilterShader || gfx.GetStereoMode() != RenderStereoMode::OFF || StereoPacking() != 0 ||
      glIsEnabled(GL_BLEND))
    return false;
  unsigned int major = 0;
  unsigned int minor = 0;
  m_renderSystem->GetRenderVersion(major, minor);
  if (major < 3)
    return false;
  GLint draw = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &draw);
  if (static_cast<GLuint>(draw) != KODI::RENDERING::OutputFramebuffer())
    return false;
  // what the first pass checks before it draws: where it changes, the picture is drawn again
  CheckVideoParameters(index);
  if (m_reloadShaders || !m_fbo.fbo.IsValid())
    return false;
  key.format = KODI::REPEAT::CRepeatCopyGLES::KeptFormat();
  if (key.format == 0)
    return false;
  // where the second pass draws it (RenderFromFBO()), with the viewport and the scissor box that the first pass
  // leaves (RenderToFBO(), set here as it sets them): the pixels whose centres it covers
  CRect viewRect;
  m_renderSystem->GetViewPort(viewRect);
  m_renderSystem->SetViewPort(viewRect);
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  GLint scissor[4];
  const bool scissorOn = glIsEnabled(GL_SCISSOR_TEST);
  if (scissorOn)
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
  float x[4];
  float y[4];
  for (int i = 0; i < 4; ++i)
  {
    float z = 0.0f;
    if (!CMatrixGL::Project(m_rotatedDestCoords[i].x, m_rotatedDestCoords[i].y, 0.0f, glMatrixModview.Get(),
                            glMatrixProject.Get(), viewport, &x[i], &y[i], &z))
      return false;
  }
  if (!KODI::REPEAT::CoveredPixels(x, y, viewport, scissorOn ? scissor : nullptr, key.rect))
    return false;
  // what it is drawn with
  if (m_videoSettings != m_repeatSettings)
  {
    m_repeatSettings = m_videoSettings;
    ++m_repeatSettingsChanges;
  }
  key.picture = buf.repeatSerial;
  key.inputs.Clear();
  key.inputs.Add(m_sourceRect.x1).Add(m_sourceRect.y1).Add(m_sourceRect.x2).Add(m_sourceRect.y2);
  key.inputs.Add(m_sourceWidth).Add(m_sourceHeight).Add(m_renderOrientation);
  key.inputs.Add(m_repeatSettingsChanges);
  key.inputs.Add(static_cast<int>(m_scalingMethod)).Add(m_pYUVProgShader).Add(m_pVideoFilterShader);
  key.inputs.Add(static_cast<int>(m_pYUVProgShader->ChromaFilter())).Add(m_pYUVProgShader->Chroma().edges);
  key.inputs.Add(m_chroma.Tag());
  key.inputs.Add(m_fullRange).Add(m_toneMap).Add(m_passthroughHDR).Add(m_sdrWide);
  key.inputs.Add(static_cast<int>(m_intermediateFormat)).Add(m_fbo.fbo.Texture());
#ifdef HAVE_DVBRIDGE
  key.inputs.Add(m_lut3dOf).Add(m_lut3dSig).Add(m_lut3dShaders).Add(m_lut3d.Valid()).Add(m_lut3d.From());
  key.inputs.Add(m_lut3d.Shape()).Add(m_lut3dSteps);
  // Hades: ... and what it has besides (PictureExtras.h)
  key.inputs.Add(m_bandsOn).Add(m_sharpTarget).Add(m_sharpTarget ? m_sharpness : 0.0f).Add(m_sharpLink).Add(m_stretch);
#endif
  return true;
}

void CLinuxRendererGLES::RenderToFBO(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(m_currentField);
  }

  //! @todo Believed dead: every FBO invalidation clears m_bValidated, and
  //! ValidateRenderTarget resets the filter cache so UpdateVideoFilter
  //! recreates the FBO before any multipass render. Kept as a failsafe
  //! against unenumerated invalidation paths.
  if (!m_fbo.fbo.IsValid())
  {
    CLog::Log(LOGWARNING, "GLES: multipass FBO invalid at render time, recreating");

    if (!m_fbo.fbo.Initialize())
    {
      CLog::Log(LOGERROR, "GLES: Error initializing FBO");
      return;
    }

    // Recreate with the format/type UpdateVideoFilter settled on, so the
    // intermediate FBO keeps the bit depth configured by hqscalerprecision.
    if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                          m_intermediateFormat, m_intermediateType, GL_NEAREST))
    {
      CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
      return;
    }
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);
  VerifyGLState();

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);
  VerifyGLState();

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);
  VerifyGLState();

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();
#ifdef HAVE_DVBRIDGE
  // Hades: or those with its bands smoothed
  if (field == FIELD_FULL)
    BindSmoothed(index);
#endif

  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader = m_pYUVProgShader;
  // make sure the yuv shader is loaded and ready to go
  if (!pYUVShader || (!pYUVShader->OK()))
  {
    CLog::Log(LOGERROR, "GLES: YUV shader not active, cannot do multipass render");
    return;
  }

  // Hades: the framebuffer that this pass draws into, bound again for the second pass where it is not that of
  // the window, which EndRender() binds (KODI::RENDERING::OutputFramebuffer())
  GLint drawTarget = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &drawTarget);
  m_fbo.fbo.BeginRender();
  VerifyGLState();

  pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  SetChroma(pYUVShader, planes[1].texwidth, planes[1].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  VerifyGLState();

  glMatrixModview.Push();
  glMatrixModview->LoadIdentity();
  glMatrixModview.Load();

  glMatrixProject.Push();
  glMatrixProject->LoadIdentity();
  glMatrixProject->Ortho2D(0, m_sourceWidth, 0, m_sourceHeight);
  glMatrixProject.Load();

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
#ifdef HAVE_DVBRIDGE
  m_lut3d.SetCodeBits(pYUVShader->CodeBits());
#endif

  CRect viewport;
  m_renderSystem->GetViewPort(viewport);
  glViewport(0, 0, m_sourceWidth, m_sourceHeight);
  glScissor(0, 0, m_sourceWidth, m_sourceHeight);

  if (!pYUVShader->Enable())
  {
    CLog::Log(LOGERROR, "GLES: Error enabling YUV shader");
  }

  m_fbo.width  = planes[0].rect.x2 - planes[0].rect.x1;
  m_fbo.height = planes[0].rect.y2 - planes[0].rect.y1;

  if (m_textureTarget == GL_TEXTURE_2D)
  {
    m_fbo.width  *= planes[0].texwidth;
    m_fbo.height *= planes[0].texheight;
  }

  m_fbo.width  *= planes[0].pixpertex_x;
  m_fbo.height *= planes[0].pixpertex_y;

  // 1st Pass to video frame size
  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat vert[4][3];
  GLfloat tex[3][4][2];

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, vert);
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, 0, tex[0]);
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, 0, tex[1]);
  glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, 0, tex[2]);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  glEnableVertexAttribArray(Vloc);

  // Setup vertex position values
  // Set vertex coordinates
  vert[0][0] = vert[3][0] = 0.0f;
  vert[0][1] = vert[1][1] = 0.0f;
  const Shaders::GLES::CFilterExtent width(m_fbo.width);
  const Shaders::GLES::CFilterExtent height(m_fbo.height);
  vert[1][0] = vert[2][0] = width.Span();
  vert[2][1] = vert[3][1] = height.Span();
  vert[0][2] = vert[1][2] = vert[2][2] = vert[3][2] = 0.0f;

  // Setup texture coordinates
  for (int i = 0; i < 3; i++)
  {
    tex[i][0][0] = tex[i][3][0] = planes[i].rect.x1;
    tex[i][0][1] = tex[i][1][1] = planes[i].rect.y1;
    const auto& rect = planes[i].rect;
    tex[i][1][0] = tex[i][2][0] = width.End(rect.x1, rect.x2);
    tex[i][2][1] = tex[i][3][1] = height.End(rect.y1, rect.y2);
  }

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);

  VerifyGLState();

  pYUVShader->Disable();

  glMatrixModview.PopLoad();
  glMatrixProject.PopLoad();

  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  m_renderSystem->SetViewPort(viewport);

  m_fbo.fbo.EndRender();
  if (static_cast<GLuint>(drawTarget) != KODI::RENDERING::OutputFramebuffer())
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(drawTarget));

  VerifyGLState();
}

void CLinuxRendererGLES::RenderFromFBO()
{
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_fbo.fbo.Texture());
  VerifyGLState();

  // Use regular normalized texture coordinates

  // 2nd Pass to screen size with optional video filter

  if (m_pVideoFilterShader)
  {
    GLint filter;
    if (!m_pVideoFilterShader->GetTextureFilter(filter))
    {
      filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
    }

    m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);
    m_pVideoFilterShader->SetSourceTexture(0);
    m_pVideoFilterShader->SetWidth(m_sourceWidth);
    m_pVideoFilterShader->SetHeight(m_sourceHeight);
    m_pVideoFilterShader->SetDrawnSize(m_fbo.width, m_fbo.height);
    m_pVideoFilterShader->SetAlpha(1.0f);
    m_pVideoFilterShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
    m_pVideoFilterShader->Enable();
  }
  else
  {
    GLint filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
    m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);
  }

  VerifyGLState();

  float imgwidth = m_fbo.width / m_sourceWidth;
  float imgheight = m_fbo.height / m_sourceHeight;

  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat vert[4][3];
  GLfloat tex[4][2];

  GLint vertLoc = m_pVideoFilterShader->GetVertexLoc();
  GLint loc = m_pVideoFilterShader->GetcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, vert);
  glVertexAttribPointer(loc, 2, GL_FLOAT, 0, 0, tex);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(loc);

  // Setup vertex position values
  for(int i = 0; i < 4; i++)
  {
    vert[i][0] = m_rotatedDestCoords[i].x;
    vert[i][1] = m_rotatedDestCoords[i].y;
    vert[i][2] = 0.0f; // set z to 0
  }

  // Setup texture coordinates
  tex[0][0] = tex[3][0] = 0.0f;
  tex[0][1] = tex[1][1] = 0.0f;
  tex[1][0] = tex[2][0] = imgwidth;
  tex[2][1] = tex[3][1] = imgheight;

#ifdef HAVE_DVBRIDGE
  // Hades: along the curve of the stretch, where the view mode has it
  if (m_stretch != 1.0)
    DrawStretched(vertLoc, vert, &loc, &tex, 1);
  else
#endif
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);

  glDisableVertexAttribArray(loc);
  glDisableVertexAttribArray(vertLoc);

  VerifyGLState();

  if (m_pVideoFilterShader)
  {
    m_pVideoFilterShader->Disable();
  }

  VerifyGLState();

  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();
}

//********************************************************************************************************/
// YUV texture creation, deletion, copying + clearing
//********************************************************************************************************/
bool CLinuxRendererGLES::UploadPlanarYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  if (im->bpp == 2)
  {
    // >8-bit: three separate GL_R16_EXT planes
    LoadPlane(buf.fields[FIELD_FULL][0], GL_RED, im->width, im->height, im->stride[0], im->bpp,
              im->plane[0]);

    LoadPlane(buf.fields[FIELD_FULL][1], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_FULL][2], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }
  else
  {
    // 8-bit: GL_LUMINANCE for Y/U, GL_ALPHA for V; Hades: or three GL_R8 planes that read as those
    // (CreatePlanarYUVTexture())
    const GLenum lumaFormat = m_planarR8 ? GL_RED : GL_LUMINANCE;
    const GLenum alphaFormat = m_planarR8 ? GL_RED : GL_ALPHA;
    LoadPlane(buf.fields[FIELD_FULL][0], lumaFormat, im->width, im->height, im->stride[0], im->bpp,
              im->plane[0]);

    LoadPlane(buf.fields[FIELD_FULL][1], lumaFormat, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_FULL][2], alphaFormat, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

bool CLinuxRendererGLES::UploadHalves(int source, const VideoHalves& halves)
{
  CPictureBuffer& buf = m_buffers[source];
  const YuvImage& im = buf.image;
  if (m_pixelStoreKey == 0 || (m_format != AV_PIX_FMT_YUV420P && m_format != AV_PIX_FMT_YUV420P10) ||
      !KODI::HALVES::Fit(halves, im.width, im.height, im.cshift_x, im.cshift_y, im.bpp))
    return false;
  // (a texture larger than its plane has an edge, which LoadPlane() fills)
  for (int plane = 0; plane < 3; ++plane)
  {
    const CYuvPlane& texture = buf.fields[FIELD_FULL][plane];
    if (texture.texwidth != (plane == 0 ? im.width : im.width >> im.cshift_x) ||
        texture.texheight != (plane == 0 ? im.height : im.height >> im.cshift_y))
      return false;
  }

  VerifyGLState();
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  for (int plane = 0; plane < 3; ++plane)
  {
    // (the formats of UploadPlanarYUVTexture())
    const GLenum format = im.bpp == 2 || m_planarR8 ? GL_RED
                          : plane == 2              ? GL_ALPHA
                                                    : GL_LUMINANCE;
    KODI::HALVES::UploadPlane(m_textureTarget, buf.fields[FIELD_FULL][plane].id, m_pixelStoreKey,
                              format, im.bpp, halves, plane,
                              plane == 0 ? im.width : im.width >> im.cshift_x,
                              plane == 0 ? im.height : im.height >> im.cshift_y);
  }
  VerifyGLState();

  CalculateTextureSourceRects(source, 3);
  return true;
}

void CLinuxRendererGLES::DeletePlanarYUVTexture(int index)
{
  YuvImage &im = m_buffers[index].image;

  if (m_buffers[index].fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (m_buffers[index].fields[f][p].id)
      {
        if (glIsTexture(m_buffers[index].fields[f][p].id))
        {
          glDeleteTextures(1, &m_buffers[index].fields[f][p].id);
        }

        m_buffers[index].fields[f][p].id = 0;
      }
    }
  }

  for(int p = 0; p < YuvImage::MAX_PLANES; p++)
  {
    im.plane[p] = nullptr;
  }
}

bool CLinuxRendererGLES::CreatePlanarYUVTexture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  unsigned p;
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  DeletePlanarYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;

  // Chroma subsampling derived from libavutil's pixdesc API. Works for any
  // planar YUV pix_fmt (4:2:0 / 4:2:2 / 4:4:4) without per-format checks.
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);
  im.cshift_x = desc ? desc->log2_chroma_w : 1;
  im.cshift_y = desc ? desc->log2_chroma_h : 1;

  buf.m_srcTextureBits = desc ? desc->comp[0].depth : 8;
  im.bpp = (buf.m_srcTextureBits > 8) ? 2 : 1;

  im.stride[0] = im.bpp * im.width;
  im.stride[1] = im.bpp * (im.width >> im.cshift_x);
  im.stride[2] = im.bpp * (im.width >> im.cshift_x);

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = im.stride[1] * (im.height >> im.cshift_y);
  im.planesize[2] = im.stride[2] * (im.height >> im.cshift_y);

  for (int i = 0; i < 3; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (!glIsTexture(m_buffers[index].fields[f][p].id))
      {
        glGenTextures(1, &m_buffers[index].fields[f][p].id);
        VerifyGLState();
      }
    }
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT ; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[2].texheight = planes[0].texheight >> im.cshift_y;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 3; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (im.bpp == 2)
      {
#if defined(GL_R16_EXT)
        glTexImage2D(m_textureTarget, 0, GL_R16_EXT, plane.texwidth, plane.texheight, 0, GL_RED,
                     GL_UNSIGNED_SHORT, nullptr);
#else
        CLog::Log(LOGERROR, "GLES: GL_R16_EXT undefined; cannot render >8-bit YUV");
        return false;
#endif
      }
      else if (m_planarR8)
      {
#if defined(GL_ES_VERSION_3_0)
        // Hades: GL_R8 (the same bytes), read as the GL_LUMINANCE texture of Y and U was (L, L, L, 1) and
        // as the GL_ALPHA one of V (its byte in alpha, where Kodi's shaders read it; the bridge's
        // libplacebo reads red), so that every shader of Kodi samples and filters the same values as
        // before; and a format that libplacebo can take, which GL_LUMINANCE and GL_ALPHA are not (the
        // upscalers of the bridge: CanUpscale())
        glTexImage2D(m_textureTarget, 0, GL_R8, plane.texwidth, plane.texheight, 0, GL_RED,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_R, GL_RED);
        glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_G, p == 2 ? GL_ZERO : GL_RED);
        glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_B, p == 2 ? GL_ZERO : GL_RED);
        glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_A, p == 2 ? GL_RED : GL_ONE);
#endif
      }
      else
      {
        GLint format;
        if (p == 2) // V plane needs an alpha texture
          format = GL_ALPHA;
        else
          format = GL_LUMINANCE;

        glTexImage2D(m_textureTarget, 0, format, plane.texwidth, plane.texheight, 0, format,
                     GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }
  return true;
}

//********************************************************************************************************
// NV12 Texture loading, creation and deletion
//********************************************************************************************************
bool CLinuxRendererGLES::UploadNV12Texture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
  {
    deinterlacing = false;
  }
  else
  {
    deinterlacing = true;
  }

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, im->bpp);

  if (deinterlacing)
  {
    // Load Odd Y field
    LoadPlane(buf.fields[FIELD_TOP][0] , GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0]);

    // Load Even Y field
    LoadPlane(buf.fields[FIELD_BOT][0], GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] + im->stride[0]) ;

    // Load Odd UV Fields
    LoadPlane(buf.fields[FIELD_TOP][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1]);

    // Load Even UV Fields
    LoadPlane(buf.fields[FIELD_BOT][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1] + im->stride[1]);

  }
  else
  {
    // Load Y plane
    LoadPlane(buf. fields[FIELD_FULL][0], GL_LUMINANCE,
              im->width, im->height,
              im->stride[0], im->bpp, im->plane[0]);

    // Load UV plane
    LoadPlane(buf.fields[FIELD_FULL][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[1], im->bpp, im->plane[1]);
  }

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

bool CLinuxRendererGLES::CreateNV12Texture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  // Delete any old texture
  DeleteNV12Texture(index);

  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;
  im.bpp = 1;

  im.stride[0] = im.width;
  im.stride[1] = im.width;
  im.stride[2] = 0;

  im.plane[0] = nullptr;
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  // Y plane
  im.planesize[0] = im.stride[0] * im.height;
  // packed UV plane
  im.planesize[1] = im.stride[1] * im.height / 2;
  // third plane is not used
  im.planesize[2] = 0;

  for (int i = 0; i < 2; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (!glIsTexture(buf.fields[f][p].id))
      {
        glGenTextures(1, &buf.fields[f][p].id);
        VerifyGLState();
      }
    }

    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 2; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (p == 1)
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE_ALPHA, plane.texwidth, plane.texheight, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
      }
      else
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE, plane.texwidth, plane.texheight, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }

  return true;
}

void CLinuxRendererGLES::DeleteNV12Texture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (buf.fields[f][p].id)
      {
        if (glIsTexture(buf.fields[f][p].id))
        {
          glDeleteTextures(1, &buf.fields[f][p].id);
        }

        buf.fields[f][p].id = 0;
      }
    }

    buf.fields[f][2].id = 0;
  }

  for(int p = 0; p < 2; p++)
  {
    im.plane[p] = nullptr;
  }
}

//********************************************************************************************************
// YUV422 packed Texture creation, deletion, copying + clearing
//********************************************************************************************************
bool CLinuxRendererGLES::UploadPackedYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  // Load YUYV plane
  LoadPlane(buf.fields[FIELD_FULL][0], GL_BGRA_EXT, im->width / 2, im->height, im->stride[0],
            im->bpp, im->plane[0]);

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

void CLinuxRendererGLES::DeletePackedYUVTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
    return;

  // finish up all textures, and delete them
  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (buf.fields[f][0].id)
    {
      if (glIsTexture(buf.fields[f][0].id))
      {
        glDeleteTextures(1, &buf.fields[f][0].id);
      }
      buf.fields[f][0].id = 0;
    }
    buf.fields[f][1].id = 0;
    buf.fields[f][2].id = 0;
  }

  im.plane[0] = nullptr;
}

bool CLinuxRendererGLES::CreatePackedYUVTexture(int index)
{
  if (!CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_format_BGRA8888))
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::CreatePackedYUVTexture - "
                        "GL_EXT_texture_format_BGRA8888 not supported");
    return false;
  }

  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  // Delete any old texture
  DeletePackedYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 0;
  im.cshift_y = 0;
  im.bpp = 1;

  im.stride[0] = im.width * 2;
  im.stride[1] = 0;
  im.stride[2] = 0;

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = 0;
  im.planesize[2] = 0;

  im.plane[0] = nullptr; // will be set in UploadTexture()
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (!glIsTexture(buf.fields[f][0].id))
    {
      glGenTextures(1, &buf.fields[f][0].id);
      VerifyGLState();
    }
    buf.fields[f][1].id = buf.fields[f][0].id;
    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth = im.width / 2;
    planes[0].texheight = im.height >> fieldshift;
    planes[1].texwidth = planes[0].texwidth;
    planes[1].texheight = planes[0].texheight;
    planes[2].texwidth = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 2;
      planes[p].pixpertex_y = 1;
    }

    CYuvPlane& plane = planes[0];
    if (plane.texwidth * plane.texheight == 0)
      continue;

    glBindTexture(m_textureTarget, plane.id);

    glTexImage2D(m_textureTarget, 0, GL_RGBA, plane.texwidth, plane.texheight, 0, GL_BGRA_EXT,
                 GL_UNSIGNED_BYTE, NULL);

    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    VerifyGLState();
  }

  return true;
}

//********************************************************************************************************
// SurfaceTexture creation, deletion, copying + clearing
//********************************************************************************************************
void CLinuxRendererGLES::SetTextureFilter(GLenum method)
{
  for (int i = 0; i < m_NumYUVBuffers; i++)
  {
    CPictureBuffer& buf = m_buffers[i];

    for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
    {
      for (int p = 0; p < 3; p++)
      {
        if(glIsTexture(buf.fields[f][p].id))
        {
          glBindTexture(m_textureTarget, buf.fields[f][p].id);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, method);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, method);
          VerifyGLState();
        }
      }
    }
  }
}

bool CLinuxRendererGLES::Supports(ERENDERFEATURE feature) const
{
#ifdef HAVE_DVBRIDGE
  // Hades: sharpened as it is copied to the window (PictureExtras.h), but for native Dolby Vision, bit for bit what the
  // specification composes; and stretched along a curve where the shaders of this renderer draw it
  if (feature == RENDERFEATURE_SHARPNESS)
    return !m_dvRequested;
  if (feature == RENDERFEATURE_NONLINSTRETCH)
    return !m_dvRequested && !m_dvConvert && !m_plainMap;
#endif
  if (feature == RENDERFEATURE_GAMMA ||
      feature == RENDERFEATURE_NOISE ||
      feature == RENDERFEATURE_SHARPNESS ||
      feature == RENDERFEATURE_NONLINSTRETCH)
  {
    return false;
  }

  if (feature == RENDERFEATURE_STRETCH ||
      feature == RENDERFEATURE_ZOOM ||
      feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_PIXEL_RATIO ||
      feature == RENDERFEATURE_POSTPROCESS ||
      feature == RENDERFEATURE_ROTATION ||
      feature == RENDERFEATURE_BRIGHTNESS ||
      feature == RENDERFEATURE_CONTRAST ||
      feature == RENDERFEATURE_TONEMAP)
  {
    return true;
  }

  return false;
}

bool CLinuxRendererGLES::SupportsMultiPassRendering()
{
  return true;
}

int CLinuxRendererGLES::ScalersFrom() const
{
  constexpr auto id = CSettings::SETTING_VIDEOPLAYER_HQSCALERS;
#ifdef HAVE_DVBRIDGE
  if (const auto profile = KODI::SETTINGS::PROFILES::Override(id, DVBRIDGE::VideoNumber()))
    return *profile;
#endif
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(id);
}

float CLinuxRendererGLES::ScalingAboveThreshold() const
{
  // Empty until ManageRenderArea has run, then the per-eye crop of a stereo source
  CRect source = m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
  // Hades: a picture drawn at its own size, to within half a pixel, is not scaled, whatever the
  // threshold. With "Enable high quality scalers for scaling above" at 0 %, a convolution of scale
  // 1 through an intermediate framebuffer took the place of the single pass that samples each
  // pixel where it is, as at any other threshold.
  if (std::abs(m_destRect.Width() - source.Width()) < 0.5f &&
      std::abs(m_destRect.Height() - source.Height()) < 0.5f)
    return 0.0f;
  float scaleX = m_destRect.Width() / source.Width();
  float scaleY = m_destRect.Height() / source.Height();
  float scaleFactor = (scaleX + scaleY) / 2.0f;
  float scalePercent = fabs(1.0f - scaleFactor) * 100;

  if (scalePercent < ScalersFrom())
    return 0.0f;

  // < 1.0 = downscale, > 1.0 = upscale
  return scaleFactor;
}

bool CLinuxRendererGLES::Supports(ESCALINGMETHOD method) const
{
  // nearest neighbor doesn't work on YUY2 and UYVY
  if (method == VS_SCALINGMETHOD_NEAREST && m_format != AV_PIX_FMT_YUYV422 &&
      m_format != AV_PIX_FMT_UYVY422)
  {
    return true;
  }

  if (method == VS_SCALINGMETHOD_LINEAR || method == VS_SCALINGMETHOD_AUTO)
  {
    return true;
  }

  if (method == VS_SCALINGMETHOD_CUBIC_B_SPLINE ||
      method == VS_SCALINGMETHOD_CUBIC_MITCHELL ||
      method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
      method == VS_SCALINGMETHOD_CUBIC_0_075 ||
      method == VS_SCALINGMETHOD_CUBIC_0_1 ||
      method == VS_SCALINGMETHOD_LANCZOS2 ||
      method == VS_SCALINGMETHOD_SPLINE36_FAST ||
      method == VS_SCALINGMETHOD_LANCZOS3_FAST ||
      method == VS_SCALINGMETHOD_SPLINE36 ||
      method == VS_SCALINGMETHOD_LANCZOS3)
  {
    // if scaling is below level, avoid hq scaling
    if (ScalingAboveThreshold() == 0.0f)
      return false;

    if (m_renderMethod & RENDER_GLSL)
    {
      return true;
    }
  }

  return false;
}

CRenderInfo CLinuxRendererGLES::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;
  info.ignoresPastPicture = true;
#ifdef HAVE_DVBRIDGE
  info.scene_mapped = m_sceneMapped;
#endif

  return info;
}

bool CLinuxRendererGLES::IsGuiLayer()
{
  // (Hades: SDR in BT.2020 composites the GUI over the video as HDR does)
  return !m_hdrFboActive && !m_sdrWide;
}

bool CLinuxRendererGLES::UnderGuiComposite()
{
#ifdef HAVE_DVBRIDGE
  // Hades: not native output (Dolby Vision, HDR over the tunnel), which draws the picture into a
  // frame of its own: m_hdrFboActive is the bridge's then
  if (m_dvRequested)
    return false;
#endif
  return !IsGuiLayer();
}

void CLinuxRendererGLES::CheckVideoParameters(int index)
{
  const CPictureBuffer& buf = m_buffers[index];
  const ETONEMAPMETHOD& toneMapMethod = m_videoSettings.m_ToneMapMethod;

  // Hades: SDR in BT.2020 ends where the picture is no longer SDR of BT.2020 primaries, or where
  // the composite of the GUI into BT.2020 is not on any more (fail closed: as Kodi draws it)
  if (m_sdrWide)
  {
    // (Hades: an HDR picture mapped to SDR in a wide container: while it is HDR; an SDR video in the container asked
    // for: while it is SDR)
    if (m_sdrWidePlain    ? !KODI::UTILS::SDRWIDE::PlainCandidate(buf.m_srcColTransfer)
        : m_sdrWideMapped ? !KODI::UTILS::SDRWIDE::MappedCandidate(buf.m_srcColTransfer)
                          : !KODI::UTILS::SDRWIDE::Candidate(buf.m_srcPrimaries, buf.m_srcColTransfer))
      SdrWideEnd("the primaries or the transfer of the video changed", buf.m_srcColSpace);
    else if (!CServiceBroker::GetWinSystem()->IsSdrWide())
      SdrWideEnd("the GUI composite into the wide container is not on any more", buf.m_srcColSpace);
    // (Hades: a 3D mode that puts both eyes into one picture; the eyes split side by side or one above the
    // other are drawn into it as a 2D picture is: SDRWIDE::Facts::stereo)
    else if (KODI::UTILS::STEREO3D::MixesEyes(
                 CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode()))
      SdrWideEnd("the output went into a 3D mode that puts both eyes into one picture",
                 buf.m_srcColSpace);
  }

  if (buf.m_srcPrimaries != m_srcPrimaries)
  {
    m_srcPrimaries = buf.m_srcPrimaries;
    m_reloadShaders = true;
  }

  bool toneMap = false;
  const bool streamIsHDRPQ =
      (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 && buf.m_srcPrimaries == AVCOL_PRI_BT2020);

  if (streamIsHDRPQ && !m_passthroughHDR && toneMapMethod != VS_TONEMAPMETHOD_OFF)
  {
    toneMap = true;
  }

  if (toneMap != m_toneMap || toneMapMethod != m_toneMapMethod)
  {
    m_reloadShaders = true;

    //! @todo HACK for #28468; clean up properly in Piers beta 2
    if (toneMap != m_toneMap)
    {
      VideoPicture tmp{};
      // (Hades: and without tone mapping, the colours as they are drawn: BT.709 where the HDR is
      // not passed through, KODI::UTILS::DrawnColorSpace(); before, the picture's BT.2020 again)
      tmp.color_space = toneMap ? AVCOL_SPC_UNSPECIFIED
                                : KODI::UTILS::DrawnColorSpace(buf.m_srcColSpace, m_passthroughHDR);
      tmp.iWidth = m_sourceWidth;
      tmp.iHeight = m_sourceHeight;
      CServiceBroker::GetWinSystem()->SetColorimetry(&tmp);
    }

    m_toneMap = toneMap;
    m_toneMapMethod = toneMapMethod;
  }
}

bool CLinuxRendererGLES::Chroma420()
{
  const EShaderFormat format = GetShaderFormat();
  if (format == SHADER_NV12 || format == SHADER_NV12_RRG)
    return true;
  if (format < SHADER_YV12 || format > SHADER_YV12_16)
    return false;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);
  return desc && desc->log2_chroma_w == 1 && desc->log2_chroma_h == 1;
}

KODI::CHROMA::Drawn CLinuxRendererGLES::ChromaFilter()
{
  if (!Chroma420())
    return KODI::CHROMA::Filter::KODI;
  // (the scaling method Nearest takes the chroma as it takes the luma: the sample nearest to each
  // pixel, now where the video places it)
  if (m_scalingMethod == VS_SCALINGMETHOD_NEAREST)
    return KODI::CHROMA::Filter::SITED;
  return m_chroma.Level();
}

void CLinuxRendererGLES::SetChroma(BaseYUV2RGBGLSLShader* shader, int width, int height) const
{
  shader->SetChroma(std::max(width, 1), std::max(height, 1),
                    KODI::CHROMA::ShiftOf(m_chromaLocation));
  // the filters of more than one sample read each sample at the centre of its texel, where a
  // bilinear filter of fixed-point weights may weigh a neighbour in by a step where the centre falls
  // a hair short of it: their chroma textures, bound to units 1 and 2, are read GL_NEAREST (the
  // others keep the filter that UpdateVideoFilter() or the renderer of the decoder gave them,
  // GL_LINEAR)
  // (SITED: the filter Kodi gives them, as UpdateVideoFilter() sets it, back where a level of more
  // samples set GL_NEAREST before a step down)
  const KODI::CHROMA::Filter filter = shader->ChromaFilter();
  if (filter == KODI::CHROMA::Filter::KODI)
    return;
  const GLint wanted = filter == KODI::CHROMA::Filter::LANCZOS3 ||
                               filter == KODI::CHROMA::Filter::SPLINE16 ||
                               (m_renderQuality == RQ_SINGLEPASS &&
                                m_scalingMethod == VS_SCALINGMETHOD_NEAREST)
                           ? GL_NEAREST
                           : GL_LINEAR;
  for (GLenum unit : {GL_TEXTURE1, GL_TEXTURE2})
  {
    glActiveTexture(unit);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, wanted);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, wanted);
  }
  glActiveTexture(GL_TEXTURE0);
}

void CLinuxRendererGLES::TellChroma(KODI::CHROMA::Drawn drawn)
{
  if (m_chromaTold)
    return;
  m_chromaTold = true;
  if (!Chroma420())
  {
    CLog::Log(LOGINFO,
              "Chroma: the chroma of this {}x{} video is not 4:2:0 in a format whose chroma the "
              "shaders take ({}): Kodi's own sampling",
              m_sourceWidth, m_sourceHeight,
              fmt::formatter<EShaderFormat>::ToString(GetShaderFormat()));
    return;
  }
  const bool nearest =
      drawn.filter == KODI::CHROMA::Filter::SITED && m_scalingMethod == VS_SCALINGMETHOD_NEAREST;
  CLog::Log(LOGINFO,
            "Chroma: the 4:2:0 chroma of this {}x{} video (its samples {}) is drawn with {}{}",
            m_sourceWidth, m_sourceHeight, KODI::CHROMA::LocationName(m_chromaLocation),
            nearest ? "the sample nearest to each pixel (scaling method Nearest)"
                    : KODI::CHROMA::Name(drawn),
            ChromaStepSaid());
}

std::string CLinuxRendererGLES::ChromaStepSaid() const
{
  using Measure = KODI::CHROMA::CStepDown::Measure;
  if (m_chroma.Forced())
    return ", as advancedsettings.xml asks (chromastep)";
  switch (m_chroma.HowMeasured())
  {
    case Measure::GPU_TIME:
      return m_chroma.Timing() ? ", a level down where the GPU time of its pictures says it does not keep up" : "";
    case Measure::MISSED_REFRESHES:
      return m_chroma.CountingRefreshes()
                 ? StringUtils::Format(", a level down where its pictures miss refreshes of the display (their GPU "
                                       "time cannot be measured: {})",
                                       ChromaQueries().absent)
                 : "";
    case Measure::NONE:
      break;
  }
  return StringUtils::Format("; its pictures can be neither timed ({}) nor their refreshes read (the flips of the "
                             "display have no fence): no step-down",
                             ChromaQueries().absent);
}

KODI::CHROMA::CStepDown::Measure CLinuxRendererGLES::ChromaMeasure() const
{
  using Measure = KODI::CHROMA::CStepDown::Measure;
  // the GPU time where the GPU has a timer (the same levels and bytes as ever); else the refreshes that the commits
  // of its pictures miss, where the window system reads the flips (CFlipChain)
  if (ChromaQueries().Usable())
    return Measure::GPU_TIME;
#ifdef HAVE_DVBRIDGE
  if (const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem());
      window && window->KodiFlipsKnown())
    return Measure::MISSED_REFRESHES;
#endif
  return Measure::NONE;
}

void CLinuxRendererGLES::ChromaFlipsCollect()
{
#ifdef HAVE_DVBRIDGE
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return;
  const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const double periodMs = fps > 0 ? 1000.0 / static_cast<double>(fps) : 0;
  for (const auto& outcome : window->KodiFlipsTake())
  {
    // Hades: of a picture with something besides (m_extras), where that is still what is measured
    if (outcome.tag >= EXTRAS_TAG)
    {
      if (outcome.tag == EXTRAS_TAG + static_cast<int>(m_extras.Generation()))
        if (const auto extra = m_extras.Presented(outcome.late, periodMs))
        {
          const auto& w = m_extras.Decided();
          ExtraTaken(*extra, StringUtils::Format("of {} pictures presented, {} missed their refresh of {:.1f} ms, in two "
                                                 "windows in a row: this GPU's time cannot be measured",
                                                 w.frames, w.lost, w.periodMs));
        }
      continue;
    }
    // (a picture drawn at the level before a change is not this level's)
    if (!m_chroma.CountingRefreshes() || outcome.tag != m_chroma.Tag())
      continue;
    const KODI::CHROMA::Drawn was = m_chroma.Level();
    const unsigned int windows = m_chroma.Windows();
    if (m_chroma.Presented(outcome.late, periodMs))
    {
      const auto& w = m_chroma.Last();
      CLog::Log(LOGWARNING,
                "Chroma: the chroma of this video is drawn with {} from now on, in place of {}: of {} pictures "
                "presented, {} missed their refresh of {:.1f} ms, in two windows in a row (this GPU's time cannot "
                "be measured: {})",
                KODI::CHROMA::Name(m_chroma.Level()), KODI::CHROMA::Name(was), w.frames, w.lost, w.periodMs,
                ChromaQueries().absent);
      m_reloadShaders = true;
      break;
    }
    if (windows == 0 && m_chroma.Windows() == 1)
    {
      const auto& w = m_chroma.Last();
      CLog::Log(LOGINFO,
                "Chroma: with {}, of the first {} pictures presented, {} missed their refresh of {:.1f} ms "
                "(counted by the flips of the display: this GPU's time cannot be measured)",
                KODI::CHROMA::Name(m_chroma.Level()), w.frames, w.lost, w.periodMs);
    }
  }
#endif
}

void CLinuxRendererGLES::ChromaTimerMark(bool begin, unsigned int extras)
{
  const ChromaTimerQueries& q = ChromaQueries();
  if (!q.Usable())
    return;
  if (!m_chromaTimersMade)
  {
    m_chromaTimersMade = true;
    for (auto& timer : m_chromaTimers)
    {
      q.gen(1, &timer.begin);
      q.gen(1, &timer.end);
    }
#ifdef HAVE_DVBRIDGE
    if (const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      window->GpuDisjointJoin(m_chromaDisjoint);
#endif
  }
  auto& timer = m_chromaTimers[m_chromaTimerIndex];
  if (!timer.begin || !timer.end)
    return;
  if (begin)
  {
    if (timer.pending)
      return; // (its result is not back yet: this picture is not timed)
    q.counter(timer.begin, GL_TIMESTAMP_EXT);
    timer.begun = true;
    timer.extras = extras;
  }
  else if (timer.begun)
  {
    q.counter(timer.end, GL_TIMESTAMP_EXT);
    timer.begun = false;
    timer.pending = true;
    m_chromaTimerIndex = (m_chromaTimerIndex + 1) % m_chromaTimers.size();
  }
}

void CLinuxRendererGLES::ChromaTimerCollect()
{
  // Hades: on a GPU without a timer, the refreshes that its pictures missed (CFlipChain)
  bool flips = m_chroma.HowMeasured() == KODI::CHROMA::CStepDown::Measure::MISSED_REFRESHES;
#ifdef HAVE_DVBRIDGE
  flips = flips || m_extras.CountingRefreshes();
#endif
  if (flips)
  {
    ChromaFlipsCollect();
    return;
  }
  const ChromaTimerQueries& q = ChromaQueries();
  if (!q.Usable() || !m_chromaTimersMade)
    return;
  // (a disjoint period makes the results in flight useless; the state is read once a frame by the window system for
  // every reader of GPU times, CGpuDisjoint, so that none takes another's notice; here where the window system is not
  // GBM's)
  bool disjoint = false;
#ifdef HAVE_DVBRIDGE
  if (auto* window =
          dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    disjoint = window->GpuDisjointLost(m_chromaDisjoint);
  else
#endif
  {
    GLint state = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &state);
    disjoint = state != 0;
  }
  const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const double periodMs = fps > 0 ? 1000.0 / static_cast<double>(fps) : 0;
  // An unavailable result may arrive after the driver has cleared its
  // disjoint flag. Keep that information with each affected query.
  if (disjoint)
    for (auto& timer : m_chromaTimers)
      if (timer.pending)
        timer.invalid = true;
  for (size_t n = 0; n < m_chromaTimers.size(); ++n)
  {
    auto& timer = m_chromaTimers[(m_chromaTimerIndex + n) % m_chromaTimers.size()];
    if (!timer.pending)
      continue;
    GLuint available = 0;
    q.getUiv(timer.end, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
    if (!available)
      break;
    timer.pending = false;
    if (timer.invalid)
    {
      timer.invalid = false;
      continue;
    }
    GLuint64 start = 0;
    GLuint64 finish = 0;
    q.getUi64v(timer.begin, GL_QUERY_RESULT_EXT, &start);
    q.getUi64v(timer.end, GL_QUERY_RESULT_EXT, &finish);
    if (finish <= start)
      continue;
    const double ms = static_cast<double>(finish - start) / 1e6;
#ifdef HAVE_DVBRIDGE
    // Hades: of a picture with something besides (m_extras), where that is still what is measured
    if (timer.extras != 0)
    {
      if (timer.extras != m_extras.Generation())
        continue;
      if (const auto extra = m_extras.Timed(ms, periodMs))
      {
        const auto& w = m_extras.Decided();
        ExtraTaken(*extra, StringUtils::Format("of {} pictures, {} took more than {:.0f} % of a refresh of {:.1f} ms of "
                                               "GPU time: {:.1f} ms on average, {:.1f} at most",
                                               w.frames, w.over, KODI::CHROMA::CStepDown::LOADED * 100, w.periodMs,
                                               w.averageMs, w.maxMs));
      }
      continue;
    }
#endif
    if (!m_chroma.Timing())
      continue;
    const KODI::CHROMA::Drawn was = m_chroma.Level();
    const unsigned int windows = m_chroma.Windows();
    ++m_chromaTimed;
    m_chromaSumMs += ms;
    if (m_chroma.Timed(ms, periodMs))
    {
      const auto& w = m_chroma.Last();
      CLog::Log(LOGWARNING,
                "Chroma: the chroma of this video is drawn with {} from now on, in place of {}: of "
                "{} pictures, {} took more than {:.0f} % of a refresh of {:.1f} ms of GPU time "
                "({:.1f} ms on average, {:.1f} at most)",
                KODI::CHROMA::Name(m_chroma.Level()), KODI::CHROMA::Name(was), w.frames, w.over,
                KODI::CHROMA::CStepDown::LOADED * 100, w.periodMs, w.averageMs, w.maxMs);
      m_reloadShaders = true;
      m_chromaTimed = 0;
      m_chromaSumMs = 0;
      // (the results still in flight are of the level before)
      for (auto& other : m_chromaTimers)
        other.pending = other.begun = false;
      break;
    }
    if (windows == 0 && m_chroma.Windows() == 1)
    {
      const auto& w = m_chroma.Last();
      CLog::Log(LOGINFO,
                "Chroma: with {}, the first {} pictures measured took {:.2f} ms of GPU time on "
                "average ({:.2f} at most, {} over {:.0f} % of the refresh) for a refresh of {:.1f} ms",
                KODI::CHROMA::Name(m_chroma.Level()), w.frames, w.averageMs, w.maxMs, w.over,
                KODI::CHROMA::CStepDown::LOADED * 100, w.periodMs);
    }
  }
}

void CLinuxRendererGLES::ReleaseChromaTimers()
{
  const ChromaTimerQueries& q = ChromaQueries();
  if (!m_chromaTimersMade || !q.Usable())
    return;
  for (auto& timer : m_chromaTimers)
  {
    if (timer.begin)
      q.del(1, &timer.begin);
    if (timer.end)
      q.del(1, &timer.end);
    timer = {};
  }
  m_chromaTimersMade = false;
}

#ifdef HAVE_DVBRIDGE
int CLinuxRendererGLES::StereoPacking() const
{
  // as ManageRenderArea() takes the half of each eye (CBaseRenderer: CONF_FLAGS_STEREO_MODE_SBS, _TAB)
  switch (CONF_FLAGS_STEREO_MODE_MASK(m_iFlags))
  {
    case CONF_FLAGS_STEREO_MODE_SBS:
      return static_cast<int>(KODI::UTILS::STEREO3D::Packing::SIDE_BY_SIDE);
    case CONF_FLAGS_STEREO_MODE_TAB:
      return static_cast<int>(KODI::UTILS::STEREO3D::Packing::TOP_AND_BOTTOM);
    default:
      return 0;
  }
}

void CLinuxRendererGLES::TellStereoVideo(const VideoPicture& picture, int transfer)
{
  namespace S = KODI::UTILS::STEREO3D;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return;
  if (S::PackingOf(picture.stereoMode) == S::Packing::NONE)
  {
    window->NoteStereoVideo("", "");
    return;
  }
  // what it goes out as: HDR as the output was told (PQ or HLG), else SDR in the container it was drawn into
  const char* signal = m_passthroughHDR ? (transfer == AVCOL_TRC_ARIB_STD_B67 ? "hlg" : "hdr10")
                       : !m_sdrWide     ? "sdr709"
                       : (m_sdrWideMapped || m_sdrWidePlain) && m_sdrContainer == 2 ? "sdrp3"
                                                                : "sdr2020";
  const bool hdrVideo = picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                        picture.color_transfer == AVCOL_TRC_ARIB_STD_B67 ||
                        picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
  const S::Choice choice = window->Stereo3DChoice();
  // ... and whether the choice for 3D video made it (of an HDR video only: an SDR one goes out as it is); at
  // Automatic, what Check this setup found of HDR in 3D on this display
  const bool hdrOut = m_passthroughHDR;
  const bool had = choice == S::Choice::HDR          ? hdrOut
                   : choice == S::Choice::SDR_BT2020 ? std::string_view(signal) == "sdr2020"
                   : choice == S::Choice::SDR_BT709  ? std::string_view(signal) == "sdr709"
                                                     : true;
  const char* by = S::ByCode(choice, window->Stereo3DHdr(), hdrVideo, had);
  // (the player information says it of an HDR video, which the choice is about: of an SDR one, such as a 3D Blu-ray,
  // its 3D row stays as it was)
  window->NoteStereoVideo(hdrVideo ? signal : "", by);
  const bool bridge = m_dvConvert || m_plainMap;
  CLog::Log(
      had ? LOGINFO : LOGWARNING, "3D video ({}x{}, {}): goes out as {}{}; {}", picture.iWidth,
      picture.iHeight, picture.stereoMode,
      std::string_view(signal) == "hdr10"     ? "HDR10 (PQ)"
      : std::string_view(signal) == "hlg"     ? "HLG"
      : std::string_view(signal) == "sdr2020" ? "SDR in BT.2020"
      : std::string_view(signal) == "sdrp3"   ? "SDR in DCI-P3 (D65)"
                                              : "SDR in BT.709",
      !hdrVideo ? " (an SDR video goes out as it is, whatever the choice for 3D video)"
      : choice == S::Choice::AUTOMATIC ? " (videoscreen.hades3dcolour: Automatic)"
      : had
          ? StringUtils::Format(" (as chosen for 3D video: {})", S::ChoiceName(choice))
          : StringUtils::Format(" (not {}, chosen for 3D video: the display or the output does not "
                                "take it here; the lines before say why)",
                                S::ChoiceName(choice)),
      bridge
          ? "drawn by the Dolby Vision bridge a view at a time, each view as the same picture in 2D"
          : "drawn by Kodi's own shaders, an eye at a time");
}
#endif

// Hades: the frame of the video at its own size (VideoFrameCapture.h): the picture presented last, where
// these shaders drew it whole (Render()), not rotated
bool CLinuxRendererGLES::CanCaptureVideoOwnSize() const
{
  // (Hades: nor an SDR picture that goes out in HDR10: a capture is tagged as the output is, PQ, and what this
  // renderer draws again is the SDR picture before it is converted; it is read where it is shown)
  if (m_ownDrawn < 0 || m_ownDrawn != m_iYUVRenderBuffer || m_renderOrientation != 0 || m_sdrAsHdr10)
    return false;
  return m_ownDrawnMultiPass ? m_fbo.fbo.IsValid() && m_fbo.width >= 1.0f && m_fbo.height >= 1.0f
                             : m_pYUVProgShader != nullptr;
}

bool CLinuxRendererGLES::CaptureVideoOwnSize(KODI::RENDERING::CAPTURE::CaptureResult& result,
                                             std::string& how)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (!CanCaptureVideoOwnSize())
    return false;

  ReadbackBuffer buffer;
  if (m_ownDrawnMultiPass)
  {
    // drawn in two passes: the first one drew the picture at its own size (the part of it that is
    // shown, from its corner: RenderToFBO()), which the second one scales to the screen with the
    // display's 3D LUT and the dither of the window, where they are on
    if (!ReadTextureCorner(m_fbo.fbo.Texture(), static_cast<unsigned int>(std::lround(m_fbo.width)),
                           static_cast<unsigned int>(std::lround(m_fbo.height)), buffer))
      return false;
    how = "the picture of Kodi's renderer before its scaler (the first of its two passes)";
  }
  else
  {
    // drawn in one pass: drawn again, the same picture with the same shader, into a picture of its
    // own size, one pixel of the picture to one (the display's 3D LUT left out, as a picture drawn
    // anywhere but into the window takes none: Lut3dTake() sets it again for the next frame)
    const unsigned int width = static_cast<unsigned int>(std::lround(m_sourceRect.Width()));
    const unsigned int height = static_cast<unsigned int>(std::lround(m_sourceRect.Height()));
    const bool deep = CServiceBroker::GetWinSystem()->GetOutputBitDepth() > 8;
    const int index = m_ownDrawn;
    const auto draw = [&]()
    {
      glMatrixModview.Push();
      glMatrixModview->LoadIdentity();
      glMatrixModview.Load();
      glMatrixProject.Push();
      glMatrixProject->LoadIdentity();
      glMatrixProject->Ortho2D(0, static_cast<float>(width), 0, static_cast<float>(height));
      glMatrixProject.Load();
      // (the top of the picture at y = 0: the first row of the framebuffer, read first)
      saveRotatedCoords();
      m_rotatedDestCoords[0] = CPoint(0.0f, 0.0f);
      m_rotatedDestCoords[1] = CPoint(static_cast<float>(width), 0.0f);
      m_rotatedDestCoords[2] = CPoint(static_cast<float>(width), static_cast<float>(height));
      m_rotatedDestCoords[3] = CPoint(0.0f, static_cast<float>(height));
#ifdef HAVE_DVBRIDGE
      m_lut3d.SetSignal(!m_fullRange, false);
#endif
      m_pYUVProgShader->SetAlpha(1.0f);
      RenderSinglePass(index, FIELD_FULL);
#ifdef HAVE_DVBRIDGE
      m_lut3d.SetSignal(!m_fullRange, m_lut3dShaders);
#endif
      restoreRotatedCoords();
      glMatrixProject.PopLoad();
      glMatrixModview.PopLoad();
      return true;
    };
    if (!DrawOwnSize(width, height, deep, draw, buffer))
      return false;
    how =
        StringUtils::Format("drawn again at its own size by Kodi's renderer, with the shader that "
                            "drew it ({} bits)",
                            deep ? 10 : 8);
  }

  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(buffer.pixels));
  result.width = buffer.width;
  result.height = buffer.height;
  result.stride = buffer.stride;
  result.format = buffer.format;
  return true;
}

#ifdef HAVE_DVBRIDGE
void CLinuxRendererGLES::TapScopesInput(int index)
{
  // Hades: the planes that Kodi's shaders draw this picture from, for the video analyser
  // (HADES_SCOPES::TapKodiInput()), in the textures that UploadTexture() filled, as ScopesPlanes()
  // says they hold it; the part of the source shown (m_sourceRect)
  const CPictureBuffer& buffer = m_buffers[index];
  const CYuvPlane* planes = buffer.fields[FIELD_FULL];
  HADES_SCOPES::InputSource in;
  if (m_textureTarget != GL_TEXTURE_2D || !planes[0].id || !planes[1].id || !ScopesPlanes(in) ||
      (in.planar && !planes[2].id))
    return;
  for (int i = 0; i < 3; ++i)
    in.textures[i] = planes[i].id;
  in.width = m_sourceWidth;
  in.height = m_sourceHeight;
  in.format.fullRange = buffer.m_srcFullRange;
  in.x0 = m_sourceRect.x1;
  in.y0 = m_sourceRect.y1;
  in.x1 = m_sourceRect.x2;
  in.y1 = m_sourceRect.y2;
  HADES_SCOPES::TapKodiInput(in, buffer.m_srcColSpace, buffer.m_srcPrimaries,
                             buffer.m_srcColTransfer);
}

bool CLinuxRendererGLES::ScopesPlanes(HADES_SCOPES::InputSource& in) const
{
  // Hades: 4:2:0 as UploadTexture() fills it: three planes (GL_R16 above 8 bits, the value in its low
  // bits; of 8 bits, V in GL_ALPHA where they are not GL_R8: m_planarR8) or NV12 (CbCr in
  // GL_LUMINANCE_ALPHA). Nothing else (a packed format) is read.
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);
  if (!desc || desc->nb_components != 3 || desc->log2_chroma_w != 1 || desc->log2_chroma_h != 1)
    return false;
  const int depth = desc->comp[0].depth;
  const bool threePlanes = (desc->flags & AV_PIX_FMT_FLAG_PLANAR) && desc->comp[0].plane == 0 &&
                           desc->comp[1].plane == 1 && desc->comp[2].plane == 2;
  if (m_format == AV_PIX_FMT_NV12)
    in.crAlpha = true;
  else if (threePlanes)
  {
    in.planar = true;
    in.crAlpha = depth <= 8 && !m_planarR8;
  }
  else
    return false;
  in.storage = depth > 8 ? 16 : 8;
  in.format.depth = depth;
  return true;
}
#endif
