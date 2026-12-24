/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureTypes.h"
#include "utils/DisplayInfo.h"
#include "windowing/WinSystem.h"

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <gtest/gtest.h>

using namespace KODI::RENDERING::CAPTURE;

namespace
{
class CTestWinSystem : public CWinSystemBase
{
public:
  explicit CTestWinSystem(KODI::UTILS::Eotf eotf, bool captureFramebuffer = false)
    : m_eotf(eotf),
      m_captureFramebuffer(captureFramebuffer)
  {
  }

  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override
  {
    return true;
  }
  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override { return true; }
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override
  {
    return true;
  }
  void Register(IDispResource* resource) override {}
  void Unregister(IDispResource* resource) override {}
  bool UseLimitedColor() override { return false; }
  KODI::UTILS::Eotf GetEotf() const override { return m_eotf; }
  bool HasCaptureFramebuffer() const override { return m_captureFramebuffer; }
  // Hades: the metadata of the picture on the output, where the test gives them
  bool FillCaptureHdrMetadata(CaptureResult& result) override
  {
    if (!m_peak)
      return false;
    result.hasDisplayMetadata = true;
    result.displayMetadata = {};
    result.displayMetadata.has_luminance = 1;
    result.displayMetadata.max_luminance = AVRational{m_peak, 1};
    result.hasLightMetadata = false;
    return true;
  }
  int m_peak = 0;

private:
  const KODI::UTILS::Eotf m_eotf;
  const bool m_captureFramebuffer;
};
} // namespace

TEST(TestCaptureMetadata, TagsSdrAsSrgb)
{
  CTestWinSystem winSystem(KODI::UTILS::Eotf::TRADITIONAL_SDR);
  const ImageColorMetadata color = GetOutputColorMetadata(winSystem);
  EXPECT_EQ(color.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(color.transfer, AVCOL_TRC_IEC61966_2_1);
  EXPECT_EQ(color.range, AVCOL_RANGE_JPEG);
}

TEST(TestCaptureMetadata, TagsPqAsPq)
{
  CTestWinSystem winSystem(KODI::UTILS::Eotf::PQ);
  EXPECT_EQ(GetOutputColorMetadata(winSystem).transfer, AVCOL_TRC_SMPTE2084);
}

// Hades: the framebuffer of native Dolby Vision is PQ; that of HDR over the tunnel of an HLG
// video is HLG, as the output signals it
TEST(TestCaptureMetadata, CaptureFramebufferIsPq)
{
  CTestWinSystem winSystem(KODI::UTILS::Eotf::TRADITIONAL_SDR, true);
  const ImageColorMetadata color = GetOutputColorMetadata(winSystem);
  EXPECT_EQ(color.primaries, AVCOL_PRI_BT2020);
  EXPECT_EQ(color.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(color.range, AVCOL_RANGE_JPEG);
}

TEST(TestCaptureMetadata, CaptureFramebufferOfHlgIsHlg)
{
  CTestWinSystem winSystem(KODI::UTILS::Eotf::HLG, true);
  EXPECT_EQ(GetOutputColorMetadata(winSystem).transfer, AVCOL_TRC_ARIB_STD_B67);
}

// Hades: the metadata of the picture on the output go into a PQ capture, where they are known
TEST(TestCaptureMetadata, OutputHdrMetadataOfPq)
{
  CTestWinSystem winSystem(KODI::UTILS::Eotf::PQ);
  CaptureResult result;
  result.color = GetOutputColorMetadata(winSystem);
  // not known: the capture is left as it is
  EXPECT_FALSE(FillOutputHdrMetadata(winSystem, result));
  EXPECT_FALSE(result.hasDisplayMetadata);
  winSystem.m_peak = 600;
  EXPECT_TRUE(FillOutputHdrMetadata(winSystem, result));
  EXPECT_TRUE(result.hasDisplayMetadata);
  EXPECT_EQ(result.displayMetadata.max_luminance.num, 600);
}

TEST(TestCaptureMetadata, NoOutputHdrMetadataOfHlgOrSdr)
{
  for (const auto eotf : {KODI::UTILS::Eotf::HLG, KODI::UTILS::Eotf::TRADITIONAL_SDR})
  {
    CTestWinSystem winSystem(eotf);
    winSystem.m_peak = 600;
    CaptureResult result;
    result.color = GetOutputColorMetadata(winSystem);
    EXPECT_FALSE(FillOutputHdrMetadata(winSystem, result));
    EXPECT_FALSE(result.hasDisplayMetadata);
  }
}
