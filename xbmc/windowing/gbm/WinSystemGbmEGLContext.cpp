/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbmEGLContext.h"

#include "FramePackedOwn.h"
#include "FramePackingCheck.h"
#include "OptionalsReg.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DRMHelpers.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <cmath>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace KODI::WINDOWING::GBM;
using namespace KODI::WINDOWING::LINUX;

namespace
{
//! Videos in a row for which a half-float output that keeps failing is tried, and how many
//! start without it before each further try
constexpr unsigned int FLOAT_OUTPUT_ATTEMPTS = 3;
constexpr unsigned int FLOAT_OUTPUT_WAIT = 7;

//! Hades: the bits per component of a format of the window (8 for any other)
int FormatBits(uint32_t format)
{
  switch (format)
  {
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_XBGR2101010:
      return 10;
    case DRM_FORMAT_ABGR16161616F:
    case DRM_FORMAT_XBGR16161616F:
      return 16;
    default:
      return 8;
  }
}

bool IsFloatFormat(uint32_t format)
{
  return format == DRM_FORMAT_ABGR16161616F || format == DRM_FORMAT_XBGR16161616F;
}

// Window-capable EGL configs of the given API as "R10G10B10A2:AB30", for diagnostics.
std::string DescribeWindowConfigs(EGLDisplay display, EGLint renderableType)
{
  EGLint count = 0;
  if (display == EGL_NO_DISPLAY || eglGetConfigs(display, nullptr, 0, &count) != EGL_TRUE ||
      count <= 0)
    return "none";
  std::vector<EGLConfig> configs(count);
  if (eglGetConfigs(display, configs.data(), count, &count) != EGL_TRUE)
    return "none";
  std::set<std::string> described;
  for (int i = 0; i < count; ++i)
  {
    EGLint surface = 0, renderable = 0, r = 0, g = 0, b = 0, a = 0, visual = 0;
    eglGetConfigAttrib(display, configs[i], EGL_SURFACE_TYPE, &surface);
    eglGetConfigAttrib(display, configs[i], EGL_RENDERABLE_TYPE, &renderable);
    if (!(surface & EGL_WINDOW_BIT) || !(renderable & renderableType))
      continue;
    eglGetConfigAttrib(display, configs[i], EGL_RED_SIZE, &r);
    eglGetConfigAttrib(display, configs[i], EGL_GREEN_SIZE, &g);
    eglGetConfigAttrib(display, configs[i], EGL_BLUE_SIZE, &b);
    eglGetConfigAttrib(display, configs[i], EGL_ALPHA_SIZE, &a);
    eglGetConfigAttrib(display, configs[i], EGL_NATIVE_VISUAL_ID, &visual);
    described.insert(StringUtils::Format("R{}G{}B{}A{}:{}", r, g, b, a,
                                         DRMHELPERS::FourCCToString(visual)));
  }
  std::string list;
  for (const auto& config : described)
    list += (list.empty() ? "" : " ") + config;
  return list.empty() ? "none" : list;
}
} // namespace

bool CWinSystemGbmEGLContext::InitWindowSystemEGL(EGLint renderableType, EGLint apiType)
{
  if (!m_DRM && !CWinSystemGbm::InitWindowSystem())
  {
    return false;
  }

  if (!m_eglContext.CreatePlatformDisplay(m_GBM->GetDevice().Get(), m_GBM->GetDevice().Get()))
  {
    return false;
  }

  if (!m_eglContext.InitializeDisplay(apiType))
  {
    m_eglContext.Destroy();
    return false;
  }

  m_renderableType = renderableType;

  if (!ChooseEGLConfig(renderableType))
  {
    m_eglContext.Destroy();
    return false;
  }

  if (!CreateContext())
  {
    m_eglContext.Destroy();
    return false;
  }

  if (CEGLUtils::HasExtension(m_eglContext.GetEGLDisplay(), "EGL_ANDROID_native_fence_sync") &&
      CEGLUtils::HasExtension(m_eglContext.GetEGLDisplay(), "EGL_KHR_fence_sync"))
  {
    if (m_DRM->SupportsFencing())
    {
      m_eglFence = std::make_unique<KODI::UTILS::EGL::CEGLFence>(m_eglContext.GetEGLDisplay());
    }
    else
    {
      CLog::Log(LOGWARNING, "[GBM] EGL_KHR_fence_sync and EGL_ANDROID_native_fence_sync supported"
                            ", but DRM backend doesn't support fencing");
    }
  }
  else
  {
    CLog::Log(LOGWARNING, "[GBM] missing support for EGL_KHR_fence_sync and "
                          "EGL_ANDROID_native_fence_sync - performance may be impacted");
  }

  return true;
}

bool CWinSystemGbmEGLContext::ChooseEGLConfig(EGLint renderableType, int bitDepth)
{
  // Pick the highest active output format whose bpp is in range for the
  // requested bit depth. Policy: when bitDepth > 8, accept only entries
  // with bpp >= 10 and bpp <= bitDepth (do not silently fall back to 8).
  // When bitDepth <= 8, accept entries with bpp <= 8.
  auto outputformats = m_DRM->GetOutputFormats();

  std::vector<outputformat> candidates;
  std::ranges::copy_if(outputformats, std::back_inserter(candidates),
                       [bitDepth](const outputformat& format)
                       {
                         if (!format.active)
                           return false;
                         // (Hades, 2.0: those of 16-bit components are for Kodi's own
                         // buffers alone, DeepRgb.h)
                         if (bitDepth > 8)
                           return format.bpp >= 10 && format.bpp <= bitDepth &&
                                  !COwnScanout::IsUnorm16(format.drm);
                         return format.bpp <= 8;
                       });
  // Among formats of the same depth keep the order of the list (RGB before BGR).
  std::ranges::stable_sort(candidates, std::greater<>{}, &outputformat::bpp);

  for (const auto& format : candidates)
  {
    if (m_eglContext.ChooseConfig(renderableType, format.drm, false, format.alpha))
      return true;
  }

  // No fixed-point format of that depth has both a plane and an EGL window: nvidia-drm has planes
  // of 10 bits, and its EGL no window of them. A half-float window carries the same values.
  if (bitDepth > 8 && FloatOutputUsable())
  {
    for (const auto& format : outputformats)
    {
      if (format.active && IsFloatFormat(format.drm) &&
          m_eglContext.ChooseConfig(renderableType, format.drm, false, format.alpha, true))
        return true;
    }
  }

  // Say once why there is no high bit depth output: formats the planes lack, or no EGL config.
  if (bitDepth > 8 && !m_highBitDepthReported)
  {
    m_highBitDepthReported = true;
    std::string formats;
    for (const auto& format : outputformats)
      formats += StringUtils::Format(" {}:{}", DRMHELPERS::FourCCToString(format.drm),
                                     format.active ? "plane" : "no-plane");
    CLog::LogF(LOGWARNING, "no {}-bit output; output formats{}; EGL window configs: {}", bitDepth,
               formats, DescribeWindowConfigs(m_eglContext.GetEGLDisplay(), renderableType));
  }
  return false;
}

bool CWinSystemGbmEGLContext::CreateNewWindow(const std::string& name,
                                              bool fullScreen,
                                              RESOLUTION_INFO& res)
{
  //Notify other subsystems that we change resolution
  OnLostDevice();

  // Hades: Kodi's own buffers are of the size of the window that goes: they go with it, and are
  // made again for the new one below, for the video they were made for. Nothing else asks for them
  // again during that video: the renderer is configured (SetVideoOutput()) before the mode of the
  // video is chosen (CRenderManager::UpdateResolution(), which only updates the renderer), and the
  // GUI resolution set during a video changes the window too.
  const int ownDepth = OwnScanoutOn() && !m_ownDeepRgb ? m_ownDepth : 0;
  if (ownDepth)
    OwnScanoutStop("the window is made again, for another mode", false);
  // Hades: ... and those of a frame-packed mode go with its window: a new frame-packed mode asks for
  // them again (FramePackedOwnStart(), below)
  else if (OwnScanoutOn() && m_ownFramePacked)
    OwnScanoutStop("the window is made again, for another mode", false);
  // Hades (2.0): ... and those of 16-bit components too: asked again once what the link of the new
  // mode carries is known (DeepRgbFollow())
  else if (OwnScanoutOn() && m_ownDeepRgb)
    OwnScanoutStop("the window is made again, for another mode: RGB at 12 bits is asked again once "
                   "what its link carries is known",
                   false);

  if (!DestroyWindow())
  {
    return false;
  }

  if (!m_DRM->SetMode(res))
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to set DRM mode", __FUNCTION__);
    return false;
  }

  uint32_t format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);

  // Hades: a frame-packed mode of nvidia-drm gets a window of 8 bits (issue #33): the EGL of the
  // driver has no window of 10 bits, and the driver was seen to refuse its window's buffer in that
  // mode (FramePackedOwn.h). (1.3) A video of more bits goes out in Kodi's own buffers of 10 bits
  // where the driver takes them (FramePackedDeepStart()), else in those of 8 bits, as before. The
  // window of the mode after it has the depth of the video again (SetVideoOutput()).
  m_framePackedDepth = 0;
  if (int width = res.iWidth;
      m_DRM->FramePackedBufferDemands(format, width) && FormatBits(format) > 8)
  {
    m_framePackedDepth = FormatBits(format);
    if (ChooseEGLConfig(m_renderableType, 8))
    {
      CLog::LogF(LOGINFO,
                 "3D output: the window of the frame-packed mode is made of 8 bits, not {}: the "
                 "video goes out in Kodi's own buffers of 10 bits where the driver takes them",
                 m_framePackedDepth);
      format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);
    }
  }

  std::vector<uint64_t> fallbackModifiers = {DRM_FORMAT_MOD_LINEAR};
  std::vector<uint64_t>* modifiers = &fallbackModifiers;

  for (auto& fmt : m_DRM->GetOutputFormats())
  {
    if (fmt.drm == format && fmt.active)
    {
      modifiers = &fmt.modifiers;
      break;
    }
  }

  // Hades: where the mode is frame packed and the driver makes the two eyes out of the lines
  // of the one buffer (nvidia-drm), the buffer has to be one whose lines lie one after
  // another, and wide enough that the second eye begins where the driver takes a surface
  // (CDRMUtils::FramePackedBufferDemands()). What is drawn and shown stays the width of the
  // window. In every other case the width is that of the window, and the modifiers the ones
  // found above.
  int surfaceWidth = res.iWidth;
  if (m_DRM->FramePackedBufferDemands(format, surfaceWidth))
    modifiers = &fallbackModifiers;

  if (!m_GBM->GetDevice().CreateSurface(surfaceWidth, res.iHeight, format, modifiers->data(),
                                        modifiers->size()))
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to initialize GBM", __FUNCTION__);
    return false;
  }

  // This check + the reinterpret cast is for security reason, if the user has outdated platform header files which often is the case
  static_assert(sizeof(EGLNativeWindowType) == sizeof(gbm_surface*),
                "Declaration specifier differs in size");

  if (!m_eglContext.CreatePlatformSurface(
          m_GBM->GetDevice().GetSurface().Get(),
          reinterpret_cast<khronos_uintptr_t>(m_GBM->GetDevice().GetSurface().Get())))
  {
    return false;
  }

  if (!m_eglContext.BindContext())
  {
    return false;
  }

  if (!m_eglContext.TrySwapBuffers())
  {
    return false;
  }

  struct gbm_bo* bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  if (!bo)
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to lock front buffer", __FUNCTION__);
    return false;
  }

  // Hades: ... and the buffer that was made has to be such a one: a surface is also made when
  // what was asked of it cannot be had. Known here, before any mode is set with it.
  if (std::string wrong; !m_DRM->FramePackedBufferUsable(bo, wrong))
  {
    CLog::Log(LOGINFO,
              "CWinSystemGbmEGLContext::{} - the driver cannot be given a frame-packed frame "
              "in this buffer: {}",
              __FUNCTION__, wrong);
    return false;
  }
  // Hades: ... and what it is, where it is one (issue #33: what the driver was given, next to
  // why it refused it, which the kernel log says)
  if (const std::string packed = m_DRM->DescribeFramePackedBuffer(bo); !packed.empty())
    CLog::Log(LOGINFO, "3D output: the frame-packed frame goes to the driver in {}", packed);

