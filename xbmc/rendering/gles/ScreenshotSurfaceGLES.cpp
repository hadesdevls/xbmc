/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScreenshotSurfaceGLES.h"

#include "rendering/capture/CaptureReadback.h"
#include "utils/Screenshot.h"
#include "windowing/WinSystem.h"

#include <memory>

#include "system_gl.h"

void CScreenshotSurfaceGLES::Register()
{
  CScreenShot::Register(CScreenshotSurfaceGLES::CreateSurface);
}

std::unique_ptr<IScreenshotSurface> CScreenshotSurfaceGLES::CreateSurface()
{
  return std::make_unique<CScreenshotSurfaceGLES>();
}

bool CScreenshotSurfaceGLES::Read(const ScreenshotContext& ctx)
{
  using namespace KODI::RENDERING::CAPTURE;

  ReadbackBuffer buffer;
#if HAS_GLES == 3
  // What is presented is not in the window framebuffer (native Dolby Vision output, see
  // CWinSystemBase::HasCaptureFramebuffer()): the picture is read where it is, whole and at its
  // depth. Its first row is the top one, so its rows are not flipped. A frame that has no
  // picture gives nothing, rather than the transport.
  if (ctx.winSystem.HasCaptureFramebuffer())
  {
    int width = 0;
    int height = 0;
    const unsigned int framebuffer = ctx.winSystem.GetCaptureFramebuffer(width, height);
    if (!framebuffer || width <= 0 || height <= 0)
      return false;

    GLint previous = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    const bool read = ReadFramebufferRegion(0, 0, static_cast<unsigned int>(width),
                                            static_cast<unsigned int>(height), 16, false, buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous));
    if (!read)
      return false;
  }
  else
#endif
  {
    // get current viewport: x, y, width, height
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);

    // window rows are bottom-up: flip to top-down. The shared readback negotiates
    // the deep type and delivers 8-bit when the driver offers nothing deeper.
    if (!ReadFramebufferRegion(viewport[0], viewport[1], static_cast<unsigned int>(viewport[2]),
                               static_cast<unsigned int>(viewport[3]),
                               ctx.winSystem.GetOutputBitDepth(), true, buffer))
      return false;
  }

  m_width = static_cast<int>(buffer.width);
  m_height = static_cast<int>(buffer.height);
  m_stride = buffer.stride;
  m_format = buffer.format;
  m_buffer = reinterpret_cast<unsigned char*>(buffer.pixels.release());
  return m_buffer != nullptr;
}
