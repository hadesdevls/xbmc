/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayPipGLES.h"

#include "VideoShaders/ConversionMatrix.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayPip.h"
#include "rendering/GLExtensions.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

namespace OVERLAY
{
namespace
{
// a triangle over the whole target, from the number of its vertex (no buffer of vertices)
constexpr const char* VERTEX = R"(#version 300 es
void main()
{
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Catmull-Rom, what Kodi's own bicubic scaler of the film uses where it is asked for it
#define PIP_KERNEL \
  "float kernel(float x)\n" \
  "{\n" \
  "  x = abs(x);\n" \
  "  return x < 1.0 ? (1.5 * x - 2.5) * x * x + 1.0\n" \
  "       : x < 2.0 ? ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0\n" \
  "       : 0.0;\n" \
  "}\n"

// The row 0 of a target is the top of the picture in all of them.
constexpr const char* CONVERT = "#version 300 es\n"
                                "precision highp float;\n"
                                "precision highp int;\n" PIP_KERNEL
                                R"(
uniform highp sampler2D u_luma;
uniform highp sampler2D u_cb;
uniform highp sampler2D u_cr;
uniform mat4 u_matrix;
uniform mat3 u_primaries;
uniform vec2 u_gamma; // of the source, and 1 / of the destination; 0: the primaries stay
uniform float u_key;  // the last luma that is transparent, below 0: none
out vec4 o_colour;
void main()
{
  ivec2 at = ivec2(gl_FragCoord.xy);
  float luma = texelFetch(u_luma, at, 0).r;
  // left with the even columns of the luma, half-way between two of its rows
  vec2 place = vec2(float(at.x) * 0.5, float(at.y) * 0.5 - 0.25);
  ivec2 first = ivec2(floor(place)) - 1;
  ivec2 last = textureSize(u_cb, 0) - 1;
  vec2 chroma = vec2(0.0);
  for (int y = 0; y < 4; ++y)
  {
    for (int x = 0; x < 4; ++x)
    {
      ivec2 from = first + ivec2(x, y);
      float weight = kernel(place.x - float(from.x)) * kernel(place.y - float(from.y));
      from = clamp(from, ivec2(0), last);
      chroma += weight * vec2(texelFetch(u_cb, from, 0).r, texelFetch(u_cr, from, 0).r);
    }
  }
  vec3 rgb = (u_matrix * vec4(luma, chroma, 1.0)).rgb;
  if (u_gamma.x > 0.0)
  {
    rgb = u_primaries * pow(max(rgb, vec3(0.0)), vec3(u_gamma.x));
    rgb = pow(max(rgb, vec3(0.0)), vec3(u_gamma.y));
  }
  float alpha = luma <= u_key ? 0.0 : 1.0;
  o_colour = vec4(clamp(rgb, 0.0, 1.0) * alpha, alpha);
}
)";

constexpr const char* SCALE = "#version 300 es\n"
                              "precision highp float;\n"
                              "precision highp int;\n" PIP_KERNEL
                              R"(
uniform highp sampler2D u_from;
uniform ivec2 u_along;  // (1, 0): the columns; (0, 1): the rows
uniform float u_ratio;  // pixels of the picture for one of the target
out vec4 o_colour;
void main()
{
  ivec2 at = ivec2(gl_FragCoord.xy);
  int last = u_along.x == 1 ? textureSize(u_from, 0).x - 1 : textureSize(u_from, 0).y - 1;
  float place = (float(u_along.x == 1 ? at.x : at.y) + 0.5) * u_ratio - 0.5;
  float wide = max(u_ratio, 1.0);
  int first = int(ceil(place - 2.0 * wide));
  int end = int(floor(place + 2.0 * wide));
  vec4 sum = vec4(0.0);
  float weights = 0.0;
  for (int n = first; n <= end; ++n)
  {
    float weight = kernel((place - float(n)) / wide);
    ivec2 from = u_along.x == 1 ? ivec2(clamp(n, 0, last), at.y) : ivec2(at.x, clamp(n, 0, last));
    sum += weight * texelFetch(u_from, from, 0);
    weights += weight;
  }
  sum /= weights;
  float alpha = clamp(sum.a, 0.0, 1.0);
  o_colour = vec4(clamp(sum.rgb, 0.0, alpha), alpha);
}
)";
#undef PIP_KERNEL

GLuint Compile(GLenum type, const char* source)
{
  const GLuint shader{glCreateShader(type)};
  glShaderSource(shader, 1, &source, nullptr);
  glCompileShader(shader);
  GLint ok{GL_FALSE};
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok == GL_TRUE)
    return shader;
  char text[512]{};
  glGetShaderInfoLog(shader, sizeof(text) - 1, nullptr, text);
  CLog::Log(LOGERROR, "CPipPainterGLES: a shader was not compiled: {}", text);
  glDeleteShader(shader);
  return 0;
}

