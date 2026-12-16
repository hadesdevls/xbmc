/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "rendering/capture/CaptureConvert.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <gtest/gtest.h>

using namespace KODI::RENDERING::CAPTURE;

namespace
{

// SMPTE ST 2084 inverse EOTF: absolute luminance in nits to a PQ code value.
uint16_t PQCode(double nits)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 4096.0 * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 4096.0 * 32.0;
  constexpr double c3 = 2392.0 / 4096.0 * 32.0;
  const double y = std::pow(nits / 10000.0, m1);
  const double code = std::pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
  return static_cast<uint16_t>(code * 65535.0 + 0.5);
}

// Copy bytes into a fresh heap-backed capture with BT.709/sRGB tags.
CaptureResult MakeResult(unsigned int width,
                         unsigned int height,
                         int stride,
                         AVPixelFormat format,
                         const std::vector<uint8_t>& bytes)
{
  auto pixels = std::make_unique<uint8_t[]>(bytes.size());
  std::memcpy(pixels.get(), bytes.data(), bytes.size());

  CaptureResult result;
  result.width = width;
  result.height = height;
  result.stride = stride;
  result.format = format;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels));
  result.color.primaries = AVCOL_PRI_BT709;
  result.color.transfer = AVCOL_TRC_BT709;
  result.color.range = AVCOL_RANGE_JPEG;
  return result;
}

} // namespace

TEST(TestCaptureConvert, SDRSameSizeByteExact)
{
  constexpr unsigned int width = 4;
  constexpr unsigned int height = 2;
  std::vector<uint8_t> input(width * height * 4);
  for (size_t i = 0; i < input.size(); i++)
    input[i] = static_cast<uint8_t>(i * 7 + 3);

  CaptureResult result = MakeResult(width, height, width * 4, AV_PIX_FMT_BGRA, input);
  std::vector<uint8_t> buffer(width * height * 4, 0);
  ASSERT_TRUE(CaptureToBGRA(result, width, height, buffer.data()));
  EXPECT_EQ(std::memcmp(buffer.data(), input.data(), buffer.size()), 0);
}

TEST(TestCaptureConvert, SDRStrideAwareByteExact)
{
  constexpr unsigned int width = 3;
  constexpr unsigned int height = 2;
  constexpr unsigned int stride = 16; // 4 padding bytes per row
  std::vector<uint8_t> input(stride * height, 0);
  for (unsigned int y = 0; y < height; y++)
    for (unsigned int i = 0; i < width * 4; i++)
      input[y * stride + i] = static_cast<uint8_t>(y * 100 + i);

  CaptureResult result = MakeResult(width, height, stride, AV_PIX_FMT_BGRA, input);
  std::vector<uint8_t> buffer(width * height * 4, 0xAA);
  ASSERT_TRUE(CaptureToBGRA(result, width, height, buffer.data()));
  for (unsigned int y = 0; y < height; y++)
    for (unsigned int i = 0; i < width * 4; i++)
      EXPECT_EQ(buffer[y * width * 4 + i], input[y * stride + i]);
}

TEST(TestCaptureConvert, CopyBGRA8IgnoresHDRTagsNoTonemap)
{
  // the Python RenderCapture contract: an 8-bit BGRA capture is delivered
  // verbatim even when tagged HDR, NEVER tonemapped. Byte-exact proves
  // CaptureCopyBGRA8 does not route PQ/HLG-tagged input through the
  // color-managed path the way CaptureToBGRA does.
  constexpr unsigned int width = 4;
  constexpr unsigned int height = 2;
  std::vector<uint8_t> input(width * height * 4);
  for (size_t i = 0; i < input.size(); i++)
    input[i] = static_cast<uint8_t>(i * 11 + 5);

  CaptureResult result = MakeResult(width, height, width * 4, AV_PIX_FMT_BGRA, input);
  result.color.primaries = AVCOL_PRI_BT2020;
  result.color.transfer = AVCOL_TRC_SMPTE2084; // PQ tag on an 8-bit buffer

  std::vector<uint8_t> buffer(width * height * 4, 0);
  ASSERT_TRUE(CaptureCopyBGRA8(result, width, height, buffer.data()));
  EXPECT_EQ(std::memcmp(buffer.data(), input.data(), buffer.size()), 0);
}

