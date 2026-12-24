/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "OverlayRendererGLES.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "system_gl.h"

struct AVFrame;
class CDVDOverlayPip;

namespace OVERLAY
{

/*!
 * \brief Hades: draws a picture of the window of a disc (CDVDOverlayPip) at the size it has on the
 *        screen, on the GPU.
 *
 * Three passes, each to a texture of its own:
 * - YUV to RGB at the size of the picture. The chroma is brought to the size of the luma by a
 *   Catmull-Rom kernel, from where MPEG-2, H.264 and VC-1 have it (left, half-way between two
 *   rows). What the disc makes transparent (the luma key) gets an alpha of 0 here, before anything
 *   is mixed.
 * - the columns and the rows, by the same kernel, widened by the ratio where the window is smaller
 *   than its picture, so that no line of it is left out. The colours are multiplied by their alpha:
 *   what is transparent leaves no dark edge.
 *
 * What the passes use is made once and shared by all the pictures (it is theirs together with the
 * renderer that keeps it). Needs OpenGL ES 3.0. All of the state of GL that it changes is put back.
 */
class CPipPainterGLES
{
public:
  CPipPainterGLES() = default;
  ~CPipPainterGLES();
  CPipPainterGLES(const CPipPainterGLES&) = delete;
  CPipPainterGLES& operator=(const CPipPainterGLES&) = delete;

  struct Target
  {
    GLuint texture{0};
    GLenum format{0};
    int width{0};
    int height{0};
  };

  //! The picture at width by height: an empty target where it could not be drawn (said once)
  Target Paint(const AVFrame& picture, std::optional<uint8_t> lumaKey, int width, int height);
  //! A target is not used any more: it is drawn into again
  void Return(Target target);

private:
  bool Init();
  bool Fail(const char* what);
  bool Upload(const AVFrame& picture);
  bool Into(Target& target, GLenum format, int width, int height);
  void Scale(const Target& from, const Target& to, bool rows);

  bool m_failed{false};
  GLuint m_convert{0};
  GLint m_locPlanes[3]{-1, -1, -1};
  GLint m_locMatrix{-1};
  GLint m_locPrimaries{-1};
  GLint m_locGamma{-1};
  GLint m_locKey{-1};
  GLuint m_scale{0};
  GLint m_locFrom{-1};
  GLint m_locAlong{-1};
  GLint m_locRatio{-1};
  GLuint m_vertices{0};
  GLuint m_frameBuffer{0};
  GLenum m_exact{0}; //!< the format of what is between two passes
  std::array<Target, 3> m_planes{}; //!< Y, U, V
  Target m_rgb;
  Target m_columns;
  std::vector<Target> m_free;
};

class COverlayPipGLES : public COverlayTextureGLES
{
public:
  COverlayPipGLES(const CDVDOverlayPip& o, std::shared_ptr<CPipPainterGLES> painter);
  ~COverlayPipGLES() override;

  void Render(SRenderState& state) override;

private:
  std::shared_ptr<CPipPainterGLES> m_painter;
  std::shared_ptr<const AVFrame> m_picture;
  std::optional<uint8_t> m_lumaKey;
  CPipPainterGLES::Target m_target;
};

} // namespace OVERLAY
