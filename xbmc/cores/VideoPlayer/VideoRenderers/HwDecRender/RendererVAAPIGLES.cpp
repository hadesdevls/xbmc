/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVAAPIGLES.h"

#ifdef HAVE_DVBRIDGE
#endif

#include "../RenderFactory.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecUtils.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "utils/EGLFence.h"
#include "utils/GLUtils.h"
#include "utils/log.h"
#ifdef HAVE_DVBRIDGE
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesGL.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#endif

#include <memory>

using namespace VAAPI;
using namespace KODI::UTILS::EGL;

IVaapiWinSystem* CRendererVAAPIGLES::m_pWinSystem = nullptr;

CBaseRenderer* CRendererVAAPIGLES::Create(CVideoBuffer* buffer)
{
  CVaapiRenderPicture *vb = dynamic_cast<CVaapiRenderPicture*>(buffer);
  if (vb)
    return new CRendererVAAPIGLES();

  return nullptr;
}

void CRendererVAAPIGLES::Register(IVaapiWinSystem* winSystem,
                                  VADisplay vaDpy,
                                  EGLDisplay eglDisplay,
                                  bool& general,
                                  bool& deepColor)
{
  general = deepColor = false;

  int major_version, minor_version;
  if (vaInitialize(vaDpy, &major_version, &minor_version) != VA_STATUS_SUCCESS)
  {
    vaTerminate(vaDpy);
    return;
  }

  // Probe importable surface formats via vaExportSurfaceHandle.
  CCapabilities& caps = CDecoder::GetCaps();
  CVaapi2Texture::TestInteropFormats(vaDpy, eglDisplay, caps);

  CLog::Log(LOGDEBUG, "VAAPI EGL interop: {}", caps.ToString());

  // Bool out-params are views over caps for the OptionalsReg / WinSystem
  // boundary that still expresses capability as the general/deepColor pair.
  general = caps.Supports(AV_PIX_FMT_NV12);
  deepColor = caps.Supports(AV_PIX_FMT_P010);

  vaTerminate(vaDpy);

  if (general)
  {
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("vaapi", CRendererVAAPIGLES::Create);
    m_pWinSystem = winSystem;
  }
}

CRendererVAAPIGLES::CRendererVAAPIGLES() = default;

CRendererVAAPIGLES::~CRendererVAAPIGLES()
{
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }
#ifdef HAVE_DVBRIDGE
  // (Hades: the program of the widening, WidenForBridge())
  dvbridge_gl_widen_free(&m_dvWiden);
#endif
  // renderer destruction runs on the render thread with the GL context current
  m_texturePool.ReleaseAll();
}

bool CRendererVAAPIGLES::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  CVaapiRenderPicture *pic = dynamic_cast<CVaapiRenderPicture*>(picture.videoBuffer);
  if (pic->procPic.videoSurface != VA_INVALID_ID)
    m_isVAAPIBuffer = true;
  else
    m_isVAAPIBuffer = false;

  m_vaapiFourcc = pic->procPic.fourcc;

  if (m_isVAAPIBuffer)
  {
    InteropInfo interop;
    interop.textureTarget = GL_TEXTURE_2D;
    interop.eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    interop.eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    interop.glEGLImageTargetTexture2DOES =
        (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    interop.eglDisplay = m_pWinSystem->GetEGLDisplay();

    m_texturePool.ReleaseAll();
    m_texturePool.Init(interop);
    for (auto& tex : m_vaapiTextures)
      tex = nullptr;

    for (auto& fence : m_fences)
    {
      fence = std::make_unique<CEGLFence>(CRendererVAAPIGLES::m_pWinSystem->GetEGLDisplay());
    }
  }

  return CLinuxRendererGLES::Configure(picture, fps, orientation);
}

bool CRendererVAAPIGLES::ConfigChanged(const VideoPicture& picture)
{
#ifdef HAVE_DVBRIDGE
  if (DVBridgeConfigChanged(picture))
    return true;
#endif
  const auto* pic = dynamic_cast<const CVaapiRenderPicture*>(picture.videoBuffer);
  if (!pic)
    return true;

  const bool vaapi = pic->procPic.videoSurface != VA_INVALID_ID;
  return vaapi != m_isVAAPIBuffer || (vaapi && pic->procPic.fourcc != m_vaapiFourcc);
}

