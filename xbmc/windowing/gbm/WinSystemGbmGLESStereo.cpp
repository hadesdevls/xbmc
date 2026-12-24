/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: a 3D video and the Dolby Vision bridge (KODI::UTILS::STEREO3D): how a 3D video goes out
// (videoscreen.hades3dcolour), and its pictures drawn by the bridge a view at a time.

#include "DisplayModeMemory.h"
#include "ServiceBroker.h"
#include "WinSystemGbmGLESContext.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "filesystem/File.h"
#include "rendering/OutputFramebuffer.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Stereo3DVideo.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

using namespace KODI::WINDOWING::GBM;

namespace S = KODI::UTILS::STEREO3D;

S::Choice CWinSystemGbmGLESContext::Stereo3DChoice() const
{
  // (as it was when the video started: DVConversionNewVideo(); a change applies from the next video)
  return S::ChoiceOfSetting(m_stereo3dChoice.load(std::memory_order_relaxed));
}

S::HdrIn3D CWinSystemGbmGLESContext::Stereo3DHdr() const
{
  return static_cast<S::HdrIn3D>(m_stereo3dHdr.load(std::memory_order_relaxed));
}

bool CWinSystemGbmGLESContext::Stereo3DAsSdr() const
{
  return S::AsSdr(Stereo3DChoice(), Stereo3DHdr());
}

namespace
{
// What is kept of HDR in 3D, by display (STEREO3D::HDR_IN_3D_FILE); empty where there is no file yet
DISPLAY_MODES::CDisplayModeMemory ReadHdrIn3D()
{
  DISPLAY_MODES::CDisplayModeMemory memory;
  std::vector<uint8_t> bytes;
  XFILE::CFile file;
  if (XFILE::CFile::Exists(S::HDR_IN_3D_FILE) && file.LoadFile(S::HDR_IN_3D_FILE, bytes) > 0)
    memory.Parse(std::string(bytes.begin(), bytes.end()));
  return memory;
}
} // namespace

void CWinSystemGbmGLESContext::LoadStereo3DHdr()
{
  // (the display that plays, known by the make and model of its EDID: no key, nothing found)
  const std::string key = DisplayModeKey();
  const auto kept = key.empty() ? std::nullopt : ReadHdrIn3D().Of(key);
  m_stereo3dHdr = static_cast<int>(S::HdrIn3DOf(kept.value_or("")));
  m_stereo3dHdrTold = kept && *kept == S::HDR_IN_3D_TOLD;
  std::unique_lock lock(m_stereo3dHdrLock);
  m_stereo3dHdrKey = key;
}

void CWinSystemGbmGLESContext::KeepStereo3DHdrTold() const
{
  std::string key;
  {
    std::unique_lock lock(m_stereo3dHdrLock);
    key = m_stereo3dHdrKey;
  }
  DISPLAY_MODES::CDisplayModeMemory memory = ReadHdrIn3D();
  // (never over what the check found there)
  if (key.empty() || memory.Of(key) || !memory.Remember(key, S::HDR_IN_3D_TOLD))
    return;
  const std::string text = memory.Text();
  const std::string temporary = std::string(S::HDR_IN_3D_FILE) + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temporary, true) ||
      file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
  {
    CLog::Log(LOGWARNING, "3D video: what was told of HDR in 3D could not be kept ({})",
              S::HDR_IN_3D_FILE);
    return;
  }
  file.Close();
  if (!XFILE::CFile::Rename(temporary, S::HDR_IN_3D_FILE))
    CLog::Log(LOGWARNING, "3D video: what was told of HDR in 3D could not be kept ({})",
              S::HDR_IN_3D_FILE);
}

int CWinSystemGbmGLESContext::Stereo3DChoiceSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADES3DCOLOUR)
             ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADES3DCOLOUR)
             : 0;
}

bool CWinSystemGbmGLESContext::DrawsInterlacedAsTopAndBottom() const
{
  // (before the context is made, for the lists of the settings at start: as with OpenGL ES 3, which
  // the drivers of the image give; once it is made, as it is)
  if (!m_bRenderCreated)
    return true;
  unsigned int major = 0;
  unsigned int minor = 0;
  GetRenderVersion(major, minor);
  return m_renderableType == EGL_OPENGL_ES3_BIT && major >= 3;
}

bool CWinSystemGbmGLESContext::SupportsStereo(RenderStereoMode mode) const
{
  // Hades: interlaced, for a passive 3D display, where its lines can be interleaved (CStereoRowInterleave)
  if (mode == RenderStereoMode::INTERLACED)
    return DrawsInterlacedAsTopAndBottom();
  return CRenderSystemGLES::SupportsStereo(mode);
}

