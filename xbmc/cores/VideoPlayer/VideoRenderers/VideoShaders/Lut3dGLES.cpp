/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Lut3dGLES.h"

#include "guilib/Shader.h"
#include "utils/LimitedRange.h"
#include "utils/StringUtils.h"

using namespace Shaders::GLES;

bool CLut3dGLES::Begin(int width, int height, std::string& why)
{
  why.clear();
  Release();
  if (width < 1 || height < 1)
  {
    why = "no table";
    return false;
  }
#if defined(GL_ES_VERSION_3_0)
  // (errors of before are not this upload's; a lost context may keep giving one)
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
    ;
  glGenTextures(1, &m_texture);
  glActiveTexture(GL_TEXTURE0 + UNIT);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  // (read at the centres of its texels: a float texture needs no filtering, which OpenGL ES 3 does not give one of
  // 32-bit floats)
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  // (its storage only: the parts come with Put(); the texels between the slices are never read)
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, width, height, 0, GL_RGB, GL_FLOAT, nullptr);
  const GLenum error = glGetError();
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  if (error != GL_NO_ERROR)
  {
    why = StringUtils::Format("the GPU did not take its table as a texture of {}x{} 32-bit floats ({} MB): GL error "
                              "{:#x}",
                              width, height,
                              (static_cast<size_t>(width) * static_cast<size_t>(height) * 12) >> 20, error);
    Release();
    return false;
  }
  m_bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 3 * sizeof(float);
  return true;
#else
  why = "its table is a texture of 32-bit floats, which needs OpenGL ES 3";
  return false;
#endif
}

bool CLut3dGLES::Put(const float* rgb, int x, int y, int width, int height, std::string& why)
{
  why.clear();
  if (!m_texture || !rgb || width < 1 || height < 1)
  {
    why = "no table";
    return false;
  }
#if defined(GL_ES_VERSION_3_0)
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
    ;
  // the unpacking as the table is laid out: its rows one after the other (the planes of the video may leave a row
  // length or an alignment set)
  GLint alignment = 4, rowLength = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glActiveTexture(GL_TEXTURE0 + UNIT);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, GL_RGB, GL_FLOAT, rgb);
  const GLenum error = glGetError();
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
  if (error != GL_NO_ERROR)
  {
    why = StringUtils::Format("the GPU did not take a part of its table ({}x{} at {},{}): GL error {:#x}", width,
                              height, x, y, error);
    Release();
    return false;
  }
  return true;
#else
  why = "its table is a texture of 32-bit floats, which needs OpenGL ES 3";
  return false;
#endif
}

bool CLut3dGLES::PutCurve(const float* rgb, int size, int width, int height, std::string& why)
{
  why.clear();
  if (!m_texture || !rgb || size < 2 || width < 1 || height < 1 || size > width * height ||
      size <= width * (height - 1))
  {
    why = "no 1D LUT";
    return false;
  }
#if defined(GL_ES_VERSION_3_0)
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
    ;
  GLint alignment = 4, rowLength = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glGenTextures(1, &m_curveTexture);
  glActiveTexture(GL_TEXTURE0 + CURVE_UNIT);
  glBindTexture(GL_TEXTURE_2D, m_curveTexture);
  // (read at the centres of its texels, as the table)
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, width, height, 0, GL_RGB, GL_FLOAT, nullptr);
  // the full rows, then the points of the last one, straight from the LUT
  const int full = size / width, rest = size - full * width;
  if (full > 0)
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, full, GL_RGB, GL_FLOAT, rgb);
  if (rest > 0)
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, full, rest, 1, GL_RGB, GL_FLOAT,
                    rgb + static_cast<size_t>(full) * static_cast<size_t>(width) * 3);
  const GLenum error = glGetError();
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
  if (error != GL_NO_ERROR)
  {
    why = StringUtils::Format("the GPU did not take its 1D LUT of {} points as a texture of {}x{} 32-bit floats: GL "
                              "error {:#x}",
                              size, width, height, error);
    Release();
    return false;
  }
  m_bytes += static_cast<size_t>(width) * static_cast<size_t>(height) * 3 * sizeof(float);
  return true;
#else
  why = "its 1D LUT is a texture of 32-bit floats, which needs OpenGL ES 3";
  return false;
#endif
}

void CLut3dGLES::Release()
{
  if (m_texture)
    glDeleteTextures(1, &m_texture);
  m_texture = 0;
  if (m_curveTexture)
    glDeleteTextures(1, &m_curveTexture);
  m_curveTexture = 0;
  m_bytes = 0;
  m_ready = false;
}

void CLut3dGLES::SetSignal(bool limited, bool apply)
{
  m_limited = limited;
  m_apply = apply;
}

bool CLut3dGLES::Insert(CShader& pixel, const std::string& marker) const
{
  // (the functions of the 1D LUT first: those of the table call them)
  return (!HasCurve() || pixel.InsertSource("gles_lut3d_curve.frag", "void main()")) &&
         pixel.InsertSource("gles_lut3d.frag", "void main()") &&
         pixel.InsertSource("gles_lut3d_body.frag", marker);
}

void CLut3dGLES::Locate(GLuint program, Handles& handles)
{
  handles.texture = glGetUniformLocation(program, "m_lut3d");
  handles.grid = glGetUniformLocation(program, "m_lut3dGrid");
  handles.in = glGetUniformLocation(program, "m_lut3dIn");
  handles.shaper = glGetUniformLocation(program, "m_lut3dShaper");
  handles.out = glGetUniformLocation(program, "m_lut3dOut");
  handles.signal = glGetUniformLocation(program, "m_lut3dSignal");
  // (-1 in a shader made without the 1D LUT)
  handles.curveTable = glGetUniformLocation(program, "m_lut3dCurveTable");
  handles.curve = glGetUniformLocation(program, "m_lut3dCurve");
}

void CLut3dGLES::Bind(const Handles& handles) const
{
  glActiveTexture(GL_TEXTURE0 + UNIT);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  glActiveTexture(GL_TEXTURE0);
  glUniform1i(handles.texture, UNIT);
  glUniform4fv(handles.grid, 1, m_grid);
  glUniform2fv(handles.in, 1, m_in);
  glUniform4fv(handles.shaper, 1, m_shaper);
  glUniform2fv(handles.out, 1, m_out);
  // (the limited range of the output as CConvertMatrix::GetYuvMat() makes it)
  const KODI::UTILS::LIMITED_RANGE::Range range = m_limited ? KODI::UTILS::LIMITED_RANGE::Of(m_codeBits)
                                                            : KODI::UTILS::LIMITED_RANGE::Range{1.0f, 0.0f};
  glUniform4f(handles.signal, range.scale, range.black, m_apply && Valid() ? 1.0f : 0.0f, m_from);
  if (handles.curveTable >= 0)
  {
    glActiveTexture(GL_TEXTURE0 + CURVE_UNIT);
    glBindTexture(GL_TEXTURE_2D, m_curveTexture);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(handles.curveTable, CURVE_UNIT);
    glUniform4fv(handles.curve, 1, m_curve);
  }
}

void CLut3dGLES::Unbind()
{
  glActiveTexture(GL_TEXTURE0 + UNIT);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0 + CURVE_UNIT);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
}