EShaderFormat CRendererVAAPIGLES::GetShaderFormat()
{
  if (!m_isVAAPIBuffer)
    return SHADER_NV12;

  // NV12 and P010/P012/P016 share the same channel layout. For P010 and
  // P012, SetColParams accounts for the padding in the 16-bit samples.
  // Packed 4:2:2 and 4:4:4 need their own layouts.
  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12:
    case VA_FOURCC_P010:
    case VA_FOURCC_P012:
    case VA_FOURCC_P016:
      return SHADER_NV12_RRG;
    case VA_FOURCC_Y210:
    case VA_FOURCC_Y212:
    case VA_FOURCC_Y216:
      return SHADER_Y210;
    case VA_FOURCC_AYUV:
    case VA_FOURCC_XYUV:
      return SHADER_AYUV;
    case VA_FOURCC_Y410:
      return SHADER_Y410;
    case VA_FOURCC_Y412:
    case VA_FOURCC_Y416:
      return SHADER_Y412;
    default:
      CLog::Log(LOGDEBUG, "CRendererVAAPIGLES::GetShaderFormat - unrecognized fourcc: {:#x}",
                m_vaapiFourcc);
      return SHADER_NV12_RRG;
  }
}

bool CRendererVAAPIGLES::LoadShadersHook()
{
  return false;
}

bool CRendererVAAPIGLES::RenderHook(int idx)
{
  return false;
}

#ifdef HAVE_DVBRIDGE
bool CRendererVAAPIGLES::DVFrameRejected(const char* stage)
{
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (m_dvRejected.Record(now))
    CLog::Log(LOGERROR,
              "DVBridge: VAAPI frame not usable stage={} failures={} vaapi_buffer={} "
              "texture_target=0x{:x} orientation={} fourcc=0x{:08x} source={}x{} "
              "source_rect={},{} {}x{}",
              stage, m_dvRejected.Count(), m_isVAAPIBuffer, m_textureTarget,
              m_renderOrientation, static_cast<uint32_t>(m_vaapiFourcc), m_sourceWidth,
              m_sourceHeight, m_sourceRect.x1, m_sourceRect.y1, m_sourceRect.Width(),
              m_sourceRect.Height());
  return false;
}

bool CRendererVAAPIGLES::CanRenderDVBridge(const VideoPicture& picture) const
{
  // Native decoder textures only. Postprocessed or rotated images need their own explicit
  // metadata/geometry mapping.
  const auto* pic = dynamic_cast<const CVaapiRenderPicture*>(picture.videoBuffer);
  if (!pic || pic->procPic.videoSurface == VA_INVALID_ID || m_textureTarget != GL_TEXTURE_2D ||
      m_renderOrientation != 0)
    return false;
  switch (pic->procPic.fourcc)
  {
    case VA_FOURCC_NV12:
    case VA_FOURCC_P010:
    case VA_FOURCC_P012:
    case VA_FOURCC_P016:
      break;
    default:
      return false;
  }
  // Called on the player thread: the geometry itself is computed by the render thread.
  return m_dvGeometryUsable;
}

bool CRendererVAAPIGLES::CanConvertDV(const VideoPicture& picture) const
{
  // Native decoder textures only, as for native output. The place and the size on the screen are
  // free: the reconstruction is scaled to where Kodi puts the picture. The picture itself is of
  // 4096x2304 at most, which is what the bridge takes (dvbridge_gl_frame_import()); one larger than
  // the 3840x2160 raster is scaled down to its place on it.
  const auto* pic = dynamic_cast<const CVaapiRenderPicture*>(picture.videoBuffer);
  if (!pic || pic->procPic.videoSurface == VA_INVALID_ID || m_textureTarget != GL_TEXTURE_2D ||
      m_renderOrientation != 0 || picture.iWidth < 1 || picture.iHeight < 1 ||
      !DVBRIDGE::SourceFitsRaster(static_cast<int>(picture.iWidth),
                                  static_cast<int>(picture.iHeight)))
    return false;
  switch (pic->procPic.fourcc)
  {
    case VA_FOURCC_NV12:
    case VA_FOURCC_P010:
    case VA_FOURCC_P012:
    case VA_FOURCC_P016:
      return true;
    default:
      return false;
  }
}

