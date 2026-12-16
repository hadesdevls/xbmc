/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: interlaced 3D, for a passive 3D display (its screen polarises every other line for
 *        one eye; the glasses have no batteries)
 *
 * Such a display is sent a 2D picture at its own size, with each eye on every other line: the left
 * eye on the first line and every other one after it, the right eye on the lines between (as Kodi's
 * own interlaced output does, CRenderSystemGL's stipple). Nothing tells the display: it shows the
 * lines as they come, and its filter does the rest.
 *
 * Kodi draws the frame top and bottom, each eye in its half (CRenderSystemBase::
 * DrawsInterlacedAsTopAndBottom()), so that everything that draws an eye (the video, Dolby Vision
 * rebuilt by the bridge, subtitles and their depth, the interface) draws it as for over/under; when
 * the frame goes out, its lines are put in that order (Apply()). Each line is copied whole and
 * unchanged, in the format of the frame: no line is scaled, blended or dithered.
 */
namespace STEREO_INTERLEAVE
{
/*!
 * \brief The line of the frame drawn top and bottom that a line of the interleaved frame shows,
 *        both counted from the top: even lines from the left eye (the upper half), odd lines from
 *        the right one (the lower half), each eye's lines in their order
 * \param line of the interleaved frame, 0 to height - 1
 * \param height of the frame, even (each eye has height / 2 lines)
 */
constexpr int SourceLine(int line, int height)
{
  return (line >> 1) + (line & 1) * (height >> 1);
}
} // namespace STEREO_INTERLEAVE

class CStereoRowInterleave
{
public:
  CStereoRowInterleave() = default;
  CStereoRowInterleave(const CStereoRowInterleave&) = delete;
  CStereoRowInterleave& operator=(const CStereoRowInterleave&) = delete;
  //! (the GL objects are given back by Release(), with their context current)
  ~CStereoRowInterleave() = default;

  /*!
   * \brief Interleaves the lines of a frame drawn top and bottom, in its framebuffer, before it goes
   *        out (OpenGL ES 3, the context current; its state is left as it was)
   * \param framebuffer the frame's framebuffer: the window's (0), or the one of the buffers that the
   *        window system allocates itself (KODI::RENDERING::OutputFramebuffer())
   * \param width, height of the frame; height even
   * \param[out] why what failed, where it did
   * \return whether the lines were interleaved; where not, the frame is left as it was drawn
   */
  bool Apply(unsigned int framebuffer, int width, int height, std::string& why);

  //! Gives back the GL objects (the context current)
  void Release();

private:
  bool Prepare(unsigned int framebuffer, int width, int height, std::string& why);

  unsigned int m_program{0};
  int m_heightLoc{-1};
  unsigned int m_vao{0};
  unsigned int m_texture{0};
  unsigned int m_fbo{0};
  int m_width{0};
  int m_height{0};
  unsigned int m_format{0};
};

} // namespace KODI::WINDOWING::GBM
