/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Screenshot.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/Directory.h"
#include "guilib/GUIUtils.h"
#include "guilib/ImageHdrMetadata.h"
#include "guilib/TextureFormats.h"
#include "pictures/Picture.h"
#include "rendering/capture/CaptureConvert.h"
#include "rendering/capture/CaptureHandle.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/capture/CaptureTypes.h"
#include "rendering/capture/VideoFrameCapture.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingPath.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <memory>
#include <vector>

std::vector<std::function<std::unique_ptr<IScreenshotSurface>()>> CScreenShot::m_screenShotSurfaces;

void CScreenShot::Register(const std::function<std::unique_ptr<IScreenshotSurface>()>& createFunc)
{
  m_screenShotSurfaces.emplace_back(createFunc);
}

std::unique_ptr<IScreenshotSurface> CScreenShot::CreateSurface()
{
  if (m_screenShotSurfaces.empty())
    return {};
  return m_screenShotSurfaces.back()();
}

namespace
{
std::string ResolveScreenshotDir();

// Map a capture's source coding to the encoder's XB_FMT input format.
unsigned int CaptureXbFormat(AVPixelFormat format)
{
  switch (format)
  {
    case AV_PIX_FMT_BGRA:
      return XB_FMT_A8R8G8B8;
    case AV_PIX_FMT_RGBA:
      return XB_FMT_RGBA8;
    case AV_PIX_FMT_RGBA64LE:
      return XB_FMT_RGBA16;
    case AV_PIX_FMT_X2BGR10LE:
      return XB_FMT_X2BGR10;
    default:
      return XB_FMT_UNKNOWN;
  }
}

// Hades: the name of the SDR copy of a screenshot: its own with "-sdr" before its extension
// (screenshot00001.png: screenshot00001-sdr.png)
std::string SdrCopyName(const std::string& filename)
{
  if (StringUtils::EndsWithNoCase(filename, ".png"))
    return filename.substr(0, filename.size() - 4) + "-sdr.png";
  return filename + "-sdr.png";
}

// Hades: a screenshot taken while the output is HDR (PQ or HLG) is the picture as the display
// gets it, tagged so (cICP): it looks right only in a viewer that reads that tag, and dark and
// pale in the others. Next to it goes an SDR copy, tone mapped from it (CaptureToSdrCopy()) and
// tagged sRGB, which every viewer shows right. On the capture service's worker, after the HDR one
// is written: the thread that draws is not held up.
void WriteSdrCopy(const KODI::RENDERING::CAPTURE::CaptureResult& result,
                  const std::string& filename)
{
  using namespace KODI::RENDERING::CAPTURE;
  const std::string copy = SdrCopyName(filename);
  std::vector<uint8_t> pixels(static_cast<size_t>(result.width) * result.height * 4);
  // (sRGB: an sRGB chunk in the PNG, and no cICP)
  ImageColorMetadata srgb;
  srgb.primaries = AVCOL_PRI_BT709;
  srgb.transfer = AVCOL_TRC_IEC61966_2_1;
  srgb.range = AVCOL_RANGE_JPEG;
  if (!CaptureToSdrCopy(result, pixels.data()) ||
      !CPicture::CreateThumbnailFromSurface(pixels.data(), result.width, result.height,
                                            result.width * 4, copy, XB_FMT_A8R8G8B8 | XB_FMT_OPAQUE,
                                            srgb))
  {
    CLog::Log(LOGERROR, "Screenshot: the SDR copy of {} could not be written",
              CURL::GetRedacted(filename));
    return;
  }
  const bool pq = result.color.transfer == AVCOL_TRC_SMPTE2084;
  bool assumed = false;
  const double peak = CaptureSourcePeak(result, &assumed);
  CLog::Log(
      LOGINFO,
      "Screenshot: {} is HDR as the display gets it ({}, {} primaries, tagged so with "
      "cICP); its SDR copy, tone mapped {} and tagged sRGB, is {}",
      CURL::GetRedacted(filename), pq ? "PQ" : "HLG",
      result.color.primaries == AVCOL_PRI_BT2020 ? "BT.2020" : "BT.709",
      !pq ? std::string("from HLG")
          : StringUtils::Format("from a peak of {:.0f} cd/m2{}", peak,
                                assumed ? " (the picture's is not known: 1000 is taken)" : ""),
      CURL::GetRedacted(copy));
}

// Encode a delivered capture to the destination file; runs on the capture
// service's callback worker. (Hades: whether the file was written)
bool WriteCapture(const KODI::RENDERING::CAPTURE::CaptureResult& result,
                  const std::string& filename)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (!result.pixels)
  {
    CLog::Log(LOGERROR, "Unable to write screenshot {}: no pixels", CURL::GetRedacted(filename));
    return false;
  }

