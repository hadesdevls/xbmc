/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

/*!
 * Hades: a picture of the two passes of CLinuxRendererGLES (RQ_MULTIPASS: the picture drawn at its own size, then
 * scaled into the window with Kodi's convolution scaler) shown again with nothing changed is copied from what its
 * last showing drew, instead of being drawn again. A 25 fps video on a 50 Hz display shows each picture twice, a 24 fps
 * one at 60 Hz two and three times, a pause the same one for as long as it lasts: the second pass, the one that costs,
 * runs once for each of them.
 *
 * The copy is the window's own pixels, kept in a renderbuffer of the window's format and put back with
 * glBlitFramebuffer() at the same place, one pixel to one: the same bytes as drawing it again, which gives the same
 * bytes (the same shaders, inputs and place; Kodi's dither is ordered by the place of the pixel). It is taken right
 * after the second pass, before the subtitles, the OSD and the GUI, which are drawn over it every frame as before. It is
 * kept and used only where that holds (RepeatKey):
 * - the same picture (each one that the renderer is given counts anew), drawn whole (not a field);
 * - drawn with the same inputs: the part of the picture shown, the colour settings, the shaders and their scaler,
 *   the chroma filter, the 3D LUT of the display, the range and the tone mapping;
 * - into the window (KODI::RENDERING::OutputFramebuffer()), whose format is one that is copied exactly (unsigned
 *   normalized, 8 or 10 bits a channel, one sample a pixel), with every channel written;
 * - opaque (no blending), as a rectangle of the axes inside the viewport and the scissor box whose edges do not pass
 *   near the centre of a pixel (CoveredPixels(): the pixels that the second pass writes are then those of a rectangle,
 *   and no other).
 * Anything else is drawn as before, and a copy that fails (a GL error, objects that the context no longer has) is not
 * used again until the renderer is set up again.
 */
namespace KODI::REPEAT
{
//! What a showing of a picture is drawn with, besides the picture and its place: compared value by value
class CRepeatInputs
{
public:
  CRepeatInputs& Add(uint64_t value)
  {
    m_values.push_back(value);
    return *this;
  }
  CRepeatInputs& Add(double value) { return Add(std::bit_cast<uint64_t>(value)); }
  CRepeatInputs& Add(float value) { return Add(static_cast<double>(value)); }
  CRepeatInputs& Add(int value) { return Add(static_cast<uint64_t>(static_cast<int64_t>(value))); }
  CRepeatInputs& Add(unsigned int value) { return Add(static_cast<uint64_t>(value)); }
  CRepeatInputs& Add(bool value) { return Add(static_cast<uint64_t>(value ? 1 : 0)); }
  CRepeatInputs& Add(const void* value) { return Add(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(value))); }
  void Clear() { m_values.clear(); }
  bool operator==(const CRepeatInputs&) const = default;

private:
  std::vector<uint64_t> m_values;
};

//! A rectangle of the framebuffer in pixels, as glBlitFramebuffer() takes it: x0, y0, x1, y1 (y up, x1 and y1 past it)
using Rect = std::array<GLint, 4>;

struct RepeatKey
{
  uint64_t picture{0}; //!< the picture: 0 is none
  Rect rect{}; //!< where the second pass draws it
  GLenum format{0}; //!< the window's format, as it is kept (GL_RGBA8, GL_RGB10_A2)
  CRepeatInputs inputs;

  bool operator==(const RepeatKey&) const = default;
};

/*!
 * \brief The pixels that a quad drawn by the second pass writes, from its four corners in window coordinates (as
 *        CMatrixGL::Project() gives them, in their order around it): those whose centres it covers. False where they
 *        are not a rectangle of the axes (each corner in one of its corners, each edge between two pixel centres), where
 *        a corner is nearer than 1/16 of a pixel to the line of a row or a column of pixel centres (the GPU rounds the
 *        position of a corner, to as little as 1/16 of a pixel: which side of the edge a centre falls is then not
 *        sure), or where they are not all inside the viewport and, where it is on (scissor not null), the scissor box.
 */
