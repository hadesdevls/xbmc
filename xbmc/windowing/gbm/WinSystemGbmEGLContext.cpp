/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbmEGLContext.h"

#include "OptionalsReg.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DRMHelpers.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <set>
#include <string>
#include <vector>

using namespace KODI::WINDOWING::GBM;
using namespace KODI::WINDOWING::LINUX;

namespace
{
//! Videos in a row for which a half-float output that keeps failing is tried, and how many
//! start without it before each further try
constexpr unsigned int FLOAT_OUTPUT_ATTEMPTS = 3;
constexpr unsigned int FLOAT_OUTPUT_WAIT = 7;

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
                         if (bitDepth > 8)
                           return format.bpp >= 10 && format.bpp <= bitDepth;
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
  return true;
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
  return IsFloatFormat(static_cast<uint32_t>(m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID)));
}

bool CWinSystemGbmEGLContext::OutputBufferDeep() const
{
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
  }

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
  CDVDFactoryCodec::ClearHWAccels();
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  m_eglContext.Destroy();

  return CWinSystemGbm::DestroyWindowSystem();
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