GLuint Link(const char* fragment)
{
  const GLuint vs{Compile(GL_VERTEX_SHADER, VERTEX)};
  const GLuint fs{Compile(GL_FRAGMENT_SHADER, fragment)};
  GLuint program{0};
  if (vs && fs)
  {
    program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    GLint linked{GL_FALSE};
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE)
    {
      glDeleteProgram(program);
      program = 0;
    }
  }
  glDeleteShader(vs);
  glDeleteShader(fs);
  return program;
}

//! The state of GL that the passes change, put back when they are over
class CSavedState
{
public:
  CSavedState()
  {
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_read);
    glGetIntegerv(GL_VIEWPORT, m_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vertices);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &m_active);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &m_alignment);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &m_row);
    for (int unit = 0; unit < UNITS; ++unit)
    {
      glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_textures[unit]);
    }
    for (int n = 0; n < CAPS; ++n)
    {
      m_enabled[n] = glIsEnabled(CAP[n]);
      glDisable(CAP[n]);
    }
    glGetBooleanv(GL_COLOR_WRITEMASK, m_mask);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  }
  ~CSavedState()
  {
    glColorMask(m_mask[0], m_mask[1], m_mask[2], m_mask[3]);
    for (int n = 0; n < CAPS; ++n)
    {
      if (m_enabled[n])
        glEnable(CAP[n]);
    }
    for (int unit = 0; unit < UNITS; ++unit)
    {
      glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + unit));
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_textures[unit]));
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, m_row);
    glPixelStorei(GL_UNPACK_ALIGNMENT, m_alignment);
    glActiveTexture(static_cast<GLenum>(m_active));
    glBindVertexArray(static_cast<GLuint>(m_vertices));
    glUseProgram(static_cast<GLuint>(m_program));
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_read));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_draw));
  }
  CSavedState(const CSavedState&) = delete;
  CSavedState& operator=(const CSavedState&) = delete;

private:
  static constexpr int UNITS{3};
  static constexpr int CAPS{6};
  static constexpr GLenum CAP[CAPS]{GL_BLEND,      GL_DITHER,       GL_SCISSOR_TEST,
                                    GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE};
  GLint m_draw{0};
  GLint m_read{0};
  GLint m_viewport[4]{};
  GLint m_program{0};
  GLint m_vertices{0};
  GLint m_active{0};
  GLint m_alignment{4};
  GLint m_row{0};
  GLint m_textures[UNITS]{};
  GLboolean m_enabled[CAPS]{};
  GLboolean m_mask[4]{};
};

//! A stream that names no matrix has the one of its size, as the film (LinuxRendererGLES.cpp)
AVColorSpace MatrixOf(const AVFrame& picture)
{
  if (picture.colorspace != AVCOL_SPC_UNSPECIFIED)
    return picture.colorspace;
  return picture.width > 1024 || picture.height >= 600 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
}

//! ... and one that names no primaries has those of the output
AVColorPrimaries PrimariesOf(const AVFrame& picture)
{
  return picture.color_primaries == AVCOL_PRI_UNSPECIFIED ? AVCOL_PRI_BT709
                                                          : picture.color_primaries;
}
} // unnamed namespace

// --------------------------------------------------------------------------------- CPipPainterGLES

CPipPainterGLES::~CPipPainterGLES()
{
  for (const Target& plane : m_planes)
    glDeleteTextures(1, &plane.texture);
  for (const Target& target : m_free)
    glDeleteTextures(1, &target.texture);
  glDeleteTextures(1, &m_rgb.texture);
  glDeleteTextures(1, &m_columns.texture);
  glDeleteFramebuffers(1, &m_frameBuffer);
  glDeleteVertexArrays(1, &m_vertices);
  glDeleteProgram(m_convert);
  glDeleteProgram(m_scale);
}

bool CPipPainterGLES::Fail(const char* what)
{
  m_failed = true;
  CLog::Log(LOGERROR, "CPipPainterGLES: the window of the disc is not drawn: {}", what);
  return false;
}