#if defined(HAS_GBM_MODIFIERS)
  uint64_t modifier = gbm_bo_get_modifier(bo);
#else
  uint64_t modifier = DRM_FORMAT_MOD_LINEAR;
#endif
  // Offscreen has no CRTC and no scanout planes; FindGuiPlane has nothing to
  // assign, so skip the call rather than violate its post-condition that
  // m_gui_plane is set on success.
  if (m_DRM->GetCrtc() && !m_DRM->FindGuiPlane(gbm_bo_get_format(bo), modifier))
  {
    return false;
  }
  // A constant of the driver (nvidia-drm, known by a property of its planes). Kept because
  // SupportsFloatOutput() is also asked from other threads. Not with desktop OpenGL: only the
  // GLES video shaders clamp what they draw, and only the GLES window system looks for refused
  // commits (CheckFloatOutput()).
  if (CDRMPlane* plane = m_DRM->GetGuiPlane())
    m_floatOutputSupported =
        m_renderableType != EGL_OPENGL_BIT && plane->SupportsProperty("NV_INPUT_COLORSPACE");
  m_bFullScreen = fullScreen;
  m_nWidth = res.iWidth;
  m_nHeight = res.iHeight;
  m_fRefreshRate = res.fRefreshRate;
  CLog::Log(LOGDEBUG, "CWinSystemGbmEGLContext::{} - initialized GBM", __FUNCTION__);
  if (ownDepth)
    OwnScanoutFollow(ownDepth);
  // Hades: a frame-packed mode of nvidia-drm whose window's buffer the driver refuses goes out
  // through buffers of Kodi's own (issue #33); nothing in any other mode or with any other driver
  if (!OwnScanoutOn())
    FramePackedOwnStart(bo);
  return true;
}

void CWinSystemGbmEGLContext::OwnScanoutFollow(int bitDepth)
{
  // Hades: the video that went out through Kodi's own buffers goes on in this window: they are made
  // for it, checked again (another size, mode or display: another key) and put in place of the
  // window's, on a plane that takes their format, as SetVideoOutput() puts them. Where that fails,
  // the window's buffers, which are in place, take the video, at 8 bits, as before.
  if (!m_DRM->GetCrtc() || !OwnScanoutStart(bitDepth))
  {
    CLog::LogF(LOGWARNING, "HDR output: Kodi's own buffers could not be made again for the new "
                           "window ({}x{} @ {:.3f} Hz): the video goes on at 8 bits",
               m_nWidth, m_nHeight, m_fRefreshRate);
    return;
  }
  const uint32_t format = m_ownScanout->Format();
  const uint64_t modifier = m_ownScanout->Modifier();
  if (!m_DRM->FindGuiPlane(format, modifier))
  {
    OwnScanoutStop("no plane takes them in the new mode", true);
    // (the plane of the window's buffers again; it was found for them above)
    m_DRM->FindGuiPlane(m_ownWindowFormat, m_ownWindowModifier);
    return;
  }
  CLog::LogF(LOGINFO, "HDR output: Kodi's own buffers made again for the new window ({}x{} @ "
                      "{:.3f} Hz): the video goes on at more than 8 bits",
             m_nWidth, m_nHeight, m_fRefreshRate);
}

bool CWinSystemGbmEGLContext::DestroyWindow()
{
  m_eglContext.DestroySurface();

  CLog::Log(LOGDEBUG, "CWinSystemGbmEGLContext::{} - deinitialized GBM", __FUNCTION__);
  return true;
}

int CWinSystemGbmEGLContext::VideoOutputBitDepth(const VideoPicture* picture) const
{
  return picture ? picture->colorBits : 8;
}

bool CWinSystemGbmEGLContext::HasFloatOutput() const
{
  // (Hades: the buffers of Kodi's own, while the frames go into them)
  if (m_ownBits)
    return m_ownFloat;
  return IsFloatFormat(static_cast<uint32_t>(m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID)));
}

bool CWinSystemGbmEGLContext::OutputBufferDeep() const
{
  if (m_ownBits) // (Hades)
    return true;
  switch (static_cast<uint32_t>(m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID)))
  {
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XBGR2101010:
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_XRGB16161616F:
    case DRM_FORMAT_ARGB16161616F:
    case DRM_FORMAT_XBGR16161616F:
    case DRM_FORMAT_ABGR16161616F:
      return true;
    default:
      return false;
  }
}

// A half-float buffer is chosen for video of more than 8 bits only:
// - on nvidia-drm, known by the NV_INPUT_COLORSPACE property of its planes. With that property
//   at "None" the plane has no input colour space, and NVKMS takes a half-float buffer without
//   its input table and, like a fixed-point one, through identity matrices and the identity
//   output table: the values that Kodi draws (PQ, HLG or SDR code values between 0 and 1) go out
//   as they are, at the depth of the link. What another driver does with such a buffer is not
//   known here;
// - while the setting for it is on;
// - while it has not failed: then it is left for the rest of that video, and after
//   FLOAT_OUTPUT_ATTEMPTS videos in a row for FLOAT_OUTPUT_WAIT more each time, or until the
//   display is seen to change (VideoStarted()).
bool CWinSystemGbmEGLContext::FloatOutputUsable() const
{
  if (m_floatOutputBlocked || !m_floatOutputSupported)
    return false;

  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESFLOATOUTPUT) &&
      !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESFLOATOUTPUT))
    return false;

  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!plane)
    return false;

  const auto none = plane->GetPropertyEnumValue("NV_INPUT_COLORSPACE", "None");
  return none && plane->GetPropertyValue("NV_INPUT_COLORSPACE") == none;
}

void CWinSystemGbmEGLContext::FloatOutputFailed(const char* reason)
{
  m_floatOutputBlocked = true;
  ++m_floatOutputFailures;
  m_floatOutputWait = m_floatOutputFailures >= FLOAT_OUTPUT_ATTEMPTS ? FLOAT_OUTPUT_WAIT : 0;
  if (m_floatOutputWait)
    CLog::LogF(LOGWARNING,
               "the half-float output could not be used ({}); it has failed in each of the last "
               "{} videos it was tried with: video of more than 8 bits keeps the 8-bit output "
               "for this video and the {} after it, or until the display is seen to change",
               reason, m_floatOutputFailures, m_floatOutputWait);
  else
    CLog::LogF(LOGWARNING,
               "the half-float output could not be used ({}): video of more than 8 bits keeps "
               "the 8-bit output for this video",
               reason);
}

