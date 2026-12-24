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

#ifdef HAVE_DVBRIDGE
extern "C"
{
#include "dvbridge_lut_glsl.h"
}
#endif

#include <array>
#include <cstdlib>
#include <memory>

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

void CLut3dGLES::KeepValue(void* values, const char* name, const float (*v)[4], int count, int part)
{
  static_cast<std::vector<Value>*>(values)->push_back(
      {name, v ? std::vector<float>(v[0], v[0] + 4 * count) : std::vector<float>(), part});
}

#ifdef HAVE_DVBRIDGE
struct CLut3dGLES::Packs
{
  struct Pack
  {
    GLuint texture{0};
    dvbridge_lut_pack layout{};
    uint64_t signature{0}; //!< of what it holds; 0: nothing
    int next{0}; //!< the next of its blocks
    void Release()
    {
      if (texture)
        glDeleteTextures(1, &texture);
      *this = {};
    }
  };
  std::array<Pack, DVBRIDGE_LUT_PARTS> of;
  ~Packs()
  {
    for (Pack& pack : of)
      pack.Release();
  }
};
#else
struct CLut3dGLES::Packs
{
};
#endif

CLut3dGLES::CLut3dGLES() = default;

CLut3dGLES::~CLut3dGLES()
{
  Release();
}

void CLut3dGLES::ReleaseSteps()
{
  m_packs.reset();
  m_values.clear();
  m_text.clear();
  m_steps = 0;
  m_stepsPending = false;
}

bool CLut3dGLES::TakeSteps(const dvbridge_lut_chain* chain, int maxTextureSize, size_t most, std::string& why)
{
  why.clear();
#ifdef HAVE_DVBRIDGE
  m_stepsPending = false;
  if (dvbridge_lut_chain_empty(chain) || dvbridge_lut_glsl_only_plain_file(chain))
  {
    ReleaseSteps();
    return true;
  }
#if defined(GL_ES_VERSION_3_0)
  if (!m_packs)
    m_packs = std::make_unique<Packs>();
  dvbridge_lut_chain now = *chain;
  for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
    ;
  GLint alignment = 4, rowLength = 0;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  bool ok = true;
  size_t put = 0;
  for (int p = 0; p < DVBRIDGE_LUT_PARTS && ok; ++p)
  {
    Packs::Pack& pack = m_packs->of[p];
    const bool file = p == DVBRIDGE_LUT_PART_FILE;
    dvbridge_lut_chain alone{};
    if (!file || !dvbridge_lut_glsl_plain_file(chain))
      alone.part[p] = chain->part[p];
    const uint64_t signature = dvbridge_lut_chain_signature(&alone);
    glActiveTexture(GL_TEXTURE0 + STEPS_UNIT);
    if (signature != pack.signature)
    {
      dvbridge_lut_pack layout{};
      char said[256] = {};
      if (!dvbridge_lut_pack_layout(alone.part[p], maxTextureSize, &layout, said, sizeof(said)))
      {
        why = said;
        ok = false;
        break;
      }
      // (another curve of as many points goes into the texture of the one before)
      if (layout.width != pack.layout.width || layout.height != pack.layout.height)
      {
        pack.Release();
        if (layout.width > 0)
        {
          glGenTextures(1, &pack.texture);
          glBindTexture(GL_TEXTURE_2D, pack.texture);
          // (read at the centres of its texels, as the table)
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, layout.width, layout.height, 0, GL_RGB, GL_FLOAT, nullptr);
        }
      }
      pack.layout = layout;
      pack.signature = signature;
      pack.next = 0;
    }
    glBindTexture(GL_TEXTURE_2D, pack.texture);
    // (a curve at once; the tables of a file, which may be large, a part in each frame)
    while (pack.next < pack.layout.blocks && (!file || put < most))
    {
      int at[4];
      const float* rgb = dvbridge_lut_pack_block(alone.part[p], &pack.layout, pack.next++, at);
      if (!rgb || at[2] < 1 || at[3] < 1)
        continue;
      glTexSubImage2D(GL_TEXTURE_2D, 0, at[0], at[1], at[2], at[3], GL_RGB, GL_FLOAT, rgb);
      put += static_cast<size_t>(at[2]) * static_cast<size_t>(at[3]) * 3 * sizeof(float);
    }
    if (pack.next < pack.layout.blocks)
    {
      m_stepsPending = true;
      now.part[p] = nullptr;
    }
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
  if (const GLenum error = glGetError(); ok && error != GL_NO_ERROR)
  {
    why = StringUtils::Format("the GPU did not take its curves and tables as textures of 32-bit floats: GL error {:#x}",
                              error);
    ok = false;
  }
  if (!ok)
  {
    ReleaseSteps();
    return false;
  }
  if (const uint64_t shape = dvbridge_lut_glsl_shape(&now); shape != m_steps)
  {
    const std::unique_ptr<char, decltype(&std::free)> text(dvbridge_lut_glsl_text(&now), &std::free);
    if (shape && !text)
    {
      why = "no memory for its shader";
      ReleaseSteps();
      return false;
    }
    m_text = text ? text.get() : "";
    m_steps = shape;
  }
  m_stepsPlain = dvbridge_lut_glsl_plain_file(&now);
  m_values.clear();
  dvbridge_lut_pack layouts[DVBRIDGE_LUT_PARTS];
  for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p)
    layouts[p] = m_packs->of[p].layout;
  dvbridge_lut_glsl_uniforms(&now, layouts, &CLut3dGLES::KeepValue, &m_values);
  return true;