inline bool CoveredPixels(const float x[4],
                          const float y[4],
                          const GLint viewport[4],
                          const GLint* scissor,
                          Rect& rect)
{
  constexpr float SLACK = 1.0f / 16;
  constexpr float FAR = 1 << 20;
  // the first pixel whose centre (n + 1/2) is past a coordinate c: floor(c + 1/2)
  GLint px[4];
  GLint py[4];
  for (int i = 0; i < 4; ++i)
  {
    if (!std::isfinite(x[i]) || !std::isfinite(y[i]) || std::abs(x[i]) > FAR || std::abs(y[i]) > FAR)
      return false;
    const float cx = x[i] + 0.5f;
    const float cy = y[i] + 0.5f;
    if (std::abs(cx - std::round(cx)) < SLACK || std::abs(cy - std::round(cy)) < SLACK)
      return false;
    px[i] = static_cast<GLint>(std::floor(cx));
    py[i] = static_cast<GLint>(std::floor(cy));
  }
  const GLint x0 = *std::min_element(px, px + 4);
  const GLint x1 = *std::max_element(px, px + 4);
  const GLint y0 = *std::min_element(py, py + 4);
  const GLint y1 = *std::max_element(py, py + 4);
  if (x1 <= x0 || y1 <= y0)
    return false;
  // each corner at one of the four of the rectangle, all four of them, each next to the one before it
  int seen = 0;
  for (int i = 0; i < 4; ++i)
  {
    if ((px[i] != x0 && px[i] != x1) || (py[i] != y0 && py[i] != y1))
      return false;
    seen |= 1 << ((px[i] == x1 ? 1 : 0) + (py[i] == y1 ? 2 : 0));
    const int j = (i + 1) % 4;
    if (px[i] != px[j] && py[i] != py[j])
      return false;
  }
  if (seen != 0xF)
    return false;
  rect = {x0, y0, x1, y1};
  const auto inside = [&rect](const GLint box[4])
  {
    return rect[0] >= box[0] && rect[1] >= box[1] && rect[2] <= box[0] + box[2] && rect[3] <= box[1] + box[3];
  };
  return inside(viewport) && (!scissor || inside(scissor));
}

/*!
 * \brief Whether what a showing of a picture draws is worth keeping for its next showing: where it is shown again
 *        (a pause, or a cadence that shows each picture more than once), and where the picture before it was (a
 *        cadence of repeats: the next one is likely to be). A video whose pictures are each shown once (50 fps at 50
 *        Hz) keeps nothing; one repeat now and then (a picture late) keeps two.
 */
class CRepeatCadence
{
public:
  bool Keep(uint64_t picture)
  {
    if (picture == m_picture)
    {
      m_again = true;
      return true;
    }
    const bool before = m_again;
    m_picture = picture;
    m_again = false;
    return before;
  }

  void Reset()
  {
    m_picture = 0;
    m_again = false;
  }

private:
  uint64_t m_picture{0};
  bool m_again{false};
};

#if defined(GL_ES_VERSION_3_0)
/*!
 * \brief The copy of a showing, in a renderbuffer of the window's format, and its key. Its GL objects belong to the
 *        context of the render thread, where every call is made. OpenGL ES 3 (glBlitFramebuffer()): the renderer
 *        asks for it where the context is of version 3 or later.
 */
class CRepeatCopyGLES
{
public:
  CRepeatCopyGLES() = default;
  CRepeatCopyGLES(const CRepeatCopyGLES&) = delete;
  CRepeatCopyGLES& operator=(const CRepeatCopyGLES&) = delete;
  ~CRepeatCopyGLES() { Release(); }

  /*!
   * \brief The format in which what is drawn into the framebuffer bound for drawing is kept exactly: GL_RGBA8 or
   *        GL_RGB10_A2 for one of unsigned normalized channels of 8 or 10 bits (and 8, 2 or no bits of alpha), one
   *        sample a pixel, every channel written; 0 for any other (it is then drawn again)
   */
  static GLenum KeptFormat()
  {
    GLint draw = 0;
    GLint samples = 0;
    GLboolean mask[4] = {GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (samples != 0 || !mask[0] || !mask[1] || !mask[2] || !mask[3] || glIsEnabled(GL_RASTERIZER_DISCARD))
      return 0;
    const GLenum attachment = draw == 0 ? GL_BACK : GL_COLOR_ATTACHMENT0;
    const auto get = [attachment](GLenum name)
    {
      GLint value = 0;
      glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment, name, &value);
      return value;
    };
    if (get(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) == GL_NONE)
      return 0;
    if (get(GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE) != GL_UNSIGNED_NORMALIZED ||
        get(GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING) != GL_LINEAR)
      return 0;
    const GLint red = get(GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE);
    const GLint green = get(GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE);
    const GLint blue = get(GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE);
    const GLint alpha = get(GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE);
    if (red == 8 && green == 8 && blue == 8 && (alpha == 0 || alpha == 8))
      return GL_RGBA8;
    if (red == 10 && green == 10 && blue == 10 && (alpha == 0 || alpha == 2))
      return GL_RGB10_A2;
    return 0;
  }

