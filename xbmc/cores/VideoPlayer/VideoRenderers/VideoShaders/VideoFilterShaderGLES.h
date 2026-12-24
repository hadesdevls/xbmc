/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Lut3dGLES.h"
#include "cores/VideoSettings.h"
#include "guilib/Shader.h"

#include "system_gl.h"

namespace Shaders {

namespace GLES
{
class BaseVideoFilterShader : public CGLSLShaderProgram
{
public:
  BaseVideoFilterShader();
  void OnCompiledAndLinked() override;
  bool OnEnabled() override;
  virtual void SetSourceTexture(GLint ytex) { m_sourceTexUnit = ytex; }
  virtual void SetWidth(int w)
  {
    m_width = w;
    m_stepX = w > 0 ? 1.0f / w : 0;
  }
  virtual void SetHeight(int h)
  {
    m_height = h;
    m_stepY = h > 0 ? 1.0f / h : 0;
  }
  void SetDrawnSize(float w, float h)
  {
    m_drawnWidth = w;
    m_drawnHeight = h;
  }
  virtual bool GetTextureFilter(GLint& filter) { return false; }
  virtual GLint GetVertexLoc() { return m_hVertex; }
  virtual GLint GetcoordLoc() { return m_hcoord; }
  virtual void SetMatrices(const GLfloat* p, const GLfloat* m)
  {
    m_proj = p;
    m_model = m;
  }
  virtual void SetAlpha(GLfloat alpha) { m_alpha = alpha; }
  //! Hades: this shader applies the 3D LUT of the display it was made with (Lut3dGLES.h): the second pass, which
  //! writes the picture to the window
  virtual bool HasLut3d() const { return false; }

protected:
  int m_width;
  int m_height;
  float m_stepX;
  float m_stepY;
  float m_drawnWidth = 0;
  float m_drawnHeight = 0;
  GLint m_sourceTexUnit = 0;

  // shader attribute handles
  GLint m_hSourceTex = 0;
  GLint m_hStepXY = 0;

  GLint m_hVertex = -1;
  GLint m_hcoord = -1;
  GLint m_hProj = -1;
  GLint m_hModel = -1;
  GLint m_hAlpha = -1;

  const GLfloat* m_proj;
  const GLfloat* m_model;
  GLfloat m_alpha = -1;
  };

  class ConvolutionFilterShader : public BaseVideoFilterShader
  {
  public:
    ConvolutionFilterShader(ESCALINGMETHOD method,
                            bool dither = false,
                            const CLut3dGLES* lut3d = nullptr);
    ~ConvolutionFilterShader() override;
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;
    void OnDisabled() override;
    void Free();

    bool GetTextureFilter(GLint& filter) override { filter = GL_NEAREST; return true; }
    bool HasLut3d() const override { return m_lut3d != nullptr; }

    //! (Hades, 2.0: ditherQuant, where not 0, quantises in place of (1 << ditherDepth) - 1: the
    //! codes of 8 bits in the scale of a pipe that drops bits, windowing/gbm/LinkDither.h)
    void SetDitherUniforms(bool enabled,
                           GLuint ditherTex,
                           unsigned int ditherDepth,
                           int ditherSize,
                           float ditherQuant = 0.0f);

  protected:
    // kernel textures
    GLuint m_kernelTex1 = 0;

    // shader handles to kernel textures
    GLint m_hKernTex = -1;
    GLint m_hPadding = -1;

    ESCALINGMETHOD m_method;
    bool m_floattex; //if float textures are supported
    GLint m_internalformat;

    // dithering
    bool m_dither = false;
    bool m_ditherEnabled = false;
    GLint m_hDitherEnabled = -1;
    GLint m_hDither = -1;
    GLint m_hDitherQuant = -1;
    GLint m_hDitherSize = -1;
    GLuint m_ditherTex = 0;
    unsigned int m_ditherDepth = 0;
    float m_ditherQuant = 0.0f;
    int m_ditherSize = 0;

    //! Hades: the 3D LUT of the display (the renderer's, kept while this shader is), nullptr: none
    const CLut3dGLES* m_lut3d = nullptr;
    CLut3dGLES::Handles m_lut3dHandles;
  };

  class DefaultFilterShader : public BaseVideoFilterShader
  {
    public:
      void OnCompiledAndLinked() override;
      bool OnEnabled() override;
  };

  } // namespace GLES
} // end namespace