namespace
{
/*!
 * \brief Hades: the planes of a picture of a VAAPI surface as the bridge imports them: the layout,
 *        the size, where its chroma samples are and its two textures (\a planes: those of the
 *        whole frame, CPictureBuffer::fields[FIELD_FULL]), for RenderDVConversion(),
 *        RenderPlainMapping() and RenderHdr10Tunnel()
 * \return false for a layout that the bridge does not take (the layer is then not to be used)
 */
template<typename Planes>
bool PlanesOf(std::int32_t vaapiFourcc,
              unsigned int width,
              unsigned int height,
              AVChromaLocation chroma,
              const Planes& planes,
              CDVBridgeGLES::Layer& layer)
{
  switch (vaapiFourcc)
  {
    case VA_FOURCC_NV12:
      layer.layout = DVBRIDGE_NV12;
      break;
    case VA_FOURCC_P010:
      layer.layout = DVBRIDGE_P010;
      break;
    case VA_FOURCC_P012:
      layer.layout = DVBRIDGE_P012;
      break;
    case VA_FOURCC_P016:
      layer.layout = DVBRIDGE_P016;
      break;
    default:
      return false;
  }
  layer.width = width;
  layer.height = height;
  layer.chroma = chroma;
  for (int p = 0; p < 2; ++p)
  {
    const auto& plane = planes[p];
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                       static_cast<int>(plane.texheight)};
  }
  return true;
}

//! Hades: ... and the colour of a picture that is drawn as it is (RenderPlainMapping(),
//! RenderHdr10Tunnel()): its transfer, its range and its HDR10 metadata (0 where not known)
template<typename Buffer>
dvbridge_plain PlainColourOf(const Buffer& buffer)
{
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
  return plain;
}
} // namespace

int CRendererVAAPIGLES::RenderPlainMapping(int idx)
{
  // its planes and its colour (PlanesOf(), PlainColourOf())
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  const auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  if (!PlanesOf(m_vaapiFourcc, m_sourceWidth, m_sourceHeight, buffer.doviChroma,
                buffer.fields[FIELD_FULL], layer))
    return -1;
  layer.video = buffer.doviVideo;
  // (Hades: a picture of a 3D video, drawn a view at a time)
  layer.stereo = StereoPacking();
  // Hades: ... and its HDR10+ metadata, which guide the mapping where it has them (not for HDR over
  // the tunnel, which draws the picture as it is: RenderHdr10Tunnel())
  dvbridge_plain plain = PlainColourOf(buffer);
  PlainHdr10Plus(buffer.hdr10PlusDynamic, buffer.m_srcColTransfer, plain);
  // Hades (3.0): ... and the peak that the user typed for the film, where one is
  window->FilmPeakInto(buffer.doviVideo, plain);
  // Hades: ... and its own scene, measured, where it is mapped by it (videoscreen.hadeshdr10scenes)
  if (buffer.sceneMeasured && !plain.hdr10plus.present)
  {
    layer.pts = buffer.scenePts;
    layer.duration = buffer.doviDuration;
    window->SceneOf(layer, plain);
  }
  return window->RenderPlainMapping(layer, plain, m_sourceRect, m_destRect, buffer.doviSerial);
}

bool CRendererVAAPIGLES::CanUpscale(const VideoPicture& picture) const
{
  const auto* pic = dynamic_cast<const CVaapiRenderPicture*>(picture.videoBuffer);
  if (!pic || pic->procPic.videoSurface == VA_INVALID_ID || m_textureTarget != GL_TEXTURE_2D ||
      m_renderOrientation != 0 || picture.iWidth < 1 || picture.iHeight < 1 ||
      !DVBRIDGE::SourceFitsRaster(static_cast<int>(picture.iWidth),
                                  static_cast<int>(picture.iHeight)))
    return false;
  switch (pic->procPic.fourcc)
  {
    case VA_FOURCC_NV12:
    case VA_FOURCC_P010:
    case VA_FOURCC_P012:
    case VA_FOURCC_P016:
      return true;
    default:
      return false;
  }
}

int CRendererVAAPIGLES::RenderUpscaled(int idx)
{
  // Hades: its planes (PlanesOf()) and its colour as it is (UpscaleColourOf())
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  const auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  if (!PlanesOf(m_vaapiFourcc, m_sourceWidth, m_sourceHeight, buffer.doviChroma,
                buffer.fields[FIELD_FULL], layer))
    return -1;
  layer.video = buffer.doviVideo;
  dvbridge_plain plain{};
  UpscaleColourOf(idx, plain);
  return window->RenderUpscaled(layer, plain, m_sourceRect, m_destRect, buffer.doviSerial, BandsForBridge(idx));
}