bool CPipPainterGLES::Init()
{
  if (m_failed || m_scale)
    return !m_failed;
  const char* version{reinterpret_cast<const char*>(glGetString(GL_VERSION))};
  if (!version || std::strncmp(version, "OpenGL ES ", 10) != 0 || version[10] < '3')
    return Fail("it needs OpenGL ES 3.0");
  m_convert = Link(CONVERT);
  m_scale = Link(SCALE);
  if (!m_convert || !m_scale)
    return Fail("its shaders are not accepted");

  m_locPlanes[0] = glGetUniformLocation(m_convert, "u_luma");
  m_locPlanes[1] = glGetUniformLocation(m_convert, "u_cb");
  m_locPlanes[2] = glGetUniformLocation(m_convert, "u_cr");
  m_locMatrix = glGetUniformLocation(m_convert, "u_matrix");
  m_locPrimaries = glGetUniformLocation(m_convert, "u_primaries");
  m_locGamma = glGetUniformLocation(m_convert, "u_gamma");
  m_locKey = glGetUniformLocation(m_convert, "u_key");
  m_locFrom = glGetUniformLocation(m_scale, "u_from");
  m_locAlong = glGetUniformLocation(m_scale, "u_along");
  m_locRatio = glGetUniformLocation(m_scale, "u_ratio");
  glGenVertexArrays(1, &m_vertices);
  glGenFramebuffers(1, &m_frameBuffer);
  // between two passes in half floats, where they can be drawn into: rounded once, at the end
  m_exact = CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_color_buffer_float) ? GL_RGBA16F
                                                                                       : GL_RGBA8;
  return true;
}

bool CPipPainterGLES::Into(Target& target, GLenum format, int width, int height)
{
  if (target.format != format || target.width != width || target.height != height)
  {
    glDeleteTextures(1, &target.texture);
    glGenTextures(1, &target.texture);
    target.format = format;
    target.width = width;
    target.height = height;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, target.texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
    for (const GLenum side : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T})
      glTexParameteri(GL_TEXTURE_2D, side, GL_CLAMP_TO_EDGE);
    for (const GLenum filter : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER})
      glTexParameteri(GL_TEXTURE_2D, filter, GL_NEAREST);
  }
  if (format == GL_R8)
    return true;
  glBindFramebuffer(GL_FRAMEBUFFER, m_frameBuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    return Fail("a target of it cannot be drawn into");
  glViewport(0, 0, width, height);
  return true;
}

bool CPipPainterGLES::Upload(const AVFrame& picture)
{
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  for (size_t n = 0; n < m_planes.size(); ++n)
  {
    const int width{n == 0 ? picture.width : (picture.width + 1) / 2};
    const int height{n == 0 ? picture.height : (picture.height + 1) / 2};
    if (!picture.data[n] || picture.linesize[n] < width || !Into(m_planes[n], GL_R8, width, height))
      return false;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_planes[n].texture);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, picture.linesize[n]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RED, GL_UNSIGNED_BYTE,
                    picture.data[n]);
  }
  return true;
}

void CPipPainterGLES::Scale(const Target& from, const Target& to, bool rows)
{
  glBindTexture(GL_TEXTURE_2D, from.texture);
  glUniform2i(m_locAlong, rows ? 0 : 1, rows ? 1 : 0);
  glUniform1f(m_locRatio, rows ? static_cast<float>(from.height) / static_cast<float>(to.height)
                               : static_cast<float>(from.width) / static_cast<float>(to.width));
  glDrawArrays(GL_TRIANGLES, 0, 3);
}

