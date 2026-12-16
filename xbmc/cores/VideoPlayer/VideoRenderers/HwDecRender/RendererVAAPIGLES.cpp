/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVAAPIGLES.h"

#ifdef HAVE_DVBRIDGE
#include "DVViewGeometry.h"
#endif

#include "../RenderFactory.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecUtils.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "utils/EGLFence.h"
#include "utils/GLUtils.h"
#include "utils/log.h"
#ifdef HAVE_DVBRIDGE
#include "ServiceBroker.h"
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
  CVaapiRenderPicture *pic = dynamic_cast<CVaapiRenderPicture*>(picture.videoBuffer);
  if ((pic->procPic.videoSurface != VA_INVALID_ID && !m_isVAAPIBuffer) ||
      (pic->procPic.videoSurface == VA_INVALID_ID && m_isVAAPIBuffer))
    return true;

  return false;
}

EShaderFormat CRendererVAAPIGLES::GetShaderFormat()
{
  if (!m_isVAAPIBuffer)
    return SHADER_NV12;

  // Per-fourcc sampling path. Semi-planar 4:2:0 surfaces (NV12 / P010 /
  // P012 / P016) all share SHADER_NV12_RRG; Mesa imports their DMA-BUF as
  // GL_R16 / GL_RG16 textures whose normalized 0..1 sampled floats span
  // the full range regardless of underlying bit depth, so one shader
  // covers all 4:2:0 bit depths. Packed 4:2:2 and 4:4:4 each have their
  // own shader because their channel layouts differ.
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

bool CRendererVAAPIGLES::DVGeometry(dvbridge_geometry& geometry) const
{
  // Native output draws the whole picture, at its own aspect ratio, inside the 3840x2160
  // raster. Hades: zoom (a cropped source), stretching, pixels that are not square or a shift out
  // of the raster draw the part of the picture that Kodi shows where Kodi draws it, natively too
  // (a view in the geometry: DVBRIDGE::ViewGeometry()); they kept the ordinary output.
  if (m_sourceWidth == 0 || m_sourceHeight == 0 || m_sourceWidth > 3840 || m_sourceHeight > 2160)
    return false;
  const double aspect = static_cast<double>(m_sourceHeight) / m_sourceWidth;
  if (m_sourceRect.x1 != 0 || m_sourceRect.y1 != 0 || m_sourceRect.Width() != m_sourceWidth ||
      m_sourceRect.Height() != m_sourceHeight || m_destRect.x1 < -0.5f ||
      m_destRect.y1 < -0.5f || m_destRect.x2 > 3840.5f || m_destRect.y2 > 2160.5f ||
      std::abs(static_cast<double>(m_destRect.Width()) * aspect -
               static_cast<double>(m_destRect.Height())) > 1.5)
    return DVBRIDGE::ViewGeometry(static_cast<int>(m_sourceWidth),
                                  static_cast<int>(m_sourceHeight), m_sourceRect.x1,
                                  m_sourceRect.y1, m_sourceRect.x2, m_sourceRect.y2,
                                  m_destRect.x1, m_destRect.y1, m_destRect.x2, m_destRect.y2,
                                  geometry);
  // The 4:2:2 transport needs an even horizontal position and width (for example a 3586-pixel
  // wide picture pillarboxed at x = 127): move each side inwards to an even column, at most one
  // pixel, and take the height from that width, centred where Kodi placed the picture.
  const int left = std::clamp(2 * static_cast<int>(std::ceil(m_destRect.x1 / 2.0f - 0.01f)), 0, 3840);
  const int right =
      std::clamp(2 * static_cast<int>(std::floor(m_destRect.x2 / 2.0f + 0.01f)), 0, 3840);
  const int width = right - left;
  if (width <= 0)
    return false;
  const int height = std::min(2160, static_cast<int>(std::lround(width * aspect)));
  if (height <= 0)
    return false;
  const int top = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(m_destRect.y1 + m_destRect.y2) / 2.0 -
                                   height / 2.0)),
      0, 2160 - height);
  // (no view: the whole picture, as before)
  geometry = {static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight), left, top, width,
              height, {0.0f, 0.0f, 0.0f, 0.0f}};
  return true;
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
  // 3840x2160 at most, which is what the bridge takes (dvbridge_gl_frame_import()).
  const auto* pic = dynamic_cast<const CVaapiRenderPicture*>(picture.videoBuffer);
  if (!pic || pic->procPic.videoSurface == VA_INVALID_ID || m_textureTarget != GL_TEXTURE_2D ||
      m_renderOrientation != 0 || picture.iWidth < 1 || picture.iWidth > 3840 ||
      picture.iHeight < 1 || picture.iHeight > 2160)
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

