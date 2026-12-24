/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the two views of a stereoscopic picture, still apart where the decoder wrote them
// (CVideoBuffer::GetHalves()), each uploaded to its half of the textures of the picture that shows them side by
// side. The textures hold what they hold after both views are joined in memory and that picture uploaded, and
// neither the joined picture nor the copy into it is made. For the renderer and for its test
// (tools/regress/mvhevc, stage halves of LibreELEC Hades).

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"

#include "system_gl.h"

namespace KODI::HALVES
{

/*!
 * \brief Whether the halves fill the planes of a picture exactly, and can be uploaded as they lie
 * \param width, height of the picture of both
 * \param shiftX, shiftY of its chroma planes
 * \param bytes of a sample
 */
inline bool Fit(const VideoHalves& halves,
                unsigned int width,
                unsigned int height,
                unsigned int shiftX,
                unsigned int shiftY,
                unsigned int bytes)
{
  if (halves.width == 0 || 2 * halves.width != width || halves.height != height || bytes == 0 ||
      halves.width % (1U << shiftX) != 0)
    return false;
  for (int half = 0; half < 2; ++half)
    for (int plane = 0; plane < YuvImage::MAX_PLANES; ++plane)
    {
      const unsigned int samples = plane == 0 ? halves.width : halves.width >> shiftX;
      const int stride = halves.stride[half][plane];
      if (!halves.plane[half][plane] || stride < static_cast<int>(samples * bytes) ||
          stride % static_cast<int>(bytes) != 0)
        return false;
    }
  return (height >> shiftY) > 0;
}

/*!
 * \brief One plane of both halves into its texture
 * \param rowLength GL_UNPACK_ROW_LENGTH, as this version of GLES names it
 * \param width, height of the plane of the picture of both, in samples
 *
 * GL_UNPACK_ALIGNMENT is 1, as the renderer sets it before it uploads planes.
 */
inline void UploadPlane(GLenum target,
                        GLuint texture,
                        GLenum rowLength,
                        GLenum format,
                        unsigned int bytes,
                        const VideoHalves& halves,
                        int plane,
                        unsigned int width,
                        unsigned int height)
{
  const GLenum type = bytes == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
  const GLsizei half = static_cast<GLsizei>(width / 2);
  glBindTexture(target, texture);
  for (int eye = 0; eye < 2; ++eye)
  {
    glPixelStorei(rowLength, halves.stride[eye][plane] / static_cast<int>(bytes));
    glTexSubImage2D(target, 0, eye * half, 0, half, static_cast<GLsizei>(height), format, type,
                    halves.plane[eye][plane]);
  }
  glPixelStorei(rowLength, 0);
  glBindTexture(target, 0);
}

} // namespace KODI::HALVES