void CWinSystemGbmGLESContext::InterleaveStereoRows()
{
  if (GetGfxContext().GetStereoMode() != RenderStereoMode::INTERLACED ||
      !DrawsInterlacedAsTopAndBottom())
    return;
  if (!m_stereoRows)
    m_stereoRows = std::make_unique<CStereoRowInterleave>();
  std::string why;
  // (the framebuffer that the frame was drawn into: Kodi's own buffers where it allocates them,
  // COwnScanout, not the window of EGL, which then never goes out)
  const bool done =
      m_stereoRows->Apply(KODI::RENDERING::OutputFramebuffer(), m_width, m_height, why);
  // (said once each way, and for each size)
  const std::string told =
      done ? "interleaved " + std::to_string(m_width) + "x" + std::to_string(m_height) : why;
  if (told == m_stereoRowsTold)
    return;
  m_stereoRowsTold = told;
  if (done)
    CLog::Log(
        LOGINFO,
        "3D interlaced: each frame of {}x{} is drawn top and bottom and its lines interleaved "
        "as it goes out, the left eye on the first line and every other one, each line copied "
        "whole",
        m_width, m_height);
  else
    CLog::Log(
        LOGERROR,
        "3D interlaced: the lines of the eyes could not be interleaved ({}): the frame goes out "
        "top and bottom, as it is drawn",
        why);
}

void CWinSystemGbmGLESContext::ReleaseStereoRows()
{
  if (m_stereoRows)
    m_stereoRows->Release();
  m_stereoRows.reset();
  m_stereoRowsTold.clear();
}

#ifdef HAVE_DVBRIDGE

bool CWinSystemGbmGLESContext::PartCopyAvailable() const
{
  // glCopyImageSubData() (dvbridge_gl_part.h): OpenGL ES 3.2, or one of the extensions that have it, as the
  // render system read them when the context was made (any thread)
  unsigned int major = 0, minor = 0;
  GetRenderVersion(major, minor);
  return m_renderableType == EGL_OPENGL_ES3_BIT &&
         (major > 3 || (major == 3 && minor >= 2) || IsExtSupported("GL_EXT_copy_image") ||
          IsExtSupported("GL_OES_copy_image"));
}

bool CWinSystemGbmGLESContext::RebuildsDolbyVisionIn3D() const
{
  return PartCopyAvailable();
}

bool CWinSystemGbmGLESContext::StereoBridgeTakes(bool noPicture,
                                                 int viewWidth,
                                                 int viewHeight) const
{
  if (viewWidth < 2 || viewHeight < 2 || viewWidth % 2 || viewHeight % 2 ||
      viewWidth > DVBRIDGE::SOURCE_MAX_WIDTH || viewHeight > DVBRIDGE::SOURCE_MAX_HEIGHT ||
      !PartCopyAvailable())
    return false;
  // (the choice for 3D video and the gamut of SDR decide what the picture goes out as, as in 2D, not who draws it)
  return S::BridgeTakes(noPicture,
                        const_cast<CWinSystemGbmGLESContext*>(this)->GetGfxContext().GetStereoMode());
}

bool CWinSystemGbmGLESContext::StereoPictureTaken(const VideoPicture& picture, bool noPicture) const
{
  const S::Packing packing = S::PackingOf(picture.stereoMode);
  const int width = static_cast<int>(picture.iWidth);
  const int height = static_cast<int>(picture.iHeight);
  if (!S::ViewsFit(packing, width, height, DVBRIDGE::SOURCE_MAX_WIDTH, DVBRIDGE::SOURCE_MAX_HEIGHT))
    return false;
  const S::Size view = S::ViewSize(packing, width, height);
  return StereoBridgeTakes(noPicture, view.width, view.height);
}

void CWinSystemGbmGLESContext::NoteStereoVideo(const char* signal, const char* by)
{
  m_stereo3dSignal.store(signal ? signal : "", std::memory_order_relaxed);
  m_stereo3dBy.store(by ? by : "", std::memory_order_relaxed);
}

void CWinSystemGbmGLESContext::StereoPartsLetGo()
{
  if (!m_stereoPartsHeld)
    return;
  // (render thread: the context of the textures is current)
  dvbridge_gl_part_free(&m_stereoParts[0]);
  dvbridge_gl_part_free(&m_stereoParts[1]);
  m_stereoPartsHeld = false;
}