int CRendererVAAPIGLES::RenderHdr10Tunnel(int idx)
{
  // Hades: an HDR picture of a VAAPI surface drawn as it is into the tunnel: its planes and its
  // colour as RenderPlainMapping() takes them, the place that Kodi gives it as for a picture mapped
  // to SDR
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  const auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  if (!PlanesOf(m_vaapiFourcc, m_sourceWidth, m_sourceHeight, buffer.doviChroma,
                buffer.fields[FIELD_FULL], layer))
    return -1;
  layer.pts = buffer.doviPts;
  return window->RenderHdr10Tunnel(layer, PlainColourOf(buffer), m_sourceRect, m_destRect,
                                   buffer.doviSerial);
}

int CRendererVAAPIGLES::RenderDVConversion(int idx)
{
  // (Hades: what the line says where the reconstruction is given up, until the window has the
  // picture: CLinuxRendererGLES::DVConversionFailure())
  m_dvConvertWhy = "its VAAPI surface could not be given to the bridge";
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  if (!PlanesOf(m_vaapiFourcc, m_sourceWidth, m_sourceHeight, buffer.doviChroma,
                buffer.fields[FIELD_FULL], layer))
    return -1;
  layer.baseTransfer = buffer.doviBaseTransfer;
  layer.video = buffer.doviVideo;
  // (Hades: an 8-bit picture of HLG sent as Dolby Vision, as the same picture in 10 bits)
  if (!WidenForBridge(idx, layer))
    return -1;
  // (Hades: a picture of a 3D video, drawn a view at a time)
  layer.stereo = StereoPacking();
  // A picture without a time has no enhancement picture either (they are paired by it)
  const bool timed = buffer.doviPts != DVD_NOPTS_VALUE;
  layer.pts = timed ? buffer.doviPts : 0.0;
  m_dvConvertWhy = nullptr;
  return window->RenderDVConversion(layer, timed ? buffer.doviEnhancement.get() : nullptr,
                                    buffer.doviMetadata, m_sourceRect, m_destRect,
                                    buffer.doviSerial, timed && buffer.doviLayerNotDecoded,
                                    buffer.doviEpoch, DVConversionShowsBase(idx), timed);
}

// Hades: a picture of HDR10 measured as Dolby Vision, queued for presentation: mapped and given to the
// measurement now, so that what it shows is known before it is shown (once a picture)
void CRendererVAAPIGLES::MeasureAhead(int idx)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;
  auto& buffer = m_buffers[idx];
  // Hades: or a PQ picture that the bridge maps by its own scene (videoscreen.hadeshdr10scenes): the
  // same measurement, its own pictures (CWinSystemGbmGLESContext::SceneMeasurePicture())
  if (buffer.sceneMeasured)
  {
    if (buffer.sceneMeasureQueued || !buffer.videoBuffer || !m_isVAAPIBuffer ||
        m_vaapiFourcc != VA_FOURCC_P010 || m_textureTarget != GL_TEXTURE_2D ||
        buffer.scenePts == DVD_NOPTS_VALUE)
      return;
    buffer.sceneMeasureQueued = true;
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (!window || !UploadTexture(idx))
      return;
    CDVBridgeGLES::Layer layer{};
    layer.layout = DVBRIDGE_P010;
    layer.width = m_sourceWidth;
    layer.height = m_sourceHeight;
    layer.chroma = buffer.doviChroma;
    layer.pts = buffer.scenePts;
    layer.duration = buffer.doviDuration;
    for (int p = 0; p < 2; ++p)
    {
      const auto& plane = buffer.fields[FIELD_FULL][p];
      layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                         static_cast<int>(plane.texheight)};
    }
    window->SceneMeasurePicture(layer);
    // (its surface is kept until the GPU has read it, as for the measurement below)
    AfterRenderHook(idx);
    return;
  }
  // (Hades: or an 8-bit picture of HLG sent as Dolby Vision, measured widened: WidenForBridge())
  const bool hlg8 =
      m_vaapiFourcc == VA_FOURCC_NV12 && buffer.doviBaseTransfer == DVBRIDGE::BASE_LAYER_HLG_TO_PQ;
  if (!buffer.doviMeasured || buffer.doviMeasureQueued || !buffer.videoBuffer || !m_isVAAPIBuffer ||
      (m_vaapiFourcc != VA_FOURCC_P010 && !hlg8) || m_textureTarget != GL_TEXTURE_2D ||
      buffer.doviPts == DVD_NOPTS_VALUE)
    return;
  buffer.doviMeasureQueued = true;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window || !UploadTexture(idx))
    return;
  CDVBridgeGLES::Layer layer{};
  layer.layout = hlg8 ? DVBRIDGE_NV12 : DVBRIDGE_P010;
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.pts = buffer.doviPts;
  layer.duration = buffer.doviDuration;
  for (int p = 0; p < 2; ++p)
  {
    const auto& plane = buffer.fields[FIELD_FULL][p];
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                      static_cast<int>(plane.texheight)};
  }
  if (!WidenForBridge(idx, layer))
    return;
  window->DVMeasurePicture(layer);
  // Hades: the GPU reads its planes for the measurement after this, whether or not the picture
  // is drawn: one let go without being drawn (late) keeps its buffer, and so its surface, until
  // that read is done (NeedBuffer()), as a drawn one does until its frame is (AfterRenderHook()
  // after Render()). With nvidia-vaapi-driver a surface given back is decoded into again at once
  // (CVideoSurfaces::SetReuseLast()).
  AfterRenderHook(idx);
}