TEST(TestCaptureConvert, PQRampHonorsMasteringPeak)
{
  // one row per luminance step, gray PQ-coded RGBA64 tagged BT.2020 + PQ
  const std::vector<double> nits = {0.0, 1.0, 10.0, 50.0, 100.0, 203.0, 400.0, 1000.0, 10000.0};
  const unsigned int width = 4;
  const unsigned int height = nits.size();
  const unsigned int stride = width * 8;

  std::vector<uint8_t> input(stride * height);
  for (unsigned int y = 0; y < height; y++)
  {
    const uint16_t code = PQCode(nits[y]);
    uint16_t* row = reinterpret_cast<uint16_t*>(input.data() + y * stride);
    for (unsigned int x = 0; x < width; x++)
    {
      row[x * 4 + 0] = code;
      row[x * 4 + 1] = code;
      row[x * 4 + 2] = code;
      row[x * 4 + 3] = 0xFFFF;
    }
  }

  CaptureResult result = MakeResult(width, height, stride, AV_PIX_FMT_RGBA64LE, input);
  result.color.primaries = AVCOL_PRI_BT2020;
  result.color.transfer = AVCOL_TRC_SMPTE2084;
  result.hasDisplayMetadata = true;

  // convert the same ramp under two mastering peaks; a lower peak must map the
  // shared 203-nit row brighter, proving swscale honors the metadata we feed
  auto convertAtPeak = [&](int peakNits)
  {
    result.displayMetadata = {};
    result.displayMetadata.has_luminance = 1;
    result.displayMetadata.max_luminance = AVRational{peakNits, 1};
    std::vector<uint8_t> buffer(width * height * 4, 0);
    EXPECT_TRUE(CaptureToBGRA(result, width, height, buffer.data()));
    return buffer;
  };

  const std::vector<uint8_t> lowPeak = convertAtPeak(203);
  const std::vector<uint8_t> highPeak = convertAtPeak(1000);

  auto gray = [&](const std::vector<uint8_t>& buf, unsigned int y)
  {
    const uint8_t* px = buf.data() + y * width * 4;
    return (px[0] + px[1] + px[2]) / 3;
  };

  // row 5 is 203 nits: peak white at a 203-nit master, well below at 1000. equal
  // outputs would mean the metadata was ignored, the regression this guards
  EXPECT_GT(gray(lowPeak, 5), gray(highPeak, 5));

  // sanity on the 1000-nit pass: gray stays gray, ramp monotone and not clipped
  std::vector<int> ramp(height);
  for (unsigned int y = 0; y < height; y++)
  {
    const uint8_t* px = highPeak.data() + y * width * 4;
    EXPECT_NEAR(px[0], px[1], 8) << "row " << y;
    EXPECT_NEAR(px[1], px[2], 8) << "row " << y;
    ramp[y] = (px[0] + px[1] + px[2]) / 3;
  }
  for (unsigned int y = 1; y < height; y++)
    EXPECT_GE(ramp[y] + 2, ramp[y - 1]) << "row " << y;
  EXPECT_LE(ramp[0], 10);
  EXPECT_GE(ramp[height - 1], 200);
  EXPECT_GT(ramp[7], ramp[4]);
}