void CWinSystemGbmEGLContext::CheckFloatOutput(bool rendered)
{
  // Taken whatever the output is: what the driver refused of an 8-bit output says nothing about
  // a half-float one that is made later.
  const bool refused = m_DRM->TakeFlipRefused();
  const bool dropped = m_DRM->TakeFlipDropped();
  // Hades: Kodi's own buffers that went, once they are off the screen
  OwnScanoutRetire(rendered, refused);
  // Hades: ... and those in use, as a half-float output: a refusal about the buffer (or that may be)
  // puts the window's buffers back, which stayed as they were
  if (OwnScanoutOn())
  {
    // Hades: those of a frame-packed mode stay with it: where the driver refuses the commit of the
    // mode with them, the output stays in the mode before, and Kodi chooses the 3D layout that comes
    // next (CWinSystemGbm::CheckStereoOutput()), whose window takes them away (CreateNewWindow())
    if (m_ownFramePacked)
    {
      if (dropped)
        RequeueOutputProperties();
      if (refused && !std::exchange(m_ownFramePackedRefused, true))
        CLog::LogF(LOGWARNING,
                   "3D output: the driver refused a commit of the frame-packed mode with "
                   "Kodi's own buffers, which it took in the test (the kernel log may say "
                   "why, in its lines \"Hades: HDMI 3D frame packing refused\")");
      // (Hades, 1.3: those of 10 bits are not asked again in this mode on this display; the next
      // time, the frame goes out in those of 8 bits, FramePackedDeepStart())
      if (refused && m_ownBits > 8 && m_ownFailedKeys.insert(FramePackedDeepKey()).second)
        CLog::LogF(LOGWARNING,
                   "3D output: Kodi's own buffers of 10 bits are not asked again in this "
                   "frame-packed mode on this display: those of 8 bits the next time");
      return;
    }
    if (!refused)
    {
      if (dropped)
        RequeueOutputProperties();
      else
        m_ownShown = m_ownShown || rendered;
      return;
    }
    if (RefusalAboutBuffer() == FloatRefusal::NOT_BUFFER)
    {
      CLog::LogF(LOGINFO, "the driver refused a commit with Kodi's own buffers of more than 8 bits, "
                          "and refuses it with an 8-bit buffer too: it is not held against them");
      return;
    }
    OwnScanoutStop("the driver refused a commit with them", true);
    RequeueOutputProperties();
    return;
  }
  if (!m_floatOutputSupported || !HasFloatOutput())
    return;

  if (!refused)
  {
    // A commit that the driver did not take as it was, and that is not held against the buffer
    // (the driver was busy, or the commit also turned off the outputs Kodi does not use): the
    // properties it carried are lost, also where its picture went out with the request before
    // it. Without the colorimetry and the HDR metadata of the video the picture is wrong through
    // any buffer: they are queued again.
    if (dropped)
      RequeueOutputProperties();
    else
      m_floatOutputShown = m_floatOutputShown || rendered;
    return;
  }

  // The driver took a half-float buffer when it was asked (TestFramebuffer()) and has refused a
  // commit since: the flip of a frame, with the colorimetry and the HDR metadata of the video
  // that the question did not have, or a change of mode that came later (Kodi commits such a
  // change with the old mode when it is refused, and does not try it again). The 8-bit output is
  // put back, through which the video plays as it did before there was a half-float one; a
  // modeset is allowed again, and what the refused commit carried is queued again. (With an
  // 8-bit output a refused commit is left as Kodi leaves it.) Whether the output is on is not
  // touched: SetActive(true) would turn on a display that is meant to be off.
  // Hades: ... where the refusal was about the buffer, or that is not known. A request that the
  // driver refuses also with an 8-bit buffer in place of the frame's (one that the request before
  // it takes), such as a mode the link cannot carry or an output that the driver cannot turn on,
  // is left as with an 8-bit output: the video goes on through the half-float one.
  if (RefusalAboutBuffer() == FloatRefusal::NOT_BUFFER)
  {
    CLog::LogF(LOGINFO, "the driver refused a commit with the half-float output, and refuses it "
                        "with an 8-bit buffer too: it is not held against the half-float output");
    return;
  }

  // Counted once: when the 8-bit output cannot be put back, this comes again with every refusal.
  const bool first = !m_floatOutputBlocked;
  if (first)
    FloatOutputFailed("the driver refused a commit with it");

  struct gbm_bo* bo = nullptr;
  if (!ChooseEGLConfig(m_renderableType, 8) ||
      !CreateOutputSurface(m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID), bo))
  {
    if (first)
      CLog::LogF(LOGERROR, "the 8-bit output could not be put back");
    return;
  }
  SetOutputPlaneFormat(bo);
  m_DRM->AllowModeset();
  RequeueOutputProperties();
}

FloatRefusal CWinSystemGbmEGLContext::RefusalAboutBuffer()
{
  // Hades: an 8-bit buffer of the output, as the 8-bit output would be made (CreateOutputSurface():
  // the first 8-bit format of the planes, with its modifiers, the size of the window), only to be
  // named in a test, and gone after it
  const outputformat* eight = nullptr;
  for (const auto& format : m_DRM->GetOutputFormats())
  {
    if (format.active && format.bpp == 8)
    {
      eight = &format;
      break;
    }
  }
  if (!eight)
    return FloatRefusal::UNKNOWN;
  std::vector<uint64_t> modifiers = eight->modifiers;
  int width = m_nWidth;
  if (m_DRM->FramePackedBufferDemands(eight->drm, width))
    modifiers = {DRM_FORMAT_MOD_LINEAR};
  struct gbm_bo* bo = nullptr;
#if defined(HAS_GBM_MODIFIERS)
  if (!modifiers.empty())
    bo = gbm_bo_create_with_modifiers(m_GBM->GetDevice().Get(), width, m_nHeight, eight->drm,
                                      modifiers.data(), modifiers.size());
#endif
  if (!bo)
    bo = gbm_bo_create(m_GBM->GetDevice().Get(), width, m_nHeight, eight->drm,
                       GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
  if (!bo)
    return FloatRefusal::UNKNOWN;
  const FloatRefusal about = m_DRM->RefusedForBuffer(bo);
  gbm_bo_destroy(bo);
  return about;
}

bool CWinSystemGbmEGLContext::CreateOutputSurface(uint32_t format, struct gbm_bo*& bo)
{
  bo = nullptr;
  // Hades: EGL destroys every buffer of the window with its surface, also the one that the screen
  // shows: its framebuffer is closed, not removed, so that the plane keeps showing it until the
  // first frame of the new surface is committed, in the same mode (before, the kernel turned the
  // plane off at once, and the screen was black until then; on amdgpu the CRTC went off).
  // (CreateNewWindow() does not need it: a modeset follows there.)
  if (m_GBM->GetDevice().HasSurface())
    m_GBM->GetDevice().GetSurface().ForEachWindowBuffer(KeepOnScreenWhenGone);
  m_eglContext.DestroySurface();

  std::vector<uint64_t> fallbackModifiers = {DRM_FORMAT_MOD_LINEAR};
  std::vector<uint64_t>* modifiers = &fallbackModifiers;

  for (auto& fmt : m_DRM->GetOutputFormats())
  {
    if (fmt.drm == format && fmt.active)
    {
      modifiers = &fmt.modifiers;
      break;
    }
  }

  // Hades: as in CreateNewWindow(), for a frame-packed mode of nvidia-drm
  int surfaceWidth = m_nWidth;
  if (m_DRM->FramePackedBufferDemands(format, surfaceWidth))
    modifiers = &fallbackModifiers;

  if (!m_GBM->GetDevice().CreateSurface(surfaceWidth, m_nHeight, format, modifiers->data(),
                                        modifiers->size()))
  {
    CLog::LogF(LOGERROR, "failed to create GBM surface");
    return false;
  }

  if (!m_eglContext.CreatePlatformSurface(
          m_GBM->GetDevice().GetSurface().Get(),
          reinterpret_cast<khronos_uintptr_t>(m_GBM->GetDevice().GetSurface().Get())))
  {
    return false;
  }

  if (!m_eglContext.BindContext())
  {
    return false;
  }

  if (!m_eglContext.TrySwapBuffers())
  {
    return false;
  }

  bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  if (std::string wrong; !m_DRM->FramePackedBufferUsable(bo, wrong))
  {
    CLog::LogF(LOGINFO, "the driver cannot be given a frame-packed frame in this buffer: {}",
               wrong);
    return false;
  }
  if (const std::string packed = m_DRM->DescribeFramePackedBuffer(bo); !packed.empty())
    CLog::Log(LOGINFO, "3D output: the frame-packed frame goes to the driver in {}", packed);
  return true;
}

// The chained base reads the active plane's cached format and
// modifier to decide which DRM plane satisfies the new role.
// After a surface rebuild that cache is stale, so refresh it from
// the new GBM front buffer (made available by TrySwapBuffers).
void CWinSystemGbmEGLContext::SetOutputPlaneFormat(struct gbm_bo* bo)
{
  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!plane || !bo)
    return;

  plane->SetFormat(gbm_bo_get_format(bo));
#if defined(HAS_GBM_MODIFIERS)
  plane->SetModifier(gbm_bo_get_modifier(bo));
#else
  plane->SetModifier(DRM_FORMAT_MOD_LINEAR);
#endif
}

bool CWinSystemGbmEGLContext::VideoOutputKeepsSurface(const VideoPicture* picture)
{
  const EGLConfig config = m_eglContext.GetEGLConfig();
  const uint32_t current = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);
  const bool chosen = ChooseEGLConfig(m_renderableType, VideoOutputBitDepth(picture));
  const uint32_t format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);
  // Only asked: the config stays the one of the surface in use, for SetVideoOutput() to compare
  // what it picks with.
  m_eglContext.SetEGLConfig(config);
  return chosen && format == current;
}

