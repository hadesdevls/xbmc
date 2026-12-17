/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureOwnSize.h"

#include "utils/log.h"

#if defined(HAS_GL) || HAS_GLES == 3
#include "system_gl.h"
#endif

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

#if defined(HAS_GL) || HAS_GLES == 3

namespace
{
// what the calls change, as they found it
class CKeptState
{
public:
  CKeptState()
  {
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_draw);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture);
    glGetIntegerv(GL_VIEWPORT, m_viewport);
    glGetIntegerv(GL_SCISSOR_BOX, m_scissorBox);
    m_scissor = glIsEnabled(GL_SCISSOR_TEST);
    m_blend = glIsEnabled(GL_BLEND);
  }
  ~CKeptState()
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_read));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_draw));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_texture));
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
    glScissor(m_scissorBox[0], m_scissorBox[1], m_scissorBox[2], m_scissorBox[3]);
    if (m_scissor)
      glEnable(GL_SCISSOR_TEST);
    else
      glDisable(GL_SCISSOR_TEST);
    if (m_blend)
      glEnable(GL_BLEND);
    else
      glDisable(GL_BLEND);
  }
  CKeptState(const CKeptState&) = delete;
  CKeptState& operator=(const CKeptState&) = delete;

private:
  GLint m_read{0};
  GLint m_draw{0};
  GLint m_texture{0};
  GLint m_viewport[4]{};
  GLint m_scissorBox[4]{};
  GLboolean m_scissor{GL_FALSE};
  GLboolean m_blend{GL_FALSE};
};
} // namespace

bool DrawOwnSize(unsigned int width,
                 unsigned int height,
                 bool deep,
                 const std::function<bool()>& draw,
                 ReadbackBuffer& out)
{
  if (width == 0 || height == 0 || !draw)
    return false;
  CKeptState kept;
  while (glGetError() != GL_NO_ERROR)
    ;

  GLuint texture = 0;
  GLuint fbo = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, deep ? GL_RGB10_A2 : GL_RGBA8, static_cast<GLsizei>(width),
               static_cast<GLsizei>(height), 0, GL_RGBA,
               deep ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

  bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (!ok)
    CLog::Log(LOGWARNING, "Video frame: a framebuffer of {}x{} ({} bits) could not be made", width,
              height, deep ? 10 : 8);
  if (ok)
  {
    glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ok = draw();
    if (ok && glGetError() != GL_NO_ERROR)
    {
      CLog::Log(LOGWARNING, "Video frame: the picture could not be drawn at {}x{}", width, height);
      ok = false;
    }
    if (ok)
    {
      // (draw() may have bound another framebuffer for reading)
      glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
      ok = ReadFramebufferRegion(0, 0, width, height, deep ? 10 : 8, false, out);
    }
  }

  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  glDeleteTextures(1, &texture);
  return ok;
}

bool ReadTextureCorner(unsigned int texture,
                       unsigned int width,
                       unsigned int height,
                       ReadbackBuffer& out)
{
  if (texture == 0 || width == 0 || height == 0)
    return false;
  CKeptState kept;
  while (glGetError() != GL_NO_ERROR)
    ;

  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         static_cast<GLuint>(texture), 0);
  bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (!ok)
    CLog::Log(LOGWARNING, "Video frame: the picture of Kodi's renderer cannot be read");
  // (16: at the depth of the texture, as the driver offers it; one of floats as 16 bits)
  if (ok)
    ok = ReadFramebufferRegion(0, 0, width, height, 16, false, out);

  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glDeleteFramebuffers(1, &fbo);
  return ok;
}

#else

bool DrawOwnSize(unsigned int, unsigned int, bool, const std::function<bool()>&, ReadbackBuffer&)
{
  return false;
}

bool ReadTextureCorner(unsigned int, unsigned int, unsigned int, ReadbackBuffer&)
{
  return false;
}

#endif

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