  {
    CScopedCapturePixels lock(*result.pixels);
    if (!lock.data())
    {
      CLog::Log(LOGERROR, "Unable to write screenshot {}: pixel lock failed",
                CURL::GetRedacted(filename));
      return false;
    }

    // OPAQUE: the encoder drops the framebuffer alpha through an X-variant source
    const unsigned int format = CaptureXbFormat(result.format) | XB_FMT_OPAQUE;
    const uint8_t* src0 = CaptureSrcRow0(lock.data(), result.stride, result.height);

    // Hades: a PQ capture with the mastering display and the content light level that the
    // display was told (mDCV and cLLI next to cICP)
    const ImageColorMetadata color = KODI::GUILIB::IMAGE_HDR::WithHdrMetadata(
        result.color, result.hasDisplayMetadata, result.displayMetadata, result.hasLightMetadata,
        result.lightMetadata);
    if (!CPicture::CreateThumbnailFromSurface(src0, result.width, result.height,
                                              static_cast<unsigned int>(result.stride), filename,
                                              format, color))
    {
      CLog::Log(LOGERROR, "Unable to write screenshot {}", CURL::GetRedacted(filename));
      return false;
    }
  }

  // Hades: and its SDR copy, where it is HDR
  if (result.color.transfer == AVCOL_TRC_SMPTE2084 ||
      result.color.transfer == AVCOL_TRC_ARIB_STD_B67)
    WriteSdrCopy(result, filename);
  return true;
}

// Hades: a frame of the video that is not saved: kodi.log says why, and the screen says so in the
// words of the interface (coreId, estuaryId: one of the strings 62863 to 62865)
void VideoFrameNotSaved(const std::string& why, uint32_t coreId, uint32_t estuaryId)
{
  CLog::Log(LOGWARNING, "Video frame: nothing saved: {}", why);
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                        CGUIUtils::GetHadesString(62861, 54861),
                                        CGUIUtils::GetHadesString(coreId, estuaryId), 6000, false);
}

// Hades: the frame of the video (CScreenShot::TakeVideoFrame()), delivered on the capture service's
// worker: written as a screenshot is, with its SDR copy where it is HDR, into target, or named after
// the frames already in the folder (videoNNNNN.png) where target is a folder or empty (the screenshot
// folder); kodi.log says what was saved and how, the screen that it was saved
void WriteVideoFrame(const KODI::RENDERING::CAPTURE::CaptureResult& result,
                     const std::string& target)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (!result.pixels)
  {
    VideoFrameNotSaved(result.videoWhyNot.empty() ? "the picture of the frame could not be read"
                                                  : result.videoWhyNot,
                       62864, 54864);
    return;
  }
  std::string file = target;
  if (file.empty() || XFILE::CDirectory::Exists(file))
  {
    const std::string dir = file.empty() ? ResolveScreenshotDir() : file;
    if (dir.empty())
    {
      VideoFrameNotSaved("no screenshot folder is set", 62865, 54865);
      return;
    }
    file = CUtil::GetNextFilename(URIUtils::AddFileToFolder(dir, VIDEOFRAME::FILE_PATTERN), 65535);
    if (file.empty())
    {
      VideoFrameNotSaved("too many files in the screenshot folder, or it cannot be read", 62865,
                         54865);
      return;
    }
  }
  if (!WriteCapture(result, file))
  {
    VideoFrameNotSaved(StringUtils::Format("{} could not be written", CURL::GetRedacted(file)),
                       62865, 54865);
    return;
  }
  const bool pq = result.color.transfer == AVCOL_TRC_SMPTE2084;
  const bool hdr = pq || result.color.transfer == AVCOL_TRC_ARIB_STD_B67;
  CLog::Log(LOGINFO,
            "Video frame: {} saved, {}x{}{}, the video alone (no menus, OSD or subtitles): {}; "
            "{}",
            CURL::GetRedacted(file), result.width, result.height,
            result.videoOwnSize ? ", the video's own size" : "", result.videoHow,
            hdr ? (pq ? "coded in PQ, with its SDR copy (the line before)"
                      : "coded in HLG, with its SDR copy (the line before)")
                : "coded in SDR");
  const std::string name = URIUtils::GetFileName(file);
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info, CGUIUtils::GetHadesString(62860, 54860),
      result.videoOwnSize ? StringUtils::Format("{} ({}x{})", name, result.width, result.height)
                          : StringUtils::Format(CGUIUtils::GetHadesString(62862, 54862), name,
                                                result.width, result.height),
      4000, false);
}
} // namespace

