/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct dvbridge_lut_chain;

namespace Shaders
{
class CShader;

namespace GLES
{

/*!
 * \brief Hades: the 3D LUT of the display (videoscreen.hadeslut3d*, windowing/gbm/DisplayLut.h) in the video shaders of
 *        Kodi's own renderer, as the last step of the colour of the pictures that it draws itself into the window.
 *
 * The renderer holds one, made from the LUT that the window system decides on (its table as a 2D texture of 32-bit
 * floats: tools/dvbridge/dvbridge_lut_atlas.h), and gives it to the shader that writes the picture to the window (the
 * YUV shader where it draws in one pass, the scaler of the second pass where it draws in two); that shader takes
 * gles_lut3d.frag before main() and gles_lut3d_body.frag before the dither, and reads the table and its values here
 * (Locate(), Bind()). A shader given none is the one before, to the byte.
 *
 * And the other steps of the picture by hand (windowing/gbm/PictureByHand.h: the colour that the user gives the film,
 * the fine adjustment of the display, a file of several steps and the greys of the display), before and after that
 * table: the text of tools/dvbridge/dvbridge_lut_glsl.h, which is put in where there is any of them, and calls
 * gles_lut3d.frag for the 3D LUT (TakeSteps()). With the 3D LUT alone, the shader is the one before, to the byte.
 */
class CLut3dGLES
{
public:
  //! The texture unit of the table (0 to 2: the planes; 3: the scaling kernel or the dither; 4: the dither)
  static constexpr int UNIT = 5;
  //! ... and of its 1D LUT
  static constexpr int CURVE_UNIT = 6;
  //! ... and the first of the three of the curves and tables of the steps (the fine adjustment, a file of several steps,
  //! the greys: dvbridge_lut_part)
  static constexpr int STEPS_UNIT = 7;

  CLut3dGLES();
  ~CLut3dGLES();
  CLut3dGLES(const CLut3dGLES&) = delete;
  CLut3dGLES& operator=(const CLut3dGLES&) = delete;

  /*!
   * \brief The table on the GPU a part at a time (the render thread, with its context), so that no frame stalls on a
   *        large one and no copy of it is made: Begin() makes the texture of width x height texels of 3 floats (false
   *        and why where the GPU does not take it: no texture is then kept), Put() puts a block of it in (the slices of
   *        blue of the LUT, each as the table has it: dvbridge_lut_atlas_slice()), Ready() once all of it is there.
   *        Until then the table is not Valid(), and no shader takes it.
   */
  bool Begin(int width, int height, std::string& why);
  bool Put(const float* rgb, int x, int y, int width, int height, std::string& why);
  /*!
   * \brief Hades: the 1D LUT applied before the table, where the LUT has one (dvbridge_lut_atlas: curve_*): its points
   *        (size of them, 3 floats each, one after the other) put on the GPU at once, in rows of width texels
   *        (height of them, the last filled as far as they go), after Begin(); false and why where the GPU does not take
   *        it (no texture is then kept, the table's neither). A shader made with it applies it (gles_lut3d_curve.frag).
   */
  bool PutCurve(const float* rgb, int size, int width, int height, std::string& why);
  //! the LUT has a 1D LUT on the GPU (its shaders take gles_lut3d_curve.frag)
  bool HasCurve() const { return m_curveTexture != 0; }
  void Ready() { m_ready = m_texture != 0; }
  void Release();
  //! the texture is made (its parts may not all be in it yet)
  bool Started() const { return m_texture != 0; }
  bool Valid() const { return m_texture != 0 && m_ready; }
  /*!
   * \brief Hades: the steps besides the table (a chain without its file, or with it where it is on the GPU: Valid(), or a
   *        file of several steps, whose tables are put here): their curves and tables on the GPU, at most `most` bytes in
   *        this call and all of what is not of the file, and the values that the shaders read, kept here. nullptr, or an
   *        empty chain: none. Until the tables of a file of several steps are all there, the rest goes without it
   *        (StepsPending()). A change of values alone changes no shader (Shape()).
   * \return false and why where the GPU does not take them (then there are none)
   */
  bool TakeSteps(const dvbridge_lut_chain* chain, int maxTextureSize, size_t most, std::string& why);
  bool StepsPending() const { return m_stepsPending; }
  void ReleaseSteps();
  //! What the text of the shaders depends on: the table, its 1D LUT and the steps; 0: nothing of it
  uint64_t Shape() const { return m_steps ? m_steps : Valid() ? (HasCurve() ? 2 : 1) : 0; }
  //! The bytes of the table on the GPU
  size_t Bytes() const { return m_bytes; }

