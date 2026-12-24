/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "SubtitleBars.h"

#include <chrono>

#include "system_gl.h"

namespace KODI::SUBTITLES::BARS
{

/*!
 * \brief Hades: the measurement of the bar under the picture for subtitles in the black bars
 *        (SubtitleBars.h), on the luma plane of the decoded picture as the renderer has it (a texture of
 *        one sample per texel: NV12, P010, the planes of software decoding; not packed 4:2:2)
 *
 * At most every PERIOD, a pass of its own draws a target of BANDS x (rows of the picture / 2) texels:
 * in each, the brightest luma of two rows of the picture in one band of columns (every other column of
 * it), scaled to the range of the luma. It is read back into a pixel buffer behind a fence, and taken
 * at a later frame once the fence has passed: the thread that draws never waits for the GPU. About 4
 * million reads of a texture for a 3840x2160 picture, twice a second. Everything of GL that the pass
 * changes is put back as it was (the framebuffers, the viewport, the program, the texture of unit 0 and
 * the active unit, the vertex array, the pixel pack buffer, blending, dithering, the scissor, depth and
 * stencil tests, culling and the colour mask). Needs OpenGL ES 3.0 (texelFetch, pixel buffers, fences);
 * where a step fails, it says so in kodi.log once and measures nothing more (the subtitles stay where
 * Kodi puts them).
 */
class CBarsMeasureGLES
{
public:
  static constexpr std::chrono::milliseconds PERIOD{500};

  CBarsMeasureGLES() = default;
  ~CBarsMeasureGLES();
  CBarsMeasureGLES(const CBarsMeasureGLES&) = delete;
  CBarsMeasureGLES& operator=(const CBarsMeasureGLES&) = delete;

  //! the GL objects freed (with the context of the renderer current)
  void Release();

  //! Hades (3.0): how often a picture is measured: where the film is enlarged to the shape of the user's screen
  //! (windowing/ScreenShape.h) a scene that opens beyond its bars is to be seen sooner
  static constexpr std::chrono::milliseconds PERIOD_SHAPE{125};
  void SetPeriod(std::chrono::milliseconds period) { m_period = period; }

  //! A stopped or unavailable detector cannot keep the clipping readout hidden.
  bool Checking(const Bar& top,
                const Bar& bottom,
                const Rect& source,
                const Rect& dest,
                const Rect& visible) const
  {
    return m_program && !m_failed && m_check.Pending(top, bottom, source, dest, visible) &&
           std::chrono::steady_clock::now() - m_last < 2 * PERIOD;
  }

  /*!
   * \brief The picture about to be drawn: its luma plane (texture, the size of the texture in texels,
   *        the size of the picture), scale (the texture's value times scale is the luma from 0 to 1 of
   *        its range of codes) and black (the black of the video in that unit)
   * \return true and the measurement where one is read back now
   */
  bool Tick(GLuint texture,
            int texWidth,
            int texHeight,
            int width,
            int height,
            float scale,
            float black,
            Measure& out,
            Measure* top = nullptr);

private:
  bool Init();
  void Fail(const char* what);
  bool Start(GLuint texture, int width, int height, float scale);

  EdgeCheck m_check;
  bool m_failed = false;
  GLuint m_program = 0;
  GLint m_locLuma = -1, m_locSize = -1, m_locScale = -1;
  GLuint m_vao = 0;
  GLuint m_fbo = 0;
  GLuint m_target = 0;
  int m_targetRows = 0;
  GLuint m_pbo = 0;
  int m_pboBytes = 0;
  GLsync m_fence = nullptr;
  //! what the measurement in the pixel buffer is of
  int m_rows = 0, m_height = 0;
  float m_black = 0.0f;
  std::chrono::steady_clock::time_point m_last{};
  std::chrono::milliseconds m_period = PERIOD;
};

} // namespace KODI::SUBTITLES::BARS
