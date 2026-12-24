/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/FieldShader.h"

#include <gtest/gtest.h>

using KODI::FIELD_SHADER::Drawing;

namespace
{
struct Shader
{
};
} // namespace

//! A whole picture: the progressive shader, with a bob shader or without one
TEST(TestFieldShader, AWholePictureIsDrawnByTheProgressiveShader)
{
  Shader progressive;
  Shader bob;
  EXPECT_EQ(&progressive, Drawing(false, &progressive, &bob));
  EXPECT_EQ(&progressive, Drawing<Shader>(false, &progressive, nullptr));
}

//! A field: the bob shader where one was made
TEST(TestFieldShader, AFieldIsDrawnByTheBobShader)
{
  Shader progressive;
  Shader bob;
  EXPECT_EQ(&bob, Drawing(true, &progressive, &bob));
}

//! A field where no bob shader was made (the filter shader of the fast scalers of GLES 3.1): the
//! progressive shader, never none
TEST(TestFieldShader, AFieldWithoutABobShaderIsDrawnByTheProgressiveShader)
{
  Shader progressive;
  EXPECT_EQ(&progressive, Drawing<Shader>(true, &progressive, nullptr));
}