// Hades: the SDR copy of an HDR screenshot (CaptureToSdrCopy(), CaptureSourcePeak())
namespace
{
// a grey PQ ramp, one row per luminance, RGBA64 tagged BT.2020 + PQ
const std::vector<double> RAMP_NITS = {0.0, 1.0, 10.0, 50.0, 100.0, 203.0, 400.0, 1000.0, 10000.0};

CaptureResult MakePQRamp()
{
  const unsigned int width = 4;
  const unsigned int height = RAMP_NITS.size();
  const unsigned int stride = width * 8;
  std::vector<uint8_t> input(stride * height);
  for (unsigned int y = 0; y < height; y++)
  {
    const uint16_t code = PQCode(RAMP_NITS[y]);
    uint16_t* row = reinterpret_cast<uint16_t*>(input.data() + y * stride);
    for (unsigned int x = 0; x < width; x++)
    {
      row[x * 4 + 0] = code;
      row[x * 4 + 1] = code;
      row[x * 4 + 2] = code;
      row[x * 4 + 3] = 0xFFFF;
    }
  }
  CaptureResult result = MakeResult(width, height, stride, AV_PIX_FMT_RGBA64LE, input);
  result.color.primaries = AVCOL_PRI_BT2020;
  result.color.transfer = AVCOL_TRC_SMPTE2084;
  return result;
}

void SetMasteringPeak(CaptureResult& result, int nits)
{
  result.hasDisplayMetadata = true;
  result.displayMetadata = {};
  result.displayMetadata.has_luminance = 1;
  result.displayMetadata.min_luminance = AVRational{50, 10000};
  result.displayMetadata.max_luminance = AVRational{nits, 1};
}

// the grey of each row of a BGRA8 picture 4 pixels wide
std::vector<int> Greys(const std::vector<uint8_t>& buffer, unsigned int height)
{
  std::vector<int> grey(height);
  for (unsigned int y = 0; y < height; y++)
  {
    const uint8_t* px = buffer.data() + y * 4 * 4;
    grey[y] = (px[0] + px[1] + px[2]) / 3;
  }
  return grey;
}

std::vector<int> SdrCopyGreys(const CaptureResult& result)
{
  std::vector<uint8_t> buffer(result.width * result.height * 4, 0);
  EXPECT_TRUE(CaptureToSdrCopy(result, buffer.data()));
  for (unsigned int y = 0; y < result.height; y++)
  {
    const uint8_t* px = buffer.data() + y * result.width * 4;
    EXPECT_NEAR(px[0], px[1], 3) << "row " << y << ": grey stays grey";
    EXPECT_NEAR(px[1], px[2], 3) << "row " << y << ": grey stays grey";
  }
  return Greys(buffer, result.height);
}
} // namespace

TEST(TestCaptureConvert, SourcePeakOfAPQCapture)
{
  CaptureResult result = MakePQRamp();
  bool assumed = false;
  // nothing given: 1000, said to be assumed
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result, &assumed), 1000.0);
  EXPECT_TRUE(assumed);
  // the mastering display alone
  SetMasteringPeak(result, 4000);
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result, &assumed), 4000.0);
  EXPECT_FALSE(assumed);
  // with a MaxCLL under it: the MaxCLL, the brightest pixel of the content
  result.hasLightMetadata = true;
  result.lightMetadata.MaxCLL = 1000;
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result), 1000.0);
  // a MaxCLL over the mastering peak: that peak
  result.lightMetadata.MaxCLL = 6000;
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result), 4000.0);
  // a MaxCLL under 100 is no peak of an HDR picture: not taken
  result.lightMetadata.MaxCLL = 40;
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result), 4000.0);
  // the MaxCLL alone
  result.hasDisplayMetadata = false;
  result.lightMetadata.MaxCLL = 600;
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result, &assumed), 600.0);
  EXPECT_FALSE(assumed);
  // not PQ: none
  result.color.transfer = AVCOL_TRC_ARIB_STD_B67;
  EXPECT_DOUBLE_EQ(CaptureSourcePeak(result), 0.0);
}

TEST(TestCaptureConvert, SdrCopyOfPQ)
{
  // mastered at 1000 cd/m2: black stays black, the peak is white, the reference white of HDR
  // (203 cd/m2, ITU-R BT.2408) is a bright grey under it, and the ramp rises
  CaptureResult result = MakePQRamp();
  SetMasteringPeak(result, 1000);
  const std::vector<int> grey = SdrCopyGreys(result);
  for (unsigned int y = 0; y < grey.size(); y++)
    std::printf("SDR copy, mastered at 1000 cd/m2: %7.1f cd/m2 -> %d\n", RAMP_NITS[y], grey[y]);
  EXPECT_LE(grey[0], 3);
  EXPECT_GE(grey[7], 250);
  EXPECT_GE(grey[5], 150);
  EXPECT_LE(grey[5], 240);
  for (unsigned int y = 1; y < grey.size(); y++)
    EXPECT_GE(grey[y] + 1, grey[y - 1]) << "row " << y;
  EXPECT_GT(grey[5], grey[3]);
  EXPECT_GT(grey[7], grey[5]);
}