bool CWinSystemGbmEGLContext::SetVideoOutput(const VideoPicture* videoPicture)
{
  // Override: the base only flips the gui/video plane role. On EGL
  // backends we additionally rebuild the GBM and EGL output surface
  // to a wider format (e.g. AR24 -> AR30) when the video needs more
  // than 8-bit through the single output plane, then chain to the
  // base so plane-role tracking sees the new format. EGL context survives
  // across the rebuild, no shader-rebuild. The next flip forces a modeset
  // when needed (amdgpu), on other drivers it is a fast flip."
  const int bitDepth = VideoOutputBitDepth(videoPicture);
  // (Hades, 2.0: for DeepRgbFollow())
  m_videoBits = bitDepth;

  // Another video has started since this was last here (VideoStarted(); a renderer is also made
  // again within a video). A half-float output that showed the last video and did not fail in
  // it works. One that failed is tried again with this video; once it has failed in
  // FLOAT_OUTPUT_ATTEMPTS videos in a row, after FLOAT_OUTPUT_WAIT videos without it each time
  // (a refusal is not always about the buffer, and none is taken to be for good). When the
  // display is seen to be connected again, or to have another EDID, what failed before counts
  // no more (VideoStarted(): that is not seen for every display).
  if (const unsigned int video = m_videosStarted; video != m_floatOutputVideo)
  {
    m_floatOutputVideo = video;
    if (const unsigned int display = m_displayChanges; display != m_floatOutputDisplay)
    {
      m_floatOutputDisplay = display;
      m_floatOutputFailures = 0;
      m_floatOutputWait = 0;
    }
    if (m_floatOutputShown && !m_floatOutputBlocked)
      m_floatOutputFailures = 0;
    m_floatOutputShown = false;
    if (m_floatOutputFailures < FLOAT_OUTPUT_ATTEMPTS || m_floatOutputWait == 0)
      m_floatOutputBlocked = false;
    else
      --m_floatOutputWait;
    // Hades: Kodi's own buffers, as the half-float output (display changes: their keys hold the
    // display, m_ownFailedKeys)
    if (m_ownShown && !m_ownBlocked)
      m_ownFailures = 0;
    m_ownShown = false;
    if (m_ownFailures < FLOAT_OUTPUT_ATTEMPTS || m_ownWait == 0)
      m_ownBlocked = false;
    else
      --m_ownWait;
  }

  // Hades: a frame-packed mode that goes out through Kodi's own buffers keeps them, of 8 bits, as its
  // window has 8 bits (CreateNewWindow()): they go with the window of the next mode
  if (OwnScanoutOn() && m_ownFramePacked)
    return CWinSystemGbm::SetVideoOutput(videoPicture);

  // Hades (2.0): buffers of 16-bit components stay for the next video of more than 8 bits, or the
  // renderer made again within this one, and DeepRgb.h is asked again for it once the depth
  // question has its answer (DeepRgbAsk(): what it says then decides whether they stay)
  m_deepRgbAsked = false;
  if (OwnScanoutOn() && m_ownDeepRgb && bitDepth > 8)
    return CWinSystemGbm::SetVideoOutput(videoPicture);

  // Hades: video of more than 8 bits through buffers that Kodi allocates itself, where the planes
  // take them and EGL offers no window of them (OwnScanoutWanted()). Where they cannot be made, or
  // fail their checks, the output is the window's, as below.
  if (bitDepth > 8 && OwnScanoutWanted(bitDepth))
  {
    if (OwnScanoutStart(bitDepth))
      return CWinSystemGbm::SetVideoOutput(videoPicture);
  }
  else if (OwnScanoutOn())
    OwnScanoutStop(bitDepth > 8 ? "the video goes out through the window of EGL"
                                : "the output has 8 bits again (no video of more than 8 bits)",
                   false);

  // Pick an EGL config matching the target bit depth, then rebuild
  // the surface only if that pick changed the native visual ID.
  uint32_t currentFormat = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);

  if (!ChooseEGLConfig(m_renderableType, bitDepth))
  {
    CLog::LogF(LOGERROR, "failed to choose EGL config for {}-bit", bitDepth);
    return false;
  }

  uint32_t format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);

  if (format != currentFormat)
  {
    const bool floating = IsFloatFormat(format);
    struct gbm_bo* bo = nullptr;
    bool created = CreateOutputSurface(format, bo);
    const char* failure = "its surface could not be made";

    // A half-float buffer is used only when the driver takes it on this output, which is asked
    // before anything is shown through it. A commit that the driver refuses later, with what
    // the video adds or in another mode, is met by CheckFloatOutput(): what it refused before
    // this buffer existed does not count. What a commit that it dropped carried is lost
    // whatever the buffer, and is queued again; the video that starts queues its own after
    // this, where it has any.
    if (created && floating)
    {
      if (m_DRM->TestFramebuffer(bo))
      {
        m_DRM->TakeFlipRefused();
        if (m_DRM->TakeFlipDropped())
          RequeueOutputProperties();
      }
      else
      {
        created = false;
        failure = "the driver does not take such a buffer on this output";
      }
    }

    if (!created)
    {
      if (!floating)
        return false;

      // Back to a fixed-point output: the video plays through it as it did before there was a
      // half-float one.
      FloatOutputFailed(failure);
      if (!ChooseEGLConfig(m_renderableType, 8))
        return false;
      format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);
      if (!CreateOutputSurface(format, bo))
        return false;
    }
    else
      CLog::LogF(LOGINFO, "Output surface recreated at {}-bit{}", bitDepth,
                 floating ? " (half-float buffer)" : "");

    // amdgpu disables the CRTC when RMFB removes a still-bound FB during
    // surface destroy (primary-plane invariant). Force a full modeset on
    // the next commit to re-enable the CRTC. No-op on drivers without the
    // quirk (Intel, RPi, etc.) so they keep the fast-flip path.
    // (Hades: CreateOutputSurface() closes that FB instead of removing it, so the CRTC is not turned
    // off where the kernel has DRM_IOCTL_MODE_CLOSEFB; this is left as it was.)
    // To and from a half-float buffer the next commit allows a modeset too: whether nvidia-drm
    // needs one for it is not known, and a commit that allows a modeset and changes no mode is an
    // ordinary flip. That one leaves the output on or off as it is.
    if (m_DRM->HasQuirk(KODI::WINDOWING::GBM::QUIRK_NEEDSPRIMARY))
      m_DRM->SetActive(true);
    else if (floating || IsFloatFormat(currentFormat))
      m_DRM->AllowModeset();

    // before chaining to the base
    SetOutputPlaneFormat(bo);

    // as when no output of that depth could be chosen at all
    if (!created)
      return false;
  }

  // Chain to base for the fine-plane part: routes through FindVideoPlane
  // if videoPicture set or FindGuiPlane if videoPicture was nullptr, using
  // the now-current cached format/modifier on the active plane.
  return CWinSystemGbm::SetVideoOutput(videoPicture);
}

bool CWinSystemGbmEGLContext::DestroyWindowSystem()
{
  // Hades: Kodi's own buffers are objects of the GL context, which goes
  if (m_GBM && OwnScanoutOn())
    m_GBM->GetDevice().GetSurface().SetOwnBuffers(nullptr);
  m_ownScanout.reset();
  m_ownRetired.clear();
  m_ownBits = 0;
  m_ownFramePacked = false;
  m_ownDeepRgb = false;
  CDVDFactoryCodec::ClearHWAccels();
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  m_eglContext.Destroy();

  return CWinSystemGbm::DestroyWindowSystem();
}

// Hades: output of more than 8 bits through buffers that Kodi allocates itself (COwnScanout).
// nvidia-drm with the 580 driver (Pascal and older GPUs) takes buffers of 10 bits (AB30, XB30)
// and of half floats (AB4H) on its planes, and its EGL offers windows of 8 bits only: video of
// more than 8 bits went out at 8 (NVKMS sends no more than the buffer holds). Kodi draws then into
// buffers of its own, imported into EGL and drawn into through framebuffer objects; they stand
// for the window's for Kodi's queue and commits (CGBMSurface::SetOwnBuffers()), and the window
// of EGL stays, unswapped, for when the output has 8 bits again.
// 10 bits are chosen before half floats: in the depth of HDR10 itself, which the driver then sends
// as it is with "None" as the input colour space (see FloatOutputUsable()), and like the window of
// 10 bits of the Mesa drivers; half the memory of half floats, and nothing out of [0, 1] to clamp.
// Half floats only where FloatOutputUsable() allows the half-float output.
// Where EGL offers a window of that depth (the 615 driver: half floats; AMD and Intel: 10 bits)
// the window is used, as before; <video><hdrownbuffersalways>true</hdrownbuffersalways></video> in
// advancedsettings.xml uses Kodi's own buffers there too, with any driver (to try this way on a
// GPU whose EGL has a deeper window), and <hdrownbuffers>false</hdrownbuffers> never.
bool CWinSystemGbmEGLContext::OwnScanoutWanted(int bitDepth)
{
  if (m_renderableType == EGL_OPENGL_BIT)
    return false;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  if (advanced && !advanced->m_videoHdrOwnBuffers)
    return false;
  if (advanced && advanced->m_videoHdrOwnBuffersAlways)
    return true;
  // (nvidia-drm, known by a property of its planes: what another driver does with them is not
  // known here, and the Mesa drivers offer windows of 10 bits)
  if (!m_floatOutputSupported)
    return false;
  const EGLConfig config = m_eglContext.GetEGLConfig();
  const bool window = ChooseEGLConfig(m_renderableType, bitDepth);
  m_eglContext.SetEGLConfig(config);
  return !window;
}