int CRendererVAAPIGLES::RenderPlainMapping(int idx)
{
  // its planes, as RenderDVConversion() takes them
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  const auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12: layer.layout = DVBRIDGE_NV12; break;
    case VA_FOURCC_P010: layer.layout = DVBRIDGE_P010; break;
    case VA_FOURCC_P012: layer.layout = DVBRIDGE_P012; break;
    case VA_FOURCC_P016: layer.layout = DVBRIDGE_P016; break;
    default: return -1;
  }
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  for (int p = 0; p < 2; ++p)
  {
    const auto& plane = buffer.fields[FIELD_FULL][p];
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                      static_cast<int>(plane.texheight)};
  }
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
  return window->RenderPlainMapping(layer, plain, m_sourceRect, m_destRect, buffer.doviSerial);
}

int CRendererVAAPIGLES::RenderDVConversion(int idx)
{
  if (!m_isVAAPIBuffer || m_textureTarget != GL_TEXTURE_2D || m_renderOrientation != 0)
    return -1;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window)
    return -1;
  auto& buffer = m_buffers[idx];
  CDVBridgeGLES::Layer layer{};
  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12: layer.layout = DVBRIDGE_NV12; break;
    case VA_FOURCC_P010: layer.layout = DVBRIDGE_P010; break;
    case VA_FOURCC_P012: layer.layout = DVBRIDGE_P012; break;
    case VA_FOURCC_P016: layer.layout = DVBRIDGE_P016; break;
    default: return -1;
  }
  layer.width = m_sourceWidth;
  layer.height = m_sourceHeight;
  layer.chroma = buffer.doviChroma;
  layer.baseTransfer = buffer.doviBaseTransfer;
  layer.video = buffer.doviVideo;
  // A picture without a time has no enhancement picture either (they are paired by it)
  const bool timed = buffer.doviPts != DVD_NOPTS_VALUE;
  layer.pts = timed ? buffer.doviPts : 0.0;
  for (int p = 0; p < 2; ++p)
  {
    const auto& plane = buffer.fields[FIELD_FULL][p];
    layer.planes[p] = {plane.id, static_cast<int>(plane.texwidth),
                      static_cast<int>(plane.texheight)};
  }
  return window->RenderDVConversion(layer, timed ? buffer.doviEnhancement.get() : nullptr,
                                    buffer.doviMetadata, m_sourceRect, m_destRect,
                                    buffer.doviSerial, timed && buffer.doviLayerNotDecoded,
                                    buffer.doviEpoch, DVConversionShowsBase(idx));
}

void CRendererVAAPIGLES::ManageRenderArea()
{
  CLinuxRendererGLES::ManageRenderArea();
  dvbridge_geometry geometry{};
  m_dvGeometryUsable = DVGeometry(geometry);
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
  }
}

// Hades: a picture of HDR10 measured as Dolby Vision, queued for presentation: mapped and given to the
// measurement now, so that what it shows is known before it is shown (once a picture)
void CRendererVAAPIGLES::MeasureAhead(int idx)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;
  auto& buffer = m_buffers[idx];
  if (!buffer.doviMeasured || buffer.doviMeasureQueued || !buffer.videoBuffer || !m_isVAAPIBuffer ||
      m_vaapiFourcc != VA_FOURCC_P010 || m_textureTarget != GL_TEXTURE_2D ||
      buffer.doviPts == DVD_NOPTS_VALUE)
    return;
  buffer.doviMeasureQueued = true;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window || !UploadTexture(idx))
    return;
  CDVBridgeGLES::Layer layer{};
  layer.layout = DVBRIDGE_P010;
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
  window->DVMeasurePicture(layer);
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
    return false;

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

  CLinuxRendererGLES::ReleaseBuffer(index);
}
