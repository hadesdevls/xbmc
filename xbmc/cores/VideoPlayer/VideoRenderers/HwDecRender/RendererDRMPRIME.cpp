/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererDRMPRIME.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMECaptureGLES.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"
#ifdef HAVE_DVBRIDGE
#include "windowing/gbm/WinSystemGbmGLESContext.h"
#endif

using namespace KODI::WINDOWING::GBM;

CRendererDRMPRIME::~CRendererDRMPRIME()
{
  Flush(false);

  auto* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());

  // Clear the scanout colorspace and HDR metadata set during Configure so
  // the GUI after playback falls back to Default / SDR.
  winSystem->SetGuiCompositing(false);
  winSystem->SetHDR(nullptr);
  winSystem->SetColorimetry(nullptr);
}

CBaseRenderer* CRendererDRMPRIME::Create(CVideoBuffer* buffer)
{
  auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER))
    return nullptr;

  if (buffer && settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == 0)
  {
    auto buf = dynamic_cast<CVideoBufferDRMPRIME*>(buffer);
    if (!buf)
      return nullptr;

    auto winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    if (!winSystem)
      return nullptr;

    auto drm = std::static_pointer_cast<CDRMAtomic>(winSystem->GetDrm());
    if (!drm)
      return nullptr;

    if (!buf->AcquireDescriptor())
      return nullptr;

    AVDRMFrameDescriptor* desc = buf->GetDescriptor();
    if (!desc)
    {
      buf->ReleaseDescriptor();
      return nullptr;
    }

    AVDRMLayerDescriptor* layer = &desc->layers[0];
    uint32_t format = layer->format;
    uint64_t modifier = desc->objects[0].format_modifier;
    uint64_t width = buf->GetWidth();
    uint64_t height = buf->GetHeight();

    buf->ReleaseDescriptor();

    auto gui = drm->GetGuiPlane();
    if (!gui)
      return nullptr;

    if (!drm->FindVideoAndGuiPlane(format, modifier, width, height))
      return nullptr;

    return new CRendererDRMPRIME();
  }

  return nullptr;
}

void CRendererDRMPRIME::Register()
{
  CWinSystemGbm* winSystem = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (winSystem && std::dynamic_pointer_cast<CDRMAtomic>(winSystem->GetDrm()))
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    // as the decoder's own settings: on x86, only at the expert level while the decoder is off
    const auto setting = settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER);
    setting->SetVisible(true);
    if (CSysInfo::GetBuildTargetCpuFamily() == "x86" &&
        !settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER))
      setting->SetLevel(SettingLevel::Expert);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("drm_prime", CRendererDRMPRIME::Create);
    return;
  }
}

bool CRendererDRMPRIME::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  // Signal source colorimetry and HDR metadata on the scanout via the DRM
  // Colorspace and HDR_OUTPUT_METADATA connector properties. The direct-to-
  // plane scanout path bypasses GL video rendering entirely.
  if (auto* winSystem = CServiceBroker::GetWinSystem())
  {
    winSystem->SetColorimetry(&picture);

    const bool passthroughHDR = winSystem->SetHDR(&picture);
    m_hdr10PlusPassthrough = passthroughHDR;
    CLog::Log(LOGDEBUG, "CRendererDRMPRIME::Configure: HDR passthrough: {}",
              passthroughHDR ? "on" : "off");

    const bool hdrFboActive =
        passthroughHDR && winSystem->SetGuiCompositing(picture.color_transfer);
    if (passthroughHDR && !hdrFboActive)
      CLog::Log(LOGWARNING, "CRendererDRMPRIME::Configure: HDR passthrough active but "
                            "GUI compositing not supported by windowing system");
  }

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  Flush(false);

  m_bConfigured = true;
  return true;
}

void CRendererDRMPRIME::ManageRenderArea()
{
  CBaseRenderer::ManageRenderArea();

  RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  const bool shape = CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any();
  if (info.iScreenWidth != info.iWidth && shape && info.iWidth > 0 && info.iHeight > 0)
  {
    // Hades (3.0): in the shape of the user's screen (windowing/ScreenShape.h), as in the frame of the interface
    const float x = static_cast<float>(info.iScreenWidth) / static_cast<float>(info.iWidth);
    const float y = static_cast<float>(info.iScreenHeight) / static_cast<float>(info.iHeight);
    m_planeDestRect = CRect(m_destRect.x1 * x, m_destRect.y1 * y, m_destRect.x2 * x, m_destRect.y2 * y);
  }
  else if (info.iScreenWidth != info.iWidth)
  {
    CalcDestRect(0, 0, info.iScreenWidth, info.iScreenHeight,
                 GetAspectRatio() * CDisplaySettings::GetInstance().GetPixelRatio(),
                 CDisplaySettings::GetInstance().GetZoomAmount(),
                 CDisplaySettings::GetInstance().GetVerticalShift(), m_planeDestRect);
  }
  else
  {
    m_planeDestRect = m_destRect;
  }
}