bool CWinSystemGbmEGLContext::OwnScanoutStart(int bitDepth, bool deepRgb)
{
#if defined(HAS_GLES)
  if (OwnScanoutOn())
    return true;
  if (m_ownBlocked || !m_GBM || !m_DRM)
    return false;
  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!plane || !m_DRM->GetCrtc())
    return false;
  // OpenGL draws into a framebuffer object with the bottom row of the picture first, so a frame in
  // these buffers is upside down for the display: the plane reflects it (CDRMUtils::SetReflectY()),
  // or, where the plane cannot, the GPU flips each frame when it is swapped (COwnScanout, one
  // blit of the picture that copies every value as it is).
  const bool flipOnGpu = !CDRMUtils::CanReflectY(plane);

  std::vector<const outputformat*> candidates;
  // Hades (2.0): those of 16-bit components alone, for RGB at 12 bits (DeepRgb.h)
  if (deepRgb)
  {
    for (const auto& format : m_DRM->GetOutputFormats())
      if (format.active && COwnScanout::IsUnorm16(format.drm))
        candidates.push_back(&format);
    if (candidates.empty())
    {
      if (m_ownFailedKeys.insert("no-formats-16").second)
        CLog::LogF(LOGINFO, "HDR output: no plane takes a buffer of 16-bit components: HDR goes "
                            "out from the window's buffer of 10 bits");
      return false;
    }
  }
  else
  {
    for (const auto& format : m_DRM->GetOutputFormats())
      if (format.active && format.bpp >= 10 && format.bpp <= bitDepth &&
          COwnScanout::Bits(format.drm) == 10)
        candidates.push_back(&format);
    if (FloatOutputUsable())
      for (const auto& format : m_DRM->GetOutputFormats())
        if (format.active && COwnScanout::IsFloat(format.drm))
          candidates.push_back(&format);
  }
  if (candidates.empty())
  {
    if (m_ownFailedKeys.insert("no-formats").second)
      CLog::LogF(LOGINFO, "HDR output: no plane takes a buffer of 10 bits or of half floats: video "
                          "of more than 8 bits goes out at 8 bits");
    return false;
  }

  for (const outputformat* format : candidates)
  {
    // A frame-packed (3D) mode of nvidia-drm wants a buffer of its own kind
    // (FramePackedBufferDemands()): not one of these
    if (int width = m_nWidth; m_DRM->FramePackedBufferDemands(format->drm, width))
    {
      if (m_ownFailedKeys.insert("frame-packed").second)
        CLog::LogF(LOGINFO, "HDR output: not through Kodi's own buffers in a frame-packed (3D) "
                            "mode: video of more than 8 bits goes out at 8 bits in it");
      return false;
    }
    const std::string key =
        StringUtils::Format("{}x{}@{:.3f} display {} {}", m_nWidth, m_nHeight, m_fRefreshRate,
                            m_displayChanges.load(), DRMHELPERS::FourCCToString(format->drm));
    if (m_ownFailedKeys.contains(key))
      continue;
    std::string failed;
    auto own =
        COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), m_nWidth,
                            m_nHeight, format->drm, format->modifiers, flipOnGpu, false, failed);
    if (own && !flipOnGpu)
      m_DRM->SetReflectY(true);
    if (own && !m_DRM->TestFramebuffer(own->FirstBuffer()))
    {
      failed = flipOnGpu ? "the driver refused, in a test, a commit of the plane with one of them"
                         : "the driver refused, in a test, a commit of the plane with one of them "
                           "and its reflection";
      own.reset();
    }
    if (!own)
    {
      m_DRM->SetReflectY(false);
      m_ownFailedKeys.insert(key);
      CLog::LogF(LOGWARNING,
                 "HDR output: buffers of {} that Kodi allocates itself cannot be used in {}x{} @ "
                 "{:.3f} Hz on this display ({}): not tried again for it",
                 DRMHELPERS::FourCCToString(format->drm), m_nWidth, m_nHeight, m_fRefreshRate,
                 failed);
      continue;
    }

    // In place of the window's buffers: what the driver refused or dropped before counts no more
    // (as for a half-float window, SetVideoOutput())
    m_DRM->TakeFlipRefused();
    if (m_DRM->TakeFlipDropped())
      RequeueOutputProperties();
    m_ownWindowFormat = plane->GetFormat();
    m_ownWindowModifier = plane->GetModifier();
    m_GBM->GetDevice().GetSurface().SetOwnBuffers(own);
    m_ownScanout = own;
    m_ownFloat = own->Floating();
    m_ownBits = own->OutputBits();
    m_ownDepth = bitDepth;
    m_ownDeepRgb = deepRgb;
    plane->SetFormat(own->Format());
    plane->SetModifier(own->Modifier());
    BindOwnBack();
    if (!OwnScanoutOn())
    {
      m_DRM->SetReflectY(false);
      return false;
    }
    // (as for a half-float window: the next commit allows a modeset, which is an ordinary flip
    // when no mode changes; with the amdgpu quirk, the output is set active)
    if (m_DRM->HasQuirk(KODI::WINDOWING::GBM::QUIRK_NEEDSPRIMARY))
      m_DRM->SetActive(true);
    else
      m_DRM->AllowModeset();
    CLog::LogF(LOGINFO,
               "HDR output: video of more than 8 bits goes out at {} bits through {} buffers of {} "
               "(modifier {}) that Kodi allocates itself and draws into, {}x{}, {}: {}; checked "
               "before use (values of more than 8 bits written and read back, {})",
               deepRgb                   ? "12"
               : own->OutputBits() == 16 ? "more than 10"
                                         : "10",
               COwnScanout::BUFFERS, DRMHELPERS::FourCCToString(own->Format()),
               DRMHELPERS::ModifierToString(own->Modifier()), m_nWidth, m_nHeight,
               flipOnGpu ? "flipped from top to bottom by the GPU when each frame is swapped (the "
                           "plane cannot reflect them)"
                         : "reflected from top to bottom by the plane",
               deepRgb ? "the link carries RGB at 12 bits, and the setting \"HDR as RGB at 12 "
                         "bits\" is on (DeepRgb.h)"
               : m_floatOutputSupported ? "the EGL of nvidia-drm offers no window of that depth"
                                        : "asked for in advancedsettings.xml (hdrownbuffersalways)",
               flipOnGpu ? "a frame flipped by the GPU and read back, and a test commit"
                         : "and a test commit with the reflection");
    return true;
  }
  return false;
#else
  return false;
#endif
}

void CWinSystemGbmEGLContext::DeepRgbFollow(bool wanted, const char* why)
{
#if defined(HAS_GLES)
  if (!wanted)
  {
    if (OwnScanoutOn() && m_ownDeepRgb)
      OwnScanoutStop(std::string("RGB at 12 bits is not asked for any more (") + why +
                         "): back to the window's buffer of 10 bits",
                     false);
    return;
  }
  // (the video of more than 8 bits goes on in the window's buffer of 10 bits where Kodi's own of 16
  // bits cannot be made, or fail their checks: OwnScanoutStart() says why, and does not try them
  // again in this mode on this display)
  if (!OwnScanoutOn() && m_DRM && m_DRM->GetCrtc())
    OwnScanoutStart(m_videoBits, true);
#endif
}

void CWinSystemGbmEGLContext::OwnScanoutStop(const std::string& why, bool failed)
{
  if (!OwnScanoutOn())
    return;
#if defined(HAS_GLES)
  m_GBM->GetDevice().GetSurface().SetOwnBuffers(nullptr);
  // (the next frame, of the window, goes out upright: CDRMUtils::SetReflectY())
  m_DRM->SetReflectY(false);
  m_ownRetired.push_back(std::move(m_ownScanout));
  m_ownScanout.reset();
  m_ownRetiredFlips = 0;
  m_ownBits = 0;
  m_ownFloat = false;
  m_ownDepth = 0;
  m_ownDeepRgb = false;
  m_ownFullFrames = COwnScanout::BUFFERS + 1;
  COwnScanout::UnbindAll();
  if (CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane())
  {
    plane->SetFormat(m_ownWindowFormat);
    plane->SetModifier(m_ownWindowModifier);
  }
  if (m_DRM->HasQuirk(KODI::WINDOWING::GBM::QUIRK_NEEDSPRIMARY))
    m_DRM->SetActive(true);
  else
    m_DRM->AllowModeset();
  // Hades: those of a frame-packed mode (FramePackedOwnStart()) count no failure of the buffers of
  // more than 8 bits
  if (std::exchange(m_ownFramePacked, false))
  {
    CLog::LogF(failed ? LOGWARNING : LOGINFO,
               "3D output: Kodi's own buffers of the frame-packed mode go, back to the window of "
               "EGL: {}",
               why);
    return;
  }
  if (!failed)
  {
    CLog::LogF(LOGINFO, "HDR output: back to the window of EGL, at its depth: {}", why);
    return;
  }
  m_ownBlocked = true;
  ++m_ownFailures;
  m_ownWait = m_ownFailures >= FLOAT_OUTPUT_ATTEMPTS ? FLOAT_OUTPUT_WAIT : 0;
  CLog::LogF(LOGWARNING,
             "HDR output: Kodi's own buffers of more than 8 bits could not be used ({}): back to "
             "the window of EGL, at 8 bits, for this video{}",
             why,
             m_ownWait ? StringUtils::Format(" and the {} after it (they failed in each of the "
                                             "last {} videos they were tried with)",
                                             m_ownWait, m_ownFailures)
                       : std::string());
#endif
}

bool CWinSystemGbmEGLContext::SwapOutputBuffers()
{
#if defined(HAS_GLES)
  if (OwnScanoutOn())
    // The frame is in Kodi's own buffer: its GPU work goes to the GPU now, as eglSwapBuffers()
    // would send it; with no fence of it for the commit to wait for, it is finished first
    return m_ownScanout->Swap(!m_eglFence);
  if (m_ownFullFrames > 0)
    --m_ownFullFrames;
#endif
  return m_eglContext.TrySwapBuffers();
}

void CWinSystemGbmEGLContext::BindOwnBack()
{
#if defined(HAS_GLES)
  if (!OwnScanoutOn() || m_ownScanout->BindBack())
    return;
  // Never with Kodi's queue (two buffers held at most, CGBMSurface::LockFrontBuffer()): the
  // window's buffers, which are there, take the next frame
  OwnScanoutStop("none of them was free to draw the next frame into", true);
#endif
}

