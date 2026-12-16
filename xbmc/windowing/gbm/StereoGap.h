/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>

#include "system_gl.h"

namespace KODI::WINDOWING::GBM::STEREO_GAP
{

/*!
 * \brief Hades: the lines between the two eyes of a frame drawn for 3D frame packing, which no eye
 *        is drawn on, made black before the frame goes out
 *
 * In an HDMI 3D frame packing mode the frame is the left eye, the active space and the right eye
 * (the 3D mode of WinSystemGbm.cpp: its iHeight with the iBlanking lines of the active space, which
 * CGraphicContext::ResInfo() keeps for a mode that has its layout in its flags). Kodi draws each eye
 * under a scissor of its own, the right eye iHeight + iBlanking lines down
 * (CGraphicContext::StereoCorrection(), CGraphicContext::SetStereoView()): each frame clears and
 * draws the eyes only, and the lines of the active space keep what the buffer had, the window's two
 * or three buffers in turn or Kodi's own (COwnScanout). The display was sent whatever was left there
 * between the eyes. They are cleared to opaque black, the colour of Kodi's own background, after
 * the frame is drawn and before it is swapped (CWinSystemGbmGLESContext::PresentRender()).
 *
 * The same for eyes side by side with columns between them (SPLIT_VERTICAL), which no mode of
 * Hades has today (its half layouts have no blanking).
 */

//! A rectangle in the coordinates of GL: from the bottom left of the buffer
struct Rect
{
  GLint x = 0;
  GLint y = 0;
  GLsizei width = 0;
  GLsizei height = 0;
};

/*!
 * \brief The lines (eyes top and bottom) or columns (side by side) between the eyes, where there
 *        are such; nothing otherwise
 * \param topAndBottom the eyes are drawn top and bottom (RenderStereoMode::SPLIT_HORIZONTAL)
 * \param sideBySide ... side by side (RenderStereoMode::SPLIT_VERTICAL)
 * \param eyeWidth, eyeHeight the size of one eye (CGraphicContext::GetResInfo(): iWidth, iHeight)
 * \param blanking the gap between them (its iBlanking)
 * \param bufferWidth, bufferHeight the size of what is drawn: the coordinates of the eyes are
 *        turned into those of GL against its height (CRenderSystemGLES::SetViewPort())
 */
inline std::optional<Rect> GapOf(bool topAndBottom,
                                 bool sideBySide,
                                 int eyeWidth,
                                 int eyeHeight,
                                 int blanking,
                                 int bufferWidth,
                                 int bufferHeight)
{
  if (blanking <= 0 || bufferWidth <= 0 || bufferHeight <= 0)
    return std::nullopt;
  if (topAndBottom)
  {
    // the lines from eyeHeight to eyeHeight + blanking, from the top
    if (eyeHeight <= 0 || eyeHeight + blanking > bufferHeight)
      return std::nullopt;
    return Rect{0, bufferHeight - eyeHeight - blanking, bufferWidth, blanking};
  }
  if (sideBySide)
  {
    if (eyeWidth <= 0 || eyeWidth + blanking > bufferWidth)
      return std::nullopt;
    return Rect{eyeWidth, 0, blanking, bufferHeight};
  }
  return std::nullopt;
}

//! Clears it to opaque black, in the framebuffer that is bound; the state of GL that this changes
//! (the scissor box and test, the clear colour, the colour mask) is left as it was
inline void Clear(const Rect& gap)
{
  GLint box[4] = {};
  GLfloat colour[4] = {};
  GLboolean mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  glGetIntegerv(GL_SCISSOR_BOX, box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

  if (!scissor)
    glEnable(GL_SCISSOR_TEST);
  glScissor(gap.x, gap.y, gap.width, gap.height);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  glClearColor(colour[0], colour[1], colour[2], colour[3]);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glScissor(box[0], box[1], box[2], box[3]);
  if (!scissor)
    glDisable(GL_SCISSOR_TEST);
}

} // namespace KODI::WINDOWING::GBM::STEREO_GAP
