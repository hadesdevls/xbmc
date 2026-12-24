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
#include <string>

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
 */
class CLut3dGLES
{
public:
  //! The texture unit of the table (0 to 2: the planes; 3: the scaling kernel or the dither; 4: the dither)
  static constexpr int UNIT = 5;
  //! ... and of its 1D LUT
  static constexpr int CURVE_UNIT = 6;

  CLut3dGLES() = default;
  ~CLut3dGLES() { Release(); }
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
  };
  //! The uniforms of the LUT in a linked program
  static void Locate(GLuint program, Handles& handles);
  //! The table on its unit (and its 1D LUT on the next) and the values of the uniforms (the program in use); the
  //! active unit is left at 0
  void Bind(const Handles& handles) const;
  //! The units of the table and of its 1D LUT emptied; the active unit is left at 0
  static void Unbind();

private:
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