void CWinSystemGbmEGLContext::OwnScanoutRetire(bool rendered, bool refused)
{
#if defined(HAS_GLES)
  if (m_ownRetired.empty() || !rendered || refused)
    return;
  // Off the screen after two flips of other buffers, and out of Kodi's queue when it has given
  // them back; a queue that went with its window never gives them back, and their framebuffers
  // are not used by it again: destroyed after a while all the same
  ++m_ownRetiredFlips;
  std::erase_if(m_ownRetired,
                [this](const std::shared_ptr<COwnScanout>& own)
                { return m_ownRetiredFlips >= 30 || (m_ownRetiredFlips >= 3 && own->Unlocked()); });
#endif
}

// Hades: an HDMI 3D frame-packed mode of nvidia-drm (issue #33; FramePackedOwn.h has the why). The
// window's buffer is asked first, in a test commit of the mode; where the driver takes it, or it
// cannot be asked, nothing changes. Only where the driver refuses it are Kodi's own buffers made: of
// the format, size and modifier (DRM_FORMAT_MOD_LINEAR) of the window's, for scanout and rendering,
// each checked (8-bit values written and read back, a frame flipped by the GPU and read back, what
// nvidia-drm asks of a frame-packed buffer) and asked the same; where the driver takes every one of
// them, the frames go out through them, drawn upright and flipped by the GPU (the plane of a
// frame-packed mode takes no rotation: nvidia-drm-crtc.c, plane_config_update_frame_packed()).
// Otherwise the window's buffer goes to the driver as before, and where the driver refuses the
// mode, Kodi takes the 3D layout that comes next (CWinSystemGbm::CheckStereoOutput()). kodi.log
// says which buffer the frame goes out in, and what the two answers say of the refusal.
std::vector<uint64_t> CWinSystemGbmEGLContext::PlaneModifiersOf(uint32_t format) const
{
  if (!m_DRM)
    return {};
  for (const auto& fmt : m_DRM->GetOutputFormats())
    if (fmt.drm == format && fmt.active)
      return fmt.modifiers;
  return {};
}

bool CWinSystemGbmEGLContext::FramePackedOwnUse(const std::shared_ptr<COwnScanout>& own)
{
#if defined(HAS_GLES)
  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!plane || !own)
    return false;
  m_DRM->SetReflectY(false);
  m_ownWindowFormat = plane->GetFormat();
  m_ownWindowModifier = plane->GetModifier();
  m_GBM->GetDevice().GetSurface().SetOwnBuffers(own);
  m_ownScanout = own;
  m_ownFramePacked = true;
  m_ownFramePackedRefused = false;
  // (1.3: buffers of more than 8 bits say so, as those of a video of more than 8 bits in a 2D mode:
  // the depth of the link is that of the buffer, CurrentLinkContent() and OutputBufferDeep())
  m_ownFloat = false;
  m_ownBits = own->OutputBits() > 8 ? own->OutputBits() : 0;
  plane->SetFormat(own->Format());
  plane->SetModifier(own->Modifier());
  BindOwnBack();
  return OwnScanoutOn();
#else
  return false;
#endif
}

std::string CWinSystemGbmEGLContext::FramePackedDeepKey() const
{
  return StringUtils::Format("frame-packed-10 {}x{}@{:.3f} display {}", m_nWidth, m_nHeight,
                             m_fRefreshRate, m_displayChanges.load());
}

// Hades (1.3, issue #33): a video of more than 8 bits in a frame-packed mode of nvidia-drm. Its
// window has 8 bits (CreateNewWindow()), and so had Kodi's own buffers in its place: a video of HDR10
// went out at 8 bits in PQ, which can band in slow gradients, and the depth of the link changed twice
// (8 bits with the mode, the depth of the video with its first picture). Kodi's own block-linear
// buffers of 10 bits are made and checked as those of 8 bits are (values of 10 bits written and read
// back, both eyes put by the GPU and read back from each buffer), and asked in a test commit of the
// mode one by one, in each format of 10 bits that the plane takes; where none is taken, the frame goes
// out as before (FramePackedOwnStart(): the window's buffer, or Kodi's own of 8 bits).
bool CWinSystemGbmEGLContext::FramePackedDeepStart(struct gbm_bo* window)
{
#if defined(HAS_GLES)
  const int depth = m_framePackedDepth;
  if (!m_DRM || !m_GBM || !window)
    return false;
  const std::string key = FramePackedDeepKey();
  const bool refusedBefore = m_ownFailedKeys.contains(key);
  if (!FP_OWN::TryDeep(m_DRM->FramePackedByOffsets(), m_renderableType != EGL_OPENGL_BIT, depth,
                       refusedBefore))
  {
    if (depth > 8 && refusedBefore && m_ownFailedKeys.insert(key + " told").second)
      CLog::LogF(LOGINFO, "3D output: the driver refused a commit of this frame-packed mode with "
                          "Kodi's own buffers of 10 bits before: the video goes out at 8 bits");
    return false;
  }

  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  const STEREO::Mode mode = m_DRM->GetSelectedStereoMode();
  // (the size of the window's buffer: as wide as the second eye needs, which is the same for any
  // format of 4 bytes a pixel, CDRMUtils::FramePackedBufferDemands())
  const int width = static_cast<int>(gbm_bo_get_width(window));
  const int height = static_cast<int>(gbm_bo_get_height(window));
  if (!plane || !FP_OWN::HoldsFrame(mode, width, height))
    return false;

  std::vector<uint32_t> active;
  for (const auto& format : m_DRM->GetOutputFormats())
    if (format.active)
      active.push_back(format.drm);
  std::string tried;
  for (const uint32_t format : FP_OWN::DeepEyesFormats(active))
  {
    std::string failed, refusal;
    auto own = COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width,
                                   height, format, PlaneModifiersOf(format), true, false, failed,
                                   COwnScanout::Memory::GBM_EYES, -1, &mode);
    FP_OWN::Asked taken = own ? FP_OWN::Asked::TAKEN : FP_OWN::Asked::NOT_ASKED;
    for (unsigned int i = 0; own && i < COwnScanout::BUFFERS && taken == FP_OWN::Asked::TAKEN; ++i)
    {
      std::string wrong;
      if (!m_DRM->FramePackedBufferUsable(own->BufferAt(i), wrong))
      {
        failed =
            "a buffer that Kodi made is not one that the driver takes for frame packing: " + wrong;
        taken = FP_OWN::Asked::NOT_ASKED;
        break;
      }
      taken = FP_OWN::AskedOf(m_DRM->TestFramePacked(own->BufferAt(i), refusal));
    }
    if (own && taken == FP_OWN::Asked::TAKEN)
    {
      if (!FramePackedOwnUse(own))
      {
        OwnScanoutStop("they could not be bound", false);
        return false;
      }
      const COwnScanout::EyeRows& at = own->Eyes();
      CLog::LogF(
          LOGINFO,
          "3D output: a video of {} bits in the frame-packed mode goes out at 10 bits in {} "
          "block-linear buffers of {} that Kodi allocates itself in video memory, for scanout "
          "and rendering, each {}; the GPU draws the frame: drawn upright and put by the GPU, "
          "each eye flipped where the buffer holds it, when each frame is swapped, nothing "
          "read back: the left eye in lines 0-{} of the buffer, the right eye in lines {}-{} "
          "(lines {}-{} of the frame drawn); checked before use (10-bit values written and "
          "read back, both eyes put by the GPU and read back from each buffer, a test commit "
          "of the mode with each buffer)",
          depth, COwnScanout::BUFFERS, DRMHELPERS::FourCCToString(format),
          m_DRM->DescribeFramePackedBuffer(own->FirstBuffer()), at.eye - 1, at.bufferRight,
          at.bufferRight + at.eye - 1, at.frameRight, at.frameRight + at.eye - 1);
      return true;
    }
    tried += (tried.empty() ? "" : "; ") + DRMHELPERS::FourCCToString(format) + ": " +
             (!failed.empty()                   ? failed
              : taken == FP_OWN::Asked::REFUSED ? "the driver refused them (" + refusal + ")"
                                                : std::string("they could not be asked in a test "
                                                              "commit (the output is off, or not "
                                                              "atomic)"));
  }
  if (m_ownFailedKeys.insert(key + " none").second)
    CLog::LogF(LOGINFO,
               "3D output: a video of {} bits in the frame-packed mode: {}: it goes out at 8 bits, "
               "as before",
               depth,
               tried.empty() ? std::string("the plane takes no buffer of 10 bits")
                             : "no buffer of 10 bits was taken (" + tried + ")");
  return false;
#else
  return false;
#endif
}

