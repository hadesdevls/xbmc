/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI::FIELD_SHADER
{
/*!
 * \brief The YUV shader of Kodi's GLES renderer that draws a picture in one pass: for one field of
 * an interlaced picture the bob shader where one was made, else the progressive shader. The
 * single-pass filter shader of the fast scalers of GLES 3.1 is made without a bob shader and draws
 * a field as it draws a whole picture.
 *
 * \param field True for one field of an interlaced picture, false for a whole picture
 */
template<typename Shader>
Shader* Drawing(bool field, Shader* progressive, Shader* bob)
{
  return field && bob ? bob : progressive;
}
} // namespace KODI::FIELD_SHADER