TEST(TestCaptureConvert, SdrCopyIsSrgbNotBT709)
{
  // the copy is coded with the sRGB transfer (the coding viewers take), the bookmark thumbnails
  // with BT.709 (CaptureToBGRA()): the shadows of the same picture differ
  CaptureResult result = MakePQRamp();
  SetMasteringPeak(result, 1000);
  const std::vector<int> srgb = SdrCopyGreys(result);
  std::vector<uint8_t> buffer(result.width * result.height * 4, 0);
  ASSERT_TRUE(CaptureToBGRA(result, result.width, result.height, buffer.data()));
  const std::vector<int> bt709 = Greys(buffer, result.height);
  std::printf("10 cd/m2: sRGB %d, BT.709 %d; 1 cd/m2: sRGB %d, BT.709 %d\n", srgb[2], bt709[2],
              srgb[1], bt709[1]);
  EXPECT_NE(srgb[1], bt709[1]);
  EXPECT_NE(srgb[2], bt709[2]);
}

TEST(TestCaptureConvert, SdrCopyWithoutMetadataTakes1000)
{
  // nothing known of the picture: as if mastered at 1000 cd/m2, not over the whole PQ range
  // (10000), which darkens all of it
  CaptureResult none = MakePQRamp();
  CaptureResult at1000 = MakePQRamp();
  SetMasteringPeak(at1000, 1000);
  CaptureResult at10000 = MakePQRamp();
  SetMasteringPeak(at10000, 10000);
  const std::vector<int> a = SdrCopyGreys(none);
  const std::vector<int> b = SdrCopyGreys(at1000);
  const std::vector<int> c = SdrCopyGreys(at10000);
  std::printf("203 cd/m2: nothing known %d, at 1000 %d, at 10000 %d\n", a[5], b[5], c[5]);
  EXPECT_EQ(a, b);
  EXPECT_GT(a[5], c[5]);
}

TEST(TestCaptureConvert, SdrCopyTakesMaxCll)
{
  // mastered at 4000 cd/m2, its brightest pixel at 1000: mapped from 1000, as the picture is
  CaptureResult cll = MakePQRamp();
  SetMasteringPeak(cll, 4000);
  cll.hasLightMetadata = true;
  cll.lightMetadata.MaxCLL = 1000;
  CaptureResult at1000 = MakePQRamp();
  SetMasteringPeak(at1000, 1000);
  CaptureResult at4000 = MakePQRamp();
  SetMasteringPeak(at4000, 4000);
  const std::vector<int> a = SdrCopyGreys(cll);
  EXPECT_EQ(a[7], SdrCopyGreys(at1000)[7]);
  EXPECT_GT(a[7], SdrCopyGreys(at4000)[7]);
}

TEST(TestCaptureConvert, SdrCopyOnlyOfHDR)
{
  // an SDR capture has no SDR copy
  constexpr unsigned int width = 4;
  constexpr unsigned int height = 2;
  std::vector<uint8_t> input(width * height * 4, 0x80);
  CaptureResult result = MakeResult(width, height, width * 4, AV_PIX_FMT_BGRA, input);
  result.color.transfer = AVCOL_TRC_IEC61966_2_1;
  std::vector<uint8_t> buffer(width * height * 4, 0);
  EXPECT_FALSE(CaptureToSdrCopy(result, buffer.data()));
}

TEST(TestCaptureConvert, SdrCopyOfHLG)
{
  // HLG (relative to its display): black stays black, its peak is white, the ramp rises
  constexpr unsigned int width = 4;
  const std::vector<double> signal = {0.0, 0.25, 0.5, 0.75, 1.0};
  const unsigned int height = signal.size();
  std::vector<uint8_t> input(width * 8 * height);
  for (unsigned int y = 0; y < height; y++)
  {
    uint16_t* row = reinterpret_cast<uint16_t*>(input.data() + y * width * 8);
    for (unsigned int x = 0; x < width; x++)
      for (int c = 0; c < 4; c++)
        row[x * 4 + c] = c == 3 ? 0xFFFF : static_cast<uint16_t>(signal[y] * 65535.0 + 0.5);
  }
  CaptureResult result = MakeResult(width, height, width * 8, AV_PIX_FMT_RGBA64LE, input);
  result.color.primaries = AVCOL_PRI_BT2020;
  result.color.transfer = AVCOL_TRC_ARIB_STD_B67;
  const std::vector<int> grey = SdrCopyGreys(result);
  for (unsigned int y = 0; y < height; y++)
    std::printf("SDR copy of HLG: signal %.2f -> %d\n", signal[y], grey[y]);
  EXPECT_LE(grey[0], 3);
  EXPECT_GE(grey[4], 245);
  for (unsigned int y = 1; y < height; y++)
    EXPECT_GT(grey[y], grey[y - 1]) << "row " << y;
}
