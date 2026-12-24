/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/HDRFrame.h"

#include "DRMPRIMEEGL.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

#include <array>
#include <memory>
#include <optional>

namespace KODI
{
namespace UTILS
{
namespace EGL
{
class CEGLFence;
}
} // namespace UTILS
} // namespace KODI

namespace Shaders
{
namespace GLES
{
class BaseYUV2RGBGLSLShader;
}
} // namespace Shaders

class CRenderSystemGLES;

class CRendererDRMPRIMEGLES : public CBaseRenderer
{
public:
  CRendererDRMPRIMEGLES() = default;
  ~CRendererDRMPRIMEGLES() override;

  // Registration
  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static void Register();

  //! Draw an imported DRMPRIME OES texture as a quad at dest (4 points,
  //! full-frame texcoords) with SM_TEXTURE_RGBA_OES; sets no contrast or
  //! brightness. Shared by Render() and direct-to-plane screencap.
  static void DrawTexture(CRenderSystemGLES& renderSystem, GLuint texture, const CPoint dest[4]);

  // Player functions
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_configured; }
  bool IsGuiLayer() override;
  //! (Hades: drawn into the window's buffer under the composited GUI, as CLinuxRendererGLES)
  bool UnderGuiComposite() override { return m_hdrFboActive; }
  bool VideoBypassesFramebuffer() override { return false; }
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void ReleaseBuffer(int idx) override;
  bool NeedBuffer(int idx) override;
  CRenderInfo GetRenderInfo() override;
  void Update() override;
  void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsLiveHDRMetadata() const override;

  // Feature support
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

private:
  void DrawBlackBars();
  bool Render(unsigned int flags, int index);

  bool m_configured = false;
  bool m_passthroughHDR{false};
  bool m_hdrFboActive{false};

  // Limited-range path: per-plane EGL import + standard YUV2RGB shader.
  // Keep the shader ready for a change to limited range during playback.
  uint32_t m_sourceFourcc{0};
  AVColorSpace m_primeMatrix{AVCOL_SPC_UNSPECIFIED};
  bool m_primeFullRange{false};
  std::unique_ptr<Shaders::GLES::BaseYUV2RGBGLSLShader> m_yuvShader;

  struct BUFFER
  {
    CVideoBuffer* videoBuffer = nullptr;
    KODI::WINDOWING::HDRFrame hdrFrame; //!< Hades: sent when this picture is drawn
    std::unique_ptr<KODI::UTILS::EGL::CEGLFence> fence;
  } m_buffers[NUM_BUFFERS];

  CDRMPRIMETexturePool m_texturePool;
};
