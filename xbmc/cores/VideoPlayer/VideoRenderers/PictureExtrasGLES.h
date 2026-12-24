/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdint>
#include <memory>

/*!
 * \file
 * \brief Hades: the GL of what CLinuxRendererGLES gives a picture besides drawing it (PictureExtras.h): the planes of an
 *        8-bit one with its bands smoothed (dvbridge_gl_deband.h), and the framebuffer that a sharpened one is drawn into
 *        and copied from (dvbridge_gl_copier_sharpen()).
 */
namespace KODI::PICTURE_EXTRAS
{

class CExtrasGLES
{
public:
  CExtrasGLES();
  //! (the GL objects are deleted: the context that made them is current)
  ~CExtrasGLES();
  CExtrasGLES(const CExtrasGLES&) = delete;
  CExtrasGLES& operator=(const CExtrasGLES&) = delete;

  struct Plane
  {
    unsigned int texture = 0;
    int width = 0;
    int height = 0;
  };

  /*!
   * \brief The planes of an 8-bit 4:2:0 picture with its bands smoothed, once a picture
   * \param picture counts the pictures; 0: not known (drawn again each time)
   * \param planes Y, Cb and Cr (planar), or Y and CbCr
   * \param crAlpha Cr is in the alpha of its plane (dvbridge_gl_deband_draw())
   * \return Smoothed() has them; false: the picture is drawn from its own
   */
  bool Smooth(uint64_t picture, int width, int height, const std::array<Plane, 3>& planes, bool planar, bool crAlpha);
  //! The texture where the shaders of Kodi read a plane (0 Y, 1 Cb, 2 Cr), read as the one it was made from
  const Plane& Smoothed(int plane) const;
  //! ... whether they are of that picture
  bool Has(uint64_t picture) const { return picture != 0 && picture == m_picture; }
  //! The GPU did not take the pass, or failed in it: it is not asked again
  bool SmoothFailed() const { return m_smoothFailed; }

  /*!
   * \brief What is drawn until End() goes into a framebuffer of this class, as large as the viewport reaches, black
   *        where nothing is drawn
   * \return false: nothing changed (what is drawn blends with what is there, a channel is masked, or the GPU has no
   *         such framebuffer)
   */
  bool Begin();
  /*!
   * \brief The picture drawn since Begin() copied, sharpened, into the framebuffer that was bound then, which is bound
   *        again, and nothing else of it
   * \param x, y the corners of the picture in window coordinates (CMatrixGL::Project())
   * \param strength 0 to 1
   * \param luma how red, green and blue weigh in the luma
   * \param levels SharpenedLevels()
   * \return false where it could not be: nothing was copied
   */
  bool End(const float x[4], const float y[4], float strength, const std::array<float, 3>& luma, float levels);
  //! The GPU did not take it: it is not asked again
  bool SharpenFailed() const { return m_sharpenFailed; }

private:
  struct GL;
  std::unique_ptr<GL> m_gl;
  std::array<Plane, 3> m_smoothed{};
  uint64_t m_picture = 0;
  bool m_smoothFailed = false;
  bool m_sharpenFailed = false;
};

} // namespace KODI::PICTURE_EXTRAS