void CWinSystemGbmEGLContext::FramePackedOwnStart(struct gbm_bo* window)
{
  // (every other mode, and every other driver: nothing, not even a test)
  if (!m_DRM || !m_DRM->FramePackedByOffsets())
    return;
#if defined(HAS_GLES)
  // Hades (1.3): a video of more than 8 bits, in Kodi's own buffers of 10 bits first
  if (FramePackedDeepStart(window))
    return;
  std::string why;
  const FP_OWN::Asked asked = FP_OWN::AskedOf(m_DRM->TestFramePacked(window, why));
  if (!FP_OWN::MakeOwn(m_DRM->FramePackedByOffsets(), m_renderableType != EGL_OPENGL_BIT, asked))
  {
    if (asked == FP_OWN::Asked::TAKEN)
      CLog::LogF(LOGINFO,
                 "3D output: the driver takes the window's buffer in the frame-packed mode "
                 "(a test commit): the frame goes out in it");
    else if (asked == FP_OWN::Asked::REFUSED)
      CLog::LogF(LOGWARNING,
                 "3D output: the driver refused the window's buffer in a test commit of the "
                 "frame-packed mode ({}); Kodi's own buffers are made only with OpenGL ES: the "
                 "frame goes out in the window's buffer",
                 why);
    else
      CLog::LogF(LOGINFO, "3D output: the window's buffer of the frame-packed mode could not be "
                          "asked in a test commit (the output is off, or not atomic): the frame "
                          "goes out in it");
    return;
  }

  CDRMPlane* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  const STEREO::Mode mode = m_DRM->GetSelectedStereoMode();
  const uint32_t format = gbm_bo_get_format(window);
  const int width = static_cast<int>(gbm_bo_get_width(window));
  const int height = static_cast<int>(gbm_bo_get_height(window));
  std::string failed;
  std::shared_ptr<COwnScanout> own;

  // Each buffer as nvidia-drm asks a frame-packed one to be, and taken in a test of the mode
  const auto ask =
      [this](std::shared_ptr<COwnScanout>& buffers, std::string& wrongOnes, std::string& refusal)
  {
    FP_OWN::Asked taken = FP_OWN::Asked::NOT_ASKED;
    if (!buffers)
      return taken;
    taken = FP_OWN::Asked::TAKEN;
    for (unsigned int i = 0; i < COwnScanout::BUFFERS && taken == FP_OWN::Asked::TAKEN; ++i)
    {
      std::string wrong;
      if (!m_DRM->FramePackedBufferUsable(buffers->BufferAt(i), wrong))
      {
        wrongOnes =
            "a buffer that Kodi made is not one that the driver takes for frame packing: " + wrong;
        buffers.reset();
        return FP_OWN::Asked::NOT_ASKED;
      }
      taken = FP_OWN::AskedOf(m_DRM->TestFramePacked(buffers->BufferAt(i), refusal));
    }
    return taken;
  };

  // Hades (1.2.3): first the buffers that the GPU draws into on NVIDIA, block-linear ones of GBM,
  // each eye on a block row of its own (FramePackedOwn.h, EyesFirst(); OwnScanout.h, GBM_EYES):
  // nothing is read back. Where they cannot be made or are refused, the linear ones as before.
  std::string eyesWhat;
  std::string ownWhy;
  FP_OWN::Asked ownAsked = FP_OWN::Asked::NOT_ASKED;
  if (plane && m_GBM && FP_OWN::HoldsFrame(mode, width, height))
  {
    std::string eyesFailed, eyesWhy;
    auto eyes = COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width,
                                    height, format, PlaneModifiersOf(format), true, false,
                                    eyesFailed, COwnScanout::Memory::GBM_EYES, -1, &mode);
    const FP_OWN::Asked eyesAsked = ask(eyes, eyesFailed, eyesWhy);
    if (FP_OWN::EyesTaken(eyes != nullptr, eyesAsked))
    {
      own = eyes;
      ownAsked = eyesAsked;
    }
    else
      eyesWhat = !eyesFailed.empty() ? "the block-linear ones could not be made: " + eyesFailed
                 : eyesAsked == FP_OWN::Asked::REFUSED
                     ? "the driver refused the block-linear ones (" + eyesWhy + ")"
                     : std::string("the block-linear ones could not be asked in a test commit");
  }

  // (the block-linear ones taken: nothing else is made)
  if (!own)
  {
    if (!plane || !m_GBM)
      failed = "there is no plane or GBM device";
    else if (!FP_OWN::HoldsFrame(mode, width, height))
      failed = StringUtils::Format(
          "the window's buffer of {}x{} does not hold the frame of the mode", width, height);
    else
      // (the size and format of the window's buffer: as wide as the second eye needs,
      // CDRMUtils::FramePackedBufferDemands(), and of 8 bits, CreateNewWindow())
      own = COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width,
                                height, format, {DRM_FORMAT_MOD_LINEAR}, true, true, failed);
    ownAsked = ask(own, failed, ownWhy);
  }

  // Hades: where GBM's own buffers could not be made (NVIDIA's GBM refuses a linear buffer for
  // scanout and rendering) or were refused, the driver's dumb buffers, which nvidia-drm makes in
  // video memory, pitch linear, for scanout (FramePackedOwn.h, TryDumb(); OwnScanout.h)
  std::string gbmWhat;
  if (plane && m_GBM && FP_OWN::HoldsFrame(mode, width, height) &&
      FP_OWN::TryDumb(own != nullptr, ownAsked))
  {
    gbmWhat = !failed.empty() ? "GBM's could not be made: " + failed
                              : "the driver refused GBM's too (" + ownWhy + ")";
    // (GBM's, of video memory where they were made, given back before the others are made)
    own.reset();
    failed.clear();
    ownWhy.clear();
    own = COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width, height,
                              format, {DRM_FORMAT_MOD_LINEAR}, true, true, failed,
                              COwnScanout::Memory::DUMB, m_DRM->GetFileDescriptor());
    ownAsked = ask(own, failed, ownWhy);
  }

  const FP_OWN::Verdict verdict = FP_OWN::Decide(asked, own != nullptr, ownAsked);
  if (verdict.use != FP_OWN::Use::OWN)
  {
    std::string what;
    if (!failed.empty())
      what = "Kodi's own buffers could not be made: " + failed;
    else if (ownAsked == FP_OWN::Asked::REFUSED)
      what = "the driver refused Kodi's own buffer too (" + ownWhy + ")";
    else
      what = "Kodi's own buffers could not be asked in a test commit";
    if (!gbmWhat.empty())
      what = "of Kodi's own buffers, " + gbmWhat + "; of the driver's dumb buffers, " + what;
    if (!eyesWhat.empty())
      what = "of Kodi's own buffers, " + eyesWhat + "; " + what;
    CLog::LogF(LOGWARNING,
               "3D output: the driver refused the window's buffer in a test commit of the "
               "frame-packed mode ({}); {}: {}. The frame goes out in the window's buffer; where "
               "the driver refuses the mode, the 3D layout that comes next is taken",
               why, what, FP_OWN::CauseText(verdict.cause));
    return;
  }

  // In place of the window's buffers, which stay, unswapped, for the next mode
  if (!FramePackedOwnUse(own))
    return;
  const auto rows = FP_OWN::RowsOf(mode);
  const bool dumb = own->MemoryKind() == COwnScanout::Memory::DUMB;
  const bool eyes = own->MemoryKind() == COwnScanout::Memory::GBM_EYES;
  if (eyes)
  {
    // (Hades, 1.2.3: the GPU draws the frame-packed frame itself; nothing is read back)
    const COwnScanout::EyeRows& at = own->Eyes();
    CLog::LogF(LOGINFO,
               "3D output: the driver refused the window's buffer in a test commit of the "
               "frame-packed mode ({}) and takes Kodi's own: {}. The frame goes out in {} "
               "block-linear buffers that Kodi allocates itself in video memory, for scanout and "
               "rendering, each {}; the GPU draws the frame: drawn upright and put by the GPU, "
               "each eye flipped where the buffer holds it, when each frame is swapped, nothing "
               "read back (the plane of a frame-packed mode takes no rotation): the left eye in "
               "lines 0-{} of the buffer, the right eye in lines {}-{} (lines {}-{} of the frame "
               "drawn), the lines between them never read; checked before use (8-bit values "
               "written and read back, both eyes put by the GPU and read back from each buffer, a "
               "test commit of the mode with each buffer)",
               why, FP_OWN::CauseText(verdict.cause), COwnScanout::BUFFERS,
               m_DRM->DescribeFramePackedBuffer(own->FirstBuffer()), at.eye - 1, at.bufferRight,
               at.bufferRight + at.eye - 1, at.frameRight, at.frameRight + at.eye - 1);
    return;
  }
  const std::string made =
      dumb ? "that the driver allocates as dumb buffers (video memory, for scanout; each with a "
             "framebuffer of its own, without GBM; of Kodi's own buffers, " +
                 (eyesWhat.empty() ? gbmWhat : eyesWhat + "; " + gbmWhat) + ")"
           : std::string("that Kodi allocates itself for scanout");
  const std::string how =
      own->CopiesOnCpu()
          ? "drawn upright, read back and copied from top to bottom by the processor into the "
            "buffer when each frame is swapped, the same bytes (the EGL of the driver cannot draw "
            "into them: " +
                own->CopyReason() + "; " +
                (own->CopiesInBands() ? "read back through pixel buffers, a band at a time"
                                      : "read back at once") +
                ")"
          : std::string(dumb ? "drawn upright and flipped from top to bottom by the GPU when each "
                               "frame is swapped (the EGL of the driver imports them; what the "
                               "GPU draws was read back by the processor where the display "
                               "engine reads it)"
                             : "drawn upright and flipped from top to bottom by the GPU when each "
                               "frame is swapped");
  CLog::LogF(LOGINFO,
             "3D output: the driver refused the window's buffer in a test commit of the "
             "frame-packed mode ({}) and takes Kodi's own: {}. The frame goes out in {} buffers "
             "{}, each {}; {} (the plane of a frame-packed mode takes no rotation): the left eye "
             "in lines {}-{}, black in {}-{}, the right eye in {}-{}; checked before use (8-bit "
             "values written and read back, a frame flipped or copied and read back, a test commit "
             "of the mode with each buffer)",
             why, FP_OWN::CauseText(verdict.cause), COwnScanout::BUFFERS, made,
             m_DRM->DescribeFramePackedBuffer(own->FirstBuffer()), how, rows ? rows->leftFirst : 0,
             rows ? rows->leftEnd - 1 : 0, rows ? rows->gapFirst : 0, rows ? rows->gapEnd - 1 : 0,
             rows ? rows->rightFirst : 0, rows ? rows->rightEnd - 1 : 0);
#endif
}

void CWinSystemGbmEGLContext::delete_CVaapiProxy::operator()(CVaapiProxy* p) const
{
  VaapiProxyDelete(p);
}

bool CWinSystemGbmEGLContext::BindTextureUploadContext()
{
  return m_eglContext.BindTextureUploadContext();
}