CPipPainterGLES::Target CPipPainterGLES::Paint(const AVFrame& picture,
                                               std::optional<uint8_t> lumaKey,
                                               int width,
                                               int height)
{
  if (!Init() || picture.width <= 0 || picture.height <= 0 || width <= 0 || height <= 0)
    return {};

  const CSavedState saved;
  // with nothing transparent in it, two bits more for each colour in place of the alpha's eight
  const GLenum format{lumaKey ? static_cast<GLenum>(GL_RGBA8) : static_cast<GLenum>(GL_RGB10_A2)};
  Target result;
  if (const auto it{std::ranges::find_if(
          m_free, [&](const Target& t)
          { return t.format == format && t.width == width && t.height == height; })};
      it != m_free.end())
  {
    result = *it;
    m_free.erase(it);
  }

  if (!Upload(picture) || !Into(m_rgb, m_exact, picture.width, picture.height))
    return {};
  CConvertMatrix convert;
  convert.SetSourceColorSpace(MatrixOf(picture))
      .SetSourceBitDepth(8)
      .SetSourceTextureBitDepth(8, CConvertMatrix::Packing::NORMALIZED)
      .SetSourceLimitedRange(picture.color_range != AVCOL_RANGE_JPEG &&
                             picture.format != AV_PIX_FMT_YUVJ420P)
      .SetSourceColorPrimaries(PrimariesOf(picture))
      .SetDestinationColorPrimaries(AVCOL_PRI_BT709)
      .SetDestinationBlack(0.0f)
      .SetDestinationContrast(1.0f)
      .SetDestinationLimitedRange(false);
  Matrix4 matrix{convert.GetYuvMat()};
  Matrix3 primaries{convert.GetPrimMat()};
  const bool other{PrimariesOf(picture) != AVCOL_PRI_BT709};

  glBindVertexArray(m_vertices);
  glUseProgram(m_convert);
  for (int n = 0; n < 3; ++n)
  {
    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + n));
    glBindTexture(GL_TEXTURE_2D, m_planes[n].texture);
    glUniform1i(m_locPlanes[n], n);
  }
  glUniformMatrix4fv(m_locMatrix, 1, GL_FALSE, matrix.ToRaw());
  glUniformMatrix3fv(m_locPrimaries, 1, GL_FALSE, primaries.ToRaw());
  glUniform2f(m_locGamma, other ? convert.GetGammaSrc() : 0.0f, 1.0f / convert.GetGammaDst());
  glUniform1f(m_locKey, lumaKey ? (static_cast<float>(*lumaKey) + 0.5f) / 255.0f : -1.0f);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  glUseProgram(m_scale);
  glUniform1i(m_locFrom, 0);
  glActiveTexture(GL_TEXTURE0);
  if (!Into(m_columns, m_exact, width, picture.height))
    return {};
  Scale(m_rgb, m_columns, false);
  if (!Into(result, format, width, height))
  {
    glDeleteTextures(1, &result.texture);
    return {};
  }
  Scale(m_columns, result, true);
  return result;
}

void CPipPainterGLES::Return(Target target)
{
  if (!target.texture)
    return;
  // two are enough: the picture on the screen has its own
  if (m_free.size() >= 2)
  {
    glDeleteTextures(1, &m_free.front().texture);
    m_free.erase(m_free.begin());
  }
  m_free.push_back(target);
}

// --------------------------------------------------------------------------------- COverlayPipGLES

COverlayPipGLES::COverlayPipGLES(const CDVDOverlayPip& o, std::shared_ptr<CPipPainterGLES> painter)
  : m_painter(std::move(painter)),
    m_picture(o.picture),
    m_lumaKey(o.lumaKey)
{
  m_isDiscPip = true;
  m_u = 1.0f;
  m_v = 1.0f;
  m_pma = true;
  m_align = ALIGN_VIDEO;
  m_pos = POSITION_ABSOLUTE;
  m_x = static_cast<float>(o.x);
  m_y = static_cast<float>(o.y);
  m_width = static_cast<float>(o.width);
  m_height = static_cast<float>(o.height);
}

COverlayPipGLES::~COverlayPipGLES()
{
  m_texture = 0; // (it is the target's)
  m_painter->Return(m_target);
}

void COverlayPipGLES::Render(SRenderState& state)
{
  // on whole pixels: it is drawn at its size, and mixed with nothing after that
  const float left{std::round(state.x)};
  const float top{std::round(state.y)};
  const int width{std::max(static_cast<int>(std::lround(state.x + state.width - left)), 1)};
  const int height{std::max(static_cast<int>(std::lround(state.y + state.height - top)), 1)};
  if (!m_target.texture || m_target.width != width || m_target.height != height)
  {
    m_painter->Return(std::exchange(m_target, {}));
    m_target = m_painter->Paint(*m_picture, m_lumaKey, width, height);
    m_texture = m_target.texture;
    m_pixelsWidth = width;
    m_pixelsHeight = height;
  }
  if (!m_texture)
    return;
  SRenderState snapped{state};
  snapped.x = left;
  snapped.y = top;
  snapped.width = static_cast<float>(width);
  snapped.height = static_cast<float>(height);
  COverlayTextureGLES::Render(snapped);
}

std::shared_ptr<COverlay> COverlay::Create(const CDVDOverlayPip& o, std::shared_ptr<void>& painter)
{
  if (!painter)
    painter = std::make_shared<CPipPainterGLES>();
  return std::make_shared<COverlayPipGLES>(o, std::static_pointer_cast<CPipPainterGLES>(painter));
}

} // namespace OVERLAY