#else
  why = "its curves and tables are textures of 32-bit floats, which need OpenGL ES 3";
  ReleaseSteps();
  return false;
#endif
#else
  // (a Kodi without the bridge, which makes the steps, has none)
  ReleaseSteps();
  return !chain;
#endif
}

void CLut3dGLES::SetSignal(bool limited, bool apply)
{
  m_limited = limited;
  m_apply = apply;
}

bool CLut3dGLES::Insert(CShader& pixel, const std::string& marker) const
{
  if (m_steps)
    // (each thing before main(), and so after what was put there before it)
    return (!m_stepsPlain || ((!HasCurve() || pixel.InsertSource("gles_lut3d_curve.frag", "void main()")) &&
                              pixel.InsertSource("gles_lut3d.frag", "void main()"))) &&
           pixel.InsertText(m_text, "void main()") &&
           pixel.InsertText("  // Hades: the picture by hand, before the dither (dvbridge_lut_glsl.h)\n"
                            "  rgb.rgb = KodiLutChain(rgb.rgb);\n",
                            marker);
  // (the functions of the 1D LUT first: those of the table call them)
  return (!HasCurve() || pixel.InsertSource("gles_lut3d_curve.frag", "void main()")) &&
         pixel.InsertSource("gles_lut3d.frag", "void main()") &&
         pixel.InsertSource("gles_lut3d_body.frag", marker);
}

void CLut3dGLES::Locate(GLuint program, Handles& handles) const
{
  handles.shape = Shape();
  handles.steps.clear();
  for (const Value& value : m_values)
    handles.steps.push_back(glGetUniformLocation(program, value.name.c_str()));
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
  // (a program of other steps than those of now applies none: it is made again before the next picture)
  const bool apply = m_apply && handles.shape != 0 && handles.shape == Shape();
  if (handles.texture >= 0)
  {
    glActiveTexture(GL_TEXTURE0 + UNIT);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(handles.texture, UNIT);
    glUniform4fv(handles.grid, 1, m_grid);
    glUniform2fv(handles.in, 1, m_in);
    glUniform4fv(handles.shaper, 1, m_shaper);
    glUniform2fv(handles.out, 1, m_out);
  }
#ifdef HAVE_DVBRIDGE
  for (size_t i = 0; apply && m_packs && i < m_values.size() && i < handles.steps.size(); ++i)
    if (const Value& value = m_values[i]; !value.v.empty())
      glUniform4fv(handles.steps[i], static_cast<GLsizei>(value.v.size() / 4), value.v.data());
    else
    {
      const int unit = STEPS_UNIT + value.part - DVBRIDGE_LUT_PART_FINE;
      glActiveTexture(GL_TEXTURE0 + unit);
      glBindTexture(GL_TEXTURE_2D, m_packs->of[value.part].texture);
      glActiveTexture(GL_TEXTURE0);
      glUniform1i(handles.steps[i], unit);
    }
#endif
  // (the limited range of the output as CConvertMatrix::GetYuvMat() makes it)
  const KODI::UTILS::LIMITED_RANGE::Range range = m_limited ? KODI::UTILS::LIMITED_RANGE::Of(m_codeBits)
                                                            : KODI::UTILS::LIMITED_RANGE::Range{1.0f, 0.0f};
  glUniform4f(handles.signal, range.scale, range.black, apply ? 1.0f : 0.0f, m_from);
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
  for (int unit = STEPS_UNIT; unit < STEPS_UNIT + 3; ++unit)
  {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, 0);
  }
  glActiveTexture(GL_TEXTURE0);
}