bool CWinSystemGbmGLESContext::PlainPictureEye(CRect& source, CRect& dest, int& shiftX, int& shiftY)
{
  shiftX = 0;
  shiftY = 0;
  auto& gfx = GetGfxContext();
  // the eye that Kodi draws now: its size, and where it lies in the window, as for the views of a
  // 3D picture (RenderStereoParts())
  const RESOLUTION_INFO eye = gfx.GetResInfo();
  const CPoint origin = gfx.StereoCorrection(CPoint(0.0f, 0.0f));
  S::Rect from{source.x1, source.y1, source.x2, source.y2};
  S::Rect to{dest.x1, dest.y1, dest.x2, dest.y2};
  float x = 0.0f;
  float y = 0.0f;
  if (!S::PlainEyePlace(gfx.GetStereoMode(), gfx.GetStereoView(), from, to,
                        static_cast<float>(eye.iWidth), static_cast<float>(eye.iHeight), origin.x,
                        origin.y, x, y))
    return false;
  source = CRect(from.x1, from.y1, from.x2, from.y2);
  dest = CRect(to.x1, to.y1, to.x2, to.y2);
  // (whole pixels: the width or height of an eye and the gap between the eyes)
  shiftX = static_cast<int>(std::lround(x));
  shiftY = static_cast<int>(std::lround(y));
  return true;
}

int CWinSystemGbmGLESContext::RenderStereoParts(
    const CDVBridgeGLES::Layer& layer,
    const CRect& source,
    const CRect& dest,
    unsigned int serial,
    const std::function<int(const CDVBridgeGLES::Layer&, const CRect&, const CRect&)>& draw)
{
  auto& gfx = GetGfxContext();
  const RenderStereoMode mode = gfx.GetStereoMode();
  const RenderStereoView view = gfx.GetStereoView();
  S::Part parts[2];
  const int count = S::Parts(static_cast<S::Packing>(layer.stereo), layer.width, layer.height,
                             {source.x1, source.y1, source.x2, source.y2},
                             {dest.x1, dest.y1, dest.x2, dest.y2}, parts);
  // (Hades: no part of the picture in the window: nothing failed, DVBRIDGE::CONVERSION_NOT_ASKED)
  if (count == 0)
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  // (the right eye where the eyes are mixed: the left one was drawn whole, in 2D: BridgeTakes())
  if (S::RoleOf(mode, view, 0, count) == S::Role::SKIPPED)
    return 1;
  // the eye that Kodi draws now: its size, and where it lies in the window (the corner of its viewport,
  // CGraphicContext::SetStereoView()); the whole window where nothing is split
  const RESOLUTION_INFO eye = gfx.GetResInfo();
  const CPoint origin = gfx.StereoCorrection(CPoint(0.0f, 0.0f));
  int result = 1;
  for (int i = 0; i < count; ++i)
  {
    S::Rect from = parts[i].source;
    S::Rect to = parts[i].dest;
    if (!S::EyePlace(from, to, static_cast<float>(eye.iWidth), static_cast<float>(eye.iHeight),
                     origin.x, origin.y))
      continue;
    CDVBridgeGLES::Layer part = layer;
    part.stereo = 0;
    part.view = parts[i].view + 1;
    part.width = parts[i].size.width;
    part.height = parts[i].size.height;
    // (once for a picture shown for more than one refresh: the part already holds this view of it)
    if (!dvbridge_gl_part_copy_of(&m_stereoParts[parts[i].view], serial, layer.layout, layer.width,
                                  layer.height, layer.planes, parts[i].x, parts[i].y, part.width,
                                  part.height, part.planes))
    {
      if (!std::exchange(m_stereoPartFailTold, true))
        CLog::Log(
            LOGERROR,
            "3D video: a view of a {}x{} picture could not be copied for the bridge ({}x{} at "
            "{},{}; glCopyImageSubData): this picture is not drawn by it",
            layer.width, layer.height, part.width, part.height, parts[i].x, parts[i].y);
      // (Hades: for the line where the reconstruction of the video is given up: DVConversionWhy())
      m_dvConvertWhy = "a view of its 3D picture could not be copied for the bridge "
                       "(glCopyImageSubData)";
      result = -1;
      break;
    }
    m_stereoPartsHeld = true;
    m_stereoRole = S::RoleOf(mode, view, i, count);
    const int drawn =
        draw(part, CRect(from.x1, from.y1, from.x2, from.y2), CRect(to.x1, to.y1, to.x2, to.y2));
    m_stereoRole = S::Role::NONE;
    // (Hades: as the view says it: nothing drawn, or nothing to draw, DVBRIDGE::CONVERSION_NOT_ASKED)
    if (drawn < 0)
    {
      result = drawn;
      break;
    }
    result = std::min(result, drawn);
  }
  return result;
}

#endif
