/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PictureExtrasGLES.h"

#include "RepeatedPictureGLES.h"

#include <algorithm>
#include <cmath>

extern "C"
{
#include "dvbridge_gl_deband.h"
#include "dvbridge_gl_pack.h"
}

#include "system_gl.h"

#ifndef GL_RGBA16_EXT
#define GL_RGBA16_EXT 0x805B
#endif

namespace KODI::PICTURE_EXTRAS
{

struct CExtrasGLES::GL
{
  dvbridge_gl_deband deband{};
  dvbridge_gl_copier* copier = nullptr;
  GLuint texture = 0;
  GLuint framebuffer = 0;
  GLint width = 0;
  GLint height = 0;
  GLint into = 0;

  void DropTarget()
  {
    if (framebuffer)
      glDeleteFramebuffers(1, &framebuffer);
    if (texture)
      glDeleteTextures(1, &texture);
    framebuffer = texture = 0;
    width = height = 0;
  }

  //! A framebuffer of that size: 16 bits a channel, or half floats where those cannot be drawn into
  bool Target(GLint w, GLint h)
  {
    if (framebuffer && w == width && h == height)
      return true;
    DropTarget();
    GLint unit = 0;
    GLint bound = 0;
    GLint boundTexture = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
    while (glGetError() != GL_NO_ERROR)
      ;
    bool made = false;
    for (const GLenum format : {static_cast<GLenum>(GL_RGBA16_EXT), static_cast<GLenum>(GL_RGBA16F)})
    {
      glGenTextures(1, &texture);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glGenFramebuffers(1, &framebuffer);
      glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
      made = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR;
      if (made)
        break;
      while (glGetError() != GL_NO_ERROR)
        ;
      DropTarget();
    }
    glBindTexture(GL_TEXTURE_2D, boundTexture);
    glActiveTexture(unit);
    glBindFramebuffer(GL_FRAMEBUFFER, bound);
    if (made)
    {
      width = w;
      height = h;
    }
    return made;
  }
};

CExtrasGLES::CExtrasGLES() : m_gl(std::make_unique<GL>())
{
}

CExtrasGLES::~CExtrasGLES()
{
  dvbridge_gl_deband_free(&m_gl->deband);
  dvbridge_gl_copier_destroy(m_gl->copier);
  m_gl->DropTarget();
}

bool CExtrasGLES::Smooth(
    uint64_t picture, int width, int height, const std::array<Plane, 3>& planes, bool planar, bool crAlpha)
{
  if (picture != 0 && picture == m_picture)
    return true;
  m_picture = 0;
  if (m_smoothFailed)
    return false;
  dvbridge_gl_plane in[3]{};
  dvbridge_gl_plane out[3]{};
  const int count = planar ? 3 : 2;
  for (int p = 0; p < count; ++p)
    in[p] = {planes[p].texture, planes[p].width, planes[p].height};
  if (!dvbridge_gl_deband_draw(&m_gl->deband, width, height, in, planar, crAlpha, out))
  {
    m_smoothFailed = true;
    return false;
  }
  for (int p = 0; p < 3; ++p)
  {
    const dvbridge_gl_plane& from = out[std::min(p, count - 1)];
    m_smoothed[p] = {from.texture, from.width, from.height};
  }
  m_picture = picture;
  return true;
}

const CExtrasGLES::Plane& CExtrasGLES::Smoothed(int plane) const
{
  return m_smoothed[std::clamp(plane, 0, 2)];
}

bool CExtrasGLES::Begin()
{
  if (m_sharpenFailed || glIsEnabled(GL_BLEND) || glIsEnabled(GL_STENCIL_TEST))
    return false;
  GLboolean mask[4] = {GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE};
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  if (!mask[0] || !mask[1] || !mask[2])
    return false;
  if (!m_gl->copier)
    m_gl->copier = dvbridge_gl_copier_create();
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  const GLint width = viewport[0] + viewport[2];
  const GLint height = viewport[1] + viewport[3];
  if (!m_gl->copier || width < 1 || height < 1 || !m_gl->Target(width, height))
  {
    m_sharpenFailed = true;
    return false;
  }
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_gl->into);
  glBindFramebuffer(GL_FRAMEBUFFER, m_gl->framebuffer);
  GLfloat clear[4];
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return true;
}

bool CExtrasGLES::End(
    const float x[4], const float y[4], float strength, const std::array<float, 3>& luma, float levels)
{
  GLint bound = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
  glBindFramebuffer(GL_FRAMEBUFFER, m_gl->into);
  // (what drew the picture bound another one: what is here may not be the whole picture)
  if (static_cast<GLuint>(bound) != m_gl->framebuffer)
    return false;
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  GLint scissor[4];
  const bool scissorOn = glIsEnabled(GL_SCISSOR_TEST);
  if (scissorOn)
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
  // the pixels that the picture covers, those inside the viewport and the scissor box; where an edge of it passes too near
  // the centre of a pixel to tell on which side it falls, that pixel too
  KODI::REPEAT::Rect r{};
  if (!KODI::REPEAT::CoveredPixels(x, y, viewport, scissorOn ? scissor : nullptr, r))
  {
    constexpr float NEAR = 0.5f + 1.0f / 16;
    const auto span = [](const float v[4], GLint first, GLint size, GLint& low, GLint& high)
    {
      const auto [least, most] = std::minmax_element(v, v + 4);
      const float past = static_cast<float>(first + size);
      if (!std::isfinite(*least) || !std::isfinite(*most))
      {
        low = first;
        high = first + size;
        return;
      }
      low = static_cast<GLint>(std::clamp(std::ceil(*least - NEAR), static_cast<float>(first), past));
      high = static_cast<GLint>(std::clamp(std::floor(*most + NEAR), static_cast<float>(first), past));
    };
    span(x, viewport[0], viewport[2], r[0], r[2]);
    span(y, viewport[1], viewport[3], r[1], r[3]);
    if (scissorOn)
      r = {std::max(r[0], scissor[0]), std::max(r[1], scissor[1]), std::min(r[2], scissor[0] + scissor[2]),
           std::min(r[3], scissor[1] + scissor[3])};
  }
  r = {std::max(r[0], 0), std::max(r[1], 0), std::min(r[2], m_gl->width), std::min(r[3], m_gl->height)};
  if (r[2] <= r[0] || r[3] <= r[1])
    return true; // (nothing of it is seen)
  const dvbridge_gl_rect rect{r[0], r[1], r[2] - r[0], r[3] - r[1]};
  dvbridge_gl_copier_sharpen(m_gl->copier, strength, luma.data());
  dvbridge_gl_copier_levels(m_gl->copier, levels);
  if (dvbridge_gl_copy_moved(m_gl->copier, m_gl->texture, static_cast<unsigned int>(m_gl->into), m_gl->width,
                             m_gl->height, &rect, &rect, 0, 0, false, false))
    return true;
  m_sharpenFailed = true;
  return false;
}

} // namespace KODI::PICTURE_EXTRAS