  //! Put back into the framebuffer bound for drawing what was kept for this key; false where nothing was (it is
  //! then drawn), or the copy failed (nothing is copied again until Reset())
  bool Restore(const RepeatKey& key)
  {
    if (!m_kept || m_failed || !(key == m_key))
      return false;
    if (!glIsFramebuffer(m_framebuffer) || !glIsRenderbuffer(m_color))
    {
      m_kept = false;
      m_failed = true;
      return false;
    }
    ClearErrors();
    GLint draw = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    const Rect& r = key.rect;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_framebuffer);
    glBlitFramebuffer(0, 0, m_width, m_height, r[0], r[1], r[2], r[3], GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // (the read framebuffer as the two passes leave it: the one they draw into, GL_FRAMEBUFFER)
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(draw));
    if (glGetError() != GL_NO_ERROR)
    {
      m_kept = false;
      m_failed = true;
      return false;
    }
    ++m_restored;
    return true;
  }

  //! Keep what the framebuffer bound for drawing has at key.rect, for the next showing with this key
  bool Keep(const RepeatKey& key)
  {
    m_kept = false;
    if (m_failed)
      return false;
    ClearErrors();
    const GLsizei width = key.rect[2] - key.rect[0];
    const GLsizei height = key.rect[3] - key.rect[1];
    if (!Allocate(key.format, width, height))
    {
      m_failed = true;
      return false;
    }
    GLint draw = 0;
    GLint read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    // (the copy is not the window's: the window's scissor box is not its own)
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor)
      glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(draw));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
    const Rect& r = key.rect;
    glBlitFramebuffer(r[0], r[1], r[2], r[3], 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
    if (scissor)
      glEnable(GL_SCISSOR_TEST);
    if (glGetError() != GL_NO_ERROR)
    {
      m_failed = true;
      return false;
    }
    m_key = key;
    m_kept = true;
    ++m_kepts;
    return true;
  }

  //! Forget what is kept (the GL objects stay, for the next)
  void Drop() { m_kept = false; }

  //! Forget it, and copy again after a failure (the renderer set up again)
  void Reset()
  {
    m_kept = false;
    m_failed = false;
  }

  //! Delete the GL objects
  void Release()
  {
    if (m_framebuffer)
      glDeleteFramebuffers(1, &m_framebuffer);
    if (m_color)
      glDeleteRenderbuffers(1, &m_color);
    m_framebuffer = m_color = 0;
    m_format = 0;
    m_width = m_height = 0;
    m_kept = false;
  }

  bool Failed() const { return m_failed; }
  //! How many showings were put back, and how many kept, since the renderer was made
  unsigned int Restored() const { return m_restored; }
  unsigned int Kept() const { return m_kepts; }
  //! (for the host test, which takes the objects away as a lost context does)
  GLuint Framebuffer() const { return m_framebuffer; }

private:
  //! (errors left by what was drawn before, which Kodi reads only to log them: not this copy's; a lost context
  //! repeats its own, so not for ever)
  static void ClearErrors()
  {
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
      ;
  }

  bool Allocate(GLenum format, GLsizei width, GLsizei height)
  {
    if (m_framebuffer && m_format == format && m_width == width && m_height == height &&
        glIsFramebuffer(m_framebuffer) && glIsRenderbuffer(m_color))
      return true;
    Release();
    glGenFramebuffers(1, &m_framebuffer);
    glGenRenderbuffers(1, &m_color);
    if (!m_framebuffer || !m_color)
      return false;
    GLint renderbuffer = 0;
    GLint draw = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glBindRenderbuffer(GL_RENDERBUFFER, m_color);
    glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(renderbuffer));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_color);
    const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
    if (glGetError() != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE)
    {
      Release();
      return false;
    }
    m_format = format;
    m_width = width;
    m_height = height;
    return true;
  }

  RepeatKey m_key;
  GLuint m_framebuffer{0};
  GLuint m_color{0};
  GLenum m_format{0};
  GLsizei m_width{0};
  GLsizei m_height{0};
  bool m_kept{false};
  bool m_failed{false};
  unsigned int m_restored{0};
  unsigned int m_kepts{0};
};
#else
//! (OpenGL ES 2: nothing is copied, every showing is drawn)
class CRepeatCopyGLES
{
public:
  static GLenum KeptFormat() { return 0; }
  bool Restore(const RepeatKey&) { return false; }
  bool Keep(const RepeatKey&) { return false; }
  void Drop() {}
  void Reset() {}
  void Release() {}
  bool Failed() const { return false; }
  unsigned int Restored() const { return 0; }
  unsigned int Kept() const { return 0; }
  GLuint Framebuffer() const { return 0; }
};
#endif
} // namespace KODI::REPEAT