bool CRendererVAAPIGLES::RenderDVBridge(int idx)
{
  // Native decoder textures only. Postprocessed/cropped/rotated images need
  // their own explicit metadata/geometry mapping and must not fall back here.
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return DVFrameRejected("vaapi-texture-or-orientation");
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  auto& buffer = m_buffers[idx];
  if (!window || !buffer.doviMetadata.Data() || buffer.doviPts == DVD_NOPTS_VALUE)
    return DVFrameRejected(!window ? "window" : "dolby-vision-metadata");
  CDVBridgeGLES::Layer layer{};
  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12: layer.layout = DVBRIDGE_NV12; break;
    case VA_FOURCC_P010: layer.layout = DVBRIDGE_P010; break;
    case VA_FOURCC_P012: layer.layout = DVBRIDGE_P012; break;
    case VA_FOURCC_P016: layer.layout = DVBRIDGE_P016; break;
    default: return DVFrameRejected("vaapi-surface-format");
  }
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.baseTransfer = buffer.doviBaseTransfer;
  layer.video = buffer.doviVideo;
  layer.pts = buffer.doviPts;
  layer.duration = buffer.doviDuration;
  for (int p = 0; p < 2; ++p)
  {
    const auto& plane = buffer.fields[FIELD_FULL][p];
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                      static_cast<int>(plane.texheight)};
  }
  // Hades: an 8-bit picture of HLG sent as Dolby Vision, as the same picture in 10 bits
  if (!WidenForBridge(idx, layer))
    return DVFrameRejected("hlg-8-bit-widening");
  // Hades: the picture's own HDR10+ metadata, where its Dolby Vision is made from them (Low-Latency)
  DVHdr10Plus(idx, layer.hdr10plus);
  // Hades: Dolby Vision metadata that Hades made (from HDR10+, or measured), not an RPU of the video
  layer.ownMetadata = buffer.doviFromHdr10Plus || buffer.doviMeasured;
  layer.fit = NativeFit();
  dvbridge_geometry geometry{};
  if (!DVGeometry(geometry))
    return DVFrameRejected("geometry");
  const bool prepared =
      window->RenderDVBridge(layer, buffer.doviEnhancement.get(), buffer.doviMetadata, geometry,
                             buffer.doviSerial, buffer.doviLayerNotDecoded, buffer.doviMeasured,
                             buffer.doviHdr10Plus);
  if (prepared && m_dvRejected.Count())
    m_dvRejected.Reset();
  return prepared;
}
#endif

