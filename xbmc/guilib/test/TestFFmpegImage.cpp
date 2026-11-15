/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/FFmpegImage.h"
#include "guilib/TextureFormats.h"
#include "test/TestUtils.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/avcodec.h>
}

TEST(TestFFmpegImage, BT709MatrixIsUsed)
{
  if (!avcodec_find_decoder(AV_CODEC_ID_HEVC))
    GTEST_SKIP() << "no HEVC decoder";

  // A flat HEIC of two tiles, RGB (200, 100, 100) in the BT.709 matrix and limited range
  std::ifstream file(XBMC_REF_FILE_PATH("xbmc/guilib/test/testdata/bt709-grid.heic"),
                     std::ios::binary);
  std::vector<unsigned char> data{std::istreambuf_iterator<char>(file), {}};
  ASSERT_FALSE(data.empty());

  constexpr unsigned int WIDTH = 128;
  constexpr unsigned int HEIGHT = 64;
  CFFmpegImage image("image/heic");
  ASSERT_TRUE(image.LoadImageFromMemory(data.data(), static_cast<unsigned int>(data.size()), WIDTH,
                                        HEIGHT));
  std::vector<uint8_t> pixels(WIDTH * HEIGHT * 4);
  ASSERT_TRUE(image.Decode(pixels.data(), WIDTH, HEIGHT, WIDTH * 4, XB_FMT_A8R8G8B8));

  // BT.601 would show these as (191, 88, 100)
  for (const unsigned int x : {32, 96})
  {
    const uint8_t* bgra{&pixels[(32 * WIDTH + x) * 4]};
    EXPECT_NEAR(bgra[0], 100, 2);
    EXPECT_NEAR(bgra[1], 100, 2);
    EXPECT_NEAR(bgra[2], 200, 2);
  }
}