bool CWinSystemGbmEGLContext::UnbindTextureUploadContext()
{
  return m_eglContext.UnbindTextureUploadContext();
}

bool CWinSystemGbmEGLContext::HasContext()
{
  return m_eglContext.HasContext();
}

// Hades: the card "3D: frame packing" of Check this setup (FramePackingCheck.h). The frame-packed mode
// that the display declares, as the driver lists it, is asked in test commits with the buffers that
// a 3D video would go out in: one of the kind of the window's of a frame-packed mode (CreateNewWindow():
// 8 bits, and on nvidia-drm linear and as wide as the second eye needs), as GBM makes it, and on
// nvidia-drm Kodi's own dumb buffers too (FramePackedOwnStart(), COwnScanout, Memory::DUMB: made and
// checked as for a video, so that what the GPU can draw into them is known too). Nothing changes on
// the screen, and everything that is made goes at the end.
std::string CWinSystemGbmEGLContext::FramePackingCheck()
{
  using namespace FP_CHECK;
  CVariant answer(CVariant::VariantTypeObject);
  answer["result"] = "notasked";
  answer["declared"] = false;
  answer["mode"] = "";
  answer["driver"] = m_DRM ? m_DRM->DriverName() : std::string();
  answer["window"] = Name(Answer::NONE);
  answer["windowwhy"] = "";
  answer["own"] = Name(Answer::NONE);
  answer["ownwhy"] = "";
  answer["draw"] = "";
  answer["drawwhy"] = "";
  // (Hades, 1.2.3: the block-linear buffers that the GPU draws into, which buffers the frame would
  // go out in, and what the copy of the processor costs a frame where it copies)
  answer["eyes"] = Name(Answer::NONE);
  answer["eyeswhy"] = "";
  answer["buffers"] = "";
  answer["copyms"] = 0.0;
  // (Hades, 1.3: Kodi's own block-linear buffers of 10 bits, in which a video of more than 8 bits
  // goes out where the driver takes them, FramePackedDeepStart())
  answer["deep"] = Name(Answer::NONE);
  answer["deepformat"] = "";
  answer["deepwhy"] = "";
  const auto finish = [&answer]()
  {
    std::string text;
    CJSONVariantWriter::Write(answer, text, true);
    CLog::Log(LOGINFO, "3D output: the check of frame packing (Check this setup): {}", text);
    return text;
  };

  answer["declared"] = StereoEdid().present;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlaying())
  {
    answer["result"] = "busy";
    return finish();
  }
  if (!m_DRM || !m_GBM || !m_DRM->GetCrtc())
    return finish();

  const std::vector<drmModeModeInfo> infos = m_DRM->FramePackedModes();
  std::vector<STEREO::Mode> modes;
  for (const auto& info : infos)
  {
    STEREO::Mode mode;
    mode.clock = info.clock;
    mode.hdisplay = info.hdisplay;
    mode.hsyncStart = info.hsync_start;
    mode.hsyncEnd = info.hsync_end;
    mode.htotal = info.htotal;
    mode.hskew = info.hskew;
    mode.vdisplay = info.vdisplay;
    mode.vsyncStart = info.vsync_start;
    mode.vsyncEnd = info.vsync_end;
    mode.vtotal = info.vtotal;
    mode.vscan = info.vscan;
    mode.flags = info.flags;
    modes.push_back(mode);
  }
  const int chosen = ChooseMode(modes);
  if (chosen < 0)
  {
    answer["result"] = "nomode";
    return finish();
  }
  const drmModeModeInfo& info = infos[chosen];
  const STEREO::Mode& mode = modes[chosen];
  answer["mode"] = ModeName(mode);
  const bool nvidia = m_DRM->DriverName() == "nvidia-drm";
  const int height = STEREO::ScanoutHeight(mode);

  // The kind of the window's buffer (8 bits, the plane's modifiers; on nvidia-drm linear and wide)
  uint32_t format = static_cast<uint32_t>(m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID));
  if (FormatBits(format) > 8)
    format = DRM_FORMAT_ARGB8888;
  std::vector<uint64_t> modifiers;
  for (const auto& fmt : m_DRM->GetOutputFormats())
    if (fmt.drm == format && fmt.active)
      modifiers = fmt.modifiers;
  int width = mode.hdisplay;
  if (nvidia)
  {
    width = STEREO::FramePackedBufferWidth(mode, 4, STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
    modifiers = {DRM_FORMAT_MOD_LINEAR};
  }
  Answer window = Answer::NOT_MADE;
  {
    struct gbm_bo* bo = nullptr;
#if defined(HAS_GBM_MODIFIERS)
    if (!modifiers.empty())
      bo = gbm_bo_create_with_modifiers2(
          m_GBM->GetDevice().Get(), width, height, format, modifiers.data(),
          static_cast<unsigned int>(modifiers.size()), GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
#endif
    if (!bo && !nvidia)
      bo = gbm_bo_create(m_GBM->GetDevice().Get(), width, height, format,
                         GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    if (!bo)
      answer["windowwhy"] = StringUtils::Format("GBM could not make a buffer of {}x{} ({})", width,
                                                height, strerror(errno));
    else
    {
      std::string why;
      const std::optional<bool> taken = m_DRM->TestFramePackedMode(info, bo, why);
      window = !taken ? Answer::NOT_ASKED : *taken ? Answer::TAKEN : Answer::REFUSED;
      answer["windowwhy"] = why;
      // (its framebuffer goes with it: CDRMUtils::DrmFbGetFromBo())
      gbm_bo_destroy(bo);
    }
  }
  answer["window"] = Name(window);

  // Kodi's own buffers, on nvidia-drm, as FramePackedOwnStart() makes them for a video: (1.2.3)
  // the block-linear ones that the GPU draws into first, and where those are not taken, the dumb
  // ones (and if the GPU draws into those, or the processor copies each picture, and what that
  // costs here)
  Answer own = Answer::NONE;
#if defined(HAS_GLES)
  if (nvidia && m_renderableType != EGL_OPENGL_BIT)
  {
    const auto askEach =
        [this, &info](const std::shared_ptr<COwnScanout>& buffers, std::string& refusal)
    {
      Answer taken = Answer::TAKEN;
      for (unsigned int i = 0; i < COwnScanout::BUFFERS && taken == Answer::TAKEN; ++i)
      {
        std::string wrong;
        if (!m_DRM->FramePackedBufferUsable(buffers->BufferAt(i), wrong))
        {
          refusal = "a buffer that Kodi made is not one that the driver takes for frame packing: " +
                    wrong;
          return Answer::NOT_ASKED;
        }
        const std::optional<bool> answered =
            m_DRM->TestFramePackedMode(info, buffers->BufferAt(i), refusal);
        taken = !answered ? Answer::NOT_ASKED : *answered ? Answer::TAKEN : Answer::REFUSED;
      }
      return taken;
    };

    std::string eyesWhy;
    Answer eyes = Answer::NOT_MADE;
    {
      auto buffers = COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(),
                                         width, height, format, PlaneModifiersOf(format), true,
                                         false, eyesWhy, COwnScanout::Memory::GBM_EYES, -1, &mode);
      if (buffers)
        eyes = askEach(buffers, eyesWhy);
      // (black and never shown: they go here, as nothing holds them)
    }
    answer["eyes"] = Name(eyes);
    answer["eyeswhy"] = eyesWhy;
    // (1.3: of 10 bits, in the first format of 10 bits that the plane takes)
    {
      std::vector<uint32_t> active;
      for (const auto& fmt : m_DRM->GetOutputFormats())
        if (fmt.active)
          active.push_back(fmt.drm);
      const std::vector<uint32_t> deepFormats = FP_OWN::DeepEyesFormats(active);
      Answer deep = Answer::NOT_MADE;
      std::string deepWhy;
      if (deepFormats.empty())
        deepWhy = "the plane takes no format of 10 bits";
      else
      {
        answer["deepformat"] = DRMHELPERS::FourCCToString(deepFormats.front());
        auto buffers =
            COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width,
                                height, deepFormats.front(), PlaneModifiersOf(deepFormats.front()),
                                true, false, deepWhy, COwnScanout::Memory::GBM_EYES, -1, &mode);
        if (buffers)
          deep = askEach(buffers, deepWhy);
        // (black and never shown: they go here, as nothing holds them)
      }
      answer["deep"] = Name(deep);
      answer["deepwhy"] = deepWhy;
    }
    if (eyes == Answer::TAKEN)
    {
      own = Answer::TAKEN;
      answer["buffers"] = "blocklinear";
      answer["draw"] = "gpu";
    }
    else
    {
      std::string failed;
      auto buffers =
          COwnScanout::Create(m_GBM->GetDevice().Get(), m_eglContext.GetEGLDisplay(), width, height,
                              format, {DRM_FORMAT_MOD_LINEAR}, true, true, failed,
                              COwnScanout::Memory::DUMB, m_DRM->GetFileDescriptor());
      if (!buffers)
      {
        own = Answer::NOT_MADE;
        answer["ownwhy"] = failed;
      }
      else
      {
        std::string why;
        own = askEach(buffers, why);
        answer["ownwhy"] = why;
        answer["buffers"] = "dumb";
        answer["draw"] = buffers->CopiesOnCpu() ? "copy" : "gpu";
        answer["drawwhy"] = buffers->CopyReason();
        // (what the copy of a frame costs here, as a video would copy it: ten black frames into a
        // buffer that never goes out)
        double ms = 0.0;
        if (buffers->CopiesOnCpu() && buffers->MeasureCopy(10, ms))
          answer["copyms"] = std::round(ms * 100.0) / 100.0;
        // (black and never shown: they go here, as nothing holds them)
      }
    }
  }
#endif
  answer["own"] = Name(own);
  answer["result"] = Overall(window, own);
  return finish();
}