#ifdef HAVE_DVBRIDGE
// Hades: an 8-bit picture of HLG sent as Dolby Vision given to the bridge as the same picture in 10
// bits (dvbridge_gl_widen.h), once a picture: by the measurement ahead of its drawing, or by its drawing
bool CRendererVAAPIGLES::WidenForBridge(int idx, CDVBridgeGLES::Layer& layer)
{
  if (layer.layout != DVBRIDGE_NV12 ||
      m_buffers[idx].doviBaseTransfer != DVBRIDGE::BASE_LAYER_HLG_TO_PQ)
    return true;
  dvbridge_gl_plane widened[3]{};
  auto& kept = m_dvWidened[idx];
  if (m_dvWidenedNow[idx])
  {
    // (the picture of this buffer was widened already: by the measurement, ahead of its drawing)
    for (int p = 0; p < 2; ++p)
      widened[p] = {kept.textures[p], kept.widths[p], kept.heights[p]};
  }
  else if (!dvbridge_gl_widen_nv12(&m_dvWiden, &kept, layer.width, layer.height, layer.planes,
                                   widened))
  {
    if (!m_dvWidenTold)
      CLog::Log(LOGWARNING,
                "DVBridge: an 8-bit HLG picture could not be given to the bridge as the "
                "same picture in 10 bits (the pass that widens it failed): it is not "
                "drawn as Dolby Vision");
    m_dvWidenTold = true;
    return false;
  }
  if (!m_dvWidenTold)
    CLog::Log(LOGINFO, "DVBridge: the 8-bit pictures of this HLG video are given to the bridge as "
                       "the same pictures in 10 bits (each code v as v << 2): the conversion to PQ "
                       "and the measurement are those of 10-bit HLG");
  m_dvWidenTold = true;
  m_dvWidenedNow[idx] = true;
  layer.layout = DVBRIDGE_P010;
  for (int p = 0; p < 3; ++p)
    layer.planes[p] = widened[p];
  return true;
}

bool CRendererVAAPIGLES::ScopesPlanes(HADES_SCOPES::InputSource& in) const
{
  // Hades: for the video analyser, the textures of UploadTexture(): a picture copied into Kodi's NV12
  // textures (UploadNV12Texture(): CbCr in GL_LUMINANCE_ALPHA), or the decoder's surface imported as
  // two (Y in GL_R8 or GL_R16, CbCr in GL_RG8 or GL_RG16, a value of more than 8 bits in the high bits
  // of its 16: GetShaderFormat()); 4:2:0 only, not the packed surfaces of 4:2:2 and 4:4:4
  in.planar = false;
  if (!m_isVAAPIBuffer)
  {
    in.crAlpha = true;
    in.storage = 8;
    in.format.depth = 8;
    return true;
  }
  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12:
      in.storage = in.format.depth = 8;
      return true;
    case VA_FOURCC_P010:
      in.storage = 16;
      in.shift = 6;
      in.format.depth = 10;
      return true;
    case VA_FOURCC_P012:
      in.storage = 16;
      in.shift = 4;
      in.format.depth = 12;
      return true;
    case VA_FOURCC_P016:
      in.storage = in.format.depth = 16;
      return true;
    default:
      return false;
  }
}
#endif

bool CRendererVAAPIGLES::CreateTexture(int index)
{
  if (!m_isVAAPIBuffer)
  {
    DeleteTexture(index);

    if (!CreateNV12Texture(index))
      return false;

    // Allocate backing memory for NV12 plane copy (base class leaves planes null).
    // CFFmpegPostproc AVFrame data may be recycled before upload, so we copy into
    // stable buffers — matching the GL renderer's approach.
    YuvImage& im = m_buffers[index].image;
    for (int i = 0; i < 2; i++)
      im.plane[i] = new uint8_t[im.planesize[i]];

    m_nv12Allocated[index] = true;
    return true;
  }

  CPictureBuffer &buf = m_buffers[index];
  YuvImage &im = buf.image;
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[0];

  DeleteTexture(index);

  im = {};
  std::fill(std::begin(planes), std::end(planes), CYuvPlane{});
  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;

  planes[0].id = 1;

  return true;
}

void CRendererVAAPIGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (!m_isVAAPIBuffer)
  {
    if (m_nv12Allocated[index])
    {
      YuvImage& im = m_buffers[index].image;
      for (int i = 0; i < 2; i++)
      {
        delete[] im.plane[i];
        im.plane[i] = nullptr;
      }
      m_nv12Allocated[index] = false;
    }
    DeleteNV12Texture(index);
    return;
  }

  CPictureBuffer &buf = m_buffers[index];
  buf.fields[FIELD_FULL][0].id = 0;
  buf.fields[FIELD_FULL][1].id = 0;
  buf.fields[FIELD_FULL][2].id = 0;