  //! The values of gles_lut3d.frag (dvbridge_lut_atlas: grid, input, shaper, output)
  float m_grid[4]{1.0f, 1.0f, 1.0f, 1.0f};
  float m_in[2]{1.0f, 0.0f};
  float m_shaper[4]{0.0f, 0.0f, 0.0f, 0.0f};
  float m_out[2]{1.0f, 0.0f};
  float m_curve[4]{1.0f, 1.0f, 1.0f, 1.0f};

  /*!
   * \brief The range of the picture's signal (limited: as CConvertMatrix makes it, SetCodeBits()) and whether the
   *        LUT is applied to the pictures drawn from now on (not to one drawn elsewhere than into the window)
   */
  void SetSignal(bool limited, bool apply);
  //! The bits of the codes that a limited signal is made for (utils/LimitedRange.h): those of the shader that makes the
  //! picture (BaseYUV2RGBGLSLShader::CodeBits()), also where a second pass applies the LUT
  void SetCodeBits(int bits) { m_codeBits = bits; }
  bool Applied() const { return m_apply; }
  //! To compare: the column of the window from which on it is applied, the picture left of it going without it; 0: all
  void SetFrom(float column) { m_from = column; }
  float From() const { return m_from; }

  //! Puts the shader files of the LUT into a pixel shader: its functions before main(), its call before marker (the
  //! place where the dither goes, which is put in after it); the functions of its 1D LUT first, where it has one
  bool Insert(CShader& pixel, const std::string& marker) const;

  struct Handles
  {
    GLint texture{-1};
    GLint grid{-1};
    GLint in{-1};
    GLint shaper{-1};
    GLint out{-1};
    GLint signal{-1};
    GLint curveTable{-1};
    GLint curve{-1};
    //! the values of the steps, in the order of m_values, and the shape that they are of
    std::vector<GLint> steps;
    uint64_t shape{0};
  };
  //! The uniforms of the LUT in a linked program
  void Locate(GLuint program, Handles& handles) const;
  //! The table on its unit (and its 1D LUT on the next) and the values of the uniforms (the program in use); the
  //! active unit is left at 0
  void Bind(const Handles& handles) const;
  //! The units of the table and of its 1D LUT emptied; the active unit is left at 0
  static void Unbind();

private:
  //! a value of the steps' shader: its name, its vectors (none: a texture) and the part that it is of
  struct Value
  {
    std::string name;
    std::vector<float> v;
    int part;
  };
  static void KeepValue(void* values, const char* name, const float (*v)[4], int count, int part);
  //! the curves and tables of each part of the steps, in one texture (none in a Kodi without the bridge)
  struct Packs;
  std::unique_ptr<Packs> m_packs;
  std::vector<Value> m_values;
  std::string m_text; //!< of m_steps
  uint64_t m_steps{0}; //!< dvbridge_lut_glsl_shape() of the steps that the shaders take now; 0: none
  bool m_stepsPlain{false}; //!< they call the table's shader
  bool m_stepsPending{false};
  GLuint m_texture{0};
  GLuint m_curveTexture{0};
  size_t m_bytes{0};
  bool m_ready{false};
  bool m_limited{false};
  int m_codeBits{10};
  bool m_apply{true};
  float m_from{0.0f};
};

} // namespace GLES
} // namespace Shaders
