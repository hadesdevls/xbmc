/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "StereoRowInterleave.h"

#include <string>

#include "system_gl.h"

using namespace KODI::WINDOWING::GBM;

namespace
{
// A triangle that covers the frame, made from the number of each corner alone: no vertex data
constexpr const char* VERTEX_SHADER = R"(#version 300 es
void main()
{
  vec2 corner = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);
  gl_Position = vec4(corner, 0.0, 1.0);
}
)";

// Each line of the frame from the line of the copy that it shows (STEREO_INTERLEAVE::SourceLine(),
// counted from the top; GL counts the lines of a framebuffer from the bottom), fetched whole: no
// filtering, no scaling
constexpr const char* FRAGMENT_SHADER = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D frame;
uniform int height;
out highp vec4 color;
void main()
{
  ivec2 at = ivec2(gl_FragCoord.xy);
  int line = height - 1 - at.y;
  int source = (line >> 1) + (line & 1) * (height >> 1);
  color = texelFetch(frame, ivec2(at.x, height - 1 - source), 0);
}
)";

GLuint Compile(GLenum type, const char* text, std::string& why)
{
  const GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  GLint ok = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok != GL_TRUE)
  {
    char log[512] = {};
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    why = std::string("its shader did not compile: ") + log;
    glDeleteShader(shader);
    return 0;
  }
  return shader;
}

//! The format of a copy that holds the frame's values exactly, from the size and the type of its
//! components; 0 where there is none here
GLenum CopyFormat(GLint red, GLint green, GLint blue, GLint type)
{
  if (red != green || red != blue)
    return 0;
  if (type == GL_UNSIGNED_NORMALIZED && red == 8)
    return GL_RGBA8;
  if (type == GL_UNSIGNED_NORMALIZED && red == 10)
    return GL_RGB10_A2;
  if (type == GL_FLOAT && red == 16)
    return GL_RGBA16F;
  return 0;
}

//! The state of GL that Apply() changes, as it was
struct SavedState
{
  GLint program{0};
  GLint vao{0};
  GLint activeTexture{GL_TEXTURE0};
  GLint texture{0};
  GLint sampler{0};
  GLint readFramebuffer{0};
  GLint drawFramebuffer{0};
  GLint viewport[4]{};
  GLboolean colorMask[4]{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  GLboolean scissor{GL_FALSE};
  GLboolean blend{GL_FALSE};
  GLboolean depth{GL_FALSE};
  GLboolean stencil{GL_FALSE};
  GLboolean cull{GL_FALSE};
  GLboolean dither{GL_FALSE};

  SavedState()
  {
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
    scissor = glIsEnabled(GL_SCISSOR_TEST);
    blend = glIsEnabled(GL_BLEND);
    depth = glIsEnabled(GL_DEPTH_TEST);
    stencil = glIsEnabled(GL_STENCIL_TEST);
    cull = glIsEnabled(GL_CULL_FACE);
    dither = glIsEnabled(GL_DITHER);
  }

  ~SavedState()
  {
    const auto set = [](GLenum cap, GLboolean on) { on ? glEnable(cap) : glDisable(cap); };
    set(GL_SCISSOR_TEST, scissor);
    set(GL_BLEND, blend);
    set(GL_DEPTH_TEST, depth);
    set(GL_STENCIL_TEST, stencil);
    set(GL_CULL_FACE, cull);
    set(GL_DITHER, dither);
    glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFramebuffer));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFramebuffer));
    glBindSampler(0, static_cast<GLuint>(sampler));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
    glActiveTexture(static_cast<GLenum>(activeTexture));
    glBindVertexArray(static_cast<GLuint>(vao));
    glUseProgram(static_cast<GLuint>(program));
  }
};
} // namespace

bool CStereoRowInterleave::Prepare(unsigned int framebuffer,
                                   int width,
                                   int height,
                                   std::string& why)
{
  if (!m_program)
  {
    const GLuint vertex = Compile(GL_VERTEX_SHADER, VERTEX_SHADER, why);
    const GLuint fragment = vertex ? Compile(GL_FRAGMENT_SHADER, FRAGMENT_SHADER, why) : 0;
    if (!fragment)
    {
      if (vertex)
        glDeleteShader(vertex);
      return false;
    }
    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE)
    {
      glDeleteProgram(program);
      why = "its shaders did not link";
      return false;
    }
    m_program = program;
    m_heightLoc = glGetUniformLocation(program, "height");
    glGenVertexArrays(1, &m_vao);
  }

  // The copy has the format of the frame, so that it holds the frame's values exactly
  const GLenum attachment = framebuffer == 0 ? GL_BACK : GL_COLOR_ATTACHMENT0;
  GLint red = 0;
  GLint green = 0;
  GLint blue = 0;
  GLint type = GL_NONE;
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
  glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, attachment,
                                        GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &red);
  glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, attachment,
                                        GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &green);
  glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, attachment,
                                        GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &blue);
  glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, attachment,
                                        GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
  const GLenum format = CopyFormat(red, green, blue, type);
  if (format == 0)
  {
    why = "the frame's format (" + std::to_string(red) + "/" + std::to_string(green) + "/" +
          std::to_string(blue) + " bits) has no exact copy here";
    return false;
  }

  if (m_texture && m_width == width && m_height == height && m_format == format)
    return true;

  if (m_fbo)
    glDeleteFramebuffers(1, &m_fbo);
  if (m_texture)
    glDeleteTextures(1, &m_texture);
  m_fbo = 0;
  m_texture = 0;
  glGenTextures(1, &m_texture);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glGenFramebuffers(1, &m_fbo);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
  if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
  {
    glDeleteFramebuffers(1, &m_fbo);
    glDeleteTextures(1, &m_texture);
    m_fbo = 0;
    m_texture = 0;
    why = "a copy in the frame's format cannot be drawn into";
    return false;
  }
  m_width = width;
  m_height = height;
  m_format = format;
  return true;
}

bool CStereoRowInterleave::Apply(unsigned int framebuffer, int width, int height, std::string& why)
{
  if (width <= 0 || height <= 1 || height % 2 != 0)
  {
    why = "the frame has " + std::to_string(height) + " lines: the eyes cannot have as many each";
    return false;
  }

  const SavedState saved;
  while (glGetError() != GL_NO_ERROR)
  {
  }
  if (!Prepare(framebuffer, width, height, why))
    return false;

  // the frame, as it was drawn, into the copy
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
  glDisable(GL_SCISSOR_TEST);
  glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);

  // and back, each line from the line of the copy that it shows
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
  glViewport(0, 0, width, height);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DITHER);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(m_program);
  glUniform1i(glGetUniformLocation(m_program, "frame"), 0);
  glUniform1i(m_heightLoc, height);
  glBindSampler(0, 0);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  glBindVertexArray(m_vao);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  const GLenum error = glGetError();
  if (error != GL_NO_ERROR)
  {
    why = "GL error " + std::to_string(error);
    return false;
  }
  return true;
}

void CStereoRowInterleave::Release()
{
  if (m_fbo)
    glDeleteFramebuffers(1, &m_fbo);
  if (m_texture)
    glDeleteTextures(1, &m_texture);
  if (m_vao)
    glDeleteVertexArrays(1, &m_vao);
  if (m_program)
    glDeleteProgram(m_program);
  m_fbo = 0;
  m_texture = 0;
  m_vao = 0;
  m_program = 0;
  m_heightLoc = -1;
  m_width = 0;
  m_height = 0;
  m_format = 0;
}