void CScreenShot::TakeScreenshot(const std::string& filename,
                                 KODI::RENDERING::CAPTURE::CaptureContent content)
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
  {
    CLog::Log(LOGERROR, "Screenshot {} failed: no capture service", CURL::GetRedacted(filename));
    return;
  }

  CLog::Log(LOGDEBUG, "Saving screenshot {}", CURL::GetRedacted(filename));

  // screenshots are tagged captures whatever their content: native depth
  // kept, the display's coding carried as cICP by the writer
  CaptureSpec spec;
  spec.content = content;
  spec.format = CaptureFormat::NATIVE;

  // failure dispatches an empty result because some consumers must act on
  // it (a bookmark still writes its DB row); here WriteCapture declines it
  auto handle = captureService->Submit(spec, [filename](const CaptureResult& result)
                                       { WriteCapture(result, filename); });
  handle->Detach();
}

namespace
{
// Resolve the configured screenshot folder, prompting for it once if unset.
std::string ResolveScreenshotDir()
{
  std::shared_ptr<CSettingPath> setting = std::static_pointer_cast<CSettingPath>(
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
          CSettings::SETTING_DEBUG_SCREENSHOTPATH));
  if (!setting)
    return {};

  std::string dir = setting->GetValue();
  if (dir.empty())
  {
    if (!CGUIControlButtonSetting::GetPath(
            setting, &CServiceBroker::GetResourcesComponent().GetLocalizeStrings()))
      return {};
    dir = setting->GetValue();
  }

  URIUtils::RemoveSlashAtEnd(dir);
  return dir;
}
} // namespace

void CScreenShot::TakeScreenshot()
{
  TakeScreenshot(KODI::RENDERING::CAPTURE::CaptureContent::COMPOSITE);
}

void CScreenShot::TakeScreenshot(KODI::RENDERING::CAPTURE::CaptureContent content)
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  CaptureSpec spec;
  spec.content = content;
  spec.format = CaptureFormat::NATIVE;

  // Submitted before any filesystem work so the readback grabs the current frame;
  // the folder dialog (when the path is unset), naming, and write all run in the
  // callback afterward, so none of them delay the capture.
  auto handle =
      captureService->Submit(spec,
                             [](const CaptureResult& result)
                             {
                               if (!result.pixels)
                                 return;
                               const std::string dir = ResolveScreenshotDir();
                               if (dir.empty())
                               {
                                 CLog::Log(LOGWARNING, "No screenshot path configured");
                                 return;
                               }
                               const std::string file = CUtil::GetNextFilename(
                                   URIUtils::AddFileToFolder(dir, "screenshot{:05}.png"), 65535);
                               if (file.empty())
                               {
                                 CLog::Log(LOGWARNING, "Too many screen shots or invalid folder");
                                 return;
                               }
                               CLog::Log(LOGDEBUG, "Saving screenshot {}", CURL::GetRedacted(file));
                               WriteCapture(result, file);
                             });
  handle->Detach();
}

void CScreenShot::TakeScreenshotBoth()
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  auto composite = std::make_shared<std::string>();
  CaptureSpec spec;
  spec.content = CaptureContent::BOTH;
  spec.format = CaptureFormat::NATIVE;
  auto handle = captureService->Submit(
      spec,
      [composite](const CaptureResult& result)
      {
        if (!result.pixels)
          return;
        if (composite->empty())
        {
          const std::string dir = ResolveScreenshotDir();
          if (dir.empty())
          {
            CLog::Log(LOGWARNING, "No screenshot path configured");
            return;
          }
          *composite =
              CUtil::GetNextFilename(URIUtils::AddFileToFolder(dir, "screenshot{:05}.png"), 65535);
        }
        if (composite->empty())
        {
          CLog::Log(LOGWARNING, "Too many screen shots or invalid folder");
          return;
        }
        // derive the video name from the same NNNNN so the pair is obvious
        const std::string file = result.content == CaptureContent::VIDEO
                                     ? composite->substr(0, composite->length() - 4) + "-video.png"
                                     : *composite;
        CLog::Log(LOGDEBUG, "Saving screenshot {}", CURL::GetRedacted(file));
        WriteCapture(result, file);
      });
  handle->Detach();
}

void CScreenShot::TakeVideoFrame(const std::string& target)
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;
  // (a capture of the video has nothing to read where none is drawn)
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!appPlayer || !appPlayer->IsRenderingVideo())
  {
    VideoFrameNotSaved("no video is drawn", 62863, 54863);
    return;
  }

  // submitted before anything else, so that the frame on the screen now is the one taken: the
  // folder, the name and the writing come in the callback, on the capture service's worker
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  spec.format = CaptureFormat::NATIVE;
  spec.videoOwnSize = true;
  auto handle = captureService->Submit(spec, [target](const CaptureResult& result)
                                       { WriteVideoFrame(result, target); });
  handle->Detach();
}