#ifdef HAVE_DVBRIDGE
  // (Hades: its widened planes, WidenForBridge())
  dvbridge_gl_widened_free(&m_dvWidened[index]);
#endif
}

bool CRendererVAAPIGLES::UploadTexture(int index)
{
  if (!m_isVAAPIBuffer)
  {
    CPictureBuffer& buf = m_buffers[index];
    CVaapiRenderPicture* pic = dynamic_cast<CVaapiRenderPicture*>(buf.videoBuffer);
    if (!pic || !pic->valid)
      return false;

    if (!buf.loaded)
    {
      YuvImage& dst = buf.image;
      YuvImage src;
      pic->GetPlanes(src.plane);
      pic->GetStrides(src.stride);
      CVideoBuffer::CopyNV12Picture(&dst, &src);
    }
    CalculateTextureSourceRects(index, 3);
    return UploadNV12Texture(index);
  }

  CPictureBuffer &buf = m_buffers[index];

  CVaapiRenderPicture *pic = dynamic_cast<CVaapiRenderPicture*>(buf.videoBuffer);

  if (!pic || !pic->valid)
  {
    return false;
  }

  m_vaapiTextures[index] = m_texturePool.Get(pic, m_vaapiTextures);
  if (!m_vaapiTextures[index])
  {
#ifdef HAVE_DVBRIDGE
    // Hades: counted for the 10 s lines of Dolby Vision in kodi.log, where the repeated warning of
    // the pool is folded into "Skipped N duplicate messages"
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      window->DVBaseImportFailed();
#endif
    return false;
  }

  YuvImage &im = buf.image;
  CYuvPlane (&planes)[3] = buf.fields[0];

  auto size = m_vaapiTextures[index]->GetTextureSize();
  planes[0].texwidth  = size.Width();
  planes[0].texheight = size.Height();

  // Packed 4:2:2 fourccs (YUY2 / Y210 / Y212 / Y216) hold two luma per
  // texel, so the GL texture covers half the source width with each texel
  // representing a (Y0, Cb, Y1, Cr) macropixel. Match the LinuxRendererGLES
  // YUYV path: halve texwidth (ceiling for odd widths) and tell the shader
  // pixpertex_x = 2.
  const bool packed422 = (m_vaapiFourcc == VA_FOURCC_Y210 || m_vaapiFourcc == VA_FOURCC_Y212 ||
                          m_vaapiFourcc == VA_FOURCC_Y216);
  if (packed422)
    planes[0].texwidth = (planes[0].texwidth + 1) / 2;

  planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
  planes[1].texheight = planes[0].texheight >> im.cshift_y;
  planes[2].texwidth  = planes[1].texwidth;
  planes[2].texheight = planes[1].texheight;

  for (int p = 0; p < 3; p++)
  {
    planes[p].pixpertex_x = packed422 ? 2 : 1;
    planes[p].pixpertex_y = 1;
  }

  // set textures
  planes[0].id = m_vaapiTextures[index]->GetTextureY();
  planes[1].id = m_vaapiTextures[index]->GetTextureVU();
  planes[2].id = m_vaapiTextures[index]->GetTextureVU();

  for (int p=0; p<2; p++)
  {
    glBindTexture(m_textureTarget, planes[p].id);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glBindTexture(m_textureTarget, 0);
    VerifyGLState();
  }

  CalculateTextureSourceRects(index, 3);
  return true;
}

void CRendererVAAPIGLES::AfterRenderHook(int index)
{
  if (m_fences[index])
  {
    m_fences[index]->DestroyFence();
    m_fences[index]->CreateFence();
  }
}

bool CRendererVAAPIGLES::NeedBuffer(int index)
{
  if (m_fences[index])
    return !m_fences[index]->IsSignaled();

  return false;
}

void CRendererVAAPIGLES::ReleaseBuffer(int index)
{
  if (m_fences[index])
    m_fences[index]->DestroyFence();

  if (m_isVAAPIBuffer)
    m_vaapiTextures[index] = nullptr;
#ifdef HAVE_DVBRIDGE
  // (Hades: the next picture of this buffer is widened anew, WidenForBridge())
  m_dvWidenedNow[index] = false;
#endif

  CLinuxRendererGLES::ReleaseBuffer(index);
}