void CRendererDRMPRIME::AddVideoPicture(const VideoPicture& picture, int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();
  buf.hdrFrame = {KODI::WINDOWING::HDRLight::Of(picture), picture.hdr10PlusVsif};

  // CDVDVideoCodecDRMPRIME fills its buffers at decode; CVideoBufferDMA arrives unfilled
  auto* drmBuffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (drmBuffer && !dynamic_cast<CVideoBufferDRMPRIMEFFmpeg*>(drmBuffer))
    drmBuffer->SetPictureParams(picture);
}

bool CRendererDRMPRIME::Flush(bool saveBuffers)
{
  if (!saveBuffers)
    for (int i = 0; i < NUM_BUFFERS; i++)
      ReleaseBuffer(i);

  m_iLastRenderBuffer = -1;
  return saveBuffers;
}

void CRendererDRMPRIME::ReleaseBuffer(int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

bool CRendererDRMPRIME::NeedBuffer(int index)
{
  if (m_iLastRenderBuffer == index)
    return true;

  return false;
}

bool CRendererDRMPRIME::CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                          KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  if (m_iLastRenderBuffer < 0)
    return false;

  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(m_buffers[m_iLastRenderBuffer].videoBuffer);
  if (!buffer || !buffer->IsValid())
    return false;

  return CaptureDRMPRIMEVideo(buffer, spec, result);
}

CRenderInfo CRendererDRMPRIME::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;
  info.ignoresPastPicture = true;
  return info;
}

void CRendererDRMPRIME::Update()
{
  if (!m_bConfigured)
    return;

  ManageRenderArea();
}

void CRendererDRMPRIME::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  if (!m_bConfigured || index < 0 || index >= NUM_BUFFERS)
    return;
  const auto signal = [&]
  {
    if (m_hdr10PlusPassthrough)
      CServiceBroker::GetWinSystem()->SetHDRFrame(m_buffers[index].hdrFrame);
    else
      CServiceBroker::GetWinSystem()->SetHDR10Plus(std::nullopt);
  };
#ifdef HAVE_DVBRIDGE
  // Hades: the 3D LUT of the display (DisplayLut.h) is applied by Kodi's own video shaders, and this picture goes on a
  // plane of the display with no pass of them: none is applied, and the window system says so (and offers to turn
  // the DRM PRIME decoder off); HDR passed through is the display's to map
  if (auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
  {
    gbm->LutFor(m_hdr10PlusPassthrough ? DISPLAY_LUT::Output::HDR_DISPLAY_MAPS : DISPLAY_LUT::Output::PRIME);
    gbm->LutDrawn(true, false, false);
  }
#endif

  if (m_iLastRenderBuffer == index && m_videoLayerBridge)
  {
    if (m_videoLayerBridge->UpdateVideoPlane())
      signal();
    return;
  }

  CVideoBufferDRMPRIME* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(m_buffers[index].videoBuffer);
  if (!buffer || !buffer->IsValid())
    return;

  if (!m_videoLayerBridge)
  {
    CWinSystemGbm* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    m_videoLayerBridge =
        std::dynamic_pointer_cast<CVideoLayerBridgeDRMPRIME>(winSystem->GetVideoLayerBridge());
    if (!m_videoLayerBridge)
      m_videoLayerBridge = std::make_shared<CVideoLayerBridgeDRMPRIME>(
          std::dynamic_pointer_cast<CDRMAtomic>(winSystem->GetDrm()));
    winSystem->RegisterVideoLayerBridge(m_videoLayerBridge);
  }

  if (m_iLastRenderBuffer == -1)
    m_videoLayerBridge->Configure(buffer);

  if (!m_videoLayerBridge->SetVideoPlane(buffer, m_planeDestRect))
  {
    m_iLastRenderBuffer = -1;
    return;
  }
  m_iLastRenderBuffer = index;
  signal();
}

bool CRendererDRMPRIME::ConfigChanged(const VideoPicture& picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
    return true;

  return false;
}

bool CRendererDRMPRIME::SupportsLiveHDRMetadata() const
{
  return m_hdr10PlusPassthrough && CServiceBroker::GetWinSystem()->SupportsLiveHDRMetadata();
}

bool CRendererDRMPRIME::Supports(ERENDERFEATURE feature) const
{
  switch (feature)
  {
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
      return true;
    default:
      return false;
  }
}

bool CRendererDRMPRIME::Supports(ESCALINGMETHOD method) const
{
  return false;
}
