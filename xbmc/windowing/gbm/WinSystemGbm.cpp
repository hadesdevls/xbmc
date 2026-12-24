/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbm.h"

#include "AviUnderscan.h" // (Hades)
#include "EdidReturn.h" // (Hades)
#include "HdrMoreBits.h" // (Hades)

#include "GBMDPMSSupport.h"
#include "ModeListRefresh.h"
#include "OptionalsReg.h"
#include "StereoLines.h" // (Hades)
#include "ServiceBroker.h"
#include "VideoSyncGbm.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "FileItem.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogTextViewer.h"
#include "dialogs/GUIDialogYesNo.h"
#include "dialogs/HadesPanelActions.h"
#include "drm/CtaTiming.h"
#include "drm/DRMAtomic.h"
#include "drm/DRMDisplayWatch.h"
#include "drm/DRMMonitorConfirm.h"
#include "drm/DRMWake.h"
#include "drm/DVBridgeLink.h"
#include "drm/DetectedProperty.h"
#include "drm/LibdrmKms.h"
#include "guilib/StereoOutputChoice.h"
#ifdef HAVE_DVBRIDGE
#include "DVEndOfStream.h"
#include "OutputCheckVerdict.h"
#include "OutputFormat.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "drm/DVBridgeRefused.h"
#include "drm/DVConverter.h"
#include "drm/DVTrial.h"
#include "drm/OutputHandover.h"
#include "settings/HadesProfiles.h"
#include "settings/HadesProfilesKodi.h"
#endif
#include "drm/DRMLegacy.h"
#include "drm/NvidiaDualMode.h"
#include "drm/OffScreenModeSetting.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "rendering/capture/CaptureTypes.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/HadesSafeSignalKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/DRMHelpers.h"
#include "utils/Digest.h"
#include "utils/DisplayIdentity.h"
#include "utils/DisplayInfo.h"
#include "utils/HDR10PlusVsif.h"
#include "utils/HDRUtils.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/LipSync.h"
#include "utils/Map.h"
#include "utils/SmallFile.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Mode48.h"
#include "windowing/Mode48Trial.h"
#include "windowing/gbm/DVPlusModeStart.h"
#include "windowing/gbm/HdmiVrrOff.h"
#ifdef HAVE_DVBRIDGE
#include "windowing/gbm/PictureByHand.h"
#include "windowing/gbm/measure/Session.h"
#endif
#include "windowing/gbm/RgbRange.h"
#include "windowing/gbm/drm/DRMCommittedMode.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string.h>
#include <thread>
#include <time.h>
#include <tuple>
#include <utility>

#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>

#ifndef HAVE_HDR_OUTPUT_METADATA
// HDR structs is copied from linux include/linux/hdmi.h
struct hdr_metadata_infoframe
{
  uint8_t eotf;
  uint8_t metadata_type;
  struct
  {
    uint16_t x, y;
  } display_primaries[3];
  struct
  {
    uint16_t x, y;
  } white_point;
  uint16_t max_display_mastering_luminance;
  uint16_t min_display_mastering_luminance;
  uint16_t max_cll;
  uint16_t max_fall;
};
struct hdr_output_metadata
{
  uint32_t metadata_type;
  union
  {
    struct hdr_metadata_infoframe hdmi_metadata_type1;
  };
};
#endif

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{

// These map to the definitions in the linux kernel
// drivers/gpu/drm/drm_connector.c

constexpr auto ColorimetryMap = make_map<KODI::UTILS::Colorimetry, std::string_view>({
    {KODI::UTILS::Colorimetry::DEFAULT, "Default"},
    {KODI::UTILS::Colorimetry::SMPTE_170M_YCC, "SMPTE_170M_YCC"},
    {KODI::UTILS::Colorimetry::BT709_YCC, "BT709_YCC"},
    {KODI::UTILS::Colorimetry::XVYCC_601, "XVYCC_601"},
    {KODI::UTILS::Colorimetry::XVYCC_709, "XVYCC_709"},
    {KODI::UTILS::Colorimetry::SYCC_601, "SYCC_601"},
    {KODI::UTILS::Colorimetry::OPYCC_601, "opYCC_601"},
    {KODI::UTILS::Colorimetry::OPRGB, "opRGB"},
    {KODI::UTILS::Colorimetry::BT2020_CYCC, "BT2020_CYCC"},
    {KODI::UTILS::Colorimetry::BT2020_RGB, "BT2020_RGB"},
    {KODI::UTILS::Colorimetry::BT2020_YCC, "BT2020_YCC"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_D65, "DCI-P3_RGB_D65"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_THEATER, "DCI-P3_RGB_Theater"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FIXED, "RGB_WIDE_FIXED"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FLOAT, "RGB_WIDE_FLOAT"},
    {KODI::UTILS::Colorimetry::BT601_YCC, "BT601_YCC"},
    {KODI::UTILS::Colorimetry::ST2113_RGB, "Default"},
    {KODI::UTILS::Colorimetry::ICTCP, "Default"},
});

// Hades: the output with Kodi's picture, for the CEC adapter of that output (UTILS::CDrivenOutput)
KODI::UTILS::DrivenOutput DrivenOutputOf(const KODI::WINDOWING::GBM::CDRMUtils* drm,
                                         KODI::WINDOWING::GBM::CDRMConnector* connector)
{
  KODI::UTILS::DrivenOutput output;
  if (drm && connector && connector->GetConnectorId())
  {
    output.node = drm->GetNode();
    output.connectorId = *connector->GetConnectorId();
    output.name = connector->GetName();
  }
  return output;
}
} // namespace

namespace
{
//! Hades (3.0): the settings of the picture by hand (PictureByHandKodi.h), which act on the picture that is on the screen
bool IsPictureByHand(std::string_view id)
{
  if (id == CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER)
    return true;
  constexpr std::string_view section = "videoscreen.hades";
  if (!id.starts_with(section))
    return false;
  id.remove_prefix(section.size());
  for (const std::string_view of : {"fine", "grey", "displaycolours", "map", "scenerise", "scenefall", "filmpeak", "curve",
                                    "sat", "hue", "raisedblack", "burntsubs"})
    if (id.starts_with(of))
      return true;
  return false;
}

//! Hades (3.0): those of the shape of the user's screen (ScreenShape.h)
bool IsScreenShape(std::string_view id)
{
  return id == CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE || id == CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESSCREENDV || id.starts_with("videoscreen.hadesedge");
}
} // namespace

CWinSystemGbm::CWinSystemGbm()
  : m_DRM(nullptr),
    m_GBM(std::make_unique<CGBMUtils>()),
    m_libinput(std::make_unique<CLibInputHandler>())
{
  m_dpms = std::make_shared<CGBMDPMSSupport>();
  m_libinput->Start();

  // registered for the lifetime of the object: applying the setting cycles the window system,
  // which would otherwise unregister the callback that is doing the applying
  // Hades: and the 3D LUTs of the display in use (DisplayLut.h), and underscanned in the AVI
  // InfoFrame of every picture (AviUnderscan.h)
  // (3.0) and what the settings say of a display, kept for each one (DisplayValues.h), and the picture by hand
  // (PictureByHand.h), which is seen as it is moved
  SettingsContainer watched{SETTING_VIDEOSCREEN_LIMITGUISIZE, CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR,
                                CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR,
                                CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYWAIT, AVI_UNDERSCAN::SETTING};
  for (const auto& entry : DISPLAY_VALUES::Entries())
    watched.insert(entry.setting);
  for (const std::string& id : KODI::SETTINGS::PROFILES::Settings())
    if (IsPictureByHand(id))
      watched.insert(id);
  watched.insert(CSettings::SETTING_VIDEOSCREEN_HADESCURVES);
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->RegisterCallback(this, watched);
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->RegisterSettingsHandler(
      this);
  ScreenShapeFollow();
}

CWinSystemGbm::~CWinSystemGbm()
{
  const auto manager = CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager();
  manager->UnregisterSettingsHandler(this);
  manager->UnregisterCallback(this);
}

void CWinSystemGbm::OnSettingsLoaded()
{
  // Hades: another profile brings the value of its own settings: that of the display in use is shown again
  {
    std::unique_lock lock(m_displayWaitsLock);
    m_displayWaitShown.clear();
  }
  DisplayWaitFollow();
  ScreenShapeFollow();
}

const std::string CWinSystemGbm::GetName()
{
  const auto* gui = m_DRM->GetGuiPlane();
  const auto* video = m_DRM->GetVideoPlane();

  std::string name = "gbm (";
  if (gui)
    name += DRMHELPERS::FourCCToString(gui->GetFormat());
  if (gui && video)
    name += " / ";
  if (video)
    name += DRMHELPERS::FourCCToString(video->GetFormat());
  name += ")";
  return name;
}

bool CWinSystemGbm::InitWindowSystem()
{
  const char* x11 = getenv("DISPLAY");
  const char* wayland = getenv("WAYLAND_DISPLAY");
  if (x11 || wayland)
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - not allowed to run GBM under a window manager",
              __FUNCTION__);
    return false;
  }

  // Hades: a monitor that this start takes, to be kept or not (DRMMonitorConfirm.h): the value of
  // the setting that the choice of the output uses, and what it leaves out, decided and noted down
  // before the output is chosen. Once in a run of Kodi, also where the start is tried again with
  // another device below.
  static const MONITOR_CONFIRM::Begin confirm = []
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto values = component ? component->GetSettings() : nullptr;
    return CDRMDisplayWatch::BeginMonitorConfirm(
        values ? values->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR) : OUTPUT_NAME_DEFAULT);
  }();
  if (confirm.active)
    CDRMUtils::SetStartChoice(confirm.use, confirm.exclude);

  m_DRM = std::make_shared<CDRMAtomic>();

  bool started = m_DRM->InitDrm();
  if (!started && CDRMUtils::ChosenAmongDevices())
  {
    // One of several graphics devices was chosen for its display (CDRMUtils::OpenDrm()) and
    // cannot be started: the first device that has a display is taken, as it was before that
    // choice existed. What that device cannot do either is found as it always was, below.
    CLog::Log(LOGWARNING,
              "CWinSystemGbm::{} - the graphics device chosen for its display cannot be started: "
              "the first one that has a display is used",
              __FUNCTION__);
    CDRMUtils::UseFirstDevice();
    m_DRM = std::make_shared<CDRMAtomic>();
    started = m_DRM->InitDrm();
  }

  // What a start that found no display saw of the outputs: where Kodi then shows itself on none,
  // a display that comes later is known by it to be one that was not there (CDRMDisplayWatch).
  DRMLook seenWithoutDisplay;

  if (!started)
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Atomic DRM", __FUNCTION__);
    seenWithoutDisplay = m_DRM->LookAtStart();
    m_DRM.reset();

    // Legacy DRM is only for drivers with no atomic modesetting support. An
    // atomic-capable driver that failed to init (e.g. no connector ready yet
    // at cold boot) must never be demoted to legacy; go headless instead.
    if (!CDRMAtomic::SupportsAtomicModesetting())
    {
      m_DRM = std::make_shared<CDRMLegacy>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Legacy DRM", __FUNCTION__);
        if (!m_DRM->LookAtStart().Empty())
          seenWithoutDisplay = m_DRM->LookAtStart();
        m_DRM.reset();
      }
    }

    if (!m_DRM)
    {
      m_DRM = std::make_shared<COffScreenModeSetting>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize off screen DRM",
                  __FUNCTION__);
        m_DRM.reset();
        return false;
      }
    }
  }

#ifdef HAVE_DVBRIDGE
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    COutputHandover::RepairAfterCrash(*drm);
#endif
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    ClearForeignOutputState(*drm);

  CDRMConnector* connector = m_DRM->GetConnector();
  // Hades: the driver of this output takes the choice of HDR in YCbCr 4:2:0 (SetHDR())
  m_hdrYCbCr420Choice = connector && connector->SupportsProperty(DVBRIDGE::LINK::HDR_YCBCR420);
  // Hades: ... and the depth of HDR on the link (SetHDR(), LinkDepth.h)
  m_hdrDepthChoice = connector && connector->SupportsProperty("NV_OUTPUT_BPC") &&
                     connector->GetRangePropertyLimits("max bpc");
  // Hades: ... and of SDR (LinkDepth.h)
  if (connector)
  {
    ReadLinkDepthOutput(*connector);
    ReadOutputFormat(*connector);
  }
  // Hades: ... and whether it can carry Dolby Vision through the converter of its board
  if (connector)
    ReadDVConverterOutput(*connector);
  // Hades: ... and which kernel option of the boot menus changes it (BootOptions.h)
  m_bootOptions.Register();
  if (connector)
    m_bootOptions.Read(*connector);
  // Hades: ... and of the RGB range (CRgbRange)
  ReadRgbRangeOutput();
  ReadContentTypeOutput();
  if (connector)
  {
    std::vector<uint8_t> edid = connector->GetEDID();
    if (!edid.empty())
    {
      m_info = UTILS::CDisplayInfo::Create(edid);
    }
    m_limitedInputPending = m_info && m_info->UhdLimitedToHdmi14();
    // Hades: the EDID that the resolutions are made with (what RefreshModes() compares with)
    m_modesEdid = edid;
#ifdef HAVE_DVBRIDGE
    m_displayEdid = edid;
    SetDVConverterDisplay(edid);
    m_dvInfo = m_info;
    m_dvDisplaySeen = m_info && m_info->SupportsDolbyVision();
#endif
    // Hades: ... and what it says of stereoscopic 3D (see m_stereoEdid)
    SetStereoEdid(edid);

    // Hades: who the display is, for the audio engine: the audio output of this display is the
    // one used while the user has chosen none (ActiveAE::INTERNAL::OutputOfTheDisplay())
    UTILS::DisplayIdentity driven = UTILS::IdentityOfEdid(edid);
    driven.model = EdidDisplayName(edid);
    driven.output = connector->GetName();
    UTILS::CDrivenDisplay::Set(driven);
    // (Hades: ... and the latencies it declares, for the lip sync with the sound on another
    // output: KODI::UTILS::ChooseLipSync())
    UTILS::CDrivenDisplayLatency::Set(UTILS::DeclaredLatencyOfEdid(edid));
    // (Hades: ... and which display it is, for "Try 48 Hz on this display": MODE48::CMode48)
    KODI::WINDOWING::MODE48::CMode48::SetDisplay(edid);
    // (Hades: ... and on which output, for the CEC adapter of that output)
    UTILS::CDrivenOutput::Set(DrivenOutputOf(m_DRM.get(), connector));
  }

  if (!m_GBM->CreateDevice(m_DRM->GetFileDescriptor()))
  {
    if (CDRMUtils::ChosenAmongDevices())
    {
      // (as above, when it is drawing with that device that cannot be set up: once more from
      // the start, with the first device that has a display)
      CLog::Log(LOGWARNING,
                "CWinSystemGbm::{} - the graphics device chosen for its display cannot draw: "
                "the first one that has a display is used",
                __FUNCTION__);
      CDRMUtils::UseFirstDevice();
      m_DRM.reset();
      // nothing that was read of the display of that device is kept: the first device may have
      // another display, or one whose EDID cannot be read
      m_info.reset();
      m_limitedInputPending = false;
      m_modesEdid.clear();
      SetStereoEdid({});
#ifdef HAVE_DVBRIDGE
      m_displayEdid.clear();
      m_dvInfo.reset();
      m_dvDisplaySeen = false;
#endif
      // This function and no override of it: the caller (InitWindowSystemEGL() of the class that
      // was started) goes on with EGL when this returns, once.
      return CWinSystemGbm::InitWindowSystem();
    }

    m_GBM.reset();
    m_DRM.reset();
    return false;
  }

  SetColorimetry(nullptr);
  SetHDR(nullptr);

  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  auto setting = settings->GetSetting(SETTING_VIDEOSCREEN_LIMITGUISIZE);
  if (setting)
    setting->SetVisible(true);

  // Hades: the colour range of Kodi's b4fd1ce in place of its boolean (CRgbRange)
  SetUpColourRangeSetting();

  SetHDR(nullptr);

  // From here on, a display that is connected later is followed. (Whether the display in use
  // takes Dolby Vision was read above: it is not read again for this.) On no output, what is
  // compared with a later look is what the start that looked for one saw.
  DRMOutput inUse = m_DRM->OutputInUse();
  inUse.dolbyVision = inUse.type == "HDMI-A" && !inUse.nonDesktop && m_info &&
                      m_info->SupportsStandardDolbyVision();
  const bool nowhere = inUse.name.empty() && m_DRM->LookAtStart().Empty();
  m_monitorSetting = settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);
  // (Hades: the value that Kodi shows itself with: what a change is noted down against)
  m_monitorWorking = confirm.active ? confirm.use : m_monitorSetting;
  // Hades: a display that the watch takes on this device moves Kodi while it runs: done by the
  // window system of then, on the application thread (none where Kodi has ended it)
  CDRMDisplayWatch::LiveMover moveLive = [](const std::string& output, bool asked, std::string& why)
  {
    auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    if (!gbm)
    {
      why = "there is no window system";
      return DRMLiveMove::NOT_NOW;
    }
    return gbm->MoveForDisplayWatch(output, asked, why);
  };
  m_displayWatch = std::make_unique<CDRMDisplayWatch>(
      inUse, m_DRM->GetNode(), m_monitorSetting,
      nowhere ? seenWithoutDisplay : m_DRM->LookAtStart(), confirm, std::move(moveLive));

  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - initialized DRM", __FUNCTION__);
  return CWinSystemBase::InitWindowSystem();
}

bool CWinSystemGbm::DestroyWindowSystem()
{
  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - deinitialized DRM", __FUNCTION__);

  m_displayWatch.reset();
  m_libinput.reset();
  m_bootOptions.Unregister();

  // Hades: an HDMI vendor InfoFrame that the driver has from the 3D output (nvidia-drm) does
  // not outlive Kodi. Left there, it is sent with whatever shows a picture next, and the next
  // Kodi finds the property taken until its first modeset has cleared it.
  ReleaseStereoInfoFrame();

  return true;
}

void CWinSystemGbm::UpdateResolutions()
{
  MakeResolutions(nullptr);
}

void CWinSystemGbm::MakeResolutions(const RESOLUTION_INFO* desktop)
{
  // (Hades: where the modes are read again while Kodi runs, the mode a start takes: RefreshModes())
  RESOLUTION_INFO current = desktop ? *desktop : m_DRM->GetCurrentMode();

  auto resolutions = m_DRM->GetModes();
  // Hades: the list is made here, whole, and replaces the one before in one step: other threads
  // may read it while Kodi runs (CDisplaySettings::ReplaceCustomResolutions(), which applies the
  // calibrations too). The desktop resolution is a copy of the last one that is the desktop mode.
  std::optional<size_t> desktopAt;
  if (resolutions.empty())
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(current);
    resolutions.push_back(current);
    desktopAt = 0;

    CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz", current.iWidth,
              current.iHeight, current.iScreenWidth, current.iScreenHeight,
              current.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", current.fRefreshRate);
  }
  else
  {
    for (size_t i = 0; i < resolutions.size(); ++i)
    {
      RESOLUTION_INFO& res = resolutions[i];
      CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(res);

      // (Hades: by the rule that a start takes the mode the console left by too:
      // MODELIST::StartsInConsoleMode())
      if (MODELIST::SameResolution(current, res))
        desktopAt = i;

      CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz", res.iWidth, res.iHeight,
                res.iScreenWidth, res.iScreenHeight,
                res.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", res.fRefreshRate);
    }
  }

  CDisplaySettings::GetInstance().ReplaceCustomResolutions(resolutions, desktopAt);

  // Ensure that scrubbed calibrations are always saved, otherwise would depend on calibration GUI
  CDisplaySettings::GetInstance().UpdateCalibrations();

  // Hades: whether the display says that it takes stereoscopic 3D: the driver lists a mode of
  // it with a 3D layout or, for a driver that lists none, its EDID has 3D in the HDMI vendor
  // block. The modes are kept as they are here, where the resolutions are made of them, for
  // the threads that ask (see m_stereoModes). The EDID is the one that Kodi has of the
  // display: it is not read again here, where the connector may know it by a number that the
  // kernel has since given to something else.
  bool stereoDisplay = false;
  {
    std::vector<STEREO::Mode> modes = m_DRM->GetStereoModes();
    std::unique_lock lock(m_infoLock);
    m_stereoModes = std::move(modes);
    stereoDisplay = STEREO::TakesStereo(m_stereoModes, m_stereoEdid);
    // (under the lock, as SetStereoEdid() stores it from the thread of the player)
    m_stereoDisplay = stereoDisplay;
  }
  CLog::Log(LOGINFO, "3D output: the display {} that it takes stereoscopic 3D",
            stereoDisplay ? "says" : "does not say");
  // Hades: ... or whether it shows two pictures side by side by itself (AR glasses in 3D)
  if (ShowsTwoPictures())
    CLog::Log(LOGINFO, "3D output: every mode of the display is a frame of two whole pictures side by "
                       "side: it shows one half to each eye, as AR glasses switched to 3D do. 3D "
                       "videos are read with both views where the setting for the two views is on "
                       "automatic, and the interface goes side by side where its setting lets it");
  // Hades: ... and at which sizes and rates the driver lists its 3D layouts (a layout that is not
  // listed at the size of Kodi's mode is not used at it: STEREO::Choose())
  if (stereoDisplay)
  {
    std::string declared;
    std::string edidDeclares;
    {
      std::unique_lock lock(m_infoLock);
      declared = STEREO::DeclaredLayouts(m_stereoModes);
      edidDeclares = STEREO::EdidLayouts(m_stereoEdid);
    }
    // (kept for the threads that ask: StereoIsTold())
    LookAtStereoInfoFrame();
    // (2160p at 24 to 30 Hz: STEREO::FormatNamed())
    const bool aviCtaVic = m_DRM->GetConnector() &&
                           m_DRM->GetConnector()->SupportsProperty(STEREO::NVIDIA_3D_AVI_CTA_VIC);
    const std::string at2160 =
        aviCtaVic ? "at 2160p at 24 to 30 Hz too: the driver names those modes by their CTA-861 "
                    "number next to it"
                  : "not at 2160p at 24 to 30 Hz, which the driver tells by a format number of "
                    "HDMI's own";
    CLog::Log(LOGINFO, "3D output: {}",
              declared.empty()
                  ? "the driver lists no mode with a 3D layout; the half layouts are told by the "
                    "HDMI vendor InfoFrame where the EDID declares them (" +
                        at2160 + "): it declares " +
                        (edidDeclares.empty() ? std::string("none") : edidDeclares)
                  : "the driver lists the 3D layouts of the display: " + declared);
  }
  // Hades: ... and where it does, on a DisplayPort output, what is behind it (DV_DUAL_MODE)
  if (const char* why = stereoDisplay ? StereoAdaptorReason() : nullptr)
    CLog::Log(LOGINFO, "3D output: no 3D mode on {}: {}", m_DRM->GetConnector()->GetName(), why);
}

// Hades: why a display that takes 3D gets no 3D mode on this output, where it is a DisplayPort one
// and what is behind it is the reason (DV_DUAL_MODE::WhyNoStereo()); nothing otherwise
const char* CWinSystemGbm::StereoAdaptorReason() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || connector->GetType() != "DP")
    return nullptr;
  {
    std::unique_lock lock(m_infoLock);
    if (!m_stereoDisplay)
      return nullptr;
  }
  const std::optional<uint64_t> nvidia =
      connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
          ? connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
          : std::nullopt;
  return DV_DUAL_MODE::WhyNoStereo(COutputHandover::DualModeVerdict(*connector), nvidia);
}

bool CWinSystemGbm::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  // Hades (3.0): a shape that no screen has is not kept
  if (setting && setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE)
    return KODI::WINDOWING::SCREEN_SHAPE::RatioValid(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
#ifdef HAVE_DVBRIDGE
  // Hades (3.0): a text of the picture by hand (PictureByHand.h) that cannot be read whole is not kept: whoever sent it is
  // told, and what was there stays
  const auto text = std::dynamic_pointer_cast<const CSettingString>(setting);
  if (!text || text->GetValue().empty())
    return true;
  const std::string& id = text->GetId();
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESFINESDR || id == CSettings::SETTING_VIDEOSCREEN_HADESFINEHDR)
    return BY_HAND::FineOf(text->GetValue()).has_value();
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS)
    return BY_HAND::ColoursOf(text->GetValue()).has_value();
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESCURVES)
    return BY_HAND::CurvesOf(text->GetValue()).has_value();
#endif
  return true;
}

void CWinSystemGbm::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  // Hades: underscanned in the AVI InfoFrame of every picture, as the setting now says: written to
  // nvidia-modeset and sent from a frame a moment later (CWinSystemGbmGLESContext::LookForAviUnderscan())
  if (setting && setting->GetId() == AVI_UNDERSCAN::SETTING)
  {
    m_aviUnderscanLook = true;
    return;
  }
  // Hades: a 3D LUT chosen in the settings is that of the display in use (DisplayLut.h); not while the settings are
  // set to the LUTs of another display (ShowDisplayLuts())
  if (setting && (setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR ||
                  setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR))
  {
    using KODI::WINDOWING::GBM::DISPLAY_LUT::Kind;
    const Kind kind =
        setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR ? Kind::SDR : Kind::HDR;
    const std::string path = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
    const std::string key = DisplayModeKey();
    std::unique_lock lock(m_displayLutsLock);
    if (m_displayLutsShowing || key.empty())
      return;
    ReadDisplayLuts();
    if (m_displayLuts.Remember(key, kind, path))
    {
      WriteDisplayLuts();
      CLog::Log(LOGINFO, "3D LUT: the LUT for {} of {}: {}", kind == Kind::SDR ? "SDR" : "HDR", key,
                path.empty() ? "none" : path);
    }
    m_displayLutsShown = key;
    return;
  }
  // Hades (3.0): what the settings say of the display is that of the display in use (DisplayValues.h), and the picture by
  // hand goes on the picture of now
  if (setting && (DISPLAY_VALUES::EntryOf(setting->GetId()) || IsPictureByHand(setting->GetId())))
  {
    NoteDisplayValue(setting);
    if (IsPictureByHand(setting->GetId()))
      PictureByHandChanged();
    if (IsScreenShape(setting->GetId()))
      ScreenShapeFollow();
    return;
  }
  // Hades: the wait chosen in the settings is that of the display in use, on its connection (DisplayWait.h); not
  // while the settings are set to that of another (ShowDisplayWait())
  if (setting && setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYWAIT)
  {
    const int seconds = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    const std::string key = DisplayWaitKey();
    std::unique_lock lock(m_displayWaitsLock);
    if (m_displayWaitShowing || key.empty())
      return;
    ReadDisplayWaits();
    m_displayWaitShown = key;
    if (DISPLAY_WAIT::SecondsOf(m_displayWaits, key) == seconds)
      return;
    m_displayWaits.Remember(key, std::to_string(seconds));
    WriteDisplayWaits();
    CLog::Log(LOGINFO, "Display wait: {} s after a change of mode, for {}", seconds, key);
    return;
  }
  if (!setting || setting->GetId() != SETTING_VIDEOSCREEN_LIMITGUISIZE)
    return;

  // post rather than call: this can run off the main thread (e.g. JSON-RPC), and it runs with the
  // settings lock held, which applying the mode needs on the main thread to write back
  // videoscreen.screenmode
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_limitGuiSizeCallback);
}

void CWinSystemGbm::ScreenShapeFollow()
{
  namespace SHAPE = KODI::WINDOWING::SCREEN_SHAPE;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto whole = [&](const char* id) { return settings->GetSetting(id) ? settings->GetInt(id) : 0; };
  const auto part = [&](const char* id) { return settings->GetSetting(id) ? settings->GetNumber(id) : 0.0; };
  const SHAPE::Shape shape = SHAPE::ShapeOf(whole(CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE),
                                            whole(CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT),
                                            part(CSettings::SETTING_VIDEOSCREEN_HADESEDGETOP),
                                            part(CSettings::SETTING_VIDEOSCREEN_HADESEDGEBOTTOM),
                                            part(CSettings::SETTING_VIDEOSCREEN_HADESEDGELEFT),
                                            part(CSettings::SETTING_VIDEOSCREEN_HADESEDGERIGHT),
                                            settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESSCREENDV) &&
                                                settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESSCREENDV));
  if (GetGfxContext().SetScreenShape(shape))
    // (post rather than call: this can run off the main thread, as for the limit of the interface below)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_screenShapeCallback);
}

void CWinSystemGbm::TellScreenShape(void* userptr)
{
  namespace SHAPE = KODI::WINDOWING::SCREEN_SHAPE;
  const CGraphicContext& gfx = static_cast<CWinSystemGbm*>(userptr)->GetGfxContext();
  const SHAPE::Shape shape = gfx.GetScreenShape();
  const RESOLUTION_INFO info = gfx.GetResInfo();
  if (shape.Any())
    CLog::Log(LOGINFO,
              "Screen shape: {}, {}, without {:.1f} % at the top, {:.1f} % at the bottom, {:.1f} % at the left and {:.1f} % "
              "at the right: all is drawn in {}x{} at {},{} of {}x{}, the menus {:.0f}x{:.0f}",
              shape.ratio ? StringUtils::Format("{:.2f}:1", shape.ratio / 100.0) : std::string("that of the frame"),
              shape.at == SHAPE::At::TOP      ? "at the top"
              : shape.at == SHAPE::At::BOTTOM ? "at the bottom"
                                              : "in the middle",
              shape.top / 10.0, shape.bottom / 10.0, shape.left / 10.0, shape.right / 10.0,
              info.Overscan.right - info.Overscan.left, info.Overscan.bottom - info.Overscan.top, info.Overscan.left,
              info.Overscan.top, info.iWidth, info.iHeight,
              static_cast<float>(info.Overscan.right - info.Overscan.left) - info.guiInsets.left - info.guiInsets.right,
              static_cast<float>(info.Overscan.bottom - info.Overscan.top) - info.guiInsets.top - info.guiInsets.bottom);
  else
    CLog::Log(LOGINFO, "Screen shape: that of the frame, whole");
  if (auto* gui = CServiceBroker::GetGUI())
  {
    gui->GetWindowManager().SendMessage(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_WINDOW_RESIZE);
    gui->GetWindowManager().MarkDirty();
  }
}

void CWinSystemGbm::ApplyLimitGuiSize(void* userptr)
{
  auto* winSystem = static_cast<CWinSystemGbm*>(userptr);

  // the limit is applied as the mode list is built, so the list has to be rebuilt and the
  // current mode re-applied for the GUI to be recreated at the new size
  CDisplaySettings& displaySettings = CDisplaySettings::GetInstance();
  const RESOLUTION_INFO desktop = displaySettings.GetResolutionInfo(RES_DESKTOP);
  winSystem->UpdateResolutions();

  // UpdateResolutions() makes the current mode the desktop mode, which during playback is the
  // mode chosen for the video rather than the one to return to when it stops
  for (size_t i = RES_CUSTOM; i < displaySettings.ResolutionInfoSize(); ++i)
  {
    const RESOLUTION_INFO& res = displaySettings.GetResolutionInfo(i);
    if (res.iScreenWidth == desktop.iScreenWidth && res.iScreenHeight == desktop.iScreenHeight &&
        res.fRefreshRate == desktop.fRefreshRate && res.dwFlags == desktop.dwFlags)
    {
      displaySettings.GetResolutionInfo(RES_DESKTOP) = res;
      break;
    }
  }

  CGraphicContext& gfx = winSystem->GetGfxContext();
  gfx.SetVideoResolution(gfx.GetVideoResolution(), true);
}

bool CWinSystemGbm::ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop)
{
  return true;
}

namespace
{
// Hades: CLOCK_BOOTTIME - CLOCK_MONOTONIC, the time the system slept since it started (-1: not
// known)
int64_t AsleepNs()
{
  timespec boot{};
  timespec mono{};
  if (clock_gettime(CLOCK_BOOTTIME, &boot) != 0 || clock_gettime(CLOCK_MONOTONIC, &mono) != 0)
    return -1;
  return (static_cast<int64_t>(boot.tv_sec) - mono.tv_sec) * 1000000000 +
         (static_cast<int64_t>(boot.tv_nsec) - mono.tv_nsec);
}
} // namespace

void CWinSystemGbm::LookForWake()
{
  const int64_t asleep = AsleepNs();
  if (asleep < 0)
    return;
  const int64_t slept = m_sleepWatch.Look(asleep);
  if (slept <= 0)
    return;
  CLog::Log(LOGINFO,
            "Wake: the system slept {:.1f} s, as the output sees before it presents the next frame "
            "(Kodi's own wake may come later, or not at all): the output is looked at now",
            static_cast<double>(slept) / 1e9);
  OnSystemWake();
}

void CWinSystemGbm::OnSystemWake()
{
#ifdef HAVE_DVBRIDGE
  // Hades: the menus in Dolby Vision end: the output is looked at as at a start, and they start again a
  // few seconds later (CDVMenus, ASLEEP)
  DVMenusStop("the system woke from a suspend");
  m_wokeAt = std::chrono::steady_clock::now();
#endif
  // Hades: (a wake handled here is not handled again by the output: LookForWake())
  if (const int64_t asleep = AsleepNs(); asleep >= 0)
    m_sleepWatch.Look(asleep);
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* crtc = drm ? drm->GetCrtc() : nullptr;
  if (!crtc)
    return;
  const auto active = crtc->ReadPropertyValue("ACTIVE");
  switch (DRMWAKE::AfterWake(drm->IsActive(), active))
  {
    case DRMWAKE::Output::OFF_BY_KODI:
      CLog::Log(LOGINFO, "Wake: the output was off before the suspend (Kodi had turned it off): it "
                         "is left off");
      return;
    case DRMWAKE::Output::UNKNOWN:
      CLog::Log(LOGWARNING,
                "Wake: the state of CRTC {} could not be read after the suspend: nothing is done",
                crtc->GetCrtcId());
      return;
    case DRMWAKE::Output::KEPT:
      CLog::Log(LOGINFO,
                "Wake: the kernel kept the output on through the suspend (CRTC {} is active): "
                "nothing to do",
                crtc->GetCrtcId());
      return;
    case DRMWAKE::Output::SET_AGAIN:
      break;
  }
  // The driver turned the output off to suspend and left the mode to its client: the next frame
  // sets the mode Kodi has (a modeset with the connector, the mode and ACTIVE), as at start
  CLog::Log(LOGINFO,
            "Wake: the kernel has the output off after the suspend (CRTC {} is not active) while "
            "Kodi had it on: the driver leaves the mode to its client (nvidia-drm turns every head "
            "off to suspend); the mode is set again with the next frame",
            crtc->GetCrtcId());
  drm->AllowModeset();
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

bool CWinSystemGbm::SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays)
{
  // (the output is being set up: the outputs are not looked at for a while, see VideoSeen())
  VideoSeen();

  // Notify other subsystems that we will change resolution (Hades: unless that was done for this
  // change already, before the output left native Dolby Vision with it)
  if (!std::exchange(m_displayLostSent, false))
    OnLostDevice();

  // Hades: whether this change of mode goes out with the head turned off and on (asked of the mode
  // on the screen, before res is selected)
  const bool fromScratch = ModeChangeRestarts(res);

  if (!m_DRM->SetMode(res))
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to set DRM mode", __FUNCTION__);
    return false;
  }

  // Hades: where the driver is told of a half 3D layout by the HDMI vendor InfoFrame
  // (nvidia-drm), it is given, or taken away, with the commit of this mode
  PrepareStereoInfoFrame(res);

  // Hades: ... and the depth of the link for what this mode will carry (LinkDepth.h), in its
  // commit: another mode sets the head again anyway
  if (const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    QueueLinkDepth(LinkContentOfMode(res), !drm->SelectedModeOnOutput(), "with the change of mode");

  struct gbm_bo* bo = nullptr;

  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
    if (!bo)
    {
      CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to lock front buffer", __FUNCTION__);
      return false;
    }
  }

  auto result = m_DRM->SetVideoMode(res, bo);
  // Hades: (legacy DRM) a mode that the driver refused did not show bo: CGBMSurface::GiveBackRefused()
  if (!result && bo)
    m_GBM->GetDevice().GetSurface().GiveBackRefused(bo);

  // Complete Kodi's queued native modeset before the next EGL buffer swap.
  // This existing GBM synchronization is required for ordinary HDR as well;
  // it does not set DV signaling or override Kodi's HDR/SDR policy.
  if (result && std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    // Hades: on a dual-mode DisplayPort connector that nvidia-drm drives as HDMI, with the head
    // turned off and on, so that the link starts from scratch in the new mode
    if (fromScratch)
      FlipModeFromScratch(res);
    else
      FlipPage(true, false, false);
  }

  // Hades: where a 3D mode was asked for, or the output was in one, what it is in now
  CheckStereoInfoFrame();
  CheckStereoOutput();

  StartDisplayReset();

  return result;
}

bool CWinSystemGbm::SetResolutionInPlace(RESOLUTION_INFO& res)
{
  RESOLUTION_IN_PLACE::Facts facts = ResolutionInPlaceFacts(res);
  AddResolutionInPlaceFacts(res, facts);
  if (!RESOLUTION_IN_PLACE::InPlace(facts))
    return false;

  // The mode of res is selected, as SetFullScreen() selects it first: its timing is the one on the
  // output, so nothing of it waits for a commit (IsSelectedModeCommitted() stays true)
  if (!m_DRM->SetMode(res))
    return false;
  CLog::Log(
      LOGINFO,
      "Display: {} is the mode on the screen already, in the same window, and nothing else of "
      "the output changes with it: the mode is not set again and the display is not lost for "
      "it",
      res.strMode);
  return true;
}

RESOLUTION_IN_PLACE::Facts CWinSystemGbm::ResolutionInPlaceFacts(const RESOLUTION_INFO& res)
{
  // What SetFullScreen() would do about the output for res, asked of what Kodi knows of it
  RESOLUTION_IN_PLACE::Facts facts;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const drmModeModeInfo* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  const drmModeModeInfo* mode = connector && index >= 0 && index < connector->GetModesCount()
                                    ? connector->GetModeForIndex(index)
                                    : nullptr;
  facts.atomic = drm && drm->IsActive();
  facts.sameWindow = res.iWidth == m_nWidth && res.iHeight == m_nHeight;
  facts.modeOfRes = mode != nullptr;
  facts.sameTiming =
      mode && selected && CCommittedMode<drmModeModeInfo>::SameTiming(*mode, *selected);
  facts.selectedCommitted = drm && drm->IsSelectedModeCommitted();
  // (what PrepareStereoInfoFrame(), CheckStereoInfoFrame() and CheckStereoOutput() do with the
  // commit of a mode, and a 3D way of drawing the eyes, now or with the next frame)
  auto& gfx = GetGfxContext();
  facts.stereo = (res.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) != 0 ||
                 (mode && STEREO::LayoutOf(mode->flags) != STEREO::Layout::NONE) ||
                 (selected && STEREO::LayoutOf(selected->flags) != STEREO::Layout::NONE) ||
                 gfx.GetStereoMode() != RenderStereoMode::OFF ||
                 gfx.GetNextStereoMode() != RenderStereoMode::OFF || StereoInfoFrameActsWith(res) ||
                 m_stereoInfoFramePending.IsValid() || m_stereoInfoFrameQueued ||
                 m_stereoLayout != STEREO::Layout::NONE || m_stereoRefusedFramePacking ||
                 m_stereoRefusedHalfModes || m_stereoRefusedInfoFrame;
  facts.nativeDV = NativeDVOutputInUse();
  // (the depth of the link for what the output carries goes with the commit of a mode:
  // QueueLinkDepth())
  facts.linkChanges = LinkContentOfMode(res) != CurrentLinkContent();
  // (the first commit on the output, where QueueLinkDepth() acts on it: on an output whose depth
  // Kodi neither manages nor puts back, m_linkNewOutput stays, and that commit has nothing to do)
  facts.firstCommit =
      m_linkNewOutput && (m_linkDepth.managed || m_linkDepth.defaultsToMaximum || m_maxBitsChoice);
#ifdef HAVE_DVBRIDGE
  facts.held = m_modeHold.Holding() != CModeChangeHold::Kind::NONE || m_modeHeldFrom ||
               m_modeAnnounce.Pending() != CHeldModeAnnouncement::Step::NONE;
#endif
  facts.lostSent = m_displayLostSent;
  facts.resetPending = m_dispReset;
  return facts;
}

// Hades: stereoscopic 3D over HDMI. While Kodi draws the two eyes of a picture one above the
// other or side by side, the display is given the mode that tells it of that layout, and shows
// 3D by itself. What is chosen, and the rules of it, are in drm/DRMStereo.h.
namespace
{
bool IsSplitStereoMode(RenderStereoMode mode)
{
  return mode == RenderStereoMode::SPLIT_HORIZONTAL || mode == RenderStereoMode::SPLIT_VERTICAL;
}

// Kodi's option of the whitelist (CResolutionUtils::FindResolutionFromWhitelist())
constexpr const char* SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE =
    "videoscreen.whitelistdoublerefreshrate";
} // namespace

bool CWinSystemGbm::SetStereoEdid(std::span<const uint8_t> edid)
{
  // (Hades: the display, for the depth of HDR10 that its modes are known to carry: HdrDepthKey())
  m_edidHash = KODI::WINDOWING::WholeMultipleEdidHash(edid.data(), edid.size());
  STEREO::Edid3D read = STEREO::Parse(edid);

  std::unique_lock lock(m_infoLock);
  m_stereoEdid = std::move(read);
  const bool takes = STEREO::TakesStereo(m_stereoModes, m_stereoEdid);
  return m_stereoDisplay.exchange(takes) != takes;
}

std::optional<uint64_t> CWinSystemGbm::HdrMaxBpc() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* connector = drm ? drm->GetConnector() : nullptr;
  if (settings && connector && m_maxBitsChoice)
    if (const auto limits = connector->GetRangePropertyLimits("max bpc"))
      if (const uint64_t chosen = OUTPUT_FORMAT::BitsWanted(
              settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMAXBPC), limits->first,
              limits->second))
        return chosen;
  if (!m_linkDepth.managed)
    return std::nullopt;
  return LinkDepthWanted(m_linkDepth, LinkContent::HDR,
                         settings && m_hdrDepthChoice
                             ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRDEPTH)
                             : 0);
}

KODI::WINDOWING::WholeMultipleDepthKey CWinSystemGbm::HdrDepthKey(uint32_t clock,
                                                                 uint32_t hdisplay,
                                                                 uint32_t vdisplay,
                                                                 uint32_t htotal,
                                                                 uint32_t vtotal,
                                                                 uint32_t flags) const
{
  KODI::WINDOWING::WholeMultipleDepthKey key;
  key.edid = m_edidHash;
  key.clock = clock;
  key.hdisplay = hdisplay;
  key.vdisplay = vdisplay;
  key.htotal = htotal;
  key.vtotal = vtotal;
  key.flags = flags & ~static_cast<uint32_t>(DRM_MODE_FLAG_3D_MASK);
  // (the settings that change what the driver chooses for HDR: SetHDR(), QueueLinkDepth())
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (settings)
  {
    key.hdr420 = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR420);
    key.hdrDepth =
        m_hdrDepthChoice ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRDEPTH) : 0;
  }
  return key;
}

void CWinSystemGbm::RememberHdrDepth(const drmModeModeInfo& mode,
                                     unsigned int bpc,
                                     const char* how)
{
  const auto key =
      HdrDepthKey(mode.clock, mode.hdisplay, mode.vdisplay, mode.htotal, mode.vtotal, mode.flags);
  if (key.edid == 0)
    return;
  std::unique_lock lock(m_hdrDepthLock);
  m_hdrDepthMemory.Remember(key, bpc, how);
}

bool CWinSystemGbm::HdrDepthRemembered(const drmModeModeInfo& mode) const
{
  const auto key =
      HdrDepthKey(mode.clock, mode.hdisplay, mode.vdisplay, mode.htotal, mode.vtotal, mode.flags);
  std::unique_lock lock(m_hdrDepthLock);
  return m_hdrDepthMemory.Has(key);
}

KODI::WINDOWING::WholeMultipleDepthFact CWinSystemGbm::HdrDepthInMode(
    const RESOLUTION_INFO& info) const
{
  // The mode of the resolution: its place among the modes of the connector is its strId, as the
  // modes are kept for any thread (m_stereoModes)
  if (info.strId.empty())
    return {};
  const int index = std::atoi(info.strId.c_str());
  STEREO::Mode mode;
  {
    std::unique_lock lock(m_infoLock);
    if (index < 0 || static_cast<size_t>(index) >= m_stereoModes.size())
      return {};
    mode = m_stereoModes[static_cast<size_t>(index)];
  }
  if (mode.hdisplay != info.iScreenWidth || mode.vdisplay != info.iScreenHeight)
    return {};
  const auto key =
      HdrDepthKey(mode.clock, mode.hdisplay, mode.vdisplay, mode.htotal, mode.vtotal, mode.flags);
  std::unique_lock lock(m_hdrDepthLock);
  return m_hdrDepthMemory.Find(key);
}

bool CWinSystemGbm::GetStereoOffers(std::vector<STEREO::Offer>& offers,
                                    STEREO::Allowed& allowed,
                                    const char*& reason,
                                    bool drawing) const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADES3DOUTPUT) ||
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADES3DOUTPUT) == 0)
  {
    reason = "the setting for it is off";
    return false;
  }
  if (!m_DRM || !std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) || !m_DRM->GetConnector())
  {
    reason = "the output is not set by atomic modesetting";
    return false;
  }
  // (the state of the thread that draws: asked of it only)
  if (drawing && NativeDVOutputInUse())
  {
    reason = "native Dolby Vision output is in use";
    return false;
  }

  // The modes of the display and what its EDID says of 3D, as they are kept for any thread:
  // another thread does not read the connector, which the thread that sets modes reads again
  // (and replaces) when it finds the display disconnected.
  std::vector<STEREO::Mode> modes;
  STEREO::Edid3D edid;
  {
    std::unique_lock lock(m_infoLock);
    modes = m_stereoModes;
    edid = m_stereoEdid;
  }
  // A mode is set by its place in the list of the connector as that is now. Where it is no
  // longer the list that the resolutions were made of (the display was read again, and has
  // other modes), no place in it is taken for a 3D mode.
  if (drawing && modes != m_DRM->GetStereoModes())
  {
    reason = "the modes of the display are no longer those that the resolutions were made of";
    return false;
  }
  offers = STEREO::Offers(modes);
  allowed.framePacking = !m_stereoRefusedFramePacking;
  allowed.halfModes = !m_stereoRefusedHalfModes;
  allowed.infoFrame = !m_stereoRefusedInfoFrame;
  // Hades: a half layout at fewer lines (1080p from 2160p), told, where the display has none at the
  // size of Kodi's mode: at Automatic, not at "Automatic, keep 2160p" (STEREO::Allowed::fewerLines)
  allowed.fewerLines = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADES3DOUTPUT) !=
                       STEREO::OUTPUT_AUTOMATIC_KEEP_LINES;
  // With a whitelist of modes, a timing of another size than the one Kodi chose is taken only
  // where the whitelist has its 2D mode
  allowed.otherSize = !CResolutionUtils::HasWhitelist();
  // A 3D mode at twice the refresh rate shows each picture twice (STEREO::Choose()): while a
  // video plays, whose picture rate is known, and where Kodi's own choice of a mode for a video
  // would take a double refresh rate (always without a whitelist; with one, by its option)
  allowed.doubleRate =
      allowed.otherSize || settings->GetBool(SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE);
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlayingVideo())
    allowed.pictureRate = static_cast<double>(CServiceBroker::GetDataCacheCore().GetVideoFps());
  if (!allowed.otherSize)
    MarkWhitelisted(offers);

  // A driver that takes the HDMI vendor InfoFrame from its user (nvidia-drm) can tell the
  // display of a half layout in the 2D mode, for the timings that the display's EDID says it
  // takes in that layout, where the driver lists no mode for it. (Not looked up for the
  // question of another thread, which is about frame packing.)
  // (Hades: an HDMI connector, or a dual-mode DisplayPort one that the card drives as HDMI now,
  // NVIDIA_DUAL_MODE::DrivenAsHdmi(): nvidia-drm takes the vendor InfoFrame there too)
  const StereoInfoFrame infoFrame = drawing ? LookAtStereoInfoFrame() : StereoInfoFrame::NONE;
  // (in a mode that HDMI has a format number of its own for, 2160p at 24 to 30 Hz, only where
  // the driver names its format by its CTA-861 number next to the layout, STEREO::FormatNamed():
  // a 3D layout is told only with that number in the AVI InfoFrame, as the kernel does for a mode
  // with a 3D layout, drm_mode_hdmi_vic(). The commit leaves such a mode untold elsewhere as
  // well, NextInfoFrameStep(): driverTells.)
  if (infoFrame != StereoInfoFrame::NONE && allowed.infoFrame && edid.read)
    STEREO::AddInfoFrameOffers(offers, modes, edid, infoFrame == StereoInfoFrame::ALL_FORMATS);
  return true;
}

CWinSystemGbm::StereoInfoFrame CWinSystemGbm::LookAtStereoInfoFrame() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return StereoInfoFrame::NONE;
  std::optional<uint64_t> dualModeTmds;
  if (connector->GetType() == "DP" && connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
  {
    // (from the kernel, which writes it when it looks at the display: once after each such look,
    // CDetectedProperty, as the handover reads it)
    static CDetectedProperty kept;
    dualModeTmds = kept.Get(connector->GetId(), [connector]
                            { return connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY); });
  }
  StereoInfoFrame told = StereoInfoFrame::NONE;
  if (NVIDIA_DUAL_MODE::DrivenAsHdmi(connector->GetType(), dualModeTmds) &&
      connector->SupportsProperty("NV_HDMI_VSIF_METADATA"))
    told = connector->SupportsProperty(STEREO::NVIDIA_3D_AVI_CTA_VIC)
               ? StereoInfoFrame::ALL_FORMATS
               : StereoInfoFrame::NOT_2160P_30HZ;
  m_stereoInfoFrameTells = told;
  return told;
}

bool CWinSystemGbm::StereoIsTold(RESOLUTION res) const
{
  const RESOLUTION_INFO entry = CDisplaySettings::GetInstance().GetResolutionInfo(res);
  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  const char* reason = nullptr;
  if (entry.strId.empty() || !GetStereoOffers(offers, allowed, reason, false))
    return false;
  if (const StereoInfoFrame infoFrame = m_stereoInfoFrameTells;
      infoFrame != StereoInfoFrame::NONE && allowed.infoFrame)
  {
    std::unique_lock lock(m_infoLock);
    if (m_stereoEdid.read)
      STEREO::AddInfoFrameOffers(offers, m_stereoModes, m_stereoEdid,
                                 infoFrame == StereoInfoFrame::ALL_FORMATS);
  }
  return STEREO::Told(offers, std::atoi(entry.strId.c_str()), allowed);
}

void CWinSystemGbm::MarkWhitelisted(std::vector<STEREO::Offer>& offers)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return;
  for (const auto& listed : settings->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST))
  {
    const RESOLUTION_INFO info = CDisplaySettings::GetInstance().GetResolutionInfo(
        CDisplaySettings::GetInstance().GetResFromString(listed.asString()));
    if (info.strId.empty())
      continue;
    const int index = std::atoi(info.strId.c_str());
    for (STEREO::Offer& offer : offers)
    {
      if (offer.base == index)
        offer.whitelisted = true;
    }
  }
}

bool CWinSystemGbm::GetPlainOffers(std::vector<STEREO::Offer>& offers,
                                   STEREO::Allowed& allowed,
                                   bool drawing) const
{
  if (!m_DRM)
    return false;
  // (as GetStereoOffers() takes them, for any thread)
  std::vector<STEREO::Mode> modes;
  {
    std::unique_lock lock(m_infoLock);
    modes = m_stereoModes;
  }
  if (modes.empty() || (drawing && modes != m_DRM->GetStereoModes()))
    return false;
  offers = STEREO::Offers(modes);
  allowed = STEREO::Allowed{};
  allowed.otherSize = !CResolutionUtils::HasWhitelist();
  if (!allowed.otherSize)
    MarkWhitelisted(offers);
  return true;
}

bool CWinSystemGbm::ShowsTwoPictures()
{
  std::vector<KODI::GUILIB::STEREO_OUTPUT::FrameSize> sizes;
  bool takes = false;
  {
    std::unique_lock lock(m_infoLock);
    for (const STEREO::Mode& mode : m_stereoModes)
    {
      if (STEREO::LayoutOf(mode.flags) == STEREO::Layout::NONE)
        sizes.push_back({mode.hdisplay, mode.vdisplay});
    }
    takes = m_stereoDisplay;
  }
  return KODI::GUILIB::STEREO_OUTPUT::ShowsTwoPictures(sizes, takes);
}

bool CWinSystemGbm::SetStereoWholeEyes(bool asked)
{
  m_stereoWholeEyes = asked;
  if (!m_DRM)
    return false;
  // (a frame twice as wide has each eye whole, asked for or not: GetStereoOutputMode())
  const RESOLUTION_INFO entry =
      CDisplaySettings::GetInstance().GetResolutionInfo(GetGfxContext().GetVideoResolution());
  if (KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(entry.iScreenWidth, entry.iScreenHeight))
    return true;
  if (!asked)
    return false;
  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  return !entry.strId.empty() && GetPlainOffers(offers, allowed, false) &&
         STEREO::WholeEyesMode(offers, std::atoi(entry.strId.c_str()), allowed) >= 0;
}

bool CWinSystemGbm::InterlacedOutputMode(RESOLUTION res, RESOLUTION_INFO& info)
{
  if (!m_DRM)
    return false;
  const RESOLUTION_INFO entry = CDisplaySettings::GetInstance().GetResolutionInfo(res);
  if (entry.strId.empty())
    return false;
  const int base = std::atoi(entry.strId.c_str());
  const int preferred = m_DRM->GetPreferredModeIndex();
  RESOLUTION_INFO native;
  const bool named = preferred >= 0 && m_DRM->GetModeInfo(preferred, native);
  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  const int own = named && GetPlainOffers(offers, allowed, true)
                      ? STEREO::OwnSizeMode(offers, base, preferred, allowed)
                      : -1;
  if (own >= 0 && m_DRM->GetModeInfo(own, info))
  {
    info.strOutput = entry.strOutput;
    GetGfxContext().ResetOverscan(info);
    TellStereoOutput(StringUtils::Format(
        "interlaced: {} for {}, the display's own size, so that each line drawn is a line of its "
        "screen; a 2D mode with no 3D signal, the left eye on the first line and every other one",
        info.strMode, entry.strMode));
    return true;
  }
  if (!named)
    TellStereoOutput(StringUtils::Format(
        "interlaced in {}: the display names no preferred mode, which would be its own size; the "
        "mode stays. A display that scales the picture puts lines of both eyes into one",
        entry.strMode));
  else if (native.iScreenWidth == entry.iScreenWidth && native.iScreenHeight == entry.iScreenHeight)
    TellStereoOutput(StringUtils::Format("interlaced in {}, the display's own size: a 2D mode with "
                                         "no 3D signal, the left eye on the "
                                         "first line and every other one",
                                         entry.strMode));
  else
    TellStereoOutput(StringUtils::Format(
        "interlaced in {}: the display has no mode of its own size ({}x{}) at this refresh rate{}; "
        "the mode stays. A display that scales the picture puts lines of both eyes into one",
        entry.strMode, native.iScreenWidth, native.iScreenHeight,
        allowed.otherSize ? "" : " in the whitelist of modes"));
  return false;
}

bool CWinSystemGbm::GetStereoOutputMode(RESOLUTION res,
                                        RenderStereoMode mode,
                                        RESOLUTION_INFO& info)
{
  // Hades: interlaced, for a passive 3D display, goes out in a 2D mode (InterlacedOutputMode())
  if (mode == RenderStereoMode::INTERLACED)
    return InterlacedOutputMode(res, info);
  if (!IsSplitStereoMode(mode) || !m_DRM)
    return false;

  // The mode of the connector behind the resolution (CDRMUtils::GetModes() puts its index in
  // strId). A resolution without one is no mode of this output.
  const RESOLUTION_INFO entry = CDisplaySettings::GetInstance().GetResolutionInfo(res);
  if (!entry.strDoubledFrom.empty())
    TellStereoOutput(StringUtils::Format(
        "none for {}, the 48 Hz mode made for this video (\"Try 48 Hz on this display\"): the display "
        "announces no 3D there. The two halves go out as they are, each picture once, and the "
        "display is switched to 3D by hand",
        entry.strMode));
  if (entry.strId.empty())
    return false;
  const int base = std::atoi(entry.strId.c_str());

  // Hades: side by side in a frame twice as wide as a picture has each eye whole
  // (STEREO_OUTPUT::WholeEyesFrame()): it goes out as it is, a 2D mode with no 3D signal
  if (mode == RenderStereoMode::SPLIT_VERTICAL &&
      KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(entry.iScreenWidth, entry.iScreenHeight))
  {
    TellStereoOutput(StringUtils::Format(
        "side by side in {}, a frame twice as wide as a picture: each eye whole, {}x{}; a 2D mode "
        "with no 3D signal",
        entry.strMode, entry.iScreenWidth / 2, entry.iScreenHeight));
    return false;
  }
  // Hades: ... and where it is asked for (SetStereoWholeEyes()), in a mode twice as wide at the
  // refresh rate of the resolution where the display has one (STEREO::WholeEyesMode()); else side by
  // side (half), below
  if (mode == RenderStereoMode::SPLIT_VERTICAL && m_stereoWholeEyes)
  {
    std::vector<STEREO::Offer> plain;
    STEREO::Allowed plainAllowed;
    const int whole = GetPlainOffers(plain, plainAllowed, true)
                          ? STEREO::WholeEyesMode(plain, base, plainAllowed)
                          : -1;
    if (whole >= 0 && m_DRM->GetModeInfo(whole, info))
    {
      info.strOutput = entry.strOutput;
      GetGfxContext().ResetOverscan(info);
      TellStereoOutput(StringUtils::Format("side by side with each eye whole, as chosen: {} for "
                                           "{}, a 2D mode twice as wide with no 3D "
                                           "signal; each eye {}x{}",
                                           info.strMode, entry.strMode, info.iScreenWidth / 2,
                                           info.iScreenHeight));
      return true;
    }
    TellStereoOutput(StringUtils::Format(
        "side by side with each eye whole, as chosen: the display has no mode twice as wide as {} "
        "at "
        "this refresh rate{}, so it goes out as side by side",
        entry.strMode, plainAllowed.otherSize ? "" : " in the whitelist of modes"));
  }

  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  const char* reason = "its modes cannot be read";
  STEREO::Choice choice;
  if (GetStereoOffers(offers, allowed, reason, true))
  {
    choice = STEREO::Choose(offers, base, ArrangementToChoose(mode), allowed);
    if (choice.layout == STEREO::Layout::NONE)
    {
      reason = allowed.framePacking && allowed.halfModes && allowed.infoFrame
                   ? "the display has no 3D mode for it at this refresh rate"
                   : "the driver did not take what the display has for it";
      // Hades: ... where the display has it at fewer lines, the setting keeps the lines
      // (STEREO::Allowed::fewerLines)
      STEREO::Allowed fewer = allowed;
      fewer.fewerLines = true;
      if (!allowed.fewerLines &&
          STEREO::Choose(offers, base, ArrangementToChoose(mode), fewer).layout !=
              STEREO::Layout::NONE)
        reason = "the display takes this 3D layout at this refresh rate only at fewer lines, and "
                 "\"Switch the display to 3D (HDMI)\" is \"Automatic, keep 2160p\" (at "
                 "\"Automatic\" it goes out there, told, and the display switches to 3D by itself)";
      // Hades: ... or, on a DisplayPort output, what is behind it (issue 26: an active converter)
      if (const char* adaptor = StereoAdaptorReason())
        reason = adaptor;
    }
    else
      reason = "its modes cannot be read";
  }

  // Told by the vendor InfoFrame in the mode of the resolution itself: the resolution is set
  // as it is, and the InfoFrame goes with it (PrepareStereoInfoFrame()).
  if (choice.infoFrame && choice.mode == base)
    return false;

  // what Kodi is told of the mode to set, and of the 2D mode whose timing that one has
  RESOLUTION_INFO chosen;
  RESOLUTION_INFO timing;
  if (choice.layout == STEREO::Layout::NONE || !m_DRM->GetModeInfo(choice.mode, chosen) ||
      !m_DRM->GetModeInfo(choice.base, timing))
  {
    TellStereoOutput(StringUtils::Format(
        "none for {}: {}. The two halves go out as they are, and the display is switched to 3D "
        "by hand",
        entry.strMode, reason));
    return false;
  }

  auto& gfx = GetGfxContext();
  if (choice.layout == STEREO::Layout::FRAME_PACKING)
  {
    // The frame of both eyes: its lines are those of the first eye, of the gap and of the
    // second eye (iHeight, with iBlanking for the gap), of which CGraphicContext makes an eye.
    info = chosen;
    // An eye is shown on as many lines as it is drawn on: what compares the lines of the
    // display with those that are drawn (the view modes of the video) is told of the lines
    // of the 2D timing.
    info.iScreenWidth = timing.iScreenWidth;
    info.iScreenHeight = timing.iScreenHeight;
    info.strMode = timing.strMode + ", 3D frame packing";
    info.strOutput = entry.strOutput;
    gfx.ResetOverscan(info);
    // Each eye is the picture of that 2D mode. Where it is the mode of the resolution, what
    // was calibrated for the resolution holds for each eye.
    if (choice.base == base && entry.iWidth == info.iWidth &&
        entry.iHeight * 2 + info.iBlanking == info.iHeight)
    {
      info.Overscan.left = entry.Overscan.left;
      info.Overscan.right = entry.Overscan.right;
      info.Overscan.top = entry.Overscan.top * 2;
      info.Overscan.bottom = entry.Overscan.bottom * 2 + info.iBlanking;
      info.iSubtitles = entry.iSubtitles * 2 + info.iBlanking;
      info.fPixelRatio = entry.fPixelRatio;
      info.guiInsets = entry.guiInsets;
    }
  }
  else if (choice.base == base)
  {
    // The frame of the resolution itself, sent in the mode that tells of its layout: drawn
    // and calibrated as the resolution is.
    info = entry;
    info.strId = chosen.strId;
  }
  else if (std::fabs(timing.fRefreshRate - entry.fRefreshRate) >= 0.01f &&
           timing.iScreenWidth == entry.iScreenWidth &&
           timing.iScreenHeight == entry.iScreenHeight && timing.dwFlags == entry.dwFlags)
  {
    // The frame of the resolution at twice its refresh rate, which has no 3D mode of its own:
    // each picture is shown twice (STEREO::Choose()). Sent in the mode that tells of its
    // layout, or with the vendor InfoFrame in that 2D mode; drawn and calibrated as the
    // resolution is.
    info = entry;
    info.strId = chosen.strId;
    info.fRefreshRate = chosen.fRefreshRate;
    info.strMode = timing.strMode;
  }
  else
  {
    // A mode of another size: the 3D mode of a half layout or, where the display is told by
    // the vendor InfoFrame, the 2D mode that it is told in.
    info = chosen;
    info.strOutput = entry.strOutput;
    gfx.ResetOverscan(info);
    // Hades: ... of fewer lines (STEREO::Allowed::fewerLines): said, with what each eye has and
    // what the setting would keep
    if (choice.layout != STEREO::Layout::FRAME_PACKING && timing.iScreenHeight < entry.iScreenHeight)
    {
      const bool sideBySide = choice.layout == STEREO::Layout::SIDE_BY_SIDE_HALF;
      TellStereoOutput(StringUtils::Format(
          "{} at {} for {}: the display takes this 3D layout only up to {} lines at this rate, so it "
          "goes out there, told, and the display switches to 3D by itself; each eye has {}x{} (at "
          "{}, {}x{}, the display switched to 3D by hand: \"Switch the display to 3D (HDMI)\", "
          "\"Automatic, keep 2160p\")",
          STEREO::LayoutName(choice.layout), timing.strMode, entry.strMode, timing.iScreenHeight,
          sideBySide ? timing.iScreenWidth / 2 : timing.iScreenWidth,
          sideBySide ? timing.iScreenHeight : timing.iScreenHeight / 2, entry.strMode,
          sideBySide ? entry.iScreenWidth / 2 : entry.iScreenWidth,
          sideBySide ? entry.iScreenHeight : entry.iScreenHeight / 2));
      // (... and asked, once, where it is not known: StereoLines.h)
      STEREO_LINES::GoesOut({sideBySide, timing.iScreenWidth, timing.iScreenHeight, entry.iScreenWidth,
                             entry.iScreenHeight},
                            m_edidHash);
    }
  }
  if (std::fabs(timing.fRefreshRate - entry.fRefreshRate) >= 0.01f)
    TellStereoOutput(StringUtils::Format(
        "{} at {}, twice the refresh rate of {}, which has no 3D mode: each picture is shown "
        "twice",
        STEREO::LayoutName(choice.layout), timing.strMode, entry.strMode));
  return true;
}

STEREO::Arrangement CWinSystemGbm::ArrangementToChoose(RenderStereoMode drawn) const
{
  return STEREO::ArrangementToChoose(drawn == RenderStereoMode::SPLIT_HORIZONTAL,
                                     m_stereoDrawnForFramePacking, m_stereoRefusedFramePacking);
}

RenderStereoMode CWinSystemGbm::GetStereoOutputArrangement(RenderStereoMode wanted, bool automatic)
{
  // (Hades: only side by side of the automatic mode; one that the user chose stays side by side)
  if (!KODI::GUILIB::STEREO_OUTPUT::MayDrawForFramePacking(wanted, automatic) || !m_DRM)
  {
    m_stereoDrawnForFramePacking = false; // (Hades: ArrangementToChoose())
    return wanted;
  }

  const RESOLUTION_INFO entry =
      CDisplaySettings::GetInstance().GetResolutionInfo(GetGfxContext().GetVideoResolution());
  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  const char* reason = nullptr;
  const bool packed =
      !entry.strId.empty() && GetStereoOffers(offers, allowed, reason, false) &&
      STEREO::PrefersTopAndBottom(offers, std::atoi(entry.strId.c_str()), allowed);
  m_stereoDrawnForFramePacking = packed; // (Hades: ArrangementToChoose())
  if (m_stereoArrangementTold.exchange(packed) != packed && packed)
    CLog::Log(LOGINFO,
              "3D output: the display takes frame packing for {}: the eyes are drawn one above "
              "the other, not side by side",
              entry.strMode);
  return packed ? RenderStereoMode::SPLIT_HORIZONTAL : wanted;
}

void CWinSystemGbm::TellStereoOutput(const std::string& status)
{
  if (status == m_stereoStatus)
    return;

  m_stereoStatus = status;
  CLog::Log(LOGINFO, "3D output: {}", status);
}

STEREO::Shown CWinSystemGbm::StereoOutputShown()
{
  const RenderStereoMode drawn = GetGfxContext().GetStereoMode();
  return STEREO::ShownOf(m_stereoLayout, m_stereoInfoFrameEnds ? STEREO::Layout::NONE
                                                               : m_stereoInfoFrameLayout,
                         IsSplitStereoMode(drawn), drawn == RenderStereoMode::SPLIT_HORIZONTAL);
}

void CWinSystemGbm::RefuseStereoOutput(std::atomic<bool>& refused,
                                       const char* what,
                                       const std::string& why)
{
  if (refused.exchange(true))
    return;

  CLog::Log(LOGINFO,
            "3D output: {} is not used: {}. What comes next in the choice is taken; it is tried "
            "again when the eyes are next drawn split",
            what, why);
  // The resolution is set once more, for what is chosen without it
  CServiceBroker::GetAppMessenger()->PostMsg(
      TMSG_SETVIDEORESOLUTION, static_cast<int>(GetGfxContext().GetVideoResolution()), 1);
}

bool CWinSystemGbm::RetryRefusedStereoOutput()
{
  std::string what;
  const auto again = [&what](std::atomic<bool>& refused, const char* name)
  {
    if (refused.exchange(false))
      what += (what.empty() ? "" : ", ") + std::string(name);
  };
  again(m_stereoRefusedFramePacking, "frame packing");
  again(m_stereoRefusedHalfModes, "the modes of a half layout");
  again(m_stereoRefusedInfoFrame, "the HDMI vendor InfoFrame of a half layout");
  if (what.empty())
    return false;
  CLog::Log(LOGINFO,
            "3D output: a 3D mode was chosen by the user: what the driver refused before for this "
            "video ({}) is tried again",
            what);
  return true;
}

bool CWinSystemGbm::StereoWindowFailed(const RESOLUTION_INFO& res,
                                       const char* why,
                                       RESOLUTION_INFO& plain)
{
  const STEREO::Layout layout = m_DRM ? m_DRM->GetModeLayout(res) : STEREO::Layout::NONE;
  if (layout == STEREO::Layout::NONE)
    return false;

  RefuseStereoOutput(layout == STEREO::Layout::FRAME_PACKING ? m_stereoRefusedFramePacking
                                                             : m_stereoRefusedHalfModes,
                     STEREO::LayoutName(layout), why);
  plain = CDisplaySettings::GetInstance().GetResolutionInfo(GetGfxContext().GetVideoResolution());
  return true;
}

STEREO::Layout CWinSystemGbm::InfoFrameLayoutFor(const RESOLUTION_INFO& res,
                                                 RenderStereoMode drawn,
                                                 bool split,
                                                 bool plain) const
{
  // (Hades: never side by side in a frame twice as wide, each eye whole: a 2D mode, which no half
  // layout tells, STEREO_OUTPUT::WholeEyesFrame())
  if (!split || !plain || res.strId.empty() ||
      (drawn == RenderStereoMode::SPLIT_VERTICAL &&
       KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(res.iScreenWidth, res.iScreenHeight)))
    return STEREO::Layout::NONE;

  std::vector<STEREO::Offer> offers;
  STEREO::Allowed allowed;
  const char* reason = nullptr;
  if (!GetStereoOffers(offers, allowed, reason, true))
    return STEREO::Layout::NONE;
  const int base = std::atoi(res.strId.c_str());
  const STEREO::Choice choice = STEREO::Choose(offers, base, ArrangementToChoose(drawn), allowed);
  return choice.infoFrame && choice.mode == base ? choice.layout : STEREO::Layout::NONE;
}

void CWinSystemGbm::PrepareStereoInfoFrame(const RESOLUTION_INFO& res)
{
  m_stereoInfoFrameQueued = false;
  auto& gfx = GetGfxContext();
  const RenderStereoMode drawn = gfx.GetStereoMode();
  // As where the 3D output of a resolution is asked for (CGraphicContext::UpdateStereoOutput()):
  // not while another way of drawing waits for the next frame, for which the resolution is set
  // once more. A display that is about to leave 3D is not told of a layout first.
  const bool split = IsSplitStereoMode(drawn) && gfx.GetNextStereoMode() == drawn;

  // Nothing here is for a mode that is set while the eyes are not drawn split and the driver
  // has no InfoFrame from here: every mode that is set without a 3D display. (Hades: but for the
  // mode that leaves a 3D layout's mode, frame packing: the display is told "no 3D" with it,
  // STEREO::NextInfoFrameStep())
  const bool leaving = m_stereoLayout != STEREO::Layout::NONE;
  if (!split && !m_stereoInfoFrame.IsValid() && !leaving)
    return;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = m_DRM->GetConnector();
  if (!drm || !connector ||
      (!split && !m_stereoInfoFrame.IsValid() &&
       !connector->SupportsProperty("NV_HDMI_VSIF_METADATA")))
    return;

  // What the driver had from here may be gone: native Dolby Vision output takes the place of
  // the one that says "no 3D", and leaves the property empty (COutputHandover::TakeOver()).
  if (m_stereoInfoFrame.IsValid() &&
      connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) != m_stereoInfoFrame.Get())
  {
    m_stereoInfoFrame = CDRMPropertyBlob();
    m_stereoInfoFrameLayout = STEREO::Layout::NONE;
    m_stereoInfoFrameEnds = false;
    if (!split)
      return;
  }

  // Never with a mode that has a 3D layout: the driver tells the display of that mode itself,
  // and what it is given here would be sent in place of what it tells.
  const STEREO::Mode mode = m_DRM->GetSelectedStereoMode();
  const bool plain =
      m_DRM->GetSelectedMode() && STEREO::LayoutOf(mode.flags) == STEREO::Layout::NONE;

  // Hades: nvidia-drm refuses a mode with a 3D layout while the connector holds a vendor InfoFrame
  // of anyone, which would take the place of the one it tells the display of that layout with
  // (nv_drm_crtc_atomic_check_frame_packed(), issue #33): Kodi's own 3D one, one that is not Kodi's
  // own (left there by a Dolby Vision output, or by a Kodi before this one) and HDR10+ metadata go
  // with this commit, by the decision that the tests of this mode take too
  // (CDRMAtomic::AddLayoutModeInfoFramesOff(), AskFramePacked()). (Kodi's own one is also taken
  // away by the step below, which keeps what the driver has from here.)
  if (!plain && m_DRM->GetSelectedMode())
  {
    const uint64_t held = connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0);
    const bool notOwn = STEREO::TakeAwayHeldInfoFrame(
        true, held, m_stereoInfoFrame.IsValid() ? m_stereoInfoFrame.Get() : 0);
    for (const std::string_view name : drm->AddLayoutModeInfoFramesOff(
             *m_DRM->GetSelectedMode(),
             [&drm](CDRMObject* object, const char* property, uint64_t value)
             { return drm->AddProperty(object, property, value); }))
    {
      if (name != STEREO::NVIDIA_VENDOR_INFOFRAMES[0])
        CLog::Log(LOGINFO, "3D output: the HDR10+ metadata that the driver holds ({}) are taken "
                           "away with the mode of a 3D layout: the driver tells the display of "
                           "that layout itself, and takes no other vendor InfoFrame in it",
                  name);
      else if (notOwn)
        CLog::Log(LOGINFO, "3D output: the HDMI vendor InfoFrame that the driver holds, which is "
                           "not Kodi's own 3D one, is taken away with the mode of a 3D layout: "
                           "the driver tells the display of that layout itself");
    }
  }
  const STEREO::Layout wanted = InfoFrameLayoutFor(res, drawn, split, plain);

  // What is done about it with this commit (STEREO::NextInfoFrameStep(), which has the rules).
  // The driver sends a vendor InfoFrame of its own, which one from here would be sent in place
  // of, for a mode with a 3D layout and for one that HDMI has a format number of its own for
  // (2160p at 24 to 30 Hz) where it does not name that format next to a layout from here
  // (STEREO::FormatNamed()).
  const bool driverTells = STEREO::DriverTells(
      mode, plain, connector->SupportsProperty(STEREO::NVIDIA_3D_AVI_CTA_VIC));
  // (Hades: a 2D mode after one of a 3D layout, which the driver told the display of itself)
  const bool leavesLayoutMode = leaving && plain;
  STEREO::InfoFrameStep step =
      STEREO::NextInfoFrameStep(m_stereoInfoFrameLayout, m_stereoInfoFrameEnds, wanted, driverTells,
                                m_stereoInfoFrameNoEnd, leavesLayoutMode);

  if (step == STEREO::InfoFrameStep::GIVE_LAYOUT)
  {
    const STEREO::InfoFramePayload payload = STEREO::HalfLayoutInfoFrame(wanted);
    CDRMPropertyBlob blob(drm->GetFileDescriptor(), payload.bytes.data(), payload.size);
    if (payload.size != 0 && blob.IsValid() &&
        drm->AddProperty(connector, "NV_HDMI_VSIF_METADATA", blob.Get()))
    {
      m_stereoInfoFramePending = std::move(blob);
      m_stereoInfoFrameAsked = wanted;
      m_stereoInfoFrameAskedEnds = false;
      m_stereoInfoFrameQueued = true;
      return;
    }

    RefuseStereoOutput(m_stereoRefusedInfoFrame, "the HDMI vendor InfoFrame of a half layout",
                       "it could not be made for the driver");
    // (what the driver has from here, if anything, as where no layout is wanted)
    step = STEREO::NextInfoFrameStep(m_stereoInfoFrameLayout, m_stereoInfoFrameEnds,
                                     STEREO::Layout::NONE, driverTells, m_stereoInfoFrameNoEnd,
                                     leavesLayoutMode);
  }

  if (step == STEREO::InfoFrameStep::GIVE_NO_LAYOUT)
  {
    if (leavesLayoutMode && STEREO::HalfLayoutInfoFrame(m_stereoInfoFrameLayout).size == 0)
      CLog::Log(LOGINFO, "3D output: the display is told \"no 3D\" (HDMI vendor InfoFrame) with "
                         "the 2D mode that follows a mode of a 3D layout, which the driver stops "
                         "telling it of");
    const STEREO::InfoFramePayload payload = STEREO::NoLayoutInfoFrame();
    CDRMPropertyBlob blob(drm->GetFileDescriptor(), payload.bytes.data(), payload.size);
    if (blob.IsValid() && drm->AddProperty(connector, "NV_HDMI_VSIF_METADATA", blob.Get()))
    {
      m_stereoInfoFramePending = std::move(blob);
      m_stereoInfoFrameAsked = STEREO::Layout::NONE;
      m_stereoInfoFrameAskedEnds = true;
      m_stereoInfoFrameQueued = true;
      return;
    }
    // (it could not be made: the one of the layout is taken away)
    step = STEREO::InfoFrameStep::TAKE_AWAY;
  }

  if (step == STEREO::InfoFrameStep::TAKE_AWAY &&
      drm->AddProperty(connector, "NV_HDMI_VSIF_METADATA", 0))
  {
    m_stereoInfoFramePending = CDRMPropertyBlob();
    m_stereoInfoFrameAsked = STEREO::Layout::NONE;
    m_stereoInfoFrameAskedEnds = false;
    m_stereoInfoFrameQueued = true;
  }
}

void CWinSystemGbm::ReleaseStereoInfoFrame()
{
  if (!m_stereoInfoFrame.IsValid())
    return;

  // (only while the driver still has it: native Dolby Vision output may have taken its place)
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (connector &&
      connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) == m_stereoInfoFrame.Get())
  {
    if (connector->SetProperty("NV_HDMI_VSIF_METADATA", 0))
      CLog::Log(LOGINFO, "3D output: the HDMI vendor InfoFrame that the driver had from Kodi is "
                         "taken away");
    else
      CLog::Log(LOGWARNING, "3D output: the HDMI vendor InfoFrame that the driver has from Kodi "
                            "could not be taken away; the next start clears it");
  }
  m_stereoInfoFrame = CDRMPropertyBlob();
  m_stereoInfoFrameLayout = STEREO::Layout::NONE;
  m_stereoInfoFrameEnds = false;
}

void CWinSystemGbm::DropEndedStereoInfoFrame()
{
  if (!m_stereoInfoFrameEnds || !m_stereoInfoFrame.IsValid())
    return;

  // (while the driver still has it; that it is gone is found out when the next mode is set)
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (connector &&
      connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) == m_stereoInfoFrame.Get())
    drm->AddProperty(connector, "NV_HDMI_VSIF_METADATA", 0);
}

void CWinSystemGbm::CheckStereoInfoFrame()
{
  if (!m_stereoInfoFrameQueued)
    return;
  m_stereoInfoFrameQueued = false;

  // What the driver took: the properties of a commit are kept when it is accepted
  // (CDRMAtomic::FinishRequest()), and those of the commit before it when it is not. So this
  // is what Kodi knows of the commits that the driver accepted, not something read from it.
  CDRMConnector* connector = m_DRM->GetConnector();
  const uint64_t has =
      connector ? connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) : 0;

  if (m_stereoInfoFramePending.IsValid())
  {
    // One was given: the one of a half layout, or the one that says "no 3D"
    const bool ends = m_stereoInfoFrameAskedEnds;
    if (has == m_stereoInfoFramePending.Get())
    {
      // (the one that the driver had before, if any, goes with this)
      m_stereoInfoFrame = std::move(m_stereoInfoFramePending);
      m_stereoInfoFrameLayout = m_stereoInfoFrameAsked;
      m_stereoInfoFrameEnds = ends;
      m_stereoInfoFrameTries = 0;
      if (ends)
      {
        TellStereoOutput("off: the display is told that the 3D layout ended (the HDMI vendor "
                         "InfoFrame says \"no 3D\")");
      }
      else
      {
        const RESOLUTION_INFO mode = m_DRM->GetCurrentMode();
        TellStereoOutput(StringUtils::Format(
            "{} with {}, told by the HDMI vendor InfoFrame in that 2D mode",
            STEREO::LayoutName(m_stereoInfoFrameLayout), mode.strMode));
      }
      return;
    }

    m_stereoInfoFramePending = CDRMPropertyBlob();
    if (!ends)
    {
      RefuseStereoOutput(m_stereoRefusedInfoFrame, "the HDMI vendor InfoFrame of a half layout",
                         "the driver did not take the commit with it");
      return;
    }

    // The one that says "no 3D" was not taken. It is not given again: the one of the half
    // layout, which the driver still has, is taken away instead (below, by setting the mode
    // again).
    m_stereoInfoFrameNoEnd = true;
    CLog::Log(LOGINFO,
              "3D output: the driver did not take the commit with the HDMI vendor InfoFrame "
              "that says \"no 3D\": the one of the half layout is taken away instead");
  }

  if (has == 0)
  {
    m_stereoInfoFrame = CDRMPropertyBlob();
    m_stereoInfoFrameLayout = STEREO::Layout::NONE;
    m_stereoInfoFrameEnds = false;
    m_stereoInfoFrameTries = 0;
    const drmModeModeInfo* mode = m_DRM->GetSelectedMode();
    if (!mode || STEREO::LayoutOf(mode->flags) == STEREO::Layout::NONE)
      TellStereoOutput("off: the display is no longer told of a 3D layout");
    return;
  }

  // The driver still has what it had. If that is the one that says "no 3D", it tells the
  // display nothing wrong: it is left until a mode is set again.
  if (m_stereoInfoFrameEnds)
    return;

  // It was to be taken away, and the driver still has the InfoFrame of a half layout: the
  // display would show a 2D picture as two eyes. The mode is set again, a few times.
  constexpr int TRIES = 3;
  if (m_stereoInfoFrameTries < TRIES)
  {
    ++m_stereoInfoFrameTries;
    CLog::Log(LOGWARNING,
              "3D output: the driver still sends the vendor InfoFrame of a half layout (it did "
              "not take the commit that takes it away): the mode is set again ({} of {})",
              m_stereoInfoFrameTries, TRIES);
    m_DRM->AllowModeset();
    CServiceBroker::GetAppMessenger()->PostMsg(
        TMSG_SETVIDEORESOLUTION, static_cast<int>(GetGfxContext().GetVideoResolution()), 1);
  }
}

void CWinSystemGbm::CheckStereoOutput()
{
  const drmModeModeInfo* mode = m_DRM->GetSelectedMode();
  const STEREO::Layout asked = mode ? STEREO::LayoutOf(mode->flags) : STEREO::Layout::NONE;
  const bool split = IsSplitStereoMode(GetGfxContext().GetStereoMode());

  // Nothing here is for a 2D mode that is set while the output is in no 3D mode, the eyes are
  // not drawn split and nothing was refused: every mode that is set without a 3D display.
  if (asked == STEREO::Layout::NONE && m_stereoLayout == STEREO::Layout::NONE && !split &&
      !m_stereoRefusedFramePacking && !m_stereoRefusedHalfModes && !m_stereoRefusedInfoFrame)
    return;

  // The eyes are drawn another way: what was refused may be tried when they are next split
  if (!split)
  {
    m_stereoRefusedFramePacking = false;
    m_stereoRefusedHalfModes = false;
    m_stereoRefusedInfoFrame = false;
  }

  if (asked == STEREO::Layout::NONE && m_stereoLayout == STEREO::Layout::NONE)
    return;

  // What the output is in, whatever became of the commit: where the driver does not take a
  // commit, CDRMAtomic commits what it committed last, and the mode stays the one before.
  // The mode is compared, not its layout alone: the one before may have the same layout
  // (frame packing at 24 Hz, where it was asked for at 23.976 Hz).
  STEREO::Mode output;
  const bool has = m_DRM->GetOutputMode(output);
  const STEREO::Layout shown = has ? STEREO::LayoutOf(output.flags) : STEREO::Layout::NONE;
  m_stereoLayout = shown;

  if (asked != STEREO::Layout::NONE &&
      !(has && STEREO::IsOutputMode(m_DRM->GetSelectedStereoMode(), output)))
  {
    RefuseStereoOutput(asked == STEREO::Layout::FRAME_PACKING ? m_stereoRefusedFramePacking
                                                              : m_stereoRefusedHalfModes,
                       STEREO::LayoutName(asked),
                       "the driver did not take its mode (the kernel log may say why)");
    return;
  }

  if (asked == STEREO::Layout::NONE && shown != STEREO::Layout::NONE)
  {
    // A 2D mode was set and the output stays in a 3D one: the display would show a 2D
    // picture as two eyes. The mode is set again, a few times.
    constexpr int TRIES = 3;
    if (m_stereoLeaveTries < TRIES)
    {
      ++m_stereoLeaveTries;
      CLog::Log(LOGWARNING,
                "3D output: the output is still in a {} mode after a 2D mode was set (the "
                "driver did not take the commit): the mode is set again ({} of {})",
                STEREO::LayoutName(shown), m_stereoLeaveTries, TRIES);
      m_DRM->AllowModeset();
      CServiceBroker::GetAppMessenger()->PostMsg(
          TMSG_SETVIDEORESOLUTION, static_cast<int>(GetGfxContext().GetVideoResolution()), 1);
    }
    return;
  }
  m_stereoLeaveTries = 0;

  if (shown == STEREO::Layout::NONE)
  {
    TellStereoOutput("off: the display is in a 2D mode again");
    return;
  }

  const bool interlaced = (mode->flags & DRM_MODE_FLAG_INTERLACE) != 0;
  const double rate = mode->htotal && mode->vtotal
                          ? mode->clock * 1000.0 / mode->htotal / mode->vtotal * (interlaced ? 2 : 1)
                          : 0.0;
  std::string status =
      StringUtils::Format("{} with {}x{}{} @ {:.3f} Hz", STEREO::LayoutName(shown), mode->hdisplay,
                          mode->vdisplay, interlaced ? "i" : "", rate);
  if (shown == STEREO::Layout::FRAME_PACKING)
    status += StringUtils::Format(" (a frame of {}x{}, {} lines between the eyes)", mode->hdisplay,
                                  mode->vdisplay + mode->vtotal, mode->vtotal - mode->vdisplay);
  TellStereoOutput(status);
}

bool CWinSystemGbm::SetStereoModeInPlace(RESOLUTION_INFO& res)
{
  // Hades: what SetFullScreen() would do about the output for res, asked of what Kodi knows of it:
  // where any of it has something to do (another mode or window, a 3D layout, the HDMI vendor
  // InfoFrame, a change of mode that waits), the resolution is set as any other (STEREO::InPlace())
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const drmModeModeInfo* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  const drmModeModeInfo* mode = connector && index >= 0 && index < connector->GetModesCount()
                                    ? connector->GetModeForIndex(index)
                                    : nullptr;
  // (a 48 Hz mode made for the video, "Try 48 Hz on this display", has no place among them: it is made
  // again, to be compared. Without it, the mode that the display is in was set once more each time
  // the eyes were drawn another way in it.)
  drmModeModeInfo made;
  if (!mode && selected && !res.strDoubledFrom.empty() && m_DRM->DoubledModeOf(res, made))
    mode = &made;
  auto& gfx = GetGfxContext();
  const RenderStereoMode drawn = gfx.GetStereoMode();
  const bool split = IsSplitStereoMode(drawn) && gfx.GetNextStereoMode() == drawn;

  STEREO::InPlaceFacts facts;
  facts.atomic = drm && drm->IsActive();
  facts.sameWindow = res.iWidth == m_nWidth && res.iHeight == m_nHeight;
  facts.modeOfRes = mode != nullptr;
  facts.sameMode =
      mode && selected && CCommittedMode<drmModeModeInfo>::SameTiming(*mode, *selected);
  facts.selectedCommitted = drm && drm->IsSelectedModeCommitted();
  facts.layoutMode = (selected && STEREO::LayoutOf(selected->flags) != STEREO::Layout::NONE) ||
                     (mode && STEREO::LayoutOf(mode->flags) != STEREO::Layout::NONE);
  facts.layoutShown = m_stereoLayout != STEREO::Layout::NONE;
  facts.infoFrameHeld =
      m_stereoInfoFrame.IsValid() || m_stereoInfoFramePending.IsValid() || m_stereoInfoFrameQueued;
  facts.infoFrameWanted =
      InfoFrameLayoutFor(res, drawn, split, !facts.layoutMode) != STEREO::Layout::NONE;
  facts.lostSent = m_displayLostSent;
#ifdef HAVE_DVBRIDGE
  facts.held = m_modeHold.Holding() != CModeChangeHold::Kind::NONE || m_modeHeldFrom ||
               m_modeAnnounce.Pending() != CHeldModeAnnouncement::Step::NONE;
#endif
  facts.outputBusy = NativeDVOutputInUse();
  if (!STEREO::InPlace(facts))
    return false;

  // What the output is in, as after a change of mode (what was refused may be tried again once the
  // eyes are drawn another way)
  CheckStereoOutput();
  CLog::Log(LOGINFO,
            "3D output: the eyes are drawn {} now, in {} as before: nothing of the output changes, "
            "so the mode is not set again and the display is not lost for it",
            drawn == RenderStereoMode::SPLIT_HORIZONTAL ? "one above the other"
            : drawn == RenderStereoMode::SPLIT_VERTICAL ? "side by side"
            : drawn == RenderStereoMode::INTERLACED     ? "one above the other, to be interlaced"
            : drawn == RenderStereoMode::OFF            ? "as one picture (2D)"
                                                        : "another way",
            res.strMode);
  return true;
}

#ifdef HAVE_DVBRIDGE
namespace
{
double ModeRate(const drmModeModeInfo& mode)
{
  return mode.htotal && mode.vtotal ? mode.clock * 1000.0 / mode.htotal / mode.vtotal : 0.0;
}

bool IsDVTransportMode(const drmModeModeInfo& mode, DVBRIDGE::Rasters rasters)
{
  // (nor a mode with a 3D layout: the display takes what it is given in one as two eyes)
  return DVBRIDGE::IsTransportMode(
      mode.hdisplay, mode.vdisplay, ModeRate(mode),
      (mode.flags &
       (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)) != 0,
      rasters);
}

// Hades: the one size that native output has now, or is asked about (DVBRIDGE::RasterSize)
DVBRIDGE::Rasters OnlyRaster(int width, int height)
{
  return DVBRIDGE::IsRaster1080(width, height) ? DVBRIDGE::Rasters::ONLY_1080
                                               : DVBRIDGE::Rasters::ONLY_2160;
}

bool DVModeInterlacedOr3D(const drmModeModeInfo& mode)
{
  return (mode.flags &
          (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)) != 0;
}

// Hades: what the modes of the output offer native output at a refresh rate (DVBRIDGE::
// TransportModesOf(): none on an HDMI 1.4 port, cable, adapter or TV input at a lower clock than
// 3840x2160 needs, or behind a DisplayPort dual-mode adapter of the first type; 24 to 30 Hz only on
// an HDMI port of 300 MHz, as on Intel graphics of display version 9). The modes are the driver's,
// which lists none that its link cannot carry; one that it carries only as YCbCr 4:2:0 is listed, and
// the kernel refuses the tunnel on it (see TransportModesOf()).
std::vector<DVBRIDGE::ModeTraits> DVModesOf(const CDRMConnector& connector)
{
  std::vector<DVBRIDGE::ModeTraits> modes;
  modes.reserve(connector.GetModesCount());
  for (int i = 0; i < connector.GetModesCount(); ++i)
  {
    const auto& mode = *connector.GetModeForIndex(i);
    modes.push_back({mode.hdisplay, mode.vdisplay, ModeRate(mode), DVModeInterlacedOr3D(mode)});
  }
  return modes;
}

DVBRIDGE::TransportModes OfferedDVTransportModes(const CDRMConnector& connector,
                                                 double refresh,
                                                 DVBRIDGE::Rasters rasters)
{
  return DVBRIDGE::TransportModesOf(DVModesOf(connector), refresh, rasters);
}

// Hades: ... and the refresh rates at which they offer it (DVBRIDGE::TransportRatesOf())
std::vector<double> OfferedDVTransportRates(const CDRMConnector& connector,
                                            DVBRIDGE::Rasters rasters)
{
  return DVBRIDGE::TransportRatesOf(DVModesOf(connector), rasters);
}

// The refresh rate is not adjusted to the video: the output keeps the current one.
bool RefreshRateFixed()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) ==
                         ADJUST_REFRESHRATE_OFF;
}

// Hades: the reason, for the log, of what of the display keeps native output away from it
// (DV_DISPLAY::Reason())
const char* DVDisplayReasonText(std::string_view code)
{
  if (code == "invalid")
    return "the display's Dolby Vision block is not read: it is in an EDID block that is not "
           "valid, or there are several different ones, or it is too short (see [display-info] "
           "above and the line on the EDID below)";
  if (code == "legacy")
    return "the display advertises Dolby Vision only with the older signalling, the HDMI 1.4b "
           "vendor InfoFrame (a version 0 block, the 15-byte version 1 block, or the 12-byte one "
           "with the low-latency field 0), which native output does not send";
  // Hades: Low-Latency would be there, and the user has not turned it on
  if (code == "lloff")
    return "the display offers Dolby Vision Low-Latency only (a TV input in its game mode), which "
           "is turned off in the settings (\"Dolby Vision for TVs in game mode (Low-Latency)\", "
           "System > Dolby Vision)";
  // Hades: no Dolby Vision block at all (DV_DISPLAY::Reason())
  if (code == "nodv")
    return "the display's EDID has no Dolby Vision block: this TV input offers no Dolby Vision (a "
           "TV may leave it out in an input mode of 4K120 or VRR; see the line on the EDID below)";
  if (code == "edidpart")
    return "the display's EDID was not read whole (it counts more blocks than were read, or a "
           "block repeats block 0) and has no Dolby Vision block in what was read: the block may "
           "be in the part that is missing (see the line on the EDID below)";
  return "the display does not advertise Dolby Vision Standard";
}
} // namespace

// Hades: whether the last check of the Dolby Vision output (hades-output-check) said that the card of
// this output changes the pixels of the tunnel, with this kernel and these parameters of its driver
// (OutputCheckVerdict.h); kodi.log says what the report holds for when that changes
bool CWinSystemGbm::OutputCheckNotExact(CDRMConnector& connector) const
{
  namespace OC = KODI::WINDOWING::GBM::OUTPUT_CHECK;
  struct stat st{};
  const bool there = stat(OC::RESULT_FILE, &st) == 0;
  const std::string key =
      there ? OC::CacheKey(static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL +
                               st.st_mtim.tv_nsec,
                           static_cast<long long>(st.st_size), connector.GetName())
            : std::string("none:") + connector.GetName();
  std::unique_lock lock(m_outputCheckLock);
  if (key == m_outputCheckKey)
    return m_outputCheckNotExact;
  std::optional<OC::Report> report;
  if (there)
    if (const auto text = OC::ReadFile(OC::RESULT_FILE))
      report = OC::Parse(*text);
  OC::Now now;
  now.driver = m_DRM ? std::string(m_DRM->DriverName()) : std::string();
  now.output = connector.GetName();
  if (report && report->result == "not-exact")
    now.system = OC::SystemNow();
  const OC::Verdict verdict =
      OC::Judge(report, now, [](const std::string& name) { return OC::ParameterNow(name); });
  m_outputCheckKey = key;
  m_outputCheckNotExact = verdict == OC::Verdict::NOT_EXACT;
  // (Hades: what a video that it keeps from native output says of it: TellOutputCheckRefusal())
  m_outputCheckNotice.clear();
  if (m_outputCheckNotExact && report)
  {
    char written[32] = "";
    struct tm utc{};
    const time_t at = st.st_mtim.tv_sec;
    if (gmtime_r(&at, &utc))
      strftime(written, sizeof(written), "%Y-%m-%d %H:%M:%S UTC", &utc);
    m_outputCheckNotice = OC::RefusalNotice(*report, written);
  }
  if (std::exchange(m_outputCheckTold, static_cast<int>(verdict)) != static_cast<int>(verdict) &&
      verdict != OC::Verdict::NONE && verdict != OC::Verdict::NOT_NOT_EXACT)
    CLog::Log(LOGINFO, "Output check: the last check of the Dolby Vision output ({}) {}",
              OC::RESULT_FILE, OC::Says(verdict));
  return m_outputCheckNotExact;
}

void CWinSystemGbm::TellOutputCheckRefusal()
{
  std::string notice;
  {
    std::unique_lock lock(m_outputCheckLock);
    if (m_outputCheckNotice.empty() || m_outputCheckKey == m_outputCheckRefusalTold)
      return;
    m_outputCheckRefusalTold = m_outputCheckKey;
    notice = m_outputCheckNotice;
  }
  // (the notification says what happens and where the check is made again, for the usual time; the
  // log says which report, when it was made, what it found and how it is cleared)
  CLog::Log(LOGINFO, "{}. The user is told so", notice);
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "Dolby Vision",
                                        CGUIUtils::GetHadesString(63820, 55820));
}

bool CWinSystemGbm::SupportsNativeDVOutput(bool anyMode, bool report) const
{
  const auto info = DVDisplayInfo();
  const char* reason = nullptr;
  const char* code = ""; // short form of the reason, for the player information
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  auto backend = COutputHandover::Driver::NONE;
  // (Hades: the code of the failure, where the driver said why it refused)
  std::string failedCode;
  // (Hades: a reason made for this output and its modes, as for "noratemode")
  std::string reasonText;
  // (Hades: the last check of the output is what keeps it away: TellOutputCheckRefusal())
  bool checkRefuses = false;
  // Hades: Dolby Vision Low-Latency, where the display offers no other and it is turned on; or the
  // HDMI 1.4b signalling, where the display asks for it and it is turned on
  const DV_DISPLAY::Signal signal = NativeDVSignal();
  const bool lowLatency = signal == DV_DISPLAY::Signal::LOW_LATENCY;
  const bool hdmi14b = signal == DV_DISPLAY::Signal::HDMI14B;
  // Hades: ... and the sizes that it may go out in: 3840x2160, unless the user turned 1920x1080 on
  // and saw it on this display
  const DVBRIDGE::Rasters rasters = DVRasters();
  // (Hades: the setting of the converter, latched with the others when a video starts, which
  // COutputHandover::DriverOf() follows)
  DVConverterUse();
  // Hades: the state of native output first; a failure not for the report (NativeStateOf())
  const DVBRIDGE::NativeState state =
      DVBRIDGE::NativeStateOf(DVTurnedOff(), m_dvDisabled, m_dvEdidUnread, report);
  if (state == DVBRIDGE::NativeState::SETTINGS)
  {
    // Hades: the user's own choice, before anything of the display
    code = "settings";
    reason = "turned off in the settings (\"Native Dolby Vision output\", System > Dolby "
             "Vision); Dolby Vision plays as on a display without it";
  }
  else if (state == DVBRIDGE::NativeState::FAILED)
  {
    failedCode = DVFailedCode();
    code = failedCode.c_str();
    reason = "disabled after a failure (see the DVBridge errors above); tried again with a later "
             "video";
  }
  else if (state == DVBRIDGE::NativeState::EDID)
  {
    code = "edid";
    reason = "the display's EDID could not be read when this video started";
  }
  // Hades: what of the display keeps it away (invalid, legacy, lloff, display)
  else if (const char* displayCode = DV_DISPLAY::Reason(info.get(), signal); *displayCode)
  {
    code = displayCode;
    reason = DVDisplayReasonText(displayCode);
  }
  else if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    code = "output";
    reason = "atomic modesetting is not in use";
  }
  else if (!connector || !connector->IsConnected() || DisplayDisconnected())
  {
    code = "output";
    reason = "no connected output";
  }
  else if ((backend = COutputHandover::DriverOf(*connector)) == COutputHandover::Driver::NONE &&
           connector->GetType() == "DP")
  {
    // Hades: a TV with Dolby Vision Standard on a connector that the driver calls DisplayPort is
    // behind a converter (an LSPCON on the board, as on many Intel desktops, or a DisplayPort or
    // USB-C adapter), or on a dual-mode port that the graphics card drives as HDMI itself: the
    // HDMI port of an HP ZBook 17 G6 is one (nvidia-drm names the connector after the port of the
    // card, and gives its HDMI properties, the vendor InfoFrame and "max bpc", to HDMI connectors
    // only). The tunnel is an HDMI one, and it is offered only where the driver has an HDMI
    // connector.
    // Hades: ... or the driver offers the tunnel through it (DVBRIDGE_DV_CONVERTER), and the
    // policy says why it does not: the setting is off, or the board is not on the list
    const auto offer = COutputHandover::ConverterOffer(*connector);
    // Hades: ... or (amdgpu) no passive dual-mode adaptor that says it is an HDMI one is behind it;
    // amdgpu has both properties since linux-9831, and the converter's reason is the one where a
    // converter is behind the port (DV_DUAL_MODE::WhyNotOffered())
    const auto dual = COutputHandover::DualModeOffer(*connector);
    const auto verdict = COutputHandover::ConverterVerdict(*connector);
    const auto why = DV_DUAL_MODE::WhyNotOffered(offer.applies, offer.code, offer.reason,
                                                 verdict && *verdict >= 1 && *verdict <= 3, dual);
    if (*why.code)
    {
      code = why.code;
      reason = why.reason;
    }
    // Hades: ... or (nvidia-drm) the card drives it as HDMI through a passive dual-mode adaptor
    // that does not identify itself as an HDMI one (NV_DUAL_MODE_ADAPTOR, NvidiaDualMode.h; the
    // code stays "converter", as for amdgpu's: the advice is an HDMI output)
    else if (const auto adaptor = COutputHandover::NvidiaAdaptorRefusal(*connector))
    {
      code = "converter";
      reasonText = NVIDIA_DUAL_MODE::AdaptorReason(*adaptor);
      reason = reasonText.c_str();
    }
    else
    {
      code = "converter";
      reason = "the display is on a connector that the driver calls DisplayPort (a converter or a "
               "dual-mode port on the board, or a DisplayPort or USB-C to HDMI adapter); native "
               "output needs one that it calls HDMI";
    }
  }
  else if (backend == COutputHandover::Driver::NONE)
  {
    code = "output";
    reason = "the output driver has no Dolby Vision backend";
    // Hades: amdgpu offers the tunnel on its DCN display cores, and by itself on DCE 11.2 (Polaris:
    // Radeon RX 400 and RX 500), where people have seen it work, unless a person turned it off; on
    // DCE 11.22 and 12 (Vega M, Vega, Radeon VII) only with "Dolby Vision on this Radeon" on, as
    // nobody has said yet how it goes there (BootOption.h; the reason code stays "output", which
    // the player information already names). (The driver as it was read when the device was opened,
    // and the option when the output was: this is asked with each picture of a Dolby Vision video.)
    if (m_DRM && m_DRM->DriverName() == "amdgpu")
      reason = !m_bootOptions.Offers(CSettings::SETTING_VIDEOSCREEN_HADESDVDCE)
                   ? "the amdgpu driver offers no Dolby Vision tunnel on this graphics chip (the "
                     "kernel log says why); Dolby Vision plays converted to HDR10"
               : m_bootOptions.ByItself()
                   ? "\"Dolby Vision on this Radeon\" was turned off (amdgpu.dvbridge_dce); Dolby "
                     "Vision plays converted to HDR10"
                   : "Dolby Vision is off by itself on this Radeon (Vega M, Vega, Radeon VII), as "
                     "nobody has said yet how it goes there: \"Dolby Vision on this Radeon\" turns "
                     "it on from the next start (amdgpu.dvbridge_dce); Dolby Vision plays converted "
                     "to HDR10";
  }
  // Hades: ... or the last check of the output found that this card changes the pixels of the
  // tunnel on this output (OutputCheckVerdict.h, RefusesNative(); the reason code stays "output", as
  // for the cards where the tunnel is not offered)
  else if (KODI::WINDOWING::GBM::OUTPUT_CHECK::RefusesNative(
               backend == COutputHandover::Driver::KMS_PROPERTIES &&
                   OutputCheckNotExact(*connector),
               backend == COutputHandover::Driver::KMS_PROPERTIES))
  {
    code = "output";
    checkRefuses = true;
    reason = "the last \"Check the Dolby Vision output\" found that this graphics card changes the "
             "pixels of the tunnel on this output, with this kernel and these parameters of its "
             "driver: a Dolby Vision display could not read its metadata, and Dolby Vision plays "
             "converted to HDR10. A new check after a change of the system decides again";
  }
  else if ((lowLatency || hdmi14b) &&
           DV_CONVERTER::Behind(COutputHandover::ConverterVerdict(*connector)))
  {
    // Hades: Low-Latency and the HDMI 1.4b signalling never go through a display converter: the
    // kernel refuses them there (DV_CONVERTER::Behind())
    code = "signalconverter";
    reason = lowLatency
                 ? "the display offers Dolby Vision Low-Latency only (a TV input in its game mode, "
                   "for one), and it is behind a DisplayPort to HDMI converter, through which the "
                   "kernel sends only the Standard form of Dolby Vision; an HDMI output of the "
                   "graphics card, or the TV input out of its game mode, takes Dolby Vision"
                 : "the display asks for the older Dolby Vision signalling, the HDMI 1.4b vendor "
                   "InfoFrame, and it is behind a DisplayPort to HDMI converter, through which the "
                   "kernel sends only the Standard form of Dolby Vision; an HDMI output of the "
                   "graphics card takes it";
  }
  else if (lowLatency && !COutputHandover::SupportsLowLatency(*connector))
  {
    // Hades: a kernel or NVIDIA module without Low-Latency over the tunnel
    code = "lldriver";
    reason = "the output driver cannot send Dolby Vision Low-Latency (it has no "
             "DVBRIDGE_DV_LOW_LATENCY_LAB or NV_HDMI_DV_LOW_LATENCY)";
  }
  else if (lowLatency && info &&
           DV_DISPLAY::LowLatencyWayOf(
               info->SupportsStandardDolbyVision(), true, true, DVLowLatencyAlways(), [this]
               { return DVLowLatencyTargetUsable(); }) == DV_DISPLAY::LowLatencyWay::NO_TARGET)
  {
    // Hades: a display of Low-Latency only (NativeDVLowLatencyOverStandard() takes Standard where
    // the display has it) whose target cannot be mapped to: no native output, and its Dolby Vision
    // plays as on a display without it. It was refused when its first picture came
    // ("low-latency-mapping"), and played as its base layer, without its enhancement layer.
    code = "lltarget";
    reason = "the display offers Dolby Vision Low-Latency only, and the target its Dolby Vision "
             "block gives for it cannot be used (the warning before says why); \"Low-Latency: peak "
             "and colours set here\" (System > Dolby Vision, expert level) sets one";
  }
  else if (hdmi14b && !COutputHandover::SupportsHdmi14b(*connector))
  {
    // Hades: a kernel or NVIDIA module without the HDMI 1.4b signalling of the tunnel (fail closed:
    // no other signal instead)
    code = "hdmi14bdriver";
    reason = "the display asks for the older Dolby Vision signalling, the HDMI 1.4b vendor "
             "InfoFrame, which is turned on in the settings, and the output driver cannot send it "
             "(it has no DVBRIDGE_DV_HDMI14B_LAB or NV_HDMI_DV_HDMI14B)";
  }
  else if (info->DolbyVisionTried() && !COutputHandover::SupportsUnread(*connector))
  {
    // Hades: its user saw Dolby Vision on this display from another output, or with another kernel
    code = "unread";
    reason = "the display's Dolby Vision block is of a version that is not known, and this output "
             "cannot send Dolby Vision to it: its driver has no DVBRIDGE_DV_UNREAD_LAB, or a "
             "DisplayPort to HDMI converter is behind it";
  }
  // (Hades: i915/xe take the Dolby Vision blocks of the rule of SupportsStandardDolbyVision() since
  // linux-9938, as amdgpu does: no more "driveredid" here for them. The code still comes from
  // the driver when it refuses for its EDID: DVBRIDGE::REFUSED::Code().)
  // (Hades: not for Low-Latency, whose AVI InfoFrame says YCbCr 4:2:2 in the limited range)
  // (Hades: on every backend: the AVI InfoFrame of the tunnel says full range RGB, which is not the
  // default range of its CTA modes, and CTA-861 lets a source say so only to a display with QS.
  // amdgpu and i915 refuse the tunnel there too since Linux 7.3 (drm_dvbridge_sink_takes() of
  // drm_dvbridge.h); NVIDIA's driver sends the default range to such a display.)
  else if (DV_DISPLAY::NeedsRangeSelection(signal) && !info->SupportsRGBQuantizationSelection())
  {
    code = "range";
    reason = "the display cannot select the RGB range (no VCDB with QS), which the full range RGB "
             "of the tunnel needs";
  }
  else if (!DV_DISPLAY::Takes2160p60(*info, signal) && mode &&
           DVBRIDGE::TransportRateNeeds2160p60(ModeRate(*mode)) &&
           (!anyMode || RefreshRateFixed()) &&
           // (Hades: at 1920x1080 the display takes every rate: where that is the mode in use, or
           // the output has one at this rate)
           !(rasters != DVBRIDGE::Rasters::ONLY_2160 &&
             (anyMode ? OfferedDVTransportModes(*connector, ModeRate(*mode),
                                                DVBRIDGE::Rasters::ONLY_1080) ==
                            DVBRIDGE::TransportModes::AT_RATE
                      : DVBRIDGE::IsRaster1080(mode->hdisplay, mode->vdisplay))))
  {
    // Also when the mode is another one for this reason (no 3840x2160 mode is chosen above 30 Hz
    // for such a display), and before a video when the refresh rate is not adjusted to it.
    code = "rate";
    reason = hdmi14b ? "the display takes Dolby Vision at 2160p up to 30 Hz only (its Dolby Vision "
                       "block does not advertise 2160p60)"
             : info->DolbyVisionTried()
                 ? "a display whose Dolby Vision block is not known is sent Dolby Vision at 2160p up "
                   "to 30 Hz only"
                     : "the display takes Dolby Vision at 2160p up to 30 Hz only (its version 1 "
                       "block does not advertise 2160p60)";
  }
  // Hades: what the mode stands in the way of (DVBRIDGE::ModeReason()). An output that offers no
  // mode that carries native output says so also before a video (anyMode): native output cannot be
  // had in any mode there, and the stream is not set up for it nor Dolby Vision told to add-ons.
  // The refresh rate is kept where the user set it when it is not adjusted to the video ("refresh"),
  // and Dolby Vision never takes another refresh rate than the one the video gets: the size alone
  // changes, where the output has a transport mode at that rate ("noratemode" where it has none).
  else if (const char* modeCode = DVBRIDGE::ModeReason(
               anyMode, RefreshRateFixed(), mode != nullptr, mode ? ModeRate(*mode) : 0.0,
               mode && IsDVTransportMode(*mode, rasters), mode && DVModeInterlacedOr3D(*mode),
               [connector, mode, rasters] {
                 return OfferedDVTransportModes(*connector, mode ? ModeRate(*mode) : 0.0, rasters);
               });
           *modeCode)
  {
    code = modeCode;
    const std::string_view which = modeCode;
    if (which == "nomode")
      reason = rasters == DVBRIDGE::Rasters::ONLY_2160
                   ? "the output offers no 3840x2160 progressive mode at 23.976 to 60 Hz (an HDMI "
                     "1.4 port, cable, adapter or TV input, or a DisplayPort dual-mode adapter, "
                     "limits it)"
                   : "the output offers no 3840x2160 or 1920x1080 progressive mode at 23.976 to "
                     "60 Hz";
    else if (which == "refresh")
      reason = "the refresh rate is not adjusted to the video, and the one set is not 23.976 to 60 "
               "Hz; turn on \"Adjust display refresh rate\" (Settings > Player > Videos)";
    else if (which == "noratemode")
    {
      // Hades: the rate in use and the rates at which the output has the transport, from the
      // driver's own modes (DVBRIDGE::NoRateModeReason())
      reasonText = DVBRIDGE::NoRateModeReason(
          ModeRate(*mode), OfferedDVTransportRates(*connector, rasters), rasters);
      reason = reasonText.c_str();
    }
    else if (rasters == DVBRIDGE::Rasters::ONLY_2160)
      reason = "the output mode is not 3840x2160 progressive at 23.976 to 60 Hz";
    else
    {
      reasonText = StringUtils::Format("the output mode is not {} progressive at 23.976 to 60 Hz",
                                       DVBRIDGE::RasterText(rasters));
      reason = reasonText.c_str();
    }
  }
  m_dvCheckRefuses = checkRefuses;
  if (anyMode)
    return reason == nullptr;

  // Hades: what the status says of a passive dual-mode adaptor that native output goes through
  const std::string_view dualModeWay =
      backend == COutputHandover::Driver::KMS_PROPERTIES
          ? DV_DUAL_MODE::Way(COutputHandover::DualModeVerdict(*connector))
          : std::string_view();
  // Log the verdict once per change, for diagnosing why Dolby Vision is (not) used.
  const std::string status =
      reason
          ? std::string("unavailable: ") + reason
          : std::string("available with the ") +
                (backend == COutputHandover::Driver::NVIDIA_DRM ? "NVIDIA" : "kernel property") +
                " backend" +
                // Hades: ... through the converter of the board (DV_CONVERTER::Way())
                (backend == COutputHandover::Driver::KMS_PROPERTIES
                     ? DV_CONVERTER::Way(DV_CONVERTER::UseOf(DVConverterUse()),
                                         COutputHandover::ConverterVerdict(*connector))
                     : std::string()) +
                // Hades: ... through a passive dual-mode adaptor (DV_DUAL_MODE::Way())
                std::string(dualModeWay) +
                // Hades: the TMDS output of a dual-mode DP connector (NvidiaDualMode.h)
                (backend == COutputHandover::Driver::NVIDIA_DRM && connector->GetType() == "DP"
                     ? ", on a dual-mode DisplayPort connector that the graphics card drives "
                       "as HDMI (NV_DUAL_MODE_TMDS is 1)" +
                           // Hades: ... and what is behind it (NV_DUAL_MODE_ADAPTOR)
                           std::string(NVIDIA_DUAL_MODE::AdaptorWay(
                               COutputHandover::NvidiaAdaptorVerdict(*connector)))
                     : std::string()) +
                // Hades: ... and why Low-Latency: the display offers no other, or the settings
                // ask for it where the display takes Standard too (it said "offers no other" for
                // both: issue #25)
                (!lowLatency ? ""
                 : NativeDVLowLatencyOverStandard()
                     ? ", as Dolby Vision Low-Latency, which the settings ask for also where the "
                       "display takes Dolby Vision Standard (\"Low-Latency also where the TV takes "
                       "Standard\" is on), the picture mapped to the display by LibreELEC Hades"
                     : ", as Dolby Vision Low-Latency (the display offers no other), the picture "
                       "mapped to the display by LibreELEC Hades") +
                (hdmi14b ? ", with the older signalling that the display asks for, the HDMI "
                           "1.4b vendor InfoFrame (\"Dolby Vision for older TVs (HDMI "
                           "1.4b)\", System > Dolby Vision, is on)"
                         : "") +
                (info->DolbyVisionTried()
                     ? ", to a display whose Dolby Vision block is of a version that is not known "
                       "(\"Try Dolby Vision on this display\", System > Dolby Vision, is on for it)"
                     : "") +
                (rasters != DVBRIDGE::Rasters::ONLY_2160 && mode &&
                         DVBRIDGE::IsRaster1080(mode->hdisplay, mode->vdisplay)
                     ? ", at 1920x1080 (\"Dolby Vision at 1080p\", System > Dolby Vision, is on for "
                       "this display)"
                     : "");
  {
    std::unique_lock lock(m_dvOutputStatusLock);
    m_dvOutputReason = code;
    if (status != m_dvOutputStatus)
    {
      m_dvOutputStatus = status;
      CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output {}", status);
    }
    // Hades: where the display is not taken for its EDID, the shape of that EDID, once for each
    // (without debug logging: the next report of "the display does not advertise Dolby Vision
    // Standard" says whether its block is missing, somewhere that is not read, or broken)
    const std::string_view why = code;
    if (info && DV_DISPLAY::LogsEdidShape(why) && info->EdidShape() != m_dvEdidShapeLogged)
    {
      m_dvEdidShapeLogged = info->EdidShape();
      CLog::Log(LOGINFO, "DVBridge: the display's EDID, as native output reads it: {}",
                m_dvEdidShapeLogged);
    }
  }
  return reason == nullptr;
}

bool CWinSystemGbm::NativeDVOutputReachable() const
{
  // (Hades: whatever a failure did, which says nothing of the display: DVBRIDGE::NativeStateOf())
  if (!SupportsNativeDVOutput(true, true))
    return false;
  // The verdict in any mode leaves out the refresh rate (SupportsNativeDVOutput()): a mode of
  // another rate may come with the video. Not when the rate is not adjusted to it and the output
  // has no transport mode at the one set (none of the transport's, or one at which the output has
  // transport modes at other rates only), where no video reaches one.
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const DVBRIDGE::Rasters rasters = DVRasters();
  return !(connector && mode &&
           DVBRIDGE::RefreshRateKeepsFromTransport(
               RefreshRateFixed(), ModeRate(*mode), IsDVTransportMode(*mode, rasters),
               DVModeInterlacedOr3D(*mode), [connector, mode, rasters]
               { return OfferedDVTransportModes(*connector, ModeRate(*mode), rasters); }));
}

bool CWinSystemGbm::DVTurnedOff() const
{
  int off = m_dvTurnedOff;
  if (off < 0)
  {
    // not read yet (no video has started): as the setting says now
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    off = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVNATIVE) &&
                  !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVNATIVE)
              ? 1
              : 0;
    // (only once the settings are there: before, the default, asked again)
    if (settings)
      m_dvTurnedOff = off;
  }
  return off > 0;
}

DVBRIDGE::Rasters CWinSystemGbm::DVRasters() const
{
#ifdef HAVE_DVBRIDGE
  if (m_dvTrial.load() == DV_TRIAL::Way::RASTER_1080)
    return DVBRIDGE::Rasters::ONLY_1080;
  // (the Standard signal alone goes out in that size)
  if (TriedSettingOn(DV_TRIAL::Way::RASTER_1080) &&
      NativeDVSignal() == DV_DISPLAY::Signal::STANDARD)
    return DVBRIDGE::Rasters::BOTH;
#endif
  return DVBRIDGE::Rasters::ONLY_2160;
}

#ifdef HAVE_DVBRIDGE
// Hades: what the output says of the converter behind it (DVBRIDGE_DV_CONVERTER), once when the
// output is taken: the setting for it is shown where a converter that the driver takes is behind
// the port (the kernel gives every DisplayPort connector of its i915 and xe ports the property, and
// most of them are a DisplayPort display or nothing: there the setting would do nothing)
namespace
{
//! Hades: the tests of a converter that are kept (DV_CONVERTER::ReadKept()), with the profile
constexpr const char* DV_CONVERTER_TESTS = "special://profile/hades-dv-converters.txt";
//! ... and the test pattern of the trials of native output (the package hades-patterns), and the same
//! one in HDR10+
constexpr const char* DV_TRIAL_PATTERN = "/usr/share/hades/patterns/hades-converter-dv81.mkv";
constexpr const char* HDR10PLUS_TRIAL_PATTERN = "/usr/share/hades/patterns/hades-trial-hdr10plus.mkv";
//! ... and in the Dolby Vision of the 3D films, profile 20 (one view)
constexpr const char* DV_PROFILE20_TRIAL_PATTERN = "/usr/share/hades/patterns/hades-trial-dv20.mkv";

const char* TrialPatternOf(DV_TRIAL::Way way)
{
  return way == DV_TRIAL::Way::PROFILE_20 ? DV_PROFILE20_TRIAL_PATTERN
         : DV_TRIAL::IsNative(way)        ? DV_TRIAL_PATTERN
                                          : HDR10PLUS_TRIAL_PATTERN;
}

std::vector<DV_CONVERTER::Kept> ReadDVConverterTests()
{
  if (!XFILE::CFile::Exists(DV_CONVERTER_TESTS))
    return {};
  std::vector<uint8_t> bytes;
  XFILE::CFile file;
  if (file.LoadFile(DV_CONVERTER_TESTS, bytes) < 0)
  {
    CLog::Log(LOGWARNING, "DVBridge: {} cannot be read: no test of a converter is known",
              DV_CONVERTER_TESTS);
    return {};
  }
  return DV_CONVERTER::ReadKept(
      std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

bool WriteDVText(const char* path, const std::string& text)
{
  XFILE::CFile file;
  if (!file.OpenForWrite(path, true))
    return false;
  const bool written = file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  return written;
}

bool WriteDVConverterTests(const std::vector<DV_CONVERTER::Kept>& kept)
{
  return WriteDVText(DV_CONVERTER_TESTS, DV_CONVERTER::WriteKept(kept));
}

//! A setting that is tried with the display in use when it is turned on, and what its trial says
struct TriedSetting
{
  DV_TRIAL::Way way;
  const char* id;
  const char* what; //!< for the log
  uint32_t heading;
  uint32_t explain;
  uint32_t waiting;
  uint32_t question;
  uint32_t kept; //!< after a Yes
  uint32_t left; //!< after a No
  uint32_t notOut; //!< it did not go out, with why
};
constexpr TriedSetting TRIED_SETTINGS[] = {
    {DV_TRIAL::Way::RASTER_1080, CSettings::SETTING_VIDEOSCREEN_HADESDV1080,
     "Dolby Vision at 1920x1080", 66590, 66592, 66593, 66594, 66595, 66596, 66599},
    {DV_TRIAL::Way::HDR10PLUS_DP, CSettings::SETTING_VIDEOSCREEN_HADESHDR10PLUSDP,
     "HDR10+ over DisplayPort", 66600, 66602, 66603, 66604, 66605, 66596, 66606},
    {DV_TRIAL::Way::PROFILE_20, CSettings::SETTING_VIDEOSCREEN_HADESDVPROFILE20,
     "Dolby Vision for 3D films shown in 2D (profile 20)", 67100, 67102, 66611, 67103, 67104, 66596,
     66614},
    {DV_TRIAL::Way::DISPLAY, CSettings::SETTING_VIDEOSCREEN_HADESDVTRYDISPLAY,
     "Dolby Vision on a display whose Dolby Vision block is not known", 66608, 66610, 66611, 66612,
     66613, 66596, 66614},
};

const TriedSetting& TriedSettingOf(DV_TRIAL::Way way)
{
  return *std::find_if(std::begin(TRIED_SETTINGS), std::end(TRIED_SETTINGS) - 1,
                       [way](const TriedSetting& tried) { return tried.way == way; });
}

//! The answers of the trials of a way of sending native output (DV_TRIAL::ReadKept()), with the
//! profile
constexpr const char* DV_TRIAL_ANSWERS = "special://profile/hades-dv-displays.txt";

DV_TRIAL::Kept ReadDVTrialAnswers()
{
  std::vector<uint8_t> bytes;
  XFILE::CFile file;
  if (!XFILE::CFile::Exists(DV_TRIAL_ANSWERS) || file.LoadFile(DV_TRIAL_ANSWERS, bytes) < 0)
    return {};
  return DV_TRIAL::ReadKept(
      std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

//! The display that a test is kept by: the first 16 hexadecimal digits of the SHA-256 of its EDID
std::string DVConverterDisplayKey(const std::vector<uint8_t>& edid)
{
  if (edid.empty())
    return {};
  std::string sha = KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256,
                                                      edid.data(), edid.size());
  StringUtils::ToLower(sha);
  return sha.substr(0, 16);
}

//! The converter of a link in a trial, for DV_CONVERTER::TestLink: none is one too, and the same link
//! only while there is none
std::string DVTrialConverterKey(const DV_CONVERTER::Identity& id)
{
  return id.valid ? id.key : "none";
}

//! A text of the test (its translation in Estuary is 3000 below)
std::string DVConverterString(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id - 3000);
}
} // namespace

void CWinSystemGbm::ReadDVConverterOutput(CDRMConnector& connector)
{
  // (the output was just read, its display probed: read from the kernel again)
  CDetectedProperty::DisplayLooked();
  {
    // (the tests that are kept are read again with each output: the profile may be another one)
    std::unique_lock lock(m_dvConverterLock);
    ++m_dvConverterChanges;
    m_dvConverterKeptRead = false;
  }
  m_dvTryDisplayChoice = COutputHandover::SupportsUnread(connector);
  RefreshDVConverter(connector, true);
}

void CWinSystemGbm::RefreshDVConverter(CDRMConnector& connector, bool taken)
{
  const auto verdict = COutputHandover::ConverterVerdict(connector);
  m_dvConverterChoice = verdict.has_value() && *verdict != 0;
  const DV_CONVERTER::Identity id = m_dvConverterChoice
                                        ? COutputHandover::ConverterIdentity(connector)
                                        : DV_CONVERTER::Identity();
  DV_CONVERTER::Tested tested;
  {
    std::unique_lock lock(m_dvConverterLock);
    if (m_dvConverterVerdict != verdict || m_dvConverterId.key != id.key)
      ++m_dvConverterChanges;
    m_dvConverterVerdict = verdict;
    m_dvConverterId = id;
    const std::string state = UpdateDVConverterTested();
    tested = m_dvConverterTested;
    if (!taken && state == m_dvConverterSaid)
      return;
    m_dvConverterSaid = state;
  }
  if (connector.GetType() == "DP")
  {
    if (const char* reason = DV_CONVERTER::TestUnavailable(
            connector.SupportsProperty(DV_CONVERTER::PROPERTY), verdict,
            connector.SupportsProperty(DV_CONVERTER::ID_PROPERTY), id.valid))
      CLog::Log(LOGINFO, "DVBridge: converter test unavailable on {} ({}): {}", connector.GetName(),
                m_DRM->DriverName(), reason);
  }
  if (!verdict)
    return;
  static const char* const names[] = {"none", "unlisted", "listed", "forced"};
  const std::string who = id.valid ? "; the converter: " + DV_CONVERTER::Describe(id) : "";
  const char* found = tested == DV_CONVERTER::Tested::WORKS
                          ? "; its test with this display was confirmed: offered by default"
                      : tested == DV_CONVERTER::Tested::FAILS
                          ? "; its test with this display was not confirmed"
                          : "";
  CLog::Log(LOGINFO,
            "DVBridge: {} can carry Dolby Vision through a DisplayPort to HDMI converter, on the "
            "board or in an adapter or USB-C hub (DVBRIDGE_DV_CONVERTER is {}): {}{}{}",
            connector.GetName(), *verdict < 4 ? names[*verdict] : "unknown",
            *verdict == 0   ? "no eligible converter was identified: the setting is not shown"
            : *verdict == 2 ? "the board or the converter is on a list of those where it was seen "
                              "working: offered by default"
            : *verdict == 3 ? "the kernel takes every converter as verified (i915.dv_pcon=1 or "
                              "amdgpu.dvbridge_pcon=1): offered by default"
                            : "offered only where \"Dolby Vision through a display converter\" is "
                              "On, as nobody has seen this converter carry Dolby Vision",
            who, found);
}

std::string CWinSystemGbm::UpdateDVConverterTested()
{
  if (!m_dvConverterKeptRead)
  {
    m_dvConverterKept = ReadDVConverterTests();
    m_dvConverterKeptRead = true;
  }
  m_dvConverterTested =
      m_dvConverterId.valid
          ? DV_CONVERTER::Recall(m_dvConverterKept, m_dvConverterId.key, m_dvConverterDisplay)
          : DV_CONVERTER::Tested::NONE;
  COutputHandover::SetConverterTested(m_dvConverterTested);
  m_dvConverterText = DV_CONVERTER::Describe(m_dvConverterId);
  m_dvConverterUseText = DV_CONVERTER::UseText(m_dvConverterVerdict, m_dvConverterTested);
  // (what skins are told of it may have changed: hades.tv.converter, hades.tv.converterdv)
  m_displayDeclaresGen.fetch_add(1, std::memory_order_acq_rel);
  return (m_dvConverterVerdict ? std::to_string(*m_dvConverterVerdict) : std::string("-")) + " " +
         m_dvConverterId.key + " " + std::to_string(static_cast<int>(m_dvConverterTested));
}

void CWinSystemGbm::SetDVConverterDisplay(const std::vector<uint8_t>& edid)
{
  const std::string display = DVConverterDisplayKey(edid);
  std::unique_lock lock(m_dvConverterLock);
  if (display == m_dvConverterDisplay)
    return;
  ++m_dvConverterChanges;
  m_dvConverterDisplay = display;
  UpdateDVConverterTested();
  // (the answers of the trials are of the display)
  m_dvRaster1080On = -1;
  m_dvProfile20On = -1;
  m_hdr10PlusDpOn = -1;
  m_dvDisplayOn = -1;
}

std::pair<std::string, std::string> CWinSystemGbm::DVConverterSeen() const
{
  std::unique_lock lock(m_dvConverterLock);
  return {m_dvConverterText, m_dvConverterUseText};
}

void CWinSystemGbm::NoteDVTrial(bool native, const std::string& reason)
{
  std::unique_lock lock(m_dvConverterLock);
  if (m_dvTrialNative && !native)
    ++m_dvConverterChanges;
  m_dvTrialNative = native;
  if (!native && !reason.empty())
    m_dvTrialReason = reason;
}

CWinSystemGbm::DVTrialOutput CWinSystemGbm::DVTrialOutputNow()
{
  DVTrialOutput now;
  now.drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  now.link.hotplugs = DVMenusHotplugs();
  CDRMConnector* connector = now.drm ? now.drm->GetConnector() : nullptr;
  if (!connector)
    return now;
  // (as the kernel has it now)
  CDetectedProperty::DisplayLooked();
  RefreshDVConverter(*connector, false);
  now.link.connector = connector->GetId();
  std::unique_lock lock(m_dvConverterLock);
  now.verdict = m_dvConverterVerdict;
  now.converter = m_dvConverterId;
  now.link.converter = DVTrialConverterKey(now.converter);
  now.link.display = m_dvConverterDisplay;
  now.link.changes = m_dvConverterChanges;
  return now;
}

namespace
{
// Hades: a mode of 1920x1080 that native output can have: the output offers it, and the whitelist,
// which native output keeps to (CResolutionUtils::FindDVTransportResolution()), has it
bool OffersDVRaster1080(const CDRMConnector& connector)
{
  if (OfferedDVTransportModes(connector, 0.0, DVBRIDGE::Rasters::ONLY_1080) ==
      DVBRIDGE::TransportModes::NONE)
    return false;
  const auto whitelist = CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(
      CSettings::SETTING_VIDEOSCREEN_WHITELIST);
  return whitelist.empty() ||
         std::any_of(whitelist.begin(), whitelist.end(),
                     [](const CVariant& mode)
                     {
                       auto& display = CDisplaySettings::GetInstance();
                       const RESOLUTION_INFO info =
                           display.GetResolutionInfo(display.GetResFromString(mode.asString()));
                       return DVBRIDGE::IsTransportMode(
                           info.iScreenWidth, info.iScreenHeight, info.fRefreshRate,
                           (info.dwFlags & D3DPRESENTFLAG_INTERLACED) != 0,
                           DVBRIDGE::Rasters::ONLY_1080);
                     });
}
} // namespace

// Hades: a trial of a way of sending native Dolby Vision or HDR10+ (DVTrial.h), on the thread of the
// GUI. The test pattern plays with that way allowed; once it went out (NoteDVTrial()), a question that
// goes away by itself after 15 seconds asks whether the pattern shows, and only a Yes counts.
// While it waits, a progress dialog draws the frames: the video starts under it, and a screen that
// stays black goes back by itself. What it allows is allowed in memory only, until it ends.
DV_TRIAL::End CWinSystemGbm::RunDVTrial(DV_TRIAL::Way way,
                                        const DVTrialOutput& output,
                                        const DVTrialTexts& texts,
                                        std::string& reason)
{
  using namespace std::chrono_literals;
  using DV_TRIAL::End;
  reason.clear();
  const char* const pattern = TrialPatternOf(way);
  const unsigned int events = output.link.hotplugs;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  auto sameLink = [&]()
  {
    // The connector may have gone away during either dialog. Never dereference the old one.
    auto* current = m_DRM == output.drm && output.drm ? output.drm->GetConnector() : nullptr;
    if (!current || !current->IsConnected() || DisplayDisconnected() ||
        current->ReadPropertyValue(DV_CONVERTER::PROPERTY) != output.verdict)
      return false;
    const auto now = COutputHandover::ConverterIdentity(*current);
    const auto edid = DVConverterDisplayKey(current->GetEDID());
    std::unique_lock lock(m_dvConverterLock);
    return output.link.Matches(current->GetId(), DVMenusHotplugs(), m_dvConverterChanges,
                               DVTrialConverterKey(now), edid);
  };
  auto chart = [&]()
  {
    const auto item = g_application.CurrentFileItemPtr();
    return item && item->GetPath() == pattern;
  };
  auto interrupted = [&]()
  {
    CLog::Log(LOGINFO, "DVBridge: trial interrupted: the output, video or question "
                       "changed, or no valid answer was received. Previous result unchanged");
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, texts.heading,
                                          DVConverterString(60713));
    return End::INTERRUPTED;
  };
  const auto getDialog = []() -> CGUIDialogYesNo*
  {
    auto* current = CServiceBroker::GetGUI();
    return current ? current->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO)
                   : nullptr;
  };
  {
    auto* dialog = getDialog();
    if (!dialog || dialog->IsDialogRunning())
      return interrupted();
    dialog->Reset();
    std::string lastHeading, lastText;
    const auto count = dialog->GetClosed(lastHeading, lastText);
    bool closed = false;
    if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{texts.heading}, CVariant{texts.explain}, closed,
                                          CVariant{222}, CVariant{DVConverterString(60703)}, 0))
      return End::LEFT;
    if (closed || g_application.IsStopping())
      return End::LEFT;
    if (getDialog() != dialog || dialog->IsDialogRunning() ||
        dialog->GetClosed(lastHeading, lastText) != count + 1 || lastHeading != texts.heading ||
        lastText != texts.explain || !sameLink() || !player || player->IsPlaying())
      return interrupted();
  }
  auto* gui = CServiceBroker::GetGUI();
  auto* progress =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS) : nullptr;
  if (!progress || !XFILE::CFile::Exists(pattern))
  {
    CLog::Log(LOGERROR, "DVBridge: the trial of {}: {}", texts.what,
              progress ? std::string(pattern) + " is not there"
                       : std::string("no progress dialog"));
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, texts.heading,
                                          CGUIUtils::GetHadesString(63809, 55809));
    return End::NO_PATTERN;
  }

  CLog::Log(LOGINFO,
            "DVBridge: the trial of {} with this display starts: its test pattern "
            "goes out that way, and nothing is kept unless the person says Yes",
            texts.what);
  {
    std::unique_lock lock(m_dvConverterLock);
    m_dvTrialReason.clear();
  }
  m_dvTrialNative = false;
  m_dvTrial = way;
  COutputHandover::SetConverterTrial(way == DV_TRIAL::Way::CONVERTER);
  CFileItem item(pattern, false);
  item.SetLabel(texts.heading);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 0, 0,
                                             static_cast<void*>(new CFileItem(item)));

  // until it went out, 20 seconds at most (the frames are drawn meanwhile)
  progress->SetHeading(CVariant{texts.heading});
  progress->SetText(CVariant{texts.waiting});
  progress->ShowProgressBar(false);
  progress->Open();
  bool canceled = false;
  const auto start = std::chrono::steady_clock::now();
  while (!m_dvTrialNative && !g_application.IsStopping() &&
         std::chrono::steady_clock::now() - start < 20s)
  {
    // Let the player receive the queued chart before leaving on a hotplug.
    progress->Progress();
    if (DVMenusHotplugs() != events || (player->IsPlaying() && !chart()))
      break;
    if (progress->IsCanceled())
    {
      canceled = true;
      break;
    }
    std::this_thread::sleep_for(20ms);
  }
  progress->Close();

  const bool native = m_dvTrialNative;
  bool yes = false;
  bool dismissed = false;
  bool answered = false;
  if (native && !canceled && chart() && player->IsPlayingVideo() && sameLink())
  {
    auto* dialog = getDialog();
    if (dialog && !dialog->IsDialogRunning())
    {
      dialog->Reset();
      std::string lastHeading, lastText;
      const auto count = dialog->GetClosed(lastHeading, lastText);
      const auto asked = std::chrono::steady_clock::now();
      yes = CGUIDialogYesNo::ShowAndGetInput(CVariant{texts.heading}, CVariant{texts.question},
                                              dismissed, CVariant{106}, CVariant{107}, 15000);
      const auto elapsed = std::chrono::steady_clock::now() - asked;
      if (!g_application.IsStopping() && getDialog() == dialog && !dialog->IsDialogRunning())
      {
        const bool ours = dialog->GetClosed(lastHeading, lastText) == count + 1 &&
                          lastHeading == texts.heading && lastText == texts.question;
        answered = !dismissed && DV_CONVERTER::TestAnswer(
            ours, std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), yes,
            dialog->IsDeclined(), dialog->IsAutoClosed());
      }
    }
  }
  // Check before stopping: the stop itself ends native output. Do not stop a replacement video.
  const bool valid = answered && chart() && player->IsPlayingVideo() && sameLink() &&
                     m_dvTrialNative;
  if (chart() && !g_application.IsStopping())
    CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_STOP);
  COutputHandover::SetConverterTrial(false);
  m_dvTrial = DV_TRIAL::Way::NONE;
  {
    std::unique_lock lock(m_dvConverterLock);
    reason = m_dvTrialReason;
  }
  if (g_application.IsStopping() || canceled || dismissed)
    return End::LEFT;
  if ((native && !valid) || DVMenusHotplugs() != events || (player->IsPlaying() && !chart()))
    return interrupted();
  if (!native)
  {
    CLog::Log(LOGINFO,
              "DVBridge: the trial of {} ended without {} ({}): nothing is kept",
              texts.what, DV_TRIAL::IsNative(way) ? "native output" : "HDR10+ on the output",
              reason.empty() ? std::string("no reason was given")
                             : "the reason of the player information: " + reason);
    return End::NO_NATIVE;
  }
  const bool works = DV_CONVERTER::TestConfirmed(native, yes, dismissed);
  CLog::Log(LOGINFO, "DVBridge: the trial of {} with this display: {}", texts.what,
            works ? "Yes" : "No, or no answer in 15 seconds");
  return works ? End::YES : End::NO;
}

// Hades: the test of Dolby Vision through the converter behind the output
// (videoscreen.hadesdvconvertertest, on the thread of the GUI): its trial (RunDVTrial()), with the
// policy taking any converter that the kernel takes (as On). The answer is kept by the identity of
// the converter and the EDID of the display (DV_CONVERTER::Remember()), and Automatic follows it. A
// test that never got native output keeps nothing and says why.
void CWinSystemGbm::TestDVConverter()
{
  if (m_dvTrial != DV_TRIAL::Way::NONE)
    return;
  const std::string heading = DVConverterString(60700);
  const DVTrialOutput output = DVTrialOutputNow();
  const std::string display = output.link.display;
  const DV_CONVERTER::Identity& id = output.converter;
  const auto info = DVDisplayInfo();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const std::string refused =
      DV_CONVERTER::TestRefused(output.verdict, id, !display.empty(),
                                info && info->SupportsStandardDolbyVision(),
                                player && player->IsPlaying());
  if (!refused.empty())
  {
    CLog::Log(LOGINFO, "DVBridge: the test of a converter does not start: {}", refused);
    const uint32_t text = refused == "noconverter" ? 60708
                          : refused == "nodisplay" ? 60709
                          : refused == "nodv"      ? 60710
                                                   : 60711;
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{heading},
                                               CVariant{DVConverterString(text)});
    return;
  }
  const std::string described = DV_CONVERTER::Describe(id);
  std::string reason;
  const DV_TRIAL::End end = RunDVTrial(
      DV_TRIAL::Way::CONVERTER, output,
      {"Dolby Vision through the converter " + described, heading,
       StringUtils::Format(DVConverterString(60702), described), DVConverterString(60704),
       DVConverterString(60705)},
      reason);
  if (end == DV_TRIAL::End::NO_NATIVE)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{heading},
        CVariant{StringUtils::Format(DVConverterString(60712), reason.empty() ? "-" : reason)});
    return;
  }
  if (!DV_TRIAL::Answered(end))
    return;
  const bool works = end == DV_TRIAL::End::YES;
  bool written = false;
  {
    std::unique_lock lock(m_dvConverterLock);
    if (!m_dvConverterKeptRead)
    {
      m_dvConverterKept = ReadDVConverterTests();
      m_dvConverterKeptRead = true;
    }
    m_dvConverterKept = DV_CONVERTER::Remember(std::move(m_dvConverterKept),
                                               {id.key, display, works,
                                                static_cast<int64_t>(time(nullptr))});
    written = WriteDVConverterTests(m_dvConverterKept);
    UpdateDVConverterTested();
  }
  CLog::Log(written ? LOGINFO : LOGWARNING,
            "DVBridge: the test of the converter {} with this display: {}; {}", described,
            works ? "confirmed, Automatic offers Dolby Vision through it to this display"
                  : "not confirmed, Automatic does not offer it",
            written ? std::string("kept in ") + DV_CONVERTER_TESTS
                    : std::string("it could not be written to ") + DV_CONVERTER_TESTS +
                          ", and holds until Kodi ends");
  CGUIDialogKaiToast::QueueNotification(
      works ? CGUIDialogKaiToast::Info : CGUIDialogKaiToast::Warning, heading,
      DVConverterString(works ? 60706 : 60707));
}

bool CWinSystemGbm::DVTrialKept(DV_TRIAL::Way way) const
{
  std::unique_lock lock(m_dvConverterLock);
  return DV_TRIAL::IsKept(ReadDVTrialAnswers(), way, m_dvConverterDisplay);
}

bool CWinSystemGbm::KeepDVTrial(DV_TRIAL::Way way, bool yes)
{
  std::unique_lock lock(m_dvConverterLock);
  const DV_TRIAL::Kept before = ReadDVTrialAnswers();
  const DV_TRIAL::Kept after = DV_TRIAL::Answer(before, way, m_dvConverterDisplay, yes);
  return after == before || WriteDVText(DV_TRIAL_ANSWERS, DV_TRIAL::WriteKept(after));
}

bool CWinSystemGbm::TriedSettingOn(DV_TRIAL::Way way) const
{
  if (m_dvTrial.load() == way)
    return true;
  std::atomic<int>& latched =
      way == DV_TRIAL::Way::HDR10PLUS_DP ? m_hdr10PlusDpOn
      : way == DV_TRIAL::Way::PROFILE_20 ? m_dvProfile20On
      : way == DV_TRIAL::Way::DISPLAY    ? m_dvDisplayOn
                                         : m_dvRaster1080On;
  int on = latched;
  if (on < 0)
  {
    // not read yet since the last video started, or since another display came
    const TriedSetting& tried = TriedSettingOf(way);
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    on = settings && settings->GetSetting(tried.id) && settings->GetBool(tried.id) ? 1 : 0;
    // (the file of the answers is read only where the setting is on)
    if (on && !DVTrialKept(way))
    {
      on = 0;
      CLog::Log(LOGINFO, "DVBridge: {} is on in the settings, and nobody said that this display "
                         "shows it: it is not used. Turning the setting off and on again tries it "
                         "with this display", tried.what);
    }
    if (settings)
      latched = on;
  }
  return on > 0;
}

void CWinSystemGbm::TriedSettingChanged(const std::string& setting, bool on)
{
  const auto tried = std::find_if(std::begin(TRIED_SETTINGS), std::end(TRIED_SETTINGS),
                                  [&](const TriedSetting& t) { return setting == t.id; });
  if (tried == std::end(TRIED_SETTINGS) || m_dvTrialAnswered)
    return;
  if (!on)
  {
    KeepDVTrial(tried->way, false);
    // (HDR10+ stops with the next frame, and the video goes on as HDR10. A video that plays as Dolby
    // Vision goes on as it is: its settings are read again with the next one)
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (tried->way == DV_TRIAL::Way::HDR10PLUS_DP)
      m_hdr10PlusDpOn = 0;
    // (with none, what the display takes is told anew at once: the menus, add-ons)
    else if (tried->way == DV_TRIAL::Way::DISPLAY && !(player && player->IsPlaying()))
      m_dvDisplayOn = 0;
    return;
  }
  // The trial starts once the change of the setting is done, on the thread of the GUI. The window
  // system is the one of then (none where Kodi has ended it).
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
    DV_TRIAL::Way way;
  };
  auto* call = new Call{{}, tried->way};
  call->message.userptr = call;
  // (freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
      gbm->TrySetting(owned->way);
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

// Hades: a setting that is tried with the display in use (TRIED_SETTINGS) was turned on: its trial
// (RunDVTrial()). The setting is off while it runs, and on again only after a Yes that could be kept,
// so a power cut or a Kodi that ends in the middle finds it off.
void CWinSystemGbm::TrySetting(DV_TRIAL::Way way)
{
  const TriedSetting& tried = TriedSettingOf(way);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (m_dvTrial.load() != DV_TRIAL::Way::NONE || !settings->GetBool(tried.id))
    return;
  settings->SetBool(tried.id, false);

  const auto text = [](uint32_t id)
  { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };
  const std::string heading = text(tried.heading);
  const DVTrialOutput output = DVTrialOutputNow();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  std::string refused;
  if (output.link.display.empty())
    refused = DVConverterString(60709);
  else if (way == DV_TRIAL::Way::HDR10PLUS_DP && !SupportsHdr10PlusDpChoice())
    refused = text(66607);
  else if (way == DV_TRIAL::Way::DISPLAY && (DVTurnedOff() || !SupportsDVTryDisplayChoice()))
    refused = text(66615);
  // (one that failed before is tried again with the pattern, and says why if it fails again)
  else if (way == DV_TRIAL::Way::PROFILE_20 &&
           (DVTurnedOff() || (!m_dvDisabled && !SupportsNativeDVOutput(true))))
    refused = text(67105);
  else if (way == DV_TRIAL::Way::RASTER_1080 &&
           (DVTurnedOff() || NativeDVSignal() != DV_DISPLAY::Signal::STANDARD))
    refused = text(66597);
  else if (way == DV_TRIAL::Way::RASTER_1080 && !OffersDVRaster1080(*output.drm->GetConnector()))
    refused = text(66598);
  else if (player && player->IsPlaying())
    refused = DVConverterString(60711);
  if (!refused.empty())
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{heading}, CVariant{refused});
    return;
  }
  std::string reason;
  const DV_TRIAL::End end = RunDVTrial(
      way, output,
      {tried.what, heading, text(tried.explain), text(tried.waiting), text(tried.question)}, reason);
  m_dvRaster1080On = -1;
  m_dvProfile20On = -1;
  m_hdr10PlusDpOn = -1;
  m_dvDisplayOn = -1;
  if (end == DV_TRIAL::End::NO_NATIVE)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{heading},
        CVariant{StringUtils::Format(text(tried.notOut), reason.empty() ? "-" : reason)});
    return;
  }
  if (!DV_TRIAL::Answered(end))
    return;
  const bool kept = end == DV_TRIAL::End::YES && KeepDVTrial(way, true);
  if (end == DV_TRIAL::End::YES && !kept)
    CLog::Log(LOGWARNING, "DVBridge: the answer could not be written to {}: {} stays off",
              DV_TRIAL_ANSWERS, tried.what);
  if (kept)
  {
    m_dvTrialAnswered = true;
    settings->SetBool(tried.id, true);
    m_dvTrialAnswered = false;
  }
  CGUIDialogKaiToast::QueueNotification(
      kept ? CGUIDialogKaiToast::Info : CGUIDialogKaiToast::Warning, heading,
      text(kept ? tried.kept : tried.left));
  if (kept && way == DV_TRIAL::Way::DISPLAY)
    OfferDVDisplayReport(heading);
}

// Hades: a display whose Dolby Vision block is not known shows Dolby Vision: what would let the next
// version know it by itself, in a file that the person sees and may give to somebody. Nothing is sent.
void CWinSystemGbm::OfferDVDisplayReport(const std::string& heading)
{
  const auto text = [](uint32_t id)
  { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };
  bool closed = false;
  const auto info = DVDisplayInfo();
  if (!info ||
      !CGUIDialogYesNo::ShowAndGetInput(CVariant{heading}, CVariant{text(66616)}, closed,
                                        CVariant{106}, CVariant{107}, 0) ||
      closed)
    return;
  const std::string path = CHadesPanelActions::SaveReport(
      "display",
      DV_TRIAL::ReportText({CSysInfo::GetOsPrettyNameWithVersion(),
                            m_DRM->DriverName() + ", kernel " + CSysInfo::GetKernelVersionFull(),
                            info->GetMake(), info->GetModel(),
                            StringUtils::Format("{}x{}", m_dvRaster.width, m_dvRaster.height),
                            info->EdidShape()}));
  CGUIDialogKaiToast::QueueNotification(
      path.empty() ? CGUIDialogKaiToast::Error : CGUIDialogKaiToast::Info, heading,
      path.empty() ? text(66020) : StringUtils::Format(text(66136), path));
  if (!path.empty())
    CGUIDialogTextViewer::ShowForFile(path, true);
}

int CWinSystemGbm::DVConverterUse() const
{
  int use = m_dvConverterUse;
  if (use < 0)
  {
    // not read yet (no video has started): as the setting says now (automatic where it is not
    // there)
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    use = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVCONVERTER)
              ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVCONVERTER)
              : 0;
    use = use == 1 || use == 2 ? use : 0;
    if (settings)
      m_dvConverterUse = use;
  }
  COutputHandover::SetConverterUse(DV_CONVERTER::UseOf(use));
  return use;
}
#else
void CWinSystemGbm::ReadDVConverterOutput(CDRMConnector&)
{
}

void CWinSystemGbm::RefreshDVConverter(CDRMConnector&, bool)
{
}

void CWinSystemGbm::SetDVConverterDisplay(const std::vector<uint8_t>&)
{
}

std::pair<std::string, std::string> CWinSystemGbm::DVConverterSeen() const
{
  return {};
}

void CWinSystemGbm::NoteDVTrial(bool, const std::string&)
{
}

void CWinSystemGbm::TestDVConverter()
{
}

bool CWinSystemGbm::TriedSettingOn(DV_TRIAL::Way) const
{
  return false;
}

void CWinSystemGbm::TriedSettingChanged(const std::string&, bool)
{
}

int CWinSystemGbm::DVConverterUse() const
{
  return 0;
}
#endif

bool CWinSystemGbm::DVLowLatencyOn() const
{
  int on = m_dvLowLatencyOn;
  if (on < 0)
  {
    // not read yet (no video has started): as the setting says now (off where it is not there)
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    on = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVLOWLATENCY) &&
                 settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVLOWLATENCY)
             ? 1
             : 0;
    // Hades: 2, also where the display takes Dolby Vision Standard (videoscreen.hadesdvllalways)
    if (on && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVLLALWAYS) &&
        settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVLLALWAYS))
      on = 2;
    if (settings)
      m_dvLowLatencyOn = on;
  }
  return on > 0;
}

bool CWinSystemGbm::DVLowLatencyAlways() const
{
  return DVLowLatencyOn() && m_dvLowLatencyOn == 2;
}

bool CWinSystemGbm::DVHdmi14bOn() const
{
  int on = m_dvHdmi14bOn;
  if (on < 0)
  {
    // not read yet (no video has started): as the setting says now (off where it is not there)
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    on = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDMI14B) &&
                 settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVHDMI14B)
             ? 1
             : 0;
    if (settings)
      m_dvHdmi14bOn = on;
  }
  return on > 0;
}

bool CWinSystemGbm::NativeDVLowLatency() const
{
  return NativeDVSignal() == DV_DISPLAY::Signal::LOW_LATENCY;
}

bool CWinSystemGbm::NativeDVHdmi14b() const
{
  return NativeDVSignal() == DV_DISPLAY::Signal::HDMI14B;
}

double CWinSystemGbm::DisplayHdrPeak() const
{
  const auto info = DisplayInfo();
  return info ? static_cast<double>(info->DesiredContentMaxLuminance()) : 0.0;
}

bool CWinSystemGbm::NativeDVLowLatencyOverStandard() const
{
  // Hades: Low-Latency also to a display that takes Dolby Vision Standard, where it offers Low-Latency
  // too and that is asked (videoscreen.hadesdvllalways, off by default: the mapping is then that of
  // Hades, not that of the display)
  const auto info = DVDisplayInfo();
  if (!info || !info->SupportsStandardDolbyVision())
    return false;
  // Hades: ... where its Low-Latency target can be used. Where it cannot, the display's Standard,
  // which it takes: refused when its first picture came, it played the base layer as HDR10, without
  // the enhancement layer, while Standard with it worked on the same display (issue #25)
  const DV_DISPLAY::LowLatencyWay way = DV_DISPLAY::LowLatencyWayOf(
      true, info->GetDolbyVideoBlock().valid && info->GetDolbyVideoBlock().lowLatency,
      DVLowLatencyOn(), DVLowLatencyAlways(), [this] { return DVLowLatencyTargetUsable(); });
  // Hades: ... and where the output can send Low-Latency: not through a display converter, nor
  // where its driver has no Low-Latency (COutputHandover::SupportsLowLatency()). The display takes
  // Standard, which goes out then, as where its target cannot be used.
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (way == DV_DISPLAY::LowLatencyWay::LOW_LATENCY && connector &&
      !COutputHandover::SupportsLowLatency(*connector))
  {
    if (!m_dvLlFellBackTold.exchange(true))
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision Low-Latency is asked also where the display takes Standard "
                "(videoscreen.hadesdvllalways), but this output cannot send it ({}): this video "
                "goes out as Dolby Vision Standard, which the display takes",
                DV_CONVERTER::Behind(COutputHandover::ConverterVerdict(*connector))
                    ? "a DisplayPort to HDMI converter is behind it"
                    : "its driver has no Low-Latency");
    return false;
  }
  if (way != DV_DISPLAY::LowLatencyWay::STANDARD)
    return way == DV_DISPLAY::LowLatencyWay::LOW_LATENCY;
  if (!m_dvLlFellBackTold.exchange(true))
    CLog::Log(
        LOGINFO,
        "DVBridge: Dolby Vision Low-Latency is asked also where the display takes Standard "
        "(videoscreen.hadesdvllalways), but the Low-Latency target of this display cannot be "
        "used (the line before says why): this video goes out as Dolby Vision Standard, which "
        "the display takes");
  return false;
}

DV_DISPLAY::Signal CWinSystemGbm::NativeDVSignal() const
{
  if (NativeDVLowLatencyOverStandard())
    return DV_DISPLAY::Signal::LOW_LATENCY;
  // (the settings are read only where the display makes them matter)
  return DV_DISPLAY::SignalOf(
      DVDisplayInfo().get(), [this] { return DVLowLatencyOn(); }, [this] { return DVHdmi14bOn(); });
}

KODI::UTILS::DolbyVideoBlock CWinSystemGbm::DVDolbyVideoBlock() const
{
  const auto info = DVDisplayInfo();
  return info ? info->GetDolbyVideoBlock() : UTILS::DolbyVideoBlock{};
}

std::string CWinSystemGbm::NativeDVOutputReason() const
{
  if (DVTurnedOff())
    return "settings";
  if (m_dvDisabled)
    return DVFailedCode();
  std::unique_lock lock(m_dvOutputStatusLock);
  return m_dvOutputReason;
}

std::string CWinSystemGbm::DisplayDolbyVisionSupport() const
{
  // (Hades: DV_DISPLAY::DisplayState(), which a host test asks of many EDIDs)
  const auto info = DVDisplayInfo();
  return DV_DISPLAY::DisplayState(info.get());
}

unsigned int CWinSystemGbm::DisplayDolbyVisionDmVersion() const
{
  const auto info = DVDisplayInfo();
  return info ? DV_DISPLAY::DmVersion(*info, NativeDVSignal()) : 0;
}

std::string CWinSystemGbm::DisplayModel() const
{
  const auto info = DVDisplayInfo();
  if (!info)
    return "";
  // ("unknown" is what CDisplayInfo keeps when the EDID names none)
  if (!info->GetModel().empty() && info->GetModel() != "unknown")
    return info->GetModel();
  if (!info->GetMake().empty() && info->GetMake() != "unknown")
    return info->GetMake();
  return "";
}

bool CWinSystemGbm::NativeDVTakesRate(double refresh) const
{
  const auto info = DVDisplayInfo();
  // (Hades: of the signal that native output sends: the Low-Latency mode where it sends that)
  return !info || DV_DISPLAY::Takes2160p60(*info, NativeDVSignal()) ||
         !DVBRIDGE::TransportRateNeeds2160p60(refresh);
}

void CWinSystemGbm::DisplayTunnelFacts(bool hlg, bool& ycbcr422, bool& hdr) const
{
  ycbcr422 = hdr = false;
  const auto info = DVDisplayInfo();
  if (!info)
    return;
  ycbcr422 = info->SupportsYCbCr422();
  hdr = info->SupportsHDRStaticMetadataType1() &&
        info->SupportsEOTF(hlg ? KODI::UTILS::Eotf::HLG : KODI::UTILS::Eotf::PQ);
}

void CWinSystemGbm::DisableHdr10Tunnel(const char* reason, const char* code, bool refusedByDriver)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const std::vector<std::string> refused = drm ? drm->DVRefused() : std::vector<std::string>{};
  bool again = false;
  {
    std::unique_lock lock(m_dvRetryLock);
    if (m_hdr10TunnelDisabled.exchange(true))
      return;
    again = m_hdr10TunnelRetry.Failed(refusedByDriver);
  }
  CLog::Log(
      LOGERROR,
      "DVBridge: HDR over the tunnel is turned off: {}{}{}; the video continues on the ordinary "
      "output, and it is {} (Dolby Vision is not affected)",
      reason,
      refused.empty() ? std::string()
                      : " (the driver refused it for: " + DVBRIDGE::REFUSED::Join(refused) +
                            "; the kernel log says what it found)",
      code ? std::string(" [") + code + "]" : std::string(),
      again ? "tried once more with the next video" : "not tried again until the display changes");
}

void CWinSystemGbm::DisableNativeDVOutput(const char* reason, const char* code)
{
  // Hades: the output that failed is that of HDR over the tunnel: that is what is turned off
  if (Hdr10TunnelOwnsOutput())
  {
    DisableHdr10Tunnel(reason, code);
    return;
  }
  // Hades: what the driver said of the refusals of this native output (DVBRIDGE_REFUSED), for the
  // player information and the log: the refusals since the output was captured for it, or since
  // a commit of it was last accepted
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const std::vector<std::string> refused = drm ? drm->DVRefused() : std::vector<std::string>{};
  unsigned int wait;
  {
    std::unique_lock lock(m_dvRetryLock);
    if (m_dvDisabled)
      return;
    {
      std::unique_lock statusLock(m_dvOutputStatusLock);
      m_dvFailedCode = DVBRIDGE::REFUSED::Code(refused);
      // Hades: ... or the code of the caller, where the driver said nothing
      if (m_dvFailedCode.empty() && code)
        m_dvFailedCode = code;
    }
    m_dvDisabled = true;
    m_dvRetryBackoff = std::min(m_dvRetryBackoff ? m_dvRetryBackoff * 2 : 1u, 8u);
    m_dvRetryWait = m_dvRetryBackoff;
    wait = m_dvRetryWait;
  }
  CLog::Log(LOGERROR,
            "DVBridge: native Dolby Vision output disabled: {}{}; the video continues on the "
            "ordinary output. It is tried again with {}",
            reason,
            refused.empty() ? std::string()
                            : " (the driver refused it for: " + DVBRIDGE::REFUSED::Join(refused) +
                                  "; the kernel log says what it found)",
            wait == 1 ? std::string("the next video")
                      : "the video that starts " + std::to_string(wait) +
                            " videos after this one, or the next one if the display changes");
}

bool CWinSystemGbm::DVNewVideo()
{
  // Hades: native output turned off or on in the settings, from this video on (never during one)
  {
    const bool before = m_dvTurnedOff > 0;
    m_dvTurnedOff = -1;
    const bool now = DVTurnedOff();
    if (now != before)
      CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output is {} in the settings",
                now ? "turned off" : "turned on");
  }
  // Hades: and Dolby Vision through the converter of the board (and what the kernel says of the
  // converter behind the port, read again with this video: CDetectedProperty)
  CDetectedProperty::DisplayLooked();
  {
    const int before = m_dvConverterUse;
    m_dvConverterUse = -1;
    const int now = DVConverterUse();
    if (before >= 0 && now != before)
      CLog::Log(LOGINFO, "DVBridge: Dolby Vision through a display converter is {} in the settings",
                now == 1   ? "on"
                : now == 2 ? "off"
                           : "automatic (boards where it was seen working)");
  }
  // Hades: and Dolby Vision Low-Latency (and what is decided of it once a video: whether its target
  // can be used, DVLowLatencyTargetUsable(), and the fall back to Standard told)
  {
    ++m_dvVideoGeneration;
    m_dvLlFellBackTold = false;
    const bool before = m_dvLowLatencyOn > 0;
    m_dvLowLatencyOn = -1;
    const bool now = DVLowLatencyOn();
    if (now != before)
      CLog::Log(LOGINFO, "DVBridge: Dolby Vision Low-Latency is {} in the settings",
                now ? "turned on" : "turned off");
  }
  // Hades: and Dolby Vision at 1920x1080 (DVRasters()), of a 3D film that plays in 2D
  // (SendsDVProfile20()), HDR10+ over DisplayPort (HDR10PlusSends())
  // and a display whose Dolby Vision block is not known (DVDisplayInfo())
  m_dvRaster1080On = -1;
  m_dvProfile20On = -1;
  m_hdr10PlusDpOn = -1;
  m_dvDisplayOn = -1;
  // Hades: and the HDMI 1.4b signalling
  {
    const bool before = m_dvHdmi14bOn > 0;
    m_dvHdmi14bOn = -1;
    const bool now = DVHdmi14bOn();
    if (now != before)
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision with the older signalling (HDMI 1.4b) is {} in the "
                "settings{}",
                now ? "turned on" : "turned off",
                now ? " (it is sent only to a display that asks for it)" : "");
  }
  // what native output does not depend on may have changed too, which the caller is told
  bool another = false;
  bool changed = false;
  {
    // (Hades: the menus in Dolby Vision look at the display too, from the render thread)
    std::unique_lock lookLock(m_displayLookLock);
    changed = CheckDisplayChange(another);
  }
  // Hades: ... and a display with Dolby Vision whose EDID is away for a moment is waited for
  // (EDID_RETURN)
  bool anotherAfterWait = false;
  if (AwaitEdidBack(anotherAfterWait))
    changed = true;
  another = another || anotherAfterWait;
  if (!changed)
    return another;
  // Hades: and a tunnel for HDR that failed on the display before is tried again with the new one,
  // as native output is
  ForgetDisplayFailures("this video");
  return true;
}

void CWinSystemGbm::DVVideoOpened()
{
  std::unique_lock lock(m_dvRetryLock);
  // Hades: ... and HDR over the tunnel, once, after the driver refused its frames
  if (m_hdr10TunnelRetry.VideoOpened() && m_hdr10TunnelDisabled.exchange(false))
    CLog::Log(LOGINFO, "DVBridge: HDR over the tunnel is tried once more from this video on, after "
                       "the driver refused its frames");
  if (!m_dvDisabled)
    return;
  if (m_dvRetryWait > 1)
  {
    --m_dvRetryWait;
    return;
  }
  m_dvRetryWait = 0;
  m_dvDisabled = false;
  CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output is tried again with this video, after "
                     "an earlier failure");
}

void CWinSystemGbm::DVOutputWorked()
{
  std::unique_lock lock(m_dvRetryLock);
  m_dvRetryBackoff = 0;
}

void CWinSystemGbm::DVStreamWithoutNativeOutput()
{
  // Hades: what keeps native output away is the last check of the output (its verdict came after
  // everything of the display): said, with what to do, instead of the Low-Latency notice below
  if (m_dvCheckRefuses)
  {
    TellOutputCheckRefusal();
    return;
  }
  // Not while the display's information may be old: its EDID could not be read, or it is gone
  if (m_dvEdidUnread || m_displayGone)
    return;
  const auto info = DVDisplayInfo();
  if (!info || !info->SupportsLowLatencyDolbyVisionOnly())
    return;
  const unsigned int generation = m_dvDisplayGeneration;
  if (m_dvLowLatencyTold.exchange(generation) == generation)
    return;
  // Hades: and, where the driver can send Low-Latency and it is not turned on, that it can be (turned on, it
  // did not work: the way of before is the one left)
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const bool lowLatency =
      !DVLowLatencyOn() && connector && COutputHandover::SupportsLowLatency(*connector);
  // (the notification says what to do, in one sentence and for the usual time; why, here and on the
  // Dolby Vision page of the player information)
  CLog::Log(LOGINFO,
            "DVBridge: the display offers Dolby Vision Low-Latency only: a TV input in its game "
            "mode (LG: Quick Frame Transport), a device between the source and the TV that offers "
            "that form alone, or a display that has no other form. Native output does not use it, "
            "so the video plays as on a display without Dolby Vision{}. The user is told to turn "
            "off the game settings of the input{}",
            lowLatency ? "; Dolby Vision Low-Latency (\"Dolby Vision for TVs in game mode "
                         "(Low-Latency)\", System > Dolby Vision) would send it in that form"
            : DVLowLatencyOn()
                ? "; Dolby Vision Low-Latency is on, and native output did not send it (the "
                  "Dolby Vision page of the player information says why)"
                : "; the driver of this output cannot send Dolby Vision Low-Latency",
            lowLatency ? ", or to turn Dolby Vision Low-Latency on" : "");
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "Dolby Vision",
                                        lowLatency ? CGUIUtils::GetHadesString(59872, 51922)
                                                   : CGUIUtils::GetHadesString(59999, 51689));
}

void CWinSystemGbm::DVLowLatencyOnlyUsed()
{
  // Not while the display's information may be old: its EDID could not be read, or it is gone
  if (m_dvEdidUnread || m_displayGone)
    return;
  const auto info = DVDisplayInfo();
  if (!info || !info->SupportsLowLatencyDolbyVisionOnly())
    return;
  if (m_dvLowLatencyUsedTold.exchange(true))
    return;
  CLog::Log(LOGINFO,
            "DVBridge: the display offers Dolby Vision Low-Latency only (a TV input in its game "
            "mode, LG: Quick Frame Transport; a device between the source and the TV that offers "
            "that form alone; or a display that has no other form), and native output sends it so: "
            "Hades maps the picture to the display, where the TV's own player has the TV map it "
            "with Dolby's processing (Standard). The user is told, once while Kodi runs, that the "
            "game settings of the input turned off bring that back");
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, "Dolby Vision",
                                        CGUIUtils::GetHadesString(63401, 55401));
}

bool CWinSystemGbm::AwaitEdidBack(bool& another)
{
  another = false;
  const bool away = m_dvEdidUnread || m_displayGone;
  // (an EDID was read: the next absence may be waited for again)
  if (!away)
  {
    m_edidWaitSpent = false;
    return false;
  }
  const auto info = DVDisplayInfo();
  // (the EDID known, as the looks at the display leave it: they write it under their lock, also
  // on the thread that draws, AdoptOutput())
  std::vector<uint8_t> known;
  {
    std::unique_lock lookLock(m_displayLookLock);
    known = m_displayEdid;
  }
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !EDID_RETURN::Waits(info && info->SupportsDolbyVision(), !known.empty(), away,
                                        m_displayAsleep, m_edidWaitSpent))
    return false;
  CLog::Log(LOGINFO,
            "DVBridge: the EDID of the display, which takes Dolby Vision, is away as this video starts "
            "({}): it is waited for, {} ms at most (a TV or a receiver that switches on, wakes or changes "
            "its input drops its hot-plug line for a moment)",
            m_displayGone ? "nothing is connected" : "the kernel has none that can be read",
            EDID_RETURN::MAX_MS);
  const auto start = std::chrono::steady_clock::now();
  const uint32_t edidProperty = connector->GetPropertyId("EDID");
  while (true)
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(EDID_RETURN::POLL_MS));
    const int64_t waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    // what the kernel has now, without a probe (nothing is asked of the display)
    bool connected = false;
    std::vector<uint8_t> edid;
    if (drmModeConnector* now =
            drmModeGetConnectorCurrent(m_DRM->GetFileDescriptor(), *connector->GetConnectorId()))
    {
      connected = now->connection != DRM_MODE_DISCONNECTED;
      uint64_t blob = 0;
      for (int i = 0; edidProperty && i < now->count_props; ++i)
        if (now->props[i] == edidProperty)
          blob = now->prop_values[i];
      drmModeFreeConnector(now);
      if (blob)
      {
        if (drmModePropertyBlobPtr data = drmModeGetPropertyBlob(m_DRM->GetFileDescriptor(), blob))
        {
          const auto* bytes = static_cast<const uint8_t*>(data->data);
          edid.assign(bytes, bytes + data->length);
          drmModeFreePropertyBlob(data);
        }
      }
    }
    const EDID_RETURN::Step step = g_application.IsStopping()
                                       ? EDID_RETURN::Step::OUT
                                       : EDID_RETURN::Next(waited, connected, edid, known);
    if (step == EDID_RETURN::Step::WAIT)
      continue;
    if (step == EDID_RETURN::Step::OUT)
    {
      m_edidWaitSpent = true;
      CLog::Log(LOGINFO,
                "DVBridge: the EDID of the display did not come back in {} ms: this video goes on "
                "without native Dolby Vision output, as before; no video waits for it again until an "
                "EDID has been read",
                waited);
      return false;
    }
    CLog::Log(LOGINFO, "DVBridge: the EDID of the display came back after {} ms: {}", waited,
              step == EDID_RETURN::Step::SAME
                  ? "the same one: native Dolby Vision output goes on with this video"
                  : "another one: it is taken as another display, and everything is checked again");
    // (looked at as any video looks at it, which takes what came back)
    std::unique_lock lookLock(m_displayLookLock);
    return CheckDisplayChange(another);
  }
}

bool CWinSystemGbm::CheckDisplayChange(bool& another)
{
  another = false;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return false;
  // Hades: every display is looked at (CDisplayLook): probed where one that offers Dolby Vision
  // was seen, after a failure, or after a hot-plug event of its device (a TV switched off and on,
  // an input setting that changes its EDID: nvidia-drm and i915 read the display's state and EDID
  // again, amdgpu reports what its hotplug handling found); any other one by the EDID that the
  // kernel has now, without a probe (nothing is asked of the display). A display without Dolby
  // Vision used not to be looked at again: one that had none when Kodi started (the TV was off or
  // on another setting) stayed without it, and with the HDR of that EDID, until Kodi started again.
  const auto info = DVDisplayInfo();
  const unsigned int hotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
  const bool hotplug = hotplugs != m_lookHotplugs;
  const unsigned int hotplugsBefore = m_lookHotplugs;
  m_lookHotplugs = hotplugs;
  // Hades: an EDID with a copy of its block 0 was not read whole (CDisplayInfo::BaseBlockCopy()):
  // the output is probed once more for it, with the first video that starts after it was read
  // (where it is probed anyway, nothing more is asked of the display)
  const bool baseCopy = info && info->BaseBlockCopy() && m_displayEdid != m_baseCopyProbedEdid;
  if (baseCopy)
    m_baseCopyProbedEdid = m_displayEdid;
  const CDisplayLook::Read how =
      CDisplayLook::HowToRead(m_dvDisplaySeen, m_dvDisabled, hotplug, baseCopy);
  if (baseCopy)
    CLog::Log(LOGINFO,
              "DVBridge: the display's EDID has a copy of its block 0 at block {} (it was not read "
              "whole): the output is probed again, once for that EDID",
              info->BaseBlockCopy());
  const auto lookStart = std::chrono::steady_clock::now();
  drmModeConnector* probed =
      how == CDisplayLook::Read::PROBE
          ? drmModeGetConnector(m_DRM->GetFileDescriptor(), *connector->GetConnectorId())
          : drmModeGetConnectorCurrent(m_DRM->GetFileDescriptor(), *connector->GetConnectorId());
  const int lookError = errno;
  // (a probe runs the detect of the kernel, which writes what it finds behind the port)
  if (how == CDisplayLook::Read::PROBE)
    CDetectedProperty::DisplayLooked();
  // Nothing was read (the connector was removed, as an output of a DisplayPort hub can be, or the
  // kernel had no memory for it): what was known of the display cannot be taken as what is there.
  // The hot-plug event stays unseen, for the next look, and native output waits as for an EDID
  // that cannot be read (the display information, and with it HDR10, stays as it was).
  if (!probed)
  {
    m_lookHotplugs = hotplugsBefore;
    if (!m_dvEdidUnread.exchange(true))
      CLog::Log(LOGINFO,
                "DVBridge: the display's output could not be read ({}); native Dolby Vision "
                "output waits for a look that reads it",
                strerror(lookError));
    return false;
  }
  const uint32_t edidProperty = connector->GetPropertyId("EDID");
  uint64_t blob = 0;
  for (int i = 0; edidProperty && i < probed->count_props; ++i)
    if (probed->props[i] == edidProperty)
      blob = probed->prop_values[i];
  const bool disconnected = probed->connection == DRM_MODE_DISCONNECTED;
  drmModeFreeConnector(probed);
  if (disconnected)
  {
    if (!m_displayGone.exchange(true))
      CLog::Log(LOGINFO, "DVBridge: the display is disconnected");
    KODI::SETTINGS::PROFILES::COMPARE::End("the display was disconnected");
    return false;
  }
  const bool back = m_displayGone.exchange(false);
  another = back;
  if (back)
    CLog::Log(LOGINFO, "DVBridge: the display is connected again");
  // The contents are compared: the kernel can give a new EDID the id of an earlier one.
  std::vector<uint8_t> edid;
  if (blob)
  {
    if (drmModePropertyBlobPtr data = drmModeGetPropertyBlob(m_DRM->GetFileDescriptor(), blob))
    {
      const auto* bytes = static_cast<const uint8_t*>(data->data);
      edid.assign(bytes, bytes + data->length);
      drmModeFreePropertyBlob(data);
    }
  }
  // No EDID, or one that cannot be read (a TV waking up): the display information stays as it was
  // (HDR10 is never lost to a read at the wrong moment), and native output waits for the next
  // video where the display was probed.
  std::shared_ptr<const UTILS::CDisplayInfo> changed;
  const bool same = !edid.empty() && edid == m_displayEdid;
  if (!edid.empty() && !same)
    changed = UTILS::CDisplayInfo::Create(edid);
  const CDisplayLook::Outcome outcome =
      CDisplayLook::Of(how, edid.empty(), same, changed != nullptr);
  CLog::Log(LOGDEBUG, "DVBridge: the display was looked at ({}) in {:.2f} ms: {}",
            how == CDisplayLook::Read::PROBE ? "probed" : "the EDID that the kernel has",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lookStart)
                .count(),
            outcome.adopt ? "another EDID" : same ? "the same EDID" : "no EDID that can be read");
  if (baseCopy && same)
    CLog::Log(LOGINFO, "DVBridge: the EDID read again is the same one, with the copy of block 0: "
                       "it is used as it is (the copy is no CTA block, and nothing of it is taken)");
  if (outcome.unread)
  {
    if (!m_dvEdidUnread.exchange(true))
      CLog::Log(LOGINFO, "DVBridge: the display's EDID could not be read; native Dolby Vision "
                         "output waits for the next video");
    return back;
  }
  if (outcome.read)
  {
    m_dvEdidUnread = false;
    // (an EDID was read: the next absence may be waited for again)
    m_edidWaitSpent = false;
  }
  if (!outcome.adopt)
    return back;
  another = true;
  const bool dvChanged = AdoptDisplayEdid(
      edid, changed,
      std::string(how == CDisplayLook::Read::PROBE ? "probed" : "read from the kernel") +
          " when this video started");
  return back || dvChanged;
}

bool CWinSystemGbm::AdoptDisplayEdid(const std::vector<uint8_t>& edid,
                                     const std::shared_ptr<const UTILS::CDisplayInfo>& changed,
                                     const std::string& when)
{
  CDRMConnector* const connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  // What was known of the display, against which the log tells what it takes now
  const auto info = DVDisplayInfo();
  const auto hdrInfo = DisplayInfo();
  m_displayEdid = edid;
  SetDVConverterDisplay(edid);
  {
    // Hades: of the decisions of HDR too: both are of the display that is there now
    std::unique_lock lock(m_infoLock);
    m_dvInfo = changed;
    m_info = changed;
  }
  // Hades: ... and what the display now says of stereoscopic 3D
  if (SetStereoEdid(edid))
    CLog::Log(LOGINFO, "3D output: the display now {} that it takes stereoscopic 3D",
              m_stereoDisplay ? "says" : "does not say");
  // Hades: ... and who it is, for the audio engine (as InitWindowSystem() says it): the audio output
  // of this display is the one used while the user has chosen none, the next time the engine
  // chooses (ActiveAE::INTERNAL::OutputOfTheDisplay())
  {
    UTILS::DisplayIdentity driven = UTILS::IdentityOfEdid(edid);
    driven.model = EdidDisplayName(edid);
    driven.output = connector ? connector->GetName() : std::string();
    UTILS::CDrivenDisplay::Set(driven);
    // (Hades: ... and the latencies it declares, for the lip sync with the sound on another
    // output: KODI::UTILS::ChooseLipSync())
    UTILS::CDrivenDisplayLatency::Set(UTILS::DeclaredLatencyOfEdid(edid));
    // (Hades: ... and which display it is, for "Try 48 Hz on this display": MODE48::CMode48)
    KODI::WINDOWING::MODE48::CMode48::SetDisplay(edid);
    // (Hades: ... and on which output, for the CEC adapter of that output)
    UTILS::CDrivenOutput::Set(DrivenOutputOf(m_DRM.get(), connector));
  }
  // Only a change of what native output depends on counts (not, for example, the audio formats of
  // a sound bar behind the TV); it also allows the Low-Latency notification again.
  const bool hdmi14bOn = DVHdmi14bOn();
  const bool dvChanged = DV_DISPLAY::Capabilities(info.get(), hdmi14bOn) !=
                         DV_DISPLAY::Capabilities(changed.get(), hdmi14bOn);
  if (dvChanged)
    m_dvDisplayGeneration++;
  if (changed->SupportsDolbyVision())
    m_dvDisplaySeen = true;
  // One line: what the display takes now, against what was known of it
  const auto yes = [](bool b) { return b ? "yes" : "no"; };
  const auto hdr10 = [](const UTILS::CDisplayInfo* i)
  { return i && i->SupportsHDRStaticMetadataType1() && i->SupportsEOTF(UTILS::Eotf::PQ); };
  const auto hlg = [](const UTILS::CDisplayInfo* i)
  { return i && i->SupportsHDRStaticMetadataType1() && i->SupportsEOTF(UTILS::Eotf::HLG); };
  const bool hdrChanged = hdr10(hdrInfo.get()) != hdr10(changed.get()) ||
                          hlg(hdrInfo.get()) != hlg(changed.get());
  CLog::Log(LOGINFO,
            "DVBridge: the display's EDID changed ({}){}: Dolby Vision Standard {} -> {}, HDR10 {} "
            "-> {}, HLG {} -> {}",
            when, dvChanged || hdrChanged ? ", and what it takes" : "",
            yes(info && info->SupportsStandardDolbyVision()),
            yes(changed->SupportsStandardDolbyVision()), yes(hdr10(hdrInfo.get())),
            yes(hdr10(changed.get())), yes(hlg(hdrInfo.get())), yes(hlg(changed.get())));
  // ... and the following of displays ranks the output in use by what it has now
  if (m_displayWatch && connector)
    m_displayWatch->SetInUseDolbyVision(connector->GetType() == "HDMI-A" &&
                                        changed->SupportsStandardDolbyVision());
  // told again only when the display enters that state (not for another change of its EDID, such
  // as the audio formats of a sound bar that wakes up)
  if (changed->UhdLimitedToHdmi14() && !(info && info->UhdLimitedToHdmi14()))
    m_limitedInputPending = true;
  return dvChanged;
}

void CWinSystemGbm::AdoptDisplayAfterHotplug(const std::vector<uint8_t>& edid)
{
  bool back = false;
  bool dvChanged = false;
  {
    std::unique_lock lookLock(m_displayLookLock);
    // (the bytes are compared: the kernel can give a new EDID the id of an earlier one. The display
    // that is known, connected again, is left to the look of the next video, as before.)
    if (edid.empty() || edid == m_displayEdid)
      return;
    const std::shared_ptr<const UTILS::CDisplayInfo> changed = UTILS::CDisplayInfo::Create(edid);
    // One that cannot be read replaces nothing, as when a video starts (CDisplayLook::Of())
    if (!changed)
    {
      CLog::Log(LOGINFO, "Display: after a hot-plug event the display has an EDID that cannot be "
                         "read: what is known of the display stays until it can be read");
      return;
    }
    back = m_displayGone.exchange(false);
    m_dvEdidUnread = false;
    m_edidWaitSpent = false;
    CLog::Log(LOGINFO,
              "Display: after a hot-plug event the display on {} is another one ({}): what Kodi "
              "knows of it (HDR, Dolby Vision, 3D, its sound) is of this one from now on",
              m_DRM && m_DRM->GetConnector() ? m_DRM->GetConnector()->GetName() : "the output",
              EdidDisplayName(edid).empty() ? std::string("no name in its EDID")
                                            : EdidDisplayName(edid));
    dvChanged = AdoptDisplayEdid(edid, changed, "probed after a hot-plug event");
  }
  // As DVNewVideo() does after a look that found another display, and as a move to another output
  // does (OnOutputMoved()): what failed on the display before counts no more
  if (back || dvChanged)
    ForgetDisplayFailures("the next video");
  OnOutputMoved();
}

void CWinSystemGbm::ForgetDisplayFailures(const char* video)
{
  std::unique_lock lock(m_dvRetryLock);
  m_hdr10TunnelRetry.Forget();
  if (m_hdr10TunnelDisabled.exchange(false))
    CLog::Log(LOGINFO, "DVBridge: HDR over the tunnel is tried again, after the display changed");
  m_dvRetryBackoff = 0;
  m_dvRetryWait = 0;
  if (!m_dvDisabled.exchange(false))
    return;
  if (m_dvEdidUnread)
    CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output is allowed again after the display "
                       "changed, from the next video whose EDID can be read");
  else
    CLog::Log(LOGINFO,
              "DVBridge: native Dolby Vision output is tried again with {}, after the display "
              "changed",
              video);
}

const char* CWinSystemGbm::DVEndOfStreamUnfit() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  if (!mode)
    return "there is no mode of an atomic output";
  DVBRIDGE::EndOfStreamOutput out;
  out.modeOnOutput = drm->IsSelectedModeCommitted();
  out.transportMode = IsDVTransportMode(*mode, OnlyRaster(m_dvRaster.width, m_dvRaster.height));
  out.windowWidth = m_nWidth;
  out.windowHeight = m_nHeight;
  out.sourceWidth = drm->GetResolutionWidth();
  out.sourceHeight = drm->GetResolutionHeight();
  return DVBRIDGE::EndOfStreamUnfit(out, m_dvRaster.width, m_dvRaster.height);
}

bool CWinSystemGbm::RequeueHdr10TunnelEntry()
{
  // Unlike Dolby Vision, the HDR tunnel leaves HDR_OUTPUT_METADATA to Kodi.
  // Retry only an outstanding change. Never replace a later request or a clear.
  if (!m_hdrBefore)
    return true;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !m_hdrBlob.IsValid() || m_hdrBlob.Get() != m_queuedHdrMetadata)
    return false;
  if (m_hdrBefore->request == drm->RequestGeneration())
    return true;
  const auto next = drm->RequestValue(connector, "HDR_OUTPUT_METADATA");
  if (next ? next != m_queuedHdrMetadata
           : !drm->AddProperty(connector, "HDR_OUTPUT_METADATA", *m_queuedHdrMetadata))
    return false;
  CHDRSignal::Requeued(m_hdrBefore, drm->RequestGeneration());
  return true;
}

void CWinSystemGbm::RetryHdr10TunnelLight()
{
  // FinishRequest discarded the first request, including its optional levels. Only
  // carry those levels again while the original HDR signal is still on this connector.
  auto& levels = m_frameLight;
  if (!levels.next || !m_hdrBefore || m_hdrBlob.Get() != levels.next ||
      m_queuedHdrMetadata != levels.next)
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (drm && drm->TryFrameLight(levels.next, levels.id))
    CHDRSignal::Requeued(m_hdrBefore, drm->RequestGeneration());
}

bool CWinSystemGbm::FlipDVBridgePage(COutputHandover& state,
                                     bool restore,
                                     DVFlip* flip,
                                     bool withMode)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_GBM || !state.HoldsOutput())
    return false;
  // Hades: a change of mode that was held, and that the frame of native output that should have
  // made it did not (the driver refused it), goes out with the restoration: told with it
  // (CHeldModeAnnouncement; the frames are told by the caller)
  if (restore)
    AnnounceHeldModeChange(false);
  auto& surface = m_GBM->GetDevice().GetSurface();
  auto* bo = surface.LockTransactionalBuffer();
  // The output state of the transport, or of before it; for a restoration that ends a wait after a
  // video (m_dvRestoreRequeue), what Kodi has asked for since then goes after it, in the same commit.
  const auto stage = [&](bool restoring)
  {
    // Hades: what Kodi's settings say now of the colour range and format goes in place of what was
    // found (the user may have changed one meanwhile), in this commit, before the first frame of
    // what follows
    if (restoring)
      HandBackIntents(state);
    const bool staged = state.PutInRequest(*drm, restoring);
    if (staged && restoring && m_dvRestoreRequeue)
      RequeueOutputProperties();
    // Hades: ... and the depth of the link for what the ordinary output carries after it, or for
    // the video whose change of mode it goes with (LinkDepth.h): the end of the transport sets the
    // head again anyway. The transport put back the depth it found; SDR of 8 bits goes on at 8.
    if (staged && restoring)
      QueueLinkDepth(m_linkNextContent.value_or(CurrentLinkContent()), true,
                     "with the end of native Dolby Vision", true);
    return staged;
  };
  bool valid = bo != nullptr;
  if (valid && !restore)
  {
    const auto mode = drm->GetSelectedMode();
    const auto format = gbm_bo_get_format(bo);
    // (Hades: of the size that native output was taken in)
    valid = static_cast<int>(gbm_bo_get_width(bo)) == m_dvRaster.width &&
            static_cast<int>(gbm_bo_get_height(bo)) == m_dvRaster.height &&
            (format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_ARGB8888) && mode &&
            IsDVTransportMode(*mode, OnlyRaster(m_dvRaster.width, m_dvRaster.height));
  }
  bool accepted = false;
  bool inPlace = true;
  bool ahead = false;
  bool waits = false; // (Hades: nothing is committed, for the mode on the output: below)
  // nvidia-drm: leaving the transport raises the depth from 8 bpc to the driver's choice on the
  // same mode, which NVKMS applies to the running head, and moves the HDMI link from an
  // unscrambled to a scrambled TMDS rate at 2160p24 to 30. Once (RTX 4080, LG C5) the TV lost
  // the signal right after that and never got it back, while Kodi went on normally. Commit the
  // original properties with the head off, then turn it on again: NVKMS brings the head and
  // the link up from scratch, as when the display is switched on. Not while the display is
  // meant to be off (DPMS): the in-place restore keeps it off, and turning it on later is a full
  // modeset anyway. The kernel backends already get a full modeset when their tunnel property
  // changes.
  // Not either where the restoration is committed with the mode that Kodi sets next
  // (withMode, see SetFullScreen() of the GLES context): turning the head on in the
  // mode of the video and setting the next mode right after it are two changes of the HDMI link
  // in a row. In the tests of 2026-10-14 (RTX 4080 SUPER, LG C5) going back that way to a GUI
  // mode that needs HDMI FRL (2160p at 119.88 Hz, or at 60 Hz with 12 bits) took 2.5 to 3.8 s,
  // against 1.3 s when an HDR10 video ended; twice NVKMS waited more than its 3 s for the
  // display engine ("Lost display notification"), and from then on no flip came and the head
  // could not be set again. With the next mode in the same commit the output changes once, as
  // when an HDR10 video ends; that mode is another one, so the head is set from scratch anyway.
  // Hades: ... but where every change of mode goes out with the head turned off and on (a dual-mode
  // DisplayPort connector, ModeFromScratch()): there the restoration with the mode that Kodi sets
  // next goes out so too, one bring-up of the head and the link in the new mode; in place, the TV
  // took no change of the rate there (issue #4)
  // (Hades: also after a new window, with the first frame of it, for a mode of another size:
  // CModeChangeHold::DVRestoreInNewWindow(). The decision: NVIDIA_DUAL_MODE::RestoreRestarts(),
  // which a test builds on the host.)
  const bool fromScratch = withMode && state.HeldLinkFromScratch() && ModeFromScratch();
  // Hades: ... and with every driver where somebody asked for the signal to be sent again, with the
  // output off for as long as that takes (LinkAgain.h)
  const auto leaveOff = restore ? m_linkAgain.LeaveOff() : std::chrono::milliseconds::zero();
  if (valid && restore &&
      NVIDIA_DUAL_MODE::RestoreRestarts(
          withMode, fromScratch, drm->IsActive(),
          state.HeldDriver() == COutputHandover::Driver::NVIDIA_DRM || leaveOff.count() > 0))
  {
    drm->SetActive(false);
    const bool off = drm->FlipPageTransactional(stage(true) ? bo : nullptr, true);
    drm->SetActive(true);
    if (off)
    {
      if (leaveOff.count() > 0)
        KODI::TIME::Sleep(leaveOff);
      // If turning it on is refused, the head stays off with the original properties until the
      // retry of EndDVBridge() (once a second) repeats this: the in-place restore would be the
      // same commit.
      inPlace = false;
      accepted = drm->FlipPageTransactional(stage(true) ? bo : nullptr, true);
      if (accepted)
        CLog::Log(LOGINFO, "DVBridge: output turned off and on again to leave native Dolby "
                           "Vision{}",
                  fromScratch ? ", with the change of mode that follows, so that the link starts "
                                "from scratch in it"
                              : "");
      else
        CLog::Log(state.TakeRefusalNotice() ? LOGWARNING : LOGDEBUG,
                  "DVBridge: turning the output on again after native Dolby Vision was refused");
    }
    else
      CLog::Log(state.TakeRefusalNotice() ? LOGWARNING : LOGDEBUG,
                "DVBridge: turning the output off to leave native Dolby Vision was refused; "
                "restoring the output in place");
  }
  // Hades: the entry into native output where it brings the link up from scratch (nvidia-drm on a
  // dual-mode DisplayPort connector that it drives as HDMI: NVIDIA_DUAL_MODE::LinkFromScratch(),
  // issue #4). There the transport never goes out with a change of mode (the mode goes out alone
  // first: CModeChangeHold::StartHolds(), CDVModeMove::Moves()): while the mode that it would go
  // out in is not the one on the output (a modeset pending, or a change of mode that the driver
  // refused and that fell back to the mode before it), nothing is committed and the frame is not
  // shown, which ends native output for the video after two seconds of them (fail closed: the TV
  // keeps the picture it has, and the video goes on in the ordinary output). In the mode on the
  // output the transport enters with the head turned off and on, as it leaves: NVKMS brings the
  // head and the link up from scratch with the Dolby InfoFrame from their first frame, instead of
  // changing the InfoFrames and the depth of a running link. Once per capture: if turning it off
  // or on is refused, the frames after it enter in place, as on an HDMI connector. The display
  // being meant to be off (DPMS) keeps the entry in place, which keeps it off.
  if (valid && !restore && !state.TransportOn() && state.HeldLinkFromScratch() && drm->IsActive())
  {
    // (Hades: the mode on the output by what the kernel has, else by what Kodi's commits put there,
    // whatever modeset is pending since: NVIDIA_DUAL_MODE::EntersInMode())
    const std::optional<bool> onCrtc = drm->SelectedModeOnCrtc();
    const bool committed = drm->SelectedModeOnOutput();
    if (!NVIDIA_DUAL_MODE::EntersInMode(onCrtc, committed))
    {
      inPlace = false;
      waits = true;
      if (state.TakeEntryNotice())
      {
        const auto* mode = drm->GetSelectedMode();
        CLog::Log(LOGWARNING,
                  "DVBridge: native Dolby Vision waits: the mode {}x{} ({} kHz) that it would go "
                  "out in is not the one on the output yet (a change of mode pending, or one that "
                  "the driver refused: the kernel {}; Kodi's commits {}; a modeset {}pending), and "
                  "on connector {} the transport does not go out with a change of mode",
                  mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, mode ? mode->clock : 0,
                  !onCrtc ? "could not be asked" : *onCrtc ? "has it" : "has another mode, or the output off",
                  committed ? "put it there" : "did not put it there",
                  drm->ModesetPending() ? "" : "not ",
                  drm->GetConnector() ? drm->GetConnector()->GetName() : "none");
      }
    }
    else if (state.TakeEntryRestart())
    {
      // (Hades: a modeset pending that changes no mode, the colorimetry of the renderer of the
      // video among them, goes out with this entry, which is a modeset in the mode on the output)
      if (drm->ModesetPending())
        CLog::Log(LOGINFO,
                  "DVBridge: the mode that native Dolby Vision goes out in is the one on the "
                  "output (the kernel {}); the modeset that is pending changes no mode and goes "
                  "out with the entry",
                  !onCrtc ? "could not be asked; Kodi's commits put it there" : "has it");
      drm->SetActive(false);
      const bool off = drm->FlipPageTransactional(stage(false) ? bo : nullptr, true);
      drm->SetActive(true);
      if (off)
      {
        // If turning it on is refused, the head stays off with the transport until a frame after it
        // turns it on in place (the same commit) or native output ends (restored off and on)
        inPlace = false;
        accepted = drm->FlipPageTransactional(stage(false) ? bo : nullptr, true);
        CLog::Log(accepted ? LOGINFO : LOGWARNING,
                  "DVBridge: native Dolby Vision {} on connector {}, which brings its link up "
                  "from scratch",
                  accepted ? "entered with the output turned off and on again"
                           : "could not turn the output on again with the transport",
                  drm->GetConnector() ? drm->GetConnector()->GetName() : "none");
      }
      else
        CLog::Log(LOGWARNING, "DVBridge: turning the output off to enter native Dolby Vision was "
                              "refused; entering in place");
    }
  }
  // Hades: native output that enters again after somebody asked for the signal to be sent again
  // (LinkAgain.h): this entry is the signal that the display has to take in the end, so the output
  // is off for as long before it too. Only the drivers whose entry sets the output up again anyway:
  // nvidia-drm changes a running head, and enters as it does for every video. Turned on by the
  // commit below, the one of every entry.
  if (valid && !restore && inPlace && !accepted && !state.TransportOn() && drm->IsActive() &&
      state.HeldDriver() != COutputHandover::Driver::NVIDIA_DRM &&
      !(state.HeldHdr10Tunnel() && ((flip && !flip->entryReady) || m_hdr10Plus.RetryNeeded())))
  {
    const auto entryOff = m_linkAgain.EntryOff(LINK_AGAIN::NowMs());
    if (entryOff.count() > 0)
    {
      drm->SetActive(false);
      const bool off = drm->FlipPageTransactional(stage(false) ? bo : nullptr, true);
      drm->SetActive(true);
      if (off)
        KODI::TIME::Sleep(entryOff);
      CLog::Log(LOGINFO,
                "Signal sent again: {}",
                off ? StringUtils::Format("the output is off for {} ms before native output "
                                          "enters",
                                          entryOff.count())
                    : std::string("the driver refused to turn the output off before native output "
                                  "enters, which enters as always"));
    }
  }
  if (!accepted && inPlace)
  {
    const bool tunnel = state.HeldHdr10Tunnel();
    if (tunnel && restore)
      ResetHDR10Plus();
    // Never put another picture under a packet that could not be removed.
    if (tunnel && ((flip && !flip->entryReady) || m_hdr10Plus.RetryNeeded()))
      valid = false;
    if (valid)
      valid = stage(restore);
    // Entering and leaving the transport change the output (depth, dither, InfoFrames) and need a
    // modeset; the transport frames in between change only the framebuffer. A modeset still
    // pending in Kodi (m_need_modeset) is allowed by FlipPageTransactional() itself.
    const bool modeset = restore || !state.TransportOn();
    ahead = flip && flip->fenced && flip->ahead && !restore;
    const bool carriesLight = tunnel && !modeset && m_frameLight.next && m_hdrBefore &&
                              m_hdrBefore->request == drm->RequestGeneration();
    accepted = drm->FlipPageTransactional(valid ? bo : nullptr, modeset, &ahead);
    if (!accepted && valid && flip && flip->fenced)
    {
      // Refused with its fences, as a commit that does not wait or as one that does: the same
      // frame without them, the way that waits, as every transport frame used to be
      // committed. The refusal closed the in-fence, so the GPU work of the frame is waited
      // for here.
      ahead = false;
      flip->refused = true;
      FinishDVBridgeRendering();
      valid = stage(restore);
      if (valid && tunnel)
      {
        if (const auto value = m_hdr10Plus.PendingValue())
          valid = drm->GetConnector() &&
                  drm->AddProperty(drm->GetConnector(), CHDR10PlusOutput::PROPERTY, *value);
        if (valid && carriesLight)
          RetryHdr10TunnelLight();
      }
      accepted = drm->FlipPageTransactional(valid ? bo : nullptr, modeset);
    }
    if (tunnel)
    {
      if (accepted)
      {
        if (m_hdr10Plus.PendingValue())
          HDR10PlusCommitted();
        m_hdr10Plus.HeldModeCommitted();
      }
      else
      {
        m_hdr10Plus.Discarded();
        // A rejected picture does not establish that the display refused the levels.
        if (carriesLight)
          m_frameLight.deferred = true;
      }
    }
  }
  if (flip)
  {
    flip->ahead = accepted && ahead;
    // Hades: (not a frame that could not be staged, which says nothing of the driver)
    flip->rejected = valid && !waits && !accepted;
  }
  surface.CompleteTransactionalBuffer(accepted, accepted && ahead);
  if (accepted && restore)
  {
    m_linkAgain.Left(LINK_AGAIN::NowMs());
    surface.EndTransactionalMode();
    // Hades: the output is read back, and what is not as it was found is set again
    // (COutputHandover::Finish()), which lets the capture go
    state.HandBackTaken(*drm);
  }
  else if (accepted)
    state.MarkTransportOn();
  else if (restore)
    // Hades: the driver is asked about each change of what gives the output back, and what it
    // would not take is left out of the next try
    state.HandBackRefused(*drm);
  if (restore)
    HeldModeChangeCommitted(accepted, false);
  return accepted;
}

bool CWinSystemGbm::FlipDVBridgeAgain(COutputHandover& state)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_GBM || !state.HoldsOutput() || !state.TransportOn() || drm->HasPendingRequest())
    return false;
  // The buffer that is the scanout stays one: nothing of the surface changes. The properties are
  // those of every transport frame, unchanged (Stage()), and nothing else: the kernel takes it as a
  // flip to the same buffer, and its commit returns with that flip, with every driver.
  gbm_bo* bo = m_GBM->GetDevice().GetSurface().ScanoutBuffer();
  return bo && drm->FlipPageTransactional(state.PutInRequest(*drm, false) ? bo : nullptr, false);
}

bool CWinSystemGbm::OtherTiming(const RESOLUTION_INFO& res) const
{
  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const drmModeModeInfo* now = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  // (a 48 Hz mode made for the video, "Try 48 Hz on this display", has no place among the modes of
  // the connector: it goes out with the HDR signalling of its video as any other mode does)
  if (drmModeModeInfo made; now && !res.strDoubledFrom.empty())
    return m_DRM->DoubledModeOf(res, made) &&
           !CCommittedMode<drmModeModeInfo>::SameTiming(made, *now);
  const int index = std::atoi(res.strId.c_str());
  if (!connector || !now || res.strId.empty() || index < 0 || index >= connector->GetModesCount())
    return false;
  // Another mode: with the same one there is no change of mode to wait for
  const drmModeModeInfo& next = *connector->GetModeForIndex(index);
  return next.clock != now->clock || next.hdisplay != now->hdisplay ||
         next.hsync_start != now->hsync_start || next.hsync_end != now->hsync_end ||
         next.htotal != now->htotal || next.hskew != now->hskew ||
         next.vdisplay != now->vdisplay || next.vsync_start != now->vsync_start ||
         next.vsync_end != now->vsync_end || next.vtotal != now->vtotal ||
         next.vscan != now->vscan || next.flags != now->flags;
}

bool CWinSystemGbm::DVTransportModeOf(const RESOLUTION_INFO& res) const
{
  // Hades: the mode of the connector that res names carries the transport, at a rate that the
  // display takes for native output (CDVModeMove)
  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  if (!connector || index < 0 || index >= connector->GetModesCount())
    return false;
  const drmModeModeInfo& mode = *connector->GetModeForIndex(index);
  // (Hades: at 1920x1080 the display takes every rate of the transport)
  return IsDVTransportMode(mode, DVRasters()) &&
         (DVBRIDGE::IsRaster1080(mode.hdisplay, mode.vdisplay) ||
          NativeDVTakesRate(ModeRate(mode)));
}

CModeChangeHold::Change CWinSystemGbm::ModeChangeOf(const RESOLUTION_INFO& res) const
{
  CModeChangeHold::Change change;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  change.atomic = drm != nullptr;
  change.active = drm && drm->IsActive();
  // The window and its buffer stay as they are: a mode of their size
  change.sameWindow = res.iWidth == m_nWidth && res.iHeight == m_nHeight;
  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  const drmModeModeInfo* mode = connector && index >= 0 && index < connector->GetModesCount()
                                    ? connector->GetModeForIndex(index)
                                    : nullptr;
  change.mode3D = (res.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) != 0 ||
                  (mode && STEREO::LayoutOf(mode->flags) != STEREO::Layout::NONE);
  // (what PrepareStereoInfoFrame(), CheckStereoInfoFrame() and CheckStereoOutput() have nothing
  // to do for, which come with the commit of a mode)
  change.stereoBusy = IsSplitStereoMode(GetGfxContext().GetStereoMode()) ||
                      StereoInfoFrameActsWith(res) || m_stereoLayout != STEREO::Layout::NONE ||
                      m_stereoRefusedFramePacking || m_stereoRefusedHalfModes ||
                      m_stereoRefusedInfoFrame;
  change.captured = NativeDVOutputInUse();
  change.timingChanges = OtherTiming(res);
  change.linkFromScratch = DVLinkFromScratch();
  change.modeFromScratch = ModeFromScratch();
  return change;
}

bool CWinSystemGbm::StereoInfoFrameActsWith(const RESOLUTION_INFO& res) const
{
  if (!m_stereoInfoFrame.IsValid())
    return false;
  // (the mode of res by its place in the list of the connector, as PrepareStereoInfoFrame() asks it
  // of the mode selected for res)
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const std::vector<STEREO::Mode> modes =
      m_DRM ? m_DRM->GetStereoModes() : std::vector<STEREO::Mode>{};
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  if (!connector || index < 0 || static_cast<size_t>(index) >= modes.size())
    return true;
  const STEREO::Mode& mode = modes[index];
  const bool driverTells =
      STEREO::DriverTells(mode, STEREO::LayoutOf(mode.flags) == STEREO::Layout::NONE,
                          connector->SupportsProperty(STEREO::NVIDIA_3D_AVI_CTA_VIC));
  return STEREO::InfoFrameStepWithPlainMode(m_stereoInfoFrameLayout, m_stereoInfoFrameEnds,
                                            driverTells, m_stereoInfoFrameNoEnd);
}

bool CWinSystemGbm::DVLinkFromScratch() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || connector->GetType() != "DP" ||
      !connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
    return false;
  return NVIDIA_DUAL_MODE::LinkFromScratch(
      "DP", connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY));
}

bool CWinSystemGbm::ModeFromScratch() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  return (!advanced || advanced->m_videoDualModeRestart) && DVLinkFromScratch();
}

bool CWinSystemGbm::OtherThanOnOutput(const RESOLUTION_INFO& res) const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  const int index = std::atoi(res.strId.c_str());
  // (Hades: as OtherTiming())
  if (drmModeModeInfo made; connector && !res.strDoubledFrom.empty())
    return drm->DoubledModeOf(res, made) &&
           CCommittedMode<drmModeModeInfo>::Differs(made, drm->ModeOnOutput(),
                                                    drm->GetSelectedMode());
  if (!connector || res.strId.empty() || index < 0 || index >= connector->GetModesCount())
    return false;
  return CCommittedMode<drmModeModeInfo>::Differs(*connector->GetModeForIndex(index),
                                                  drm->ModeOnOutput(), drm->GetSelectedMode());
}

bool CWinSystemGbm::ModeChangeRestarts(const RESOLUTION_INFO& res) const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
    return false;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  return NVIDIA_DUAL_MODE::ModeChangeRestarts(
      connector->GetType(), connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY),
      !advanced || advanced->m_videoDualModeRestart, drm->IsActive(), OtherThanOnOutput(res));
}

void CWinSystemGbm::FlipModeFromScratch(const RESOLUTION_INFO& res)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto on = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  const std::string name = drm->GetConnector() ? drm->GetConnector()->GetName() : "none";
  // The new mode with the head off, with the frame that the change of mode shows; then on again:
  // NVKMS brings the head and the link up from scratch in the new mode, as when native Dolby Vision
  // leaves (FlipDVBridgePage()). A refusal of the first commit falls back to the request before it
  // (the head on, the mode before): the second one then makes the change in place, as before.
  // (Hades: the pixel clocks of the mode on the output and of the new one, and how long the output
  // was off, for the log: a TV that gets the same clock back after a short gap may not take it for
  // a new signal)
  const drmModeModeInfo* was = drm->ModeOnOutput();
  const int clockBefore = was ? static_cast<int>(was->clock) : 0;
  const drmModeModeInfo* next = drm->GetSelectedMode();
  const int clockAfter = next ? static_cast<int>(next->clock) : 0;
  drm->SetActive(false);
  FlipPage(true, false, false);
  const auto offAt = std::chrono::steady_clock::now();
  const bool off = !drm->LastCommitRefused() && !on();
  drm->SetActive(true);
  FlipPage(false, false, false);
  const auto offMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - offAt)
          .count();
  if (on())
  {
    if (off)
      CLog::Log(LOGINFO,
                "The change of mode to {}x{} @ {:.3f} Hz went out with the output turned off and on "
                "again on connector {} (off for {} ms; pixel clock {} kHz before, {} kHz after), so "
                "that its link starts from scratch in the new mode (a dual-mode DisplayPort "
                "connector that the graphics card drives as HDMI; advancedsettings.xml: "
                "dualmoderestart)",
                res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, name, offMs, clockBefore,
                clockAfter);
    else
      CLog::Log(LOGWARNING,
                "Turning the output off for the change of mode to {}x{} @ {:.3f} Hz was refused on "
                "connector {} (pixel clock {} kHz before, {} kHz after): the mode went out in place, "
                "as before",
                res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, name, clockBefore,
                clockAfter);
    return;
  }
  // The driver can refuse to turn it on: it is asked again with the frames after it, after 1 s and
  // then less often (OutputLeftOff()), as after a flip that did not come
  CLog::Log(LOGERROR,
            "The output could not be turned on again after the change of mode to {}x{} @ {:.3f} Hz "
            "on connector {}: it is asked to again, after 1 s and then less often",
            res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, name);
  drm->AllowModeset();
  OutputLeftOff();
}

bool CWinSystemGbm::DVModeChangeJoins(const COutputHandover& state,
                                      const RESOLUTION_INFO& res) const
{
  // Hades: with every backend. nvidia-drm turns the output off and on otherwise, in the mode of
  // the video, before the mode that Kodi sets next (two changes of the HDMI link in a row, which
  // lost a notification of its display engine in the tests of 2026-10-14); amdgpu and i915 make a
  // full modeset to end the transport, in the mode of the video, and another one for the next mode
  // (two changes of the display). In the commit of that mode, the display changes once.
  if (!state.HoldsOutput())
    return false;
  // Hades: ... and a change of another window size where every change of mode goes out with the
  // head turned off and on, after its window is made (DVRestoreInNewWindow())
  return CModeChangeHold::DVRestoreGoesWithMode(DVRestoreChangeOf(state, res));
}

bool CWinSystemGbm::DVRestoreInNewWindow(const COutputHandover& state,
                                         const RESOLUTION_INFO& res) const
{
  return state.HoldsOutput() &&
         CModeChangeHold::DVRestoreInNewWindow(DVRestoreChangeOf(state, res));
}

CModeChangeHold::Change CWinSystemGbm::DVRestoreChangeOf(const COutputHandover& state,
                                                         const RESOLUTION_INFO& res) const
{
  CModeChangeHold::Change change = ModeChangeOf(res);
  // (the state of the bridge that the caller has, which is the one captured)
  change.captured = true;
  // (Hades: ... whose link starts from scratch only where it did for native output: what
  // FlipDVBridgePage() turns the head off and on for)
  change.linkFromScratch = change.linkFromScratch && state.HeldLinkFromScratch();
  return change;
}

bool CWinSystemGbm::ModeAfterVideo(RESOLUTION_INFO& res) const
{
  // As CGraphicContext::SetFullScreenVideo(): when a video stops, Kodi goes back to the resolution
  // of the GUI, unless the refresh rate is adjusted when a video starts only.
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || settings->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) ==
                       ADJUST_REFRESHRATE_ON_START)
    return false;
  RESOLUTION target = RES_DESKTOP;
  if (CDisplaySettings::GetInstance().GetCurrentResolution() > RES_DESKTOP)
    target = CDisplaySettings::GetInstance().GetCurrentResolution();
  res = CDisplaySettings::GetInstance().GetResolutionInfo(target);
  return true;
}

bool CWinSystemGbm::DVEndWaitsForMode(const COutputHandover& state) const
{
  RESOLUTION_INFO target;
  return ModeAfterVideo(target) && DVModeChangeJoins(state, target);
}

bool CWinSystemGbm::HoldModeChange(RESOLUTION_INFO& res)
{
  // As SetFullScreen() does, but the commit: the mode is chosen, and the next commit carries it.
  // (Not where the other subsystems were told of this change already: the end of native output
  // joined to the change of mode, whose commit made it.)
  if (m_displayLostSent)
    return false;
  VideoSeen();
  const drmModeModeInfo* before = m_DRM->GetSelectedMode();
  if (!m_DRM->SetMode(res))
    return false;
  // The other subsystems are told of the change with the commit that makes it, not now
  // (CHeldModeAnnouncement): VideoPlayer goes on meanwhile, and decodes the picture whose output
  // then goes out with the mode.
  m_DRM->SetVideoMode(res, nullptr);
  m_modeHeldFrom = before;
  m_modeAnnounce.Held();
  m_heldGuiFlips = true;
  m_heldGuiShown = 0;
  m_modeHold.Start(std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                       .count());
  CLog::Log(LOGINFO,
            "The change of mode to {}x{} @ {:.3f} Hz waits for the output of the video that opens "
            "(at most {} ms), to go out in one commit with it",
            res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, CModeChangeHold::START_MS);
  return true;
}

bool CWinSystemGbm::FlipHeldGui()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_GBM || !m_heldGuiFlips || !m_modeHold.GuiGoesOn())
    return false;
  // The buffer that was drawn, as FlipPage() takes it; committed alone, its flip waited for, in
  // the mode on the screen: the mode and what Kodi has queued wait for the commit that ends the
  // hold. The window keeps its size in a hold, and so does what a frame sets on the plane.
  struct gbm_bo* bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  if (bo && drm->FlipPageAlone(bo))
  {
    ++m_heldGuiShown;
    return true;
  }
  // (Hades: that buffer never reached the screen: CGBMSurface::GiveBackRefused())
  m_GBM->GetDevice().GetSurface().GiveBackRefused(bo);
  m_heldGuiFlips = false;
  CLog::Log(LOGWARNING, "A frame of the GUI could not be shown while the change of mode waits: the "
                        "display keeps the picture it has until then");
  return false;
}

void CWinSystemGbm::AnnounceModesetGivenUp()
{
  // Hades: the output keeps the mode it had (CModesetRetry). What waits for a change of mode (the
  // renderer, the audio of the display) is told of a loss and of the return of the display, as
  // SetFullScreen() tells of a change, so that it looks again at the mode that is on the output.
  m_modesetRefusedAt = std::chrono::steady_clock::now();
  OnLostDevice();
  StartDisplayReset();
}

void CWinSystemGbm::AnnounceHeldModeChange(bool transport)
{
  if (!m_modeAnnounce.Before(transport))
    return;
  // As SetFullScreen() tells of the change that it commits: lost now, back once the delay that the
  // user set has passed after this commit (SendDisplayReset(), after it)
  CLog::Log(LOGDEBUG, "The other subsystems are told of the change of mode that was held, with "
                      "the commit that makes it");
  OnLostDevice();
  StartDisplayReset();
}

void CWinSystemGbm::HeldModeChangeCommitted(bool accepted, bool transport, bool fellBack)
{
  // Hades: the commit of a held change of mode, with the output of the video, that went out as
  // the request before it: each goes out alone, as before the hold (CHeldModeAnnouncement)
  switch (m_modeAnnounce.After(accepted, transport, fellBack))
  {
    case CHeldModeAnnouncement::Then::MODE_ALONE:
      CLog::Log(LOGWARNING, "The commit of the change of mode with the output of the video was "
                            "refused: the change of mode goes out alone with the next commit, and "
                            "the output of the video after it");
      m_DRM->AllowModeset();
      break;
    case CHeldModeAnnouncement::Then::OUTPUT_AFTER:
      CLog::Log(LOGINFO, "The change of mode {}; the output of the video goes out with the next "
                         "commit",
                accepted ? "went out alone" : "was refused alone too: the mode stays as it was");
      RequeueOutputProperties();
      break;
    default:
      break;
  }
}

bool CWinSystemGbm::EndModeHoldForModeChange()
{
  // (a change of mode that was held and not told yet is not told: this one tells of itself)
  m_modeAnnounce.Dropped();
  const CModeChangeHold::Kind kind = m_modeHold.Holding();
  if (!m_modeHold.ModeChange())
    return false;
  // The mode of a video that never set up its output is not the one on the screen
  if (kind == CModeChangeHold::Kind::START && m_modeHeldFrom)
    m_DRM->ReselectMode(m_modeHeldFrom);
  m_modeHeldFrom = nullptr;
  TellModeHoldEnd();
  return kind == CModeChangeHold::Kind::STOP;
}

void CWinSystemGbm::TellModeHoldEnd()
{
  const auto [kind, end] = m_modeHold.Take();
  if (kind == CModeChangeHold::Kind::NONE)
    return;
  using End = CModeChangeHold::End;
  const bool start = kind == CModeChangeHold::Kind::START;
  // Hades: the next commit carries the mode of the video with its output and first frame, and the
  // HDR10+ metadata of that frame (CHDR10PlusOutput::WithMode())
  m_hdr10Plus.HeldModeReleased(start && end == End::CONFIGURED);
  if (start)
  {
    m_modeHeldFrom = nullptr;
    // (Hades: what the display showed meanwhile)
    CLog::Log(LOGINFO, "{} frames of the GUI were shown in the mode on the screen while the change "
                       "of mode waited",
              std::exchange(m_heldGuiShown, 0));
  }
  switch (end)
  {
    case End::CONFIGURED:
      CLog::Log(LOGINFO, "The change of mode goes out with the output of the video, in one "
                         "commit");
      break;
    case End::MODE:
      CLog::Log(LOGINFO, "The end of the HDR signalling of the video goes out with the change of "
                         "mode that follows it, in one commit");
      break;
    case End::DEADLINE:
      CLog::Log(LOGINFO, "{} did not come in time: {} goes out alone",
                start ? "The output of the video" : "A change of mode",
                start ? "the change of mode" : "the end of the HDR signalling");
      break;
    case End::CANCELLED:
      CLog::Log(LOGINFO, "{} no longer waits: another change of the output came first",
                start ? "The change of mode" : "The end of the HDR signalling");
      break;
    default:
      break;
  }
}
#endif

void CWinSystemGbm::NotifyLimitedInput()
{
  if (!m_limitedInputPending.load(std::memory_order_relaxed))
    return;
  // not before the skin and its language files are loaded
  const auto gui = CServiceBroker::GetGUI();
  if (!gui || !gui->GetSkinInfo() || !m_limitedInputPending.exchange(false))
    return;
  CLog::Log(LOGWARNING, "The display offers 2160p at 50 and 60 Hz only as YCbCr 4:2:0 and has no "
                        "HDMI Forum block: an HDR TV input in its HDMI 1.4 compatibility mode; "
                        "the user is told");
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "HDMI",
                                        CGUIUtils::GetHadesString(59995, 51693), 20000);
}

namespace
{
// Hades: the EDID of a connector read with drmModeGetConnector() (the value of its EDID property
// is the blob of it); empty where it has none
std::vector<uint8_t> EdidOfProbed(int fd, const drmModeConnector& probed, uint32_t edidProperty)
{
  uint64_t blob = 0;
  for (int i = 0; edidProperty && i < probed.count_props; ++i)
  {
    if (probed.props[i] == edidProperty)
      blob = probed.prop_values[i];
  }
  std::vector<uint8_t> edid;
  if (!blob)
    return edid;
  if (drmModePropertyBlobPtr data = drmModeGetPropertyBlob(fd, static_cast<uint32_t>(blob)))
  {
    const auto* bytes = static_cast<const uint8_t*>(data->data);
    edid.assign(bytes, bytes + data->length);
    drmModeFreePropertyBlob(data);
  }
  return edid;
}

// Hades: a resolution as the log and the notifications name it ("3840x2160 @ 59.94 Hz")
std::string ModeText(const RESOLUTION_INFO& res)
{
  return StringUtils::Format("{}x{}{} @ {:.2f} Hz", res.iScreenWidth, res.iScreenHeight,
                             res.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", res.fRefreshRate);
}

// Hades: the look at the modes is made by the application thread, between two frames (it may set
// a mode): posted, never waited for. The window system is the one of then (none where Kodi has
// ended it).
void PostModesLook()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
  };
  auto* call = new Call{};
  call->message.userptr = call;
  // (freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
      gbm->RefreshModes();
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}
} // namespace

const char* CWinSystemGbm::ModesInTheWay(bool* onlyDialog)
{
  MODELIST::Busy busy;
  busy.stopping = g_application.IsStopping();
  const auto gui = CServiceBroker::GetGUI();
  busy.noInterface = !gui || !gui->GetSkinInfo();
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  busy.playing = player && player->IsPlaying();
  // (no video plane, no HDR signalling, no HDR10+, no change of mode held for a video, nothing of
  // native Dolby Vision, no composition over HDR, no output that a flip which did not come turned
  // off: what a move to another output waits for too)
  busy.output = OutputMoveBlocked();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  busy.modeChange = (drm && drm->ModesetPending()) || m_dispReset;
  if (gui)
  {
    CGUIWindowManager& windows = gui->GetWindowManager();
    // (the question to keep a resolution, and the list of the resolutions in the settings, are
    // dialogs: what they show is of the list of before)
    busy.dialog = windows.HasModalDialog(true);
    busy.calibrating = windows.IsWindowActive(WINDOW_SCREEN_CALIBRATION);
    busy.slideshow = windows.IsWindowActive(WINDOW_SLIDESHOW);
  }
  busy.calibrating = busy.calibrating || GetGfxContext().IsCalibrating();
  busy.stereo = GetGfxContext().GetStereoMode() != RenderStereoMode::OFF;
  busy.twoPictures = ShowsTwoPictures();
  const auto power = components.GetComponent<CApplicationPowerHandling>();
  busy.dark = power && !power->GetRenderGUI();
  if (onlyDialog)
    *onlyDialog = MODELIST::OnlyDialogInTheWay(busy);
  return MODELIST::InTheWay(busy);
}

bool CWinSystemGbm::DialogStillSeen()
{
  if (m_goneReleased)
    return false;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return true;
  drmModeConnector* probed =
      drmModeGetConnector(drm->GetFileDescriptor(), *connector->GetConnectorId());
  if (!probed)
    return true;
  const std::vector<uint8_t> edid =
      EdidOfProbed(drm->GetFileDescriptor(), *probed, connector->GetPropertyId("EDID"));
  const std::vector<drmModeModeInfo> modes(probed->modes, probed->modes + probed->count_modes);
  const bool connected = probed->connection == DRM_MODE_CONNECTED;
  drmModeFreeConnector(probed);
  const drmModeModeInfo* screen = drm->GetSelectedMode();
  return MODELIST::DialogSeen(
      false, connected, !edid.empty(), !edid.empty() && edid == m_modesEdid,
      MODELIST::HoldsGonePort(drm->DriverName(), connector->GetType() == "DP") && drm->IsActive(),
      !screen || MODELIST::PlaceOf(modes, *screen) != -1);
}

void CWinSystemGbm::AskFrameForCommit(bool frameComes)
{
  if (frameComes || NativeDVOutputInUse())
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->CommitDue())
    return;
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbm::LookAtModes()
{
  // Nothing at all while no hot-plug event of the device in use came since the last look: two
  // counts compared, for each frame
  if (!m_displayWatch)
    return;
  const unsigned int hotplugs = m_displayWatch->Hotplugs();
  // (Hades: or a display that went is looked at again, its output turned off for it:
  // MODELIST::LookAgainMs())
  if (hotplugs == m_modesHotplugs && !GoneLookDue())
    return;
  // (an output that is not set by atomic modesetting is not looked at: its events are let go)
  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    m_modesHotplugs = hotplugs;
    return;
  }

  // (asked once a second at most while one is due; a look that was posted is waited for)
  const auto now = std::chrono::steady_clock::now();
  if (now < m_modesNext || (m_modesQueued && now - m_modesQueuedAt < std::chrono::seconds(10)))
    return;
  m_modesNext = now + std::chrono::seconds(1);

  bool onlyDialog = false;
  const char* inTheWay = ModesInTheWay(&onlyDialog);
  // Hades: a dialog is waited for only while the display shows it: a look is taken under it, once
  // for each event, and as often as one is due at a display that went (DialogStillSeen())
  const bool underDialog = onlyDialog && (hotplugs != m_modesDialogHotplugs || GoneLookDue());
  if (MODELIST::WhenToLook(true, m_displayWatch->SinceHotplugMs(), m_displayWatch->SinceVideoMs(),
                           underDialog ? nullptr : inTheWay) != MODELIST::When::NOW)
  {
    if (inTheWay && m_modesWaitTold != inTheWay)
    {
      m_modesWaitTold = inTheWay;
      // (without debug logging: a display that stays dark is asked about with the log at hand)
      CLog::Log(LOGINFO,
                "Modes: a hot-plug event of the device came: the display is looked at for its "
                "modes once nothing is in the way ({})",
                inTheWay);
    }
    return;
  }
  m_modesWaitTold.clear();
  m_modesQueued = true;
  m_modesQueuedAt = now;
  PostModesLook();
}

bool CWinSystemGbm::LookAtLinkStatus()
{
  using namespace LINK_STATUS;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return false;
  // What the connector's property is, once for each connector Kodi drives: where it has none, or
  // not with Good and Bad, nothing more is ever done here
  const uint32_t id = connector->GetId();
  if (id != m_linkConnector)
  {
    m_linkConnector = id;
    m_linkProperty = connector->GetPropertyId(PROPERTY);
    m_linkValues = ValuesOf(connector->GetPropertyEnumValue(PROPERTY, "Good"),
                            connector->GetPropertyEnumValue(PROPERTY, "Bad"));
    m_linkRetrain = CRetrain();
    m_linkHotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
    m_linkModesetSeen.reset();
    m_linkModesetLook.reset();
  }
  if (!m_linkValues || !m_linkProperty)
    return false;

  // (a count and a time compared for each frame while nothing is due)
  const auto now = std::chrono::steady_clock::now();
  const int64_t nowMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  const unsigned int hotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
  // A change of mode of Kodi's is a new link, with the whole budget again; the link is read once a
  // moment after it, where a Bad that the driver set then came with no event that Kodi heard
  const auto modesetAt = drm->LastModesetAt();
  if (modesetAt && modesetAt != m_linkModesetSeen)
  {
    m_linkModesetSeen = modesetAt;
    m_linkRetrain.KodiModeset();
    m_linkModesetLook = *modesetAt + std::chrono::milliseconds(AFTER_MODESET_MS);
  }
  const bool event = hotplugs != m_linkHotplugs;
  const bool afterModeset = m_linkModesetLook && now >= *m_linkModesetLook;
  if (!m_linkRetrain.Due(nowMs, event, afterModeset))
    return false;
  m_linkHotplugs = hotplugs;
  if (afterModeset)
    m_linkModesetLook.reset();

  // The output, asked only where the link is Bad: on, the connector on Kodi's CRTC, and no change
  // of mode of Kodi's pending (that commit sets it Good itself: CDRMAtomic::DrmAtomicCommit())
  const auto output = [&drm, connector]()
  {
    Output out;
    CDRMCrtc* crtc = drm->GetCrtc();
    out.on = drm->IsActive() && crtc && crtc->ReadPropertyValue("ACTIVE").value_or(0) != 0;
    out.routed = crtc && connector->ReadPropertyValue("CRTC_ID") == crtc->GetCrtcId();
    out.kodiModesetPending = drm->ModesetPending() || drm->ModesetRetryPending();
    return out;
  };
  OUTPUT_STATE::CLibdrmKms kms(drm->GetFileDescriptor());
  const Look look = LookAt(m_linkRetrain, kms, id, m_linkProperty, m_linkValues, output, nowMs);

  const std::string name = connector->GetName();
  switch (look.verdict)
  {
    case Verdict::COMMIT:
    {
      const drmModeModeInfo* mode = drm->GetSelectedMode();
      const std::string result =
          look.error == 0
              ? std::string("the driver took it; the link is read again in 1 s")
              : StringUtils::Format("the driver refused it ({}){}", strerror(look.error),
                                    m_linkRetrain.NextWaitMs() > 0
                                        ? StringUtils::Format("; asked again in {} s",
                                                              m_linkRetrain.NextWaitMs() / 1000)
                                        : std::string("; none is left"));
      CLog::Log(
          LOGINFO,
          "Link: the kernel marks the link of {} Bad (link-status: a link training that "
          "failed){}: it is set up again by a commit that sets it Good and changes nothing "
          "else, a modeset of the output as it is ({}x{} @ {} Hz, with the HDR, colour, Dolby "
          "Vision, 3D and VRR it has), attempt {} of {}: {}",
          name,
          event          ? ", after a hot-plug event"
          : afterModeset ? ", after a change of mode"
                         : "",
          mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, mode ? mode->vrefresh : 0,
          look.attempt, ATTEMPTS, result);
      // Refused while native output has the output: that output is what the driver no longer
      // takes (i915: the level-shifter mode of an MCDP2800 that did not settle, after which the
      // output is DisplayPort, where it refuses the tunnel). Kept, the display would stay without
      // a picture until the video ends: native output ends now, with what the driver said of it,
      // and the caller gives the output back to the ordinary one; a later look sets the link Good
      // on that one (one is due BACKOFF_MS[0] after a refused commit)
      if (EndsNativeOutput(look, NativeDVOutputInUse()))
      {
        drm->KeepDVRefused();
        DisableNativeDVOutput("the driver refused to set up its output again after it marked the "
                              "link Bad (link-status)");
        return true;
      }
      break;
    }
    case Verdict::GOOD_AGAIN:
      CLog::Log(LOGINFO, "Link: the link of {} is Good again after attempt {} of {} (link-status)",
                name, m_linkRetrain.Attempts(), ATTEMPTS);
      break;
    case Verdict::STILL_BAD:
      CLog::Log(LOGINFO,
                "Link: the link of {} is Bad again after attempt {} of {}: the next one in {} s",
                name, m_linkRetrain.Attempts(), ATTEMPTS, m_linkRetrain.NextWaitMs() / 1000);
      break;
    case Verdict::GIVE_UP:
      CLog::Log(LOGWARNING,
                "Link: the link of {} is still Bad after {} attempts: it is left so until Kodi's "
                "next change of mode (the kernel log says why its training failed; where the mode "
                "no longer fits the link, the modes of the display are read again after the "
                "hot-plug event, as for any other)",
                name, ATTEMPTS);
      break;
    case Verdict::KODI_MODESET:
      CLog::Log(LOGDEBUG,
                "Link: the link of {} is Bad: the change of mode that is pending sets it Good",
                name);
      break;
    case Verdict::OFF:
      CLog::Log(LOGDEBUG,
                "Link: the link of {} is Bad while the output is off or not Kodi's: turning it on "
                "sets it Good",
                name);
      break;
    case Verdict::GONE:
      CLog::Log(LOGDEBUG, "Link: the connector {} could not be read", name);
      break;
    default:
      break;
  }
  return false;
}

void CWinSystemGbm::RefreshModes()
{
  m_modesQueued = false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!m_displayWatch || !drm)
    return;
  const unsigned int hotplugs = m_displayWatch->Hotplugs();
  // (what came between the post and now is looked at again by a later frame)
  bool onlyDialog = false;
  const char* inTheWay = ModesInTheWay(&onlyDialog);
  if ((hotplugs == m_modesHotplugs && !GoneLookDue()) || (inTheWay && !onlyDialog))
    return;
  // Hades: under a dialog, the look goes on only where the display no longer shows it, so that
  // nobody could close it (MODELIST::DialogSeen()); else it is owed until the dialog closes
  if (onlyDialog)
  {
    m_modesDialogHotplugs = hotplugs;
    if (DialogStillSeen())
      return;
    CLog::Log(LOGINFO, "Modes: a dialog is open that the display no longer shows after a hot-plug "
                       "event: it is not waited for");
  }
  m_modesHotplugs = hotplugs;

  // Hades (issue #43): the other outputs of the device first, each probed: a display plugged into
  // one of them while Kodi runs (an AV receiver for the sound) is known from now on, and a look at
  // the outputs taken before this finds it at the next one
  if (drm->RefreshOtherOutputs())
    m_displayWatch->LookAgain();

  CDRMConnector* connector = drm->GetConnector();
  if (!connector)
    return;

  const std::string output = connector->GetName();
  // The display probed, as when a video starts after such an event (CDisplayLook): nvidia-drm and
  // i915 read its state and its EDID again, amdgpu reports what its hot-plug handling found
  drmModeConnector* probed =
      drmModeGetConnector(drm->GetFileDescriptor(), *connector->GetConnectorId());
  // (the probe ran the detect of the kernel, which writes what it finds behind the port)
  CDetectedProperty::DisplayLooked();
  // Hades: a display that went, whose output was turned off for it, is looked at again later (the
  // look after this one, MODELIST::LookAgainMs())
  if (m_goneLookAt)
  {
    const int64_t next = MODELIST::LookAgainMs(++m_goneLooks);
    if (next < 0)
      m_goneLookAt.reset();
    else
      m_goneLookAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(next);
  }
  if (!probed)
  {
    CLog::Log(LOGWARNING,
              "Modes: {} could not be read after a hot-plug event: the resolutions stay", output);
    return;
  }
  const std::vector<uint8_t> edid =
      EdidOfProbed(drm->GetFileDescriptor(), *probed, connector->GetPropertyId("EDID"));
  const std::vector<drmModeModeInfo> now(probed->modes, probed->modes + probed->count_modes);
  const bool connected = probed->connection == DRM_MODE_CONNECTED;
#ifdef HAVE_DVBRIDGE
  // Hades: another display on this output (another monitor in the same socket, a TV whose EDID
  // changed): what Kodi knows of it is of that one from now on, not only from the next video; its
  // modes follow below
  if (connected)
    AdoptDisplayAfterHotplug(edid);
  // Hades: ... and the converter behind the port, which the detect of the probe read again (who it
  // is, what its user found of it with this display)
  RefreshDVConverter(*connector, false);
#endif
  // Hades: what the display declares is published again for skins (hades.tv.*), whatever the
  // event changed
  m_displayDeclaresGen.fetch_add(1, std::memory_order_acq_rel);
  const std::vector<drmModeModeInfo> before = drm->GetConnectorModes();
  // (the bytes are compared: the kernel can give a new EDID the id of an earlier one)
  const bool sameEdid = !edid.empty() && edid == m_modesEdid;
  // (the modes are compared with the same EDID too: nvidia-drm offers the modes of the HDMI FRL link
  // it assessed, which a hot-plug event may assess again with the same EDID)
  const MODELIST::Found found =
      MODELIST::Of(connected, !edid.empty(), sameEdid,
                   connected && !edid.empty() && MODELIST::SameList(before, now));
  // Hades: the output that was turned off for a display that went is turned on again once the
  // display is back, after what this look does with its modes, on every way out of it
  // (MODELIST::TakesBack())
  struct OutputBack
  {
    CWinSystemGbm* self;
    const std::string& output;
    bool due;
    void Now()
    {
      if (std::exchange(due, false))
        self->TakeOutputBack(output);
    }
    ~OutputBack() { Now(); }
  } back{this, output, MODELIST::TakesBack(m_goneReleased, found)};
  if (found != MODELIST::Found::OTHER_MODES)
  {
    drmModeFreeConnector(probed);
    switch (found)
    {
      // (a TV that is turned off or wakes up: debug only, as for the same EDID. Where nothing
      // changes in a session, nothing is written)
      case MODELIST::Found::NOT_CONNECTED:
        // Hades: ... but on a USB-C port of i915 or xe, the output is turned off, so that the
        // display is found again (MODELIST::HoldsGonePort())
        if (MODELIST::HoldsGonePort(drm->DriverName(),
                                    connector->GetType() == "DP") &&
            drm->IsActive())
        {
          ReleaseGoneOutput(output);
          break;
        }
        CLog::Log(LOGDEBUG,
                  "Modes: after a hot-plug event nothing is connected to {}: the resolutions stay",
                  output);
        break;
      case MODELIST::Found::NO_EDID:
        CLog::Log(LOGDEBUG,
                  "Modes: after a hot-plug event the display of {} has no EDID that can be read "
                  "(it may be waking up): the resolutions stay",
                  output);
        break;
      case MODELIST::Found::SAME_EDID:
        CLog::Log(LOGDEBUG,
                  "Modes: after a hot-plug event the display of {} has the EDID and the modes "
                  "that the resolutions were made with: nothing is done",
                  output);
        break;
      default:
        m_modesEdid = edid;
        CLog::Log(LOGINFO,
                  "Modes: the display of {} has another EDID, with the {} modes that the "
                  "resolutions were made of: nothing is done",
                  output, now.size());
        break;
    }
    return;
  }

  // What a start would do with the new list (ModeListRefresh.h)
  const MODELIST::Plan plan = MODELIST::MakePlan(before, now);
  // (for the log: other modes with the same EDID come of the link, which the driver assessed again)
  const char* sameEdidNote =
      sameEdid ? " with the same EDID (the driver offers the modes of the link it found)" : "";
  if (plan.kind == MODELIST::Plan::Kind::SAME)
  {
    drmModeFreeConnector(probed);
    m_modesEdid = edid;
    return;
  }
  if (plan.kind == MODELIST::Plan::Kind::REFUSE)
  {
    drmModeFreeConnector(probed);
    CLog::Log(LOGWARNING,
              "Modes: the display of {} has other modes ({} -> {}), which cannot be taken ({}): "
              "the resolutions stay, and a restart takes them{}",
              output, before.size(), now.size(), plan.why,
              m_modesRefusedEdid != edid ? "; the user is told" : "");
    if (m_modesRefusedEdid != edid)
    {
      m_modesRefusedEdid = edid;
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Warning,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(14220),
          CGUIUtils::GetHadesString(59957, 51977), 10000);
    }
    return;
  }

  CDisplaySettings& display = CDisplaySettings::GetInstance();
  const RESOLUTION gfxBefore = GetGfxContext().GetVideoResolution();
  const RESOLUTION_INFO screenInfo = GetGfxContext().GetResInfo();
  // What Kodi knows of the connector becomes what was read now; the mode on the screen, where it
  // is one of the new modes, is taken there (by its timing)
  const drmModeModeInfo* screen = drm->GetSelectedMode();
  drm->TakeConnectorModes(probed, screen ? MODELIST::PlaceOf(now, *screen) : -1);
  m_modesEdid = edid;
  m_modesRefusedEdid.clear();

  // The resolutions made again, the desktop resolution that of the mode the display prefers: what
  // a start takes where the console left no mode (FindPreferredMode()), and the console takes it
  RESOLUTION_INFO desktop;
  if (!drm->GetModeInfo(plan.desktop, desktop))
  {
    CLog::Log(LOGERROR, "Modes: the mode the display prefers cannot be read: a restart takes the "
                        "display's new modes");
    return;
  }
  MakeResolutions(&desktop);

  // The current resolution: the one of the settings, or the nearest ("desktop" names the desktop
  // resolution), as a start chooses it (CApplication::CreateGUI())
  const std::string setting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOSCREEN_SCREENMODE);
  RESOLUTION current = display.GetDisplayResolution();
  if (current < RES_DESKTOP || !GetGfxContext().IsValidResolution(current))
    current = RES_DESKTOP;
  display.SetCurrentResolution(current, false);
  const RESOLUTION_INFO currentNow = display.GetResolutionInfo(current);
  const RESOLUTION_INFO desktopNow = display.GetResolutionInfo(RES_DESKTOP);
  const char* chosenAs = setting == "DESKTOP" ? "the settings say desktop"
                         : display.GetStringFromRes(current) == setting
                             ? "the one of the settings"
                             : "the nearest to the one of the settings";
  const drmModeModeInfo* chosen = nullptr;
  if (!currentNow.strId.empty())
  {
    const int place = std::atoi(currentNow.strId.c_str());
    if (place >= 0 && place < drm->GetConnector()->GetModesCount())
      chosen = drm->GetConnector()->GetModeForIndex(place);
  }

  if (MODELIST::ScreenStays(drm->GetSelectedMode(), chosen))
  {
    // Nothing changes on the screen: its resolution has another place now, which Kodi takes as it
    // takes a mode that the system set (ApplyModeChange(): the state of the graphics context, and
    // the interface told of its size, without a mode set)
    if (current != gfxBefore)
      GetGfxContext().ApplyModeChange(current);
    CLog::Log(LOGINFO,
              "Modes: the display of {} has other modes ({} -> {}){}: the resolutions are made "
              "again of them, as a start makes them. The interface stays in {}, the resolution a "
              "start sets ({}; resolution {} -> {}); the desktop resolution is {}, the mode the "
              "display prefers",
              output, before.size(), now.size(), sameEdidNote, ModeText(currentNow), chosenAs,
              gfxBefore, current, ModeText(desktopNow));
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(14220),
        CGUIUtils::GetHadesString(59955, 51975));
    return;
  }

  // The interface is set in the resolution a start sets
  CLog::Log(LOGINFO,
            "Modes: the display of {} has other modes ({} -> {}){}: the resolutions are made "
            "again of them, as a start makes them. The interface is set in {}, the resolution a "
            "start sets ({}), from {}; the desktop resolution is {}, the mode the display prefers",
            output, before.size(), now.size(), sameEdidNote, ModeText(currentNow), chosenAs,
            ModeText(screenInfo), ModeText(desktopNow));
  GetGfxContext().SetVideoResolution(current, true);
  // (Hades: the output turned off for a display that went, on again in that resolution)
  back.Now();
  if (drm->LastCommitRefused())
  {
    CLog::Log(LOGWARNING,
              "Modes: the driver refused {}: a restart takes the display's new modes; the user "
              "is told",
              ModeText(currentNow));
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Warning,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(14220),
        CGUIUtils::GetHadesString(59957, 51977), 10000);
    return;
  }
  std::string text = CGUIUtils::GetHadesString(59956, 51976);
  StringUtils::Replace(text, "{0}", ModeText(currentNow));
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(14220), text);
}

bool CWinSystemGbm::GoneLookDue() const
{
  return m_goneLookAt && std::chrono::steady_clock::now() >= *m_goneLookAt;
}

void CWinSystemGbm::ReleaseGoneOutput(const std::string& output)
{
  CLog::Log(LOGINFO,
            "Modes: the display of {} has gone: its output is turned off, as when the display is "
            "put to sleep, so that the driver lets the port go and finds the display when it comes "
            "back (i915 and xe hold a USB-C port while a picture goes out of it, and see nothing "
            "connected to it until then); it is looked at again in a moment, and after each "
            "hot-plug event",
            output);
  Hide();
  m_goneReleased = true;
  m_goneLooks = 0;
  m_goneLookAt =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(MODELIST::LookAgainMs(0));
  // ... and the display watch is told: where the display stays away, Kodi shows itself on the
  // panel of the machine (CDRMDisplayWatch::GoneToPanel())
  if (m_displayWatch)
    m_displayWatch->InUseGone(true);
}

void CWinSystemGbm::TakeOutputBack(const std::string& output)
{
  m_goneReleased = false;
  m_goneLookAt.reset();
  if (m_displayWatch)
    m_displayWatch->InUseGone(false);
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  // (on already: Kodi's display was woken meanwhile)
  if (!drm || drm->IsActive())
    return;
  CLog::Log(LOGINFO, "Modes: the display of {} is there again: its output is turned on again",
            output);
  Show(true);
}

void CWinSystemGbm::FlipPage(bool rendered, bool videoLayer, bool async)
{
  // Hades: what the commits before this one did with a change of the HDR signalling
  SettleHDR();
  // Hades: ... and the end of it that the driver refused, asked for again with this frame
  // (CHDRSignal::EndRetry)
  AskHDREndAgain();

  // A refused clear on stop may have no further video frames to carry it.
  // Retry on this flip, never over a packet of a new video or a native transport.
  if (m_hdr10Plus.NeedsClear() && !NativeDVOutputInUse())
  {
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    auto* connector = drm ? drm->GetConnector() : nullptr;
    if (connector && connector->SupportsProperty(CHDR10PlusOutput::PROPERTY) &&
        !drm->RequestValue(connector, CHDR10PlusOutput::PROPERTY) &&
        drm->AddProperty(connector, CHDR10PlusOutput::PROPERTY, 0))
      m_hdr10Plus.Queued(0, std::nullopt);
  }

  if (m_videoLayerBridge && !videoLayer)
  {
    // disable video plane when video layer no longer is active
    m_videoLayerBridge->Disable();
  }

  struct gbm_bo* bo = nullptr;

  if (rendered)
  {
    bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  }

  // Hades: the colour format that the user chose, in a commit with a mode set (OutputFormat.h)
  StageOutputFormat();
  // Hades: HDMI VRR left off, or allowed again, in a commit with a mode set (CHdmiVrrOff)
  StageHdmiVrrOff();
  // Hades: ... and the modes of videos kept on HDMI FRL while the menus need it (FrlKeep.h)
  StageFrlKeep();
  // Hades: ... and Kodi's limited range asked of the driver, in a commit with a mode set (CRgbRange)
  StageRgbRange();
  // Hades: ... and the content type of the AVI InfoFrame, in a commit that changes the mode
  // anyway (ContentType.h)
  StageContentType();
  // Hades: whether this commit may set a mode, for CCtaVicKept (fail-closed: yes where not known)
  const auto atomicForCta = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const bool mayModeset = !atomicForCta || atomicForCta->ModesetPending() || m_dispReset;
  // Hades: the video at its own rate with VRR (VrrVideo.h): Media VRR in the mode sets that Kodi
  // makes, and this frame's time, waited for here or held by the display engine; a paced commit
  // waits for its flip
  StageVrrMediaMode();
  const auto vrrAsked = PaceVrrVideo();
  m_DRM->FlipPage(bo, rendered, videoLayer, async && !vrrAsked);
  VrrVideoFlipped(vrrAsked);
  // Hades: a buffer whose commit the driver refused never reached the screen: given back now, so that
  // the one the screen shows is never given back for drawing (CGBMSurface::GiveBackRefused())
  if (bo && !m_DRM->LastBufferTaken())
    m_GBM->GetDevice().GetSurface().GiveBackRefused(bo);
  // Hades: a change of mode that the driver kept refusing was given up (CModesetRetry)
  if (m_DRM->TakeModesetGivenUp())
    AnnounceModesetGivenUp();
  // Hades: whether the driver took the HDR10+ metadata that the request carried
  HDR10PlusCommitted();
  m_ctaVicKept.Committed(mayModeset, HDR10PlusSent().has_value(), CtaVicMode());
  HdmiVrrOffCommitted();
  FrlKeepCommitted();
  OutputFormatCommitted();
  RgbRangeCommitted();
  ContentTypeCommitted();
  // ... and the commit that a hold of the change of mode released, if any, went out
  m_hdr10Plus.HeldModeCommitted();

  // !videoLayer alone cannot gate teardown: FlipPage also runs with videoLayer
  // false during a mode switch or renderer swap. use_count reaches 1 only when
  // CRendererDRMPRIME drops its bridge reference, which happens at video stop.
  if (m_videoLayerBridge && !videoLayer && m_videoLayerBridge.use_count() == 1)
  {
    // delete video layer bridge when video layer no longer is active
    m_videoLayerBridge.reset();

    //! @todo unify D2P and single-plane teardown behind one winsystem plane API
    m_DRM->ReleaseVideoPlane();
    auto* gui = m_DRM->GetGuiPlane();
    m_DRM->FindGuiPlane(gui->GetFormat(), gui->GetModifier());
  }
}

namespace
{
// Hades: what the connector offers of "Broadcast RGB", and the value the kernel has (CRgbRange)
CRgbRange::Connector RgbRangeOf(const CDRMConnector* connector)
{
  CRgbRange::Connector range;
  if (!connector)
    return range;
  range.automatic = connector->GetPropertyEnumValue(CRgbRange::PROPERTY, CRgbRange::AUTOMATIC);
  range.full = connector->GetPropertyEnumValue(CRgbRange::PROPERTY, CRgbRange::FULL);
  range.limited = connector->GetPropertyEnumValue(CRgbRange::PROPERTY, CRgbRange::LIMITED);
  range.kernel = connector->GetPropertyValue(CRgbRange::PROPERTY);
  return range;
}
} // namespace

bool CWinSystemGbm::UseLimitedColor()
{
  // Hades: where the driver makes the limited range (Broadcast RGB "Limited 16:235", CRgbRange),
  // Kodi draws full range, so that the range is compressed once; by the setting that the kernel
  // has (CRgbRange::Settled()): while a change of the setting waits for a mode set (a video
  // plays), who compresses stays as it was
  const int applied = m_rgbRangeApplied;
  return CRgbRange::KodiCompresses(applied < 0 ? RangeChoice() : CRgbRange::ChoiceOf(applied),
                                   RgbRangeOf(m_DRM ? m_DRM->GetConnector() : nullptr));
}

CRgbRange::Choice CWinSystemGbm::RangeChoice() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return CRgbRange::Choice::AUTO;
  if (settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE))
    return CRgbRange::ChoiceOf(settings->GetInt(SETTING_VIDEOSCREEN_COLORRANGE));
  return settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE) ? CRgbRange::Choice::LIMITED
                                                                        : CRgbRange::Choice::AUTO;
}

CRgbRange::HdrChoice CWinSystemGbm::HdrRangeChoice() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDRRANGE))
    return CRgbRange::HdrChoice::SAME;
  return CRgbRange::HdrChoiceOf(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRRANGE));
}

CRgbRange::InEffect CWinSystemGbm::RangeChoiceNow(const CRgbRange::Connector& range) const
{
  // (the InfoFrame that says SDR in BT.2020 is no HDR)
  const bool hdr = m_queuedHdrMetadata.value_or(0) != 0 && !SdrSignalQueued();
  return CRgbRange::ChoiceNow(hdr, hdr ? HdrRangeChoice() : CRgbRange::HdrChoice::SAME,
                              RangeChoice(), range, m_rgbRange);
}

namespace
{
const char* RangeChoiceName(CRgbRange::Choice choice)
{
  switch (choice)
  {
    case CRgbRange::Choice::FULL:
      return "Full";
    case CRgbRange::Choice::LIMITED:
      return "Limited";
    case CRgbRange::Choice::AUTO:
      break;
  }
  return "Auto";
}
} // namespace

void CWinSystemGbm::SetUpColourRangeSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return;
  const auto range = settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE);
  if (!range)
    return;
  const bool legacy = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE);
  const CRgbRange::Choice current =
      CRgbRange::ChoiceOf(settings->GetInt(SETTING_VIDEOSCREEN_COLORRANGE));
  const CRgbRange::Choice migrated = CRgbRange::Migrated(legacy, range->IsDefault(), current);
  if (migrated != current)
  {
    CLog::Log(LOGINFO, "RGB range: \"Use limited colour range\" was on: the colour range is {}",
              RangeChoiceName(migrated));
    settings->SetInt(SETTING_VIDEOSCREEN_COLORRANGE, static_cast<int>(migrated));
  }
  // turned off either way, or choosing Auto later would be undone by the next start
  if (legacy)
    settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, false);
  range->SetVisible(true);
  if (const auto legacySetting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE))
    legacySetting->SetVisible(false);
}

bool CWinSystemGbm::Hide()
{
#ifdef HAVE_DVBRIDGE
  // Hades: the menus in Dolby Vision end first: the display goes to sleep on the ordinary output
  DVMenusStop("the display is put to sleep");
  m_displayAsleep = true;
  KODI::SETTINGS::PROFILES::COMPARE::End("the display was put to sleep");
  WaitDVBridgeFlip();
  // Hades: this commit carries what a hold of the output kept back (CModeChangeHold), and a change
  // of mode that was held is told with it
  if (m_modeHold.Cancel())
    TellModeHoldEnd();
  AnnounceHeldModeChange(false);
#endif
  // Hades: nothing is known of the signalling of the output once it is off (CCtaVicKept)
  m_ctaVicKept.Lost();
  bool ret = m_DRM->SetActive(false);
  FlipPage(false, false, false);
#ifdef HAVE_DVBRIDGE
  HeldModeChangeCommitted(true, false);
#endif
  return ret;
}

bool CWinSystemGbm::Show(bool raise)
{
#ifdef HAVE_DVBRIDGE
  m_displayAsleep = false;
  WaitDVBridgeFlip();
  if (m_modeHold.Cancel())
    TellModeHoldEnd();
  AnnounceHeldModeChange(false);
#endif
  bool ret = m_DRM->SetActive(true);
  FlipPage(false, false, false);
#ifdef HAVE_DVBRIDGE
  HeldModeChangeCommitted(true, false);
#endif
  return ret;
}

void CWinSystemGbm::Register(IDispResource* resource)
{
  // (Hades: told of a loss that is on as it registers)
  m_dispResources.Register(resource);
}

void CWinSystemGbm::Unregister(IDispResource* resource)
{
  m_dispResources.Unregister(resource);
}

void CWinSystemGbm::OnLostDevice()
{
  // Hades: once until the display is back (SendDisplayReset()): the resources are told of a loss
  // and of its end in pairs, never of a loss twice in a row (a change of mode that comes before the
  // reset of the one before, or one that is told with its commit while a stalled flip turns the
  // output off and on)
  if (m_dispReset)
  {
    CLog::Log(LOGDEBUG, "{} - the display is lost already: not told again", __FUNCTION__);
    return;
  }
  CLog::Log(LOGDEBUG, "{} - notify display change event", __FUNCTION__);
  m_ctaVicKept.Lost(); // (Hades: CCtaVicKept)
  m_dispResources.TellLost();
}

void CWinSystemGbm::OnResetDisplay()
{
  CLog::Log(LOGDEBUG, "{} - notify display reset event", __FUNCTION__);
  m_dispResources.TellReset();
}

std::unique_ptr<CVideoSync> CWinSystemGbm::GetVideoSync(CVideoReferenceClock* clock)
{
  return std::make_unique<CVideoSyncGbm>(clock);
}

namespace
{
// Hades: whether the outputs of the device in use are asked of the kernel as they are now (a
// display connected since Kodi started is offered too, and Kodi can move to it): from the thread
// that draws, and not while a video plays (the kernel may be busy with a display, and the thread
// would wait for it)
bool OutputsNow()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return messenger && messenger->IsProcessThread() && !(player && player->IsPlayingVideo());
}
} // namespace

std::vector<std::string> CWinSystemGbm::GetConnectedOutputs()
{
  std::vector<std::string> outputs;
  outputs.emplace_back(OUTPUT_NAME_DEFAULT);
  for (const auto& name : m_DRM->GetConnectedConnectorNames(OutputsNow()))
  {
    outputs.emplace_back(name);
  }
  return outputs;
}

std::vector<CWinSystemBase::OutputOption> CWinSystemGbm::GetConnectedOutputOptions()
{
  std::vector<OutputOption> options;
  options.push_back(
      {OUTPUT_NAME_DEFAULT, CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(571)});
  for (const DRMOutputOption& output : m_DRM->GetOfferedOutputs(OutputsNow()))
    options.push_back({output.value, output.label});
  return options;
}

std::string CWinSystemGbm::GetMissingOutputLabel(const std::string& output)
{
  // the output named in the settings, which is not among the connected outputs: its name, and
  // that it is not connected
  std::string label = CGUIUtils::GetHadesString(59852, 51723);
  StringUtils::Replace(label, "{0}", output);
  return label;
}

CWinSystemBase::ScreenChange CWinSystemGbm::ChangeScreen(const std::string& screen, bool reverting)
{
  // (what follows the displays that are connected later asks nothing of Kodi by itself)
  if (m_displayWatch)
    m_displayWatch->SetAsked(screen);
  // (the value of before, which a start of Kodi for another graphics card notes down)
  const std::string previous = std::exchange(m_monitorSetting, screen);

  // Hades: a start that puts back a monitor that was not kept gives the setting its value: taken as
  // it is (DRMMonitorConfirm.h)
  if (MONITOR_CONFIRM::g_quiet)
  {
    // (it is the value that Kodi shows itself with now: the one kept, or the one Kodi is on)
    m_monitorWorking = screen;
    m_moveUndo = nullptr;
    CLog::Log(LOGINFO, "Monitor: the setting names \"{}\", as decided on a monitor to keep",
              screen);
    return ScreenChange::DONE;
  }

  const auto gui = CServiceBroker::GetGUI();
  const auto messenger = CServiceBroker::GetAppMessenger();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  // Only the thread that draws changes the output (the settings of the interface are changed
  // from it; a remote control of Kodi changes them from another one)
  const bool drawing = messenger && messenger->IsProcessThread();

  // A change that is not kept: the user said no to it, or did not answer (the monitor Kodi moved
  // to may show nothing). Kodi goes back to the output it was on. Any other change that the
  // setting takes back (one that was refused) changed nothing to go back from.
  CDRMConnector* const undo = std::exchange(m_moveUndo, nullptr);
  // (a move that was made while Kodi runs and kept: Kodi shows itself with that value now)
  if (undo && !reverting)
    m_monitorWorking = previous;
  if (reverting)
  {
    if (!undo || !drm || !drawing)
      return ScreenChange::DONE;
    CLog::Log(LOGINFO, "Monitor: the change was not kept: Kodi goes back to {}", undo->GetName());
    if (MoveOutputTo(undo, "the change was not kept") == OutputMoved::MOVED)
      return ScreenChange::MOVED;
    // The output that Kodi was on a moment ago cannot be had back: a start of Kodi takes it (the
    // setting names it again by now), and shows Kodi there whatever happened here.
    CLog::Log(LOGERROR, "Monitor: Kodi cannot go back to {}: it is started again, which takes it",
              undo->GetName());
    messenger->PostMsg(TMSG_RESTARTAPP);
    return ScreenChange::DONE;
  }

  if (!m_DRM || !gui || !gui->GetSkinInfo())
    return ScreenChange::DONE;

  // Where Kodi would show itself, were it started now (a start sees every display that is
  // connected): nothing changes where that is the output in use. Nothing is read of the displays
  // of this device while a video plays (OutputsNow()).
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool playing = player && player->IsPlaying();
  std::vector<std::vector<DRMOutput>> devices;
  int here = -1;
  const DRMMove move = m_DRM->OutputMoveFor(screen, OutputsNow(), devices, here);
  if (move.kind == DRMMove::Kind::STAY)
  {
    CLog::Log(LOGINFO, "Monitor: \"{}\" leaves Kodi on {}", screen,
              m_DRM->GetConnector() ? m_DRM->GetConnector()->GetName() : "no output");
    // (the next start takes the output in use: a change to another one that was noted down for it
    // is not one any more; NoteFor(STAYS))
    m_monitorWorking = screen;
    CDRMDisplayWatch::ForgetMonitorConfirm();
    return ScreenChange::DONE;
  }

  const auto withConnected = std::ranges::count_if(
      devices, [](const std::vector<DRMOutput>& outputs)
      { return std::ranges::any_of(outputs, [](const DRMOutput& o) { return o.connected; }); });
  const DRMOutput& target = devices[move.device][move.output];
  const std::string label = OutputLabel(target, withConnected > 1);

  // Not taken: the setting keeps what it had, and the notification says why (playback, which
  // neither a move nor a start of Kodi is made under; or an output that carries more than the
  // interface for a moment yet)
  const auto refuse = [this, &screen, &previous](bool whilePlaying)
  {
    m_monitorSetting = previous;
    CLog::Log(LOGINFO, "Monitor: \"{}\" is not taken while {}: the setting keeps what it had",
              screen,
              whilePlaying ? "something plays" : "the output carries more than the interface");
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246),
        whilePlaying ? CGUIUtils::GetHadesString(59856, 51727)
                     : CGUIUtils::GetHadesString(59857, 51728),
        8000);
    return ScreenChange::REFUSED;
  };

  // Every change after which the next start would use a display that this Kodi was not seen on is
  // noted down for that start, which asks whether to keep it (DRMMonitorConfirm.h): against the
  // value Kodi shows itself with. Where it cannot be noted down, the setting keeps what it had, and
  // the user is told: no change leaves a display that nobody kept for the next start.
  const auto noteDown = [this, &screen](MONITOR_CONFIRM::Change change)
  {
    switch (MONITOR_CONFIRM::NoteFor(change, m_monitorWorking, screen))
    {
      case MONITOR_CONFIRM::NoteDown::FORGET:
        CDRMDisplayWatch::ForgetMonitorConfirm();
        break;
      case MONITOR_CONFIRM::NoteDown::ARM:
        return CDRMDisplayWatch::ArmMonitorConfirm(m_monitorWorking, screen);
      case MONITOR_CONFIRM::NoteDown::NOTHING:
        break;
    }
    return true;
  };
  const auto notNoted = [this, &screen, &previous]
  {
    m_monitorSetting = previous;
    CLog::Log(LOGWARNING, "Monitor: \"{}\" could not be noted down for the next start, which would "
                          "use it without asking: the setting keeps what it had",
              screen);
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Warning,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246),
        CGUIUtils::GetHadesString(59862, 51733), 10000);
    return ScreenChange::REFUSED;
  };
  // ... the user's answer to whether to start Kodi again now: yes, or the next start
  const auto startFor = [&noteDown, &notNoted, &screen, &messenger](bool now)
  {
    if (!noteDown(now ? MONITOR_CONFIRM::Change::RESTART_NOW : MONITOR_CONFIRM::Change::NOT_NOW))
      return notNoted();
    if (now)
    {
      // (once the setting has taken it: the message is handled after this, and the settings are
      // saved when Kodi stops)
      CLog::Log(LOGINFO, "Monitor: the user said to start Kodi again now, for \"{}\"", screen);
      messenger->PostMsg(TMSG_RESTARTAPP);
    }
    else
      CLog::Log(LOGINFO, "Monitor: the user said not now: the next start uses \"{}\", and asks "
                         "whether to keep it",
                screen);
    return ScreenChange::DONE;
  };

  // Another graphics device: what Kodi draws with lives in that of this one (its OpenGL context,
  // the buffers of the window, every texture, the decoders that hand it their pictures). Only a
  // start of Kodi takes another device, which is not offered under playback (it would end it), as
  // a move on this device is not made under it.
  if (move.kind == DRMMove::Kind::ELSEWHERE)
  {
    if (playing)
      return refuse(true);
    CLog::Log(LOGINFO, "Monitor: \"{}\" takes Kodi to {}, of another graphics device: only a start "
                       "of Kodi takes it; the user is asked whether to start Kodi again now",
              screen, QualifiedOutputName(target));
    return startFor(AskRestart(label, 59854, 51725));
  }

  // Another output of this device. Not from another thread than the one that draws, and not while
  // the display of Kodi sleeps (nobody sees the interface then): from the next start of Kodi, as
  // before, which asks whether to keep it.
  if (!drawing || !drm || !drm->IsActive())
  {
    if (!noteDown(MONITOR_CONFIRM::Change::DEFERRED))
      return notNoted();
    CLog::Log(LOGINFO, "Monitor: \"{}\" is used when Kodi is started again ({})", screen,
              !drawing ? "not changed from the interface" : "the display of Kodi sleeps");
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246),
        CGUIUtils::GetHadesString(59986, 51703), 10000);
    return ScreenChange::DONE;
  }

  // Never under something that plays, nor while the output carries more than the interface
  // (Hades: HDR10 for the menus is the interface: it leaves the output first, OutputMoveBlockedForMove())
  if (playing || OutputMoveBlockedForMove())
    return refuse(playing);

  CDRMConnector* const from = m_DRM->GetConnector();
  switch (MoveOutputTo(m_DRM->GetOwnConnector(move.output), "chosen in the settings"))
  {
    case OutputMoved::MOVED:
      m_moveUndo = from;
      return ScreenChange::MOVED;
    case OutputMoved::STAYED:
      // The driver would not take it, or did not, and Kodi is on the output it was on: a start of
      // Kodi takes it, its console having turned on every display that is connected
      return startFor(AskRestart(label, 59855, 51726));
    case OutputMoved::LOST:
      break;
  }
  // Nothing Kodi could do gave the screen back: a start of Kodi shows it on that monitor, which it
  // asks about, or, where that could not be noted down, on the monitor of before (the setting
  // keeps it)
  const bool noted = noteDown(MONITOR_CONFIRM::Change::LOST);
  CLog::Log(LOGERROR, "Monitor: Kodi shows itself on neither output: it is started again");
  messenger->PostMsg(TMSG_RESTARTAPP);
  return noted ? ScreenChange::DONE : notNoted();
}

bool CWinSystemGbm::AskRestart(const std::string& monitor, uint32_t coreText, uint32_t estuaryText)
{
  std::string text = CGUIUtils::GetHadesString(coreText, estuaryText);
  StringUtils::Replace(text, "{0}", monitor);
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  return HELPERS::ShowYesNoDialogText(CVariant{246}, CVariant{text}) ==
         HELPERS::DialogResponse::CHOICE_YES;
}

CWinSystemGbm::OutputMoved CWinSystemGbm::MoveOutputTo(CDRMConnector* target, const char* why)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* const from = drm ? drm->GetConnector() : nullptr;
  if (!target || !from)
    return OutputMoved::STAYED;

  // Planned (the output read again, its display probed), and asked of the driver with a buffer
  // of the size of the window there: nothing changes where it would not take it
  CDRMUtils::OutputMove plan;
  std::string wrong;
  if (!drm->PlanOutputMove(target, plan, wrong))
  {
    CLog::Log(LOGWARNING, "Monitor: Kodi cannot move to {}: {}", target->GetName(), wrong);
    return OutputMoved::STAYED;
  }
  CDRMPlane* const gui = drm->GetGuiPlane();
  const uint32_t format = gui ? gui->GetFormat() : DRM_FORMAT_XRGB8888;
  uint64_t modifier = gui ? gui->GetModifier() : DRM_FORMAT_MOD_INVALID;
  struct gbm_bo* bo = nullptr;
#if defined(HAS_GBM_MODIFIERS)
  if (modifier != DRM_FORMAT_MOD_INVALID)
    bo = gbm_bo_create_with_modifiers(m_GBM->GetDevice().Get(), plan.width, plan.height, format,
                                      &modifier, 1);
#endif
  if (!bo)
    bo = gbm_bo_create(m_GBM->GetDevice().Get(), plan.width, plan.height, format,
                       GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
  const bool takes = bo && drm->TestOutputMove(plan, bo, wrong);
  if (bo)
    gbm_bo_destroy(bo);
  if (!takes)
  {
    CLog::Log(LOGWARNING, "Monitor: Kodi cannot move to {}: {}", target->GetName(),
              bo ? wrong : "no buffer of the size of its window could be made");
    return OutputMoved::STAYED;
  }

  CLog::Log(LOGINFO,
            "Monitor: Kodi moves from {} to {} ({}); the driver would take it in {}x{} @ {} Hz, "
            "the mode its display prefers",
            from->GetName(), target->GetName(), why, plan.mode.hdisplay, plan.mode.vdisplay,
            plan.mode.vrefresh);

  // The HDMI vendor InfoFrame that the driver has from Kodi on the output it leaves (3D on
  // nvidia-drm) is taken away with the commit of the move; what Kodi knew of it is of that output
  if (m_stereoInfoFrame.IsValid() &&
      from->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) == m_stereoInfoFrame.Get())
    drm->AddProperty(from, "NV_HDMI_VSIF_METADATA", 0);
  m_stereoInfoFrame = CDRMPropertyBlob();
  m_stereoInfoFramePending = CDRMPropertyBlob();
  m_stereoInfoFrameLayout = STEREO::Layout::NONE;
  m_stereoInfoFrameEnds = false;
  m_stereoInfoFrameQueued = false;
  m_stereoInfoFrameTries = 0;
  m_stereoLayout = STEREO::Layout::NONE;
  m_stereoLeaveTries = 0;

  drm->MoveOutput(plan);
  AdoptOutput();
  SetResolutionAfterMove();
  if (drm->TakeMoveResult().value_or(false))
    return OutputMoved::MOVED;

  // Refused (or no commit of a mode was made): the screen shows what it showed, on the output Kodi
  // was on, which takes it back as it was
  CLog::Log(LOGWARNING, "Monitor: the move to {} did not go out: Kodi goes back to {}",
            target->GetName(), from->GetName());
  CDRMUtils::OutputMove back;
  wrong.clear();
  if (drm->PlanOutputMove(from, back, wrong))
  {
    drm->MoveOutput(back);
    AdoptOutput();
    SetResolutionAfterMove();
    if (drm->TakeMoveResult().value_or(false))
      return OutputMoved::STAYED;
  }
  CLog::Log(LOGERROR, "Monitor: Kodi cannot go back to {} ({})", from->GetName(),
            wrong.empty() ? "the driver refused it" : wrong);
  return OutputMoved::LOST;
}

DRMLiveMove CWinSystemGbm::MoveForDisplayWatch(const std::string& output,
                                               bool asked,
                                               std::string& why)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto gui = CServiceBroker::GetGUI();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  // The conditions of a move for the Monitor setting (ChangeScreen()); music, which a start of Kodi
  // would end, only where the user said to move
  if (!messenger || !messenger->IsProcessThread())
    why = "not on the thread that draws";
  else if (!drm)
    why = "the output is not set by atomic modesetting";
  else if (!drm->IsActive())
    why = "the display of Kodi sleeps";
  else if (!gui || !gui->GetSkinInfo())
    why = "the interface is not up";
  else if (m_displaySwitch.Active())
    why = "the user has it on its way to another display";
  else if (player && player->IsPlayingVideo())
    why = "a video plays";
  else if (player && player->IsPlaying() && !asked)
    why = "something plays, and nobody said to move";
  // (Hades: HDR10 for the menus is the interface: it leaves the output first, OutputMoveBlockedForMove())
  else if (OutputMoveBlockedForMove())
    why = "the output carries more than the interface";
  if (!why.empty())
    return DRMLiveMove::NOT_NOW;

  // Where a start would take Kodi now, with the outputs of this device as the kernel has them (as a
  // change of the Monitor setting asks it): that very output of this device, or nothing is moved
  std::vector<std::vector<DRMOutput>> devices;
  int here = -1;
  const DRMMove move = m_DRM->OutputMoveFor(m_monitorSetting, true, devices, here);
  if (move.kind != DRMMove::Kind::HERE || move.device != here || move.device < 0 ||
      move.output < 0 || devices[move.device][move.output].name != output)
  {
    why = move.kind == DRMMove::Kind::ELSEWHERE ? "a start would take an output of another device"
          : move.kind == DRMMove::Kind::STAY    ? "a start would leave Kodi where it is"
                                                : "a start would take " +
                                                      devices[move.device][move.output].name;
    return DRMLiveMove::NOT_NOW;
  }

  switch (MoveOutputTo(m_DRM->GetOwnConnector(move.output), "a display was connected to it"))
  {
    case OutputMoved::MOVED:
      return DRMLiveMove::MOVED;
    case OutputMoved::STAYED:
      why = "the driver would not take the move, or did not: Kodi is on the output it was on";
      return DRMLiveMove::REFUSED;
    case OutputMoved::LOST:
      break;
  }
  why = "neither the move nor the way back went out";
  return DRMLiveMove::LOST;
}

void CWinSystemGbm::AdoptOutput()
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;

  // As InitWindowSystem() reads the output it starts on
  m_hdrYCbCr420Choice = connector->SupportsProperty(DVBRIDGE::LINK::HDR_YCBCR420);
  m_hdrDepthChoice = connector->SupportsProperty("NV_OUTPUT_BPC") &&
                     connector->GetRangePropertyLimits("max bpc");
  ReadLinkDepthOutput(*connector);
  ReadOutputFormat(*connector);
  ReadDVConverterOutput(*connector);
  m_bootOptions.Read(*connector);
  ReadRgbRangeOutput();
  ReadContentTypeOutput();
  // Hades: ... and what the display declares is published again for skins (hades.tv.*)
  m_displayDeclaresGen.fetch_add(1, std::memory_order_acq_rel);
  const std::vector<uint8_t> edid = connector->GetEDID();
  std::shared_ptr<const UTILS::CDisplayInfo> info;
  if (!edid.empty())
    info = UTILS::CDisplayInfo::Create(edid);
  {
    std::unique_lock lock(m_infoLock);
    m_info = info;
#ifdef HAVE_DVBRIDGE
    m_dvInfo = info;
#endif
  }
  m_limitedInputPending = info && info->UhdLimitedToHdmi14();
  // Hades: ... and who the display is, for the audio engine (as InitWindowSystem() says it)
  {
    UTILS::DisplayIdentity driven = UTILS::IdentityOfEdid(edid);
    driven.model = EdidDisplayName(edid);
    driven.output = connector->GetName();
    UTILS::CDrivenDisplay::Set(driven);
    // (Hades: ... and the latencies it declares, for the lip sync with the sound on another
    // output: KODI::UTILS::ChooseLipSync())
    UTILS::CDrivenDisplayLatency::Set(UTILS::DeclaredLatencyOfEdid(edid));
    // (Hades: ... and which display it is, for "Try 48 Hz on this display": MODE48::CMode48)
    KODI::WINDOWING::MODE48::CMode48::SetDisplay(edid);
    // (Hades: ... and on which output, for the CEC adapter of that output)
    UTILS::CDrivenOutput::Set(DrivenOutputOf(m_DRM.get(), connector));
  }
  // Hades: ... the EDID that its resolutions are made with (SetResolutionAfterMove()): what a look
  // at its modes compares with (RefreshModes())
  m_modesEdid = edid;
  m_modesRefusedEdid.clear();
  m_modesHotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
  m_modesDialogHotplugs = m_modesHotplugs;
#ifdef HAVE_DVBRIDGE
  // Another display: as when a video finds the display changed (DVNewVideo()), and a failure of
  // native output on the display before counts no more (under the lock of the looks at the
  // display, as they write it: a video that starts reads it, AwaitEdidBack())
  {
    std::unique_lock lookLock(m_displayLookLock);
    m_displayEdid = edid;
    SetDVConverterDisplay(edid);
    m_dvDisplaySeen = info && info->SupportsDolbyVision();
    m_dvEdidUnread = false;
    m_edidWaitSpent = false;
    m_displayGone = false;
    m_dvDisplayGeneration++;
    m_lookHotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
  }
  {
    std::unique_lock lock(m_dvRetryLock);
    m_dvRetryBackoff = 0;
    m_dvRetryWait = 0;
    m_dvDisabled = false;
  }
  {
    std::unique_lock lock(m_dvOutputStatusLock);
    m_dvFailedCode.clear();
  }
  drm->ClearDVRefused();
  // ... and what a session before may have left on this connector, as at start
  COutputHandover::RepairAfterCrash(*drm);
#endif
  ClearForeignOutputState(*drm);
  SetStereoEdid(edid);

  // The colorimetry and the HDR signalling of the interface, on this connector
  SetColorimetry(nullptr);
  SetHDR(nullptr);

  // ... the following of the displays that are connected later, from this output
  if (m_displayWatch)
  {
    DRMOutput inUse = m_DRM->OutputInUse();
    inUse.dolbyVision = inUse.type == "HDMI-A" && !inUse.nonDesktop && info &&
                        info->SupportsStandardDolbyVision();
    m_displayWatch->SetInUse(inUse);
  }
  OnOutputMoved();
}

namespace
{
constexpr const char* DISPLAY_MODES_FILE = "special://profile/hades-display-modes.txt";
} // namespace

std::string CWinSystemGbm::DisplayModeKey() const
{
  const auto info = DisplayInfo();
  return info ? DISPLAY_MODES::Key(info->GetMake(), info->GetModel()) : std::string();
}

void CWinSystemGbm::WriteDisplayModes()
{
  const std::string text = m_displayModes.Text();
  const std::string temporary = std::string(DISPLAY_MODES_FILE) + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temporary, true) ||
      file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
  {
    CLog::Log(LOGWARNING,
              "Display modes: the mode of the menus of each display could not be "
              "written ({})",
              DISPLAY_MODES_FILE);
    return;
  }
  file.Close();
  if (!XFILE::CFile::Rename(temporary, DISPLAY_MODES_FILE))
    CLog::Log(LOGWARNING,
              "Display modes: the mode of the menus of each display could not be "
              "written ({})",
              DISPLAY_MODES_FILE);
}

std::optional<std::chrono::steady_clock::time_point> CWinSystemGbm::ModesetRefusedAt() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto made = drm ? drm->LastModesetAt() : std::nullopt;
  return m_modesetRefusedAt && made && *made > *m_modesetRefusedAt ? std::nullopt : m_modesetRefusedAt;
}

std::string CWinSystemGbm::ScreenModeFor(const std::string& setting)
{
  const std::string key = DisplayModeKey();
  // Hades: the settings show the 3D LUTs of this display (DisplayLut.h), and its wait (DisplayWait.h)
  DisplayLutsFollow(key);
  DisplayValuesFollow(key);
  DisplayWaitFollow();
  if (key.empty())
    return setting;
  std::unique_lock lock(m_displayModesLock);
  if (!m_displayModesRead)
  {
    m_displayModesRead = true;
    m_displayModes.Parse(KODI::UTILS::ReadSmallFile(DISPLAY_MODES_FILE, 64 * 1024));
  }
  // (the safe picture is of whatever display there is: HadesSafeSignal.h)
  if (KODI::SETTINGS::SAFE_SIGNAL::On())
  {
    if (m_displayModes.Remember(key, setting))
      WriteDisplayModes();
    return setting;
  }
  // (Kodi on one display only, so far: the mode of the settings is that display's, as always)
  if (m_displayModes.Empty())
  {
    if (m_displayModes.Remember(key, setting))
      WriteDisplayModes();
    return setting;
  }
  const std::string mode = m_displayModes.Choose(key, setting);
  const std::string told = key + '\t' + mode + '\t' + setting;
  if (mode != setting && told != m_displayModesTold)
  {
    m_displayModesTold = told;
    CLog::Log(LOGINFO,
              "Display modes: the menus of {} go in {} ({}), not in {} of the settings, which was "
              "set on another display",
              key, mode == DISPLAY_MODES::DESKTOP ? "the mode it prefers" : mode,
              m_displayModes.Of(key) ? "the mode they had on it" : "it is new to Kodi", setting);
  }
  return mode;
}

namespace
{
constexpr const char* DISPLAY_LUTS_FILE = "special://profile/hades-display-luts.txt";
} // namespace

void CWinSystemGbm::ReadDisplayLuts()
{
  if (m_displayLutsRead)
    return;
  m_displayLutsRead = true;
  m_displayLuts.Parse(KODI::UTILS::ReadSmallFile(DISPLAY_LUTS_FILE, 256 * 1024));
}

void CWinSystemGbm::WriteDisplayLuts()
{
  const std::string text = m_displayLuts.Text();
  const std::string temporary = std::string(DISPLAY_LUTS_FILE) + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temporary, true) ||
      file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
  {
    CLog::Log(LOGWARNING, "3D LUT: the LUTs of each display could not be written ({})", DISPLAY_LUTS_FILE);
    return;
  }
  file.Close();
  if (!XFILE::CFile::Rename(temporary, DISPLAY_LUTS_FILE))
    CLog::Log(LOGWARNING, "3D LUT: the LUTs of each display could not be written ({})", DISPLAY_LUTS_FILE);
}

std::string CWinSystemGbm::DisplayLutPath(KODI::WINDOWING::GBM::DISPLAY_LUT::Kind kind,
                                          const std::string& setting)
{
  const std::string key = DisplayModeKey();
  std::unique_lock lock(m_displayLutsLock);
  ReadDisplayLuts();
  return KODI::WINDOWING::GBM::DISPLAY_LUT::PathFor(m_displayLuts, key, kind, setting);
}

std::string CWinSystemGbm::DisplayLutKey() const
{
  return DisplayModeKey();
}

std::vector<std::string> CWinSystemGbm::DisplayLutPaths()
{
  std::unique_lock lock(m_displayLutsLock);
  ReadDisplayLuts();
  return m_displayLuts.Paths();
}

void CWinSystemGbm::ForgetDisplayLut(const std::string& path)
{
  std::unique_lock lock(m_displayLutsLock);
  ReadDisplayLuts();
  if (m_displayLuts.Forget(path))
    WriteDisplayLuts();
}

void CWinSystemGbm::DisplayLutsFollow(const std::string& key)
{
  if (key.empty())
    return;
  {
    std::unique_lock lock(m_displayLutsLock);
    if (key == m_displayLutsShown || key == m_displayLutsNext)
      return;
    m_displayLutsNext = key;
  }
  // (posted: this runs while the settings of the display are applied, whose lock setting a value needs)
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_displayLutsCallback);
}

void CWinSystemGbm::ShowDisplayLuts(void* userptr)
{
  using KODI::WINDOWING::GBM::DISPLAY_LUT::Kind;
  auto* winSystem = static_cast<CWinSystemGbm*>(userptr);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string settingSdr = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR);
  const std::string settingHdr = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR);
  std::string key, sdr, hdr;
  {
    std::unique_lock lock(winSystem->m_displayLutsLock);
    key = winSystem->m_displayLutsNext;
    winSystem->m_displayLutsNext.clear();
    if (key.empty() || key == winSystem->m_displayLutsShown)
      return;
    winSystem->ReadDisplayLuts();
    // (nothing noted of any display yet: the LUTs of the settings are this display's, as a display takes the mode of
    // the settings where Kodi has only ever shown on one, DisplayModeMemory.h)
    if (winSystem->m_displayLuts.Text().empty())
    {
      const bool a = winSystem->m_displayLuts.Remember(key, Kind::SDR, settingSdr);
      const bool b = winSystem->m_displayLuts.Remember(key, Kind::HDR, settingHdr);
      if (a || b)
        winSystem->WriteDisplayLuts();
      winSystem->m_displayLutsShown = key;
      return;
    }
    sdr = winSystem->m_displayLuts.Of(key, Kind::SDR);
    hdr = winSystem->m_displayLuts.Of(key, Kind::HDR);
    winSystem->m_displayLutsShowing = true;
  }
  if (sdr != settingSdr || hdr != settingHdr)
    CLog::Log(LOGINFO, "3D LUT: the settings show the LUTs of {}: for SDR {}, for HDR {}", key,
              sdr.empty() ? "none" : sdr, hdr.empty() ? "none" : hdr);
  settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR, sdr);
  settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR, hdr);
  std::unique_lock lock(winSystem->m_displayLutsLock);
  winSystem->m_displayLutsShowing = false;
  winSystem->m_displayLutsShown = key;
}

namespace
{
constexpr const char* DISPLAY_VALUES_FILE = "special://profile/hades-display-values.txt";
} // namespace

void CWinSystemGbm::ReadDisplayValues()
{
  if (std::exchange(m_displayValuesRead, true))
    return;
  m_displayValues.Parse(KODI::UTILS::ReadSmallFile(DISPLAY_VALUES_FILE, 256 * 1024));
}

void CWinSystemGbm::WriteDisplayValues()
{
  const std::string text = m_displayValues.Text();
  const std::string temporary = std::string(DISPLAY_VALUES_FILE) + ".new";
  XFILE::CFile file;
  bool written = file.OpenForWrite(temporary, true) &&
                 file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  written = written && XFILE::CFile::Rename(temporary, DISPLAY_VALUES_FILE);
  if (!written)
    CLog::Log(LOGWARNING, "Picture by hand: the values of each display could not be written ({})", DISPLAY_VALUES_FILE);
}

void CWinSystemGbm::NoteDisplayValue(const std::shared_ptr<const CSetting>& setting)
{
  if (!DISPLAY_VALUES::EntryOf(setting->GetId()))
    return;
  const std::string key = DisplayModeKey();
  std::unique_lock lock(m_displayValuesLock);
  // (while they are being shown those of another, or of a display that they do not show yet)
  if (m_displayValuesShowing || key.empty() || key != m_displayValuesShown)
    return;
  ReadDisplayValues();
  if (m_displayValues.Remember(key, setting->GetId(), setting->ToString()))
    WriteDisplayValues();
}

void CWinSystemGbm::DisplayValuesFollow(const std::string& key)
{
  if (key.empty())
    return;
  {
    std::unique_lock lock(m_displayValuesLock);
    if (key == m_displayValuesShown || key == m_displayValuesNext)
      return;
    m_displayValuesNext = key;
  }
  // (posted, as for the 3D LUTs: DisplayLutsFollow())
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_displayValuesCallback);
}

void CWinSystemGbm::ShowDisplayValues(void* userptr)
{
  auto* winSystem = static_cast<CWinSystemGbm*>(userptr);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  DISPLAY_VALUES::Values now, defaults;
  for (const auto& entry : DISPLAY_VALUES::Entries())
    if (const auto setting = settings->GetSetting(entry.setting))
    {
      now[entry.setting] = setting->ToString();
      const auto original = setting->Clone(setting->GetId());
      original->SetCallback(nullptr);
      original->Reset();
      defaults[entry.setting] = original->ToString();
    }
  std::string key;
  DISPLAY_VALUES::Values next;
  {
    std::unique_lock lock(winSystem->m_displayValuesLock);
    key = std::exchange(winSystem->m_displayValuesNext, {});
    if (key.empty() || key == winSystem->m_displayValuesShown)
      return;
    winSystem->ReadDisplayValues();
    next = winSystem->m_displayValues.For(key, now, defaults);
    winSystem->m_displayValuesShowing = true;
  }
  int changed = 0;
  for (const auto& [id, value] : next)
    if (value != now[id])
      if (const auto setting = settings->GetSetting(id))
      {
        // (one that this build does not take is left as it is: a file of a later version)
        if (!setting->FromString(value))
          CLog::Log(LOGWARNING, "Picture by hand: {} of {} cannot be {}", id, key, value);
        else
          ++changed;
      }
  if (changed)
  {
    CLog::Log(LOGINFO, "Picture by hand: the settings show the values of {}: {} changed", key, changed);
    settings->Save();
  }
  bool noted = false;
  std::unique_lock lock(winSystem->m_displayValuesLock);
  for (const auto& entry : DISPLAY_VALUES::Entries())
    if (const auto setting = settings->GetSetting(entry.setting))
      noted = winSystem->m_displayValues.Remember(key, entry.setting, setting->ToString()) || noted;
  if (noted)
    winSystem->WriteDisplayValues();
  winSystem->m_displayValuesShowing = false;
  winSystem->m_displayValuesShown = key;
  lock.unlock();
#ifdef HAVE_DVBRIDGE
  // (now that the settings are those of this display)
  MEASURE::CSession::Recover(key);
#endif
}

namespace
{
// (of the display, not of who watches it: the same for every profile)
constexpr const char* DISPLAY_WAITS_FILE = "special://masterprofile/hades-display-waits.txt";
//! The notice of the wait (CGUIDialogKaiToast's group)
constexpr const char* DISPLAY_WAIT_NOTICE = "hadesdisplaywait";

int64_t SteadyMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Whether a video plays or opens (one that opens has no stream yet)
bool VideoOpen()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlaying() && !player->IsPlayingAudio();
}

// Whether it is a video's picture that goes out, and not the menus while it opens
bool VideoShown()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsRenderingVideo();
}
} // namespace

std::string CWinSystemGbm::DisplayWaitKey() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return connector ? DISPLAY_WAIT::Key(connector->GetName(), DisplayModeKey()) : std::string();
}

void CWinSystemGbm::ReadDisplayWaits()
{
  if (std::exchange(m_displayWaitsRead, true))
    return;
  m_displayWaits.Parse(KODI::UTILS::ReadSmallFile(DISPLAY_WAITS_FILE, 64 * 1024));
}

void CWinSystemGbm::WriteDisplayWaits()
{
  const std::string text = m_displayWaits.Text();
  const std::string temporary = std::string(DISPLAY_WAITS_FILE) + ".new";
  XFILE::CFile file;
  bool written = file.OpenForWrite(temporary, true) &&
                 file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  written = written && XFILE::CFile::Rename(temporary, DISPLAY_WAITS_FILE);
  if (!written)
    CLog::Log(LOGWARNING, "Display wait: the wait of each display could not be written ({})",
              DISPLAY_WAITS_FILE);
}

int CWinSystemGbm::DisplayWaitMs()
{
  const std::string key = DisplayWaitKey();
  std::unique_lock lock(m_displayWaitsLock);
  ReadDisplayWaits();
  return DISPLAY_WAIT::SecondsOf(m_displayWaits, key) * 1000;
}

void CWinSystemGbm::DisplayWaitFollow()
{
  const std::string key = DisplayWaitKey();
  {
    std::unique_lock lock(m_displayWaitsLock);
    if (key.empty() || key == m_displayWaitShown)
      return;
  }
  // (posted, as for the 3D LUTs: DisplayLutsFollow())
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_displayWaitCallback);
}

void CWinSystemGbm::ShowDisplayWait(void* userptr)
{
  auto* winSystem = static_cast<CWinSystemGbm*>(userptr);
  const std::string key = winSystem->DisplayWaitKey();
  int seconds = 0;
  {
    std::unique_lock lock(winSystem->m_displayWaitsLock);
    if (key.empty() || key == winSystem->m_displayWaitShown)
      return;
    winSystem->ReadDisplayWaits();
    seconds = DISPLAY_WAIT::SecondsOf(winSystem->m_displayWaits, key);
    winSystem->m_displayWaitShowing = true;
  }
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
      CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYWAIT, seconds);
  std::unique_lock lock(winSystem->m_displayWaitsLock);
  winSystem->m_displayWaitShowing = false;
  winSystem->m_displayWaitShown = key;
}

void CWinSystemGbm::StartDisplayReset()
{
  const int delay = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                        "videoscreen.delayrefreshchange") *
                    100;
  const int wait = DisplayWaitMs();
  m_displayWait.Start(SteadyMs(), delay, wait);
  if (wait > delay)
    CLog::Log(LOGINFO, "Display wait: {:.1f} s for {} after this change, for a video", wait / 1000.0,
              DisplayWaitKey());
}

bool CWinSystemGbm::DisplayResetDue(unsigned int video)
{
  const int64_t now = SteadyMs();
  // The display was sent another kind of signal with no change of mode (CSignalChange): a loss as that
  // of a change of mode, only where the person set a wait for this display. Not for the menus that
  // come between two videos: the change to the second one is what the wait is for. One that comes
  // while the display is lost is waited for from then on, and tells nobody of another loss.
  if (m_signalChange.Changed(NativeDVOutputInUse() ? -1 : static_cast<int>(m_eotf)) &&
      DisplayWaitMs() > 0 && VideoShown() && (m_signalChange.FirstOf(video) || m_dispReset))
  {
    OnLostDevice();
    StartDisplayReset();
  }
  if (!m_dispReset || !m_displayWait.Over(now, false))
    return false;
  const bool holds = m_displayWait.Holds(now, true) && VideoOpen();
  if (holds == m_displayWaitTold)
    return !holds;
  // (Kodi's own delay is over, and only the wait of this display holds the video back; or it ended)
  m_displayWaitTold = holds;
  if (holds)
  {
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    const int left = m_displayWait.Left(now);
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info, strings.Get(65900),
        StringUtils::Format(strings.Get(65902), left), left * 1000, false,
        TOAST_MESSAGE_TIME, DISPLAY_WAIT_NOTICE);
  }
  else
    CGUIDialogKaiToast::CloseGroup(DISPLAY_WAIT_NOTICE);
  return !holds;
}

bool CWinSystemGbm::EndDisplayWait()
{
  if (!m_dispReset || !m_displayWait.Holds(SteadyMs(), true) || !VideoOpen())
    return false;
  CLog::Log(LOGINFO, "Display wait: ended by the person {} s before its time",
            m_displayWait.Left(SteadyMs()));
  m_displayWait.End();
  return true;
}

void CWinSystemGbm::ScreenModeChosen(const std::string& mode)
{
  const std::string key = DisplayModeKey();
  if (key.empty())
    return;
  std::unique_lock lock(m_displayModesLock);
  if (m_displayModes.Remember(key, mode))
    WriteDisplayModes();
}

void CWinSystemGbm::SetResolutionAfterMove()
{
  // The modes of this output; and of them, the resolution that a start sets (that of the settings,
  // or the nearest to it: CDisplaySettings::GetDisplayResolution())
  UpdateResolutions();
  CDisplaySettings& display = CDisplaySettings::GetInstance();
  RESOLUTION res = display.GetDisplayResolution();
  // (no window here: CanDoWindowed())
  if (res < RES_DESKTOP)
    res = RES_DESKTOP;
  display.SetCurrentResolution(res, false);
  GetGfxContext().SetVideoResolution(res, true);
  // Hades: the mode of the menus of this display in the settings, where they held another display's
  // (ScreenModeFor()); saving the resolution set asks nothing
  const std::string setting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOSCREEN_SCREENMODE);
  if (ScreenModeFor(setting) != setting)
    display.SetCurrentResolution(res, true);
}

bool CWinSystemGbm::OutputMoveBlocked() const
{
  if (m_videoLayerBridge || m_eotf != KODI::UTILS::Eotf::TRADITIONAL_SDR || m_hdr10Plus.Active())
    return true;
#ifdef HAVE_DVBRIDGE
  if (m_modeHold.Holding() != CModeChangeHold::Kind::NONE || m_modeHeldFrom)
    return true;
#endif
  return NativeDVOutputInUse();
}

bool CWinSystemGbm::OutputMoveBlockedForMove()
{
#ifdef HAVE_DVBRIDGE
  if (OutputMoveBlocked())
    Hdr10MenusLeave("Kodi moves to another output");
#endif
  return OutputMoveBlocked();
}

void CWinSystemGbm::VideoSeen()
{
  if (m_displayWatch)
    m_displayWatch->VideoSeen();
}

bool CWinSystemGbm::SetVideoOutput(const VideoPicture* videoPicture)
{
  VideoSeen();

  // Base: flip the gui/video plane role for the single shared output
  // plane on GBM. videoPicture set means a video is starting and the
  // output plane should be tracked as the video plane; nullptr means
  // playback ended and the plane reverts to the gui role.
  //
  // Format and modifier come from whichever plane is currently active.
  // EGL backends override this and rebuild the GBM/EGL output surface
  // at the target bit depth before chaining here, so by the time we
  // run the active plane's cached format reflects the post-rebuild
  // surface (e.g. AR30 for 10-bit content).
  CDRMPlane* current = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!current)
    return false;

  return videoPicture ? m_DRM->FindVideoPlane(current->GetFormat(), current->GetModifier())
                      : m_DRM->FindGuiPlane(current->GetFormat(), current->GetModifier());
}

void CWinSystemGbm::SetColorimetry(const VideoPicture* videoPicture)
{
  KODI::UTILS::Colorimetry colorimetry = KODI::UTILS::Colorimetry::DEFAULT;

  if (videoPicture)
    colorimetry = KODI::UTILS::GetColorimetry(*videoPicture);

  // The DRM Colorspace connector property controls what colorimetry tag the
  // driver transmits in the HDMI AVI InfoFrame (or DisplayPort VSC SDP). The
  // transmitted tag must match the pixel encoding actually on the wire.
  // Kodi scans out to an RGB primary plane (XR24/XR30/AB4H), so we must pick
  // an RGB-variant Colorspace. Signaling YCC while sending RGB causes most
  // DP-to-HDMI bridges (incl. LSPCON) to misinterpret the signal.
  //
  // The CTA-861 standard (used by both HDMI and DisplayPort for colorimetry
  // signaling) defines explicit RGB variants only for wide-gamut spaces
  // (BT.2020_RGB, DCI-P3_RGB). BT.709 RGB and BT.601 RGB are signaled via
  // "Default", with the sink inferring primaries from the transmitted mode
  // (HD resolution -> BT.709, SD resolution -> BT.601).
  KODI::UTILS::Colorimetry scanoutColorimetry;
  switch (colorimetry)
  {
    case KODI::UTILS::Colorimetry::BT2020_YCC:
    case KODI::UTILS::Colorimetry::BT2020_CYCC:
      scanoutColorimetry = KODI::UTILS::Colorimetry::BT2020_RGB;
      break;
    default:
      // BT709_YCC, SMPTE_170M_YCC, and all other YCC variants map to Default,
      // which signals sRGB/BT.709 RGB (HD) or BT.601 RGB (SD) based on the
      // transmitted resolution.
      scanoutColorimetry = KODI::UTILS::Colorimetry::DEFAULT;
      break;
  }
  ApplyColorimetry(colorimetry, scanoutColorimetry);
}

void CWinSystemGbm::SetColorimetryP3D65()
{
  ApplyColorimetry(KODI::UTILS::Colorimetry::DCI_P3_RGB_D65,
                   KODI::UTILS::Colorimetry::DCI_P3_RGB_D65);
}

void CWinSystemGbm::ApplyColorimetry(KODI::UTILS::Colorimetry colorimetry,
                                     KODI::UTILS::Colorimetry scanoutColorimetry)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("Colorspace"))
    return;

  m_colorimetry = colorimetry;

  std::optional<uint64_t> colorspace =
      connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(scanoutColorimetry));
  if (colorspace)
  {
    CLog::LogF(LOGDEBUG, "setting connector colorspace to {} (source {})",
               KODI::UTILS::ColorimetryToString(scanoutColorimetry),
               KODI::UTILS::ColorimetryToString(colorimetry));
    drm->AddProperty(connector, "Colorspace", colorspace.value());
    drm->SetActive(true);
    m_queuedColorspace = colorspace.value();
  }
}

bool CWinSystemGbm::DisplayDeclaresBt2020Rgb() const
{
  const auto info = DisplayInfo();
  return info && info->SupportsColorimetry(KODI::UTILS::Colorimetry::BT2020_RGB);
}

bool CWinSystemGbm::DisplayDeclaresP3Rgb() const
{
  const auto info = DisplayInfo();
  return info && info->SupportsColorimetry(KODI::UTILS::Colorimetry::DCI_P3_RGB_D65);
}

bool CWinSystemGbm::ConnectorOffersP3Rgb() const
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  return connector && connector->SupportsProperty("Colorspace") &&
         connector->GetPropertyEnumValue("Colorspace", "DCI-P3_RGB_D65").has_value();
}

bool CWinSystemGbm::ConnectorOffersBt2020Rgb() const
{
  // (atomic modesetting, which SetColorimetry() needs to tell the display)
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  return connector && connector->SupportsProperty("Colorspace") &&
         connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB").has_value();
}

namespace
{
// Hades: the lines of the log of HDR10+, once per video each (CWinSystemGbm::m_hdr10PlusTold)
enum HDR10PlusTold : unsigned int
{
  TOLD_SENDING = 1,
  TOLD_NO_DRIVER = 2,
  TOLD_MISSING = 4,
  TOLD_VERSION = 8,
  TOLD_LAYOUT_MODE = 16,
};
} // namespace

// ---- Hades: the video at its own rate with VRR (VrrVideo.h) ----

bool CWinSystemGbm::TakeVideoAtOwnRate(float fps,
                                       bool is3D,
                                       bool nativeDV,
                                       bool progressive,
                                       KODI::WINDOWING::WholeMultipleVideo video,
                                       RESOLUTION& gui,
                                       bool automatic,
                                       RESOLUTION sized)
{
  using namespace VRR_VIDEO;
  const Mode mode = VrrVideoMode();
  Query q;
  // "Always" asks before Kodi's choice of a mode (and has answered once that one comes: Resolution.cpp
  // asks after it only where the first said no); "Where the display has no mode at the video's
  // rate" only after it (Automatic()); "Off", the default: nothing
  if (automatic ? mode != Mode::NO_MODE : !TakesBeforeKodi(mode))
  {
    if (!automatic || mode == Mode::OFF)
    {
      std::unique_lock lock(m_vrrLock);
      m_vrrWanted = {};
    }
    return false;
  }
  q.setting = true;
  // VRR did not come on in the first second of this video (JudgeVrrStart()): its mode is chosen as
  // without the setting, until its playback ends
  bool refused = false;
  bool heldForModeSet = false;
  bool tellRefused = false;
  {
    std::unique_lock lock(m_vrrLock);
    refused = m_vrrRefused;
    heldForModeSet = m_vrrHeldForModeSet;
    if (refused || heldForModeSet)
    {
      m_vrrWanted = {};
      const std::string key =
          StringUtils::Format("{}|{:.3f}", refused ? "refused" : "modeset", fps);
      tellRefused = key != m_vrrToldKey;
      m_vrrToldKey = key;
    }
  }
  if (refused)
  {
    if (tellRefused)
      CLog::Log(LOGINFO,
                "VRR video: {:.3f} fps {}: VRR did not come on in the first second of this video "
                "(the line \"VRR video: VRR did not come on\" above says why); the next video "
                "tries it again",
                fps,
                automatic ? "plays in the mode that Kodi chose"
                          : "changes the mode as Kodi chooses it without VRR");
    return false;
  }
  // (Hades: the video was refused only because the mode of the menus had HDMI VRR off: it keeps the
  // mode it got, one change of mode, until its playback ends; VRR_VIDEO::RefusedForModeSetOnly())
  if (heldForModeSet)
  {
    if (tellRefused)
      CLog::Log(LOGINFO,
                "VRR video: {:.3f} fps keeps the mode it got for this video: the mode of the menus "
                "had HDMI VRR off when it started, and going back to it now would be a second "
                "change of mode; the next video goes with VRR",
                fps);
    return false;
  }
  bool amdSlots = false;
  bool amdReceiver = false;
  bool amdAllowed = false;
  q.fps = fps;
  q.progressive = progressive;
  q.is3D = is3D;
  q.nativeDV = nativeDV;
  q.video = video;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (connector && crtc)
  {
    q.vrrCapable = connector->GetPropertyValue("vrr_capable") == 1u;
    q.crtcVrrEnabled = crtc->SupportsProperty("VRR_ENABLED");
    q.flipTime = crtc->SupportsProperty(FLIP_TIME_RAW_NS);
    q.nvidia = q.flipTime || connector->SupportsProperty(CHdmiVrrOff::PROPERTY);
    q.media = crtc->SupportsProperty(MEDIA_TARGET) && crtc->GetPropertyValue(VRR_MEDIA) == 1u;
    q.hdmiVrrOffInMode = connector->GetPropertyValue(CHdmiVrrOff::PROPERTY) == 1u;
    q.hdr10PlusWithVrr = connector->GetPropertyValue(HDR10PLUS_WITH_VRR) == 1u;
  }
  q.hdmiVrrAllowed = HdmiVrrAllowedBySetting();
#ifdef HAVE_DVBRIDGE
  // (a Dolby Vision video that does not go out natively may go out as HLG)
  q.dvMayBeHlg = DVBRIDGE::StreamOutputMayBeHlg();
#endif
  if (const auto info = DisplayInfo())
  {
    const auto range = VRR_VIDEO::PlaybackRange(
        q.nvidia, drm && drm->DriverName() == "amdgpu" && connector &&
                      connector->GetType() == "HDMI-A",
        {info->FreeSyncMin(), info->FreeSyncMax()}, {info->HdmiVrrMin(), info->HdmiVrrMax()});
    q.vrrMin = range.minHz;
    q.vrrMax = range.maxHz;
    if (!q.nvidia && video == WholeMultipleVideo::HDR10PLUS && connector && crtc)
    {
      amdSlots = AmdPacketSlots(
          drm->DriverName(), connector->GetType(), connector->GetPropertyValue(AMD_HDR10PLUS_VRR),
          connector->SupportsProperty(CHDR10PlusOutput::PROPERTY), q.vrrCapable);
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      const auto key = CSettings::SETTING_VIDEOSCREEN_HADESAMDHDR10PLUSVRR;
      amdAllowed = settings && settings->GetSetting(key) && settings->GetBool(key);
      amdReceiver = info->SupportsHDR10Plus();
      q.hdr10PlusWithVrr = AmdHdr10PlusVrr(video, amdAllowed, amdSlots, amdReceiver);
    }
  }
  RESOLUTION menus = RES_DESKTOP;
  if (CDisplaySettings::GetInstance().GetCurrentResolution() > RES_DESKTOP)
    menus = CDisplaySettings::GetInstance().GetCurrentResolution();
  const RESOLUTION_INFO menusInfo = GetGfxContext().GetResInfo(menus);
  // Hades: "Where the display has no mode at the video's rate": only where Kodi's choice stays in
  // the mode of the menus, that mode does not show the video evenly, and the display has no mode at
  // the video's rate at any resolution (Automatic()); "Always" takes any display (Decide())
  const std::vector<double> refreshes = DisplayRefreshes();
  const bool hasMode = DisplayHasModeFor(refreshes, fps);
  // (Kodi's choice from the mode of the video's size, where a first answer put the output: KodiStays())
  const bool kodiStays =
      KodiStays(gui == menus, sized > RES_INVALID,
                sized > RES_INVALID && GetGfxContext().GetVideoResolution() == sized);
  if (automatic && !Automatic(true, kodiStays, menusInfo.fRefreshRate, fps, hasMode))
  {
    bool tellMode = false;
    {
      std::unique_lock lock(m_vrrLock);
      m_vrrWanted = {};
      const std::string key = StringUtils::Format("mode|{:.3f}", fps);
      tellMode = hasMode && gui == menus && !WholeMultipleOf(menusInfo.fRefreshRate, fps) &&
                 key != m_vrrToldKey;
      if (tellMode)
        m_vrrToldKey = key;
    }
    // (the case of the LG C5 with the menus in a resolution whose modes Kodi does not leave for a
    // video: a mode at its rate is there, at another resolution)
    if (tellMode)
      CLog::Log(
          LOGINFO,
          "VRR video: {:.3f} fps plays at the {:.3f} Hz of the menus ({}), as Kodi chose: the "
          "display has a mode at its rate at another resolution, and that is what it gets, "
          "never VRR (whether a display applies VRR cannot be known); Kodi's whitelist did not "
          "take it from the resolution of the menus",
          fps, menusInfo.fRefreshRate, menusInfo.strMode);
    return false;
  }
  // Hades: "Adjust display resolution" with it: the video goes in the mode of its size that the
  // display has with VRR (VIDEO_SIZE::ChooseForVrr()), one change of mode, in whose mode set Kodi
  // allows HDMI VRR (the settings that take this video allow it: CHdmiVrrOff::Allowed()), so that
  // how the menus had it does not count
  const bool inSized = sized > RES_INVALID;
  const RESOLUTION videoMode = inSized ? sized : menus;
  const RESOLUTION_INFO modeInfo = inSized ? GetGfxContext().GetResInfo(sized) : menusInfo;
  if (inSized)
    q.hdmiVrrOffInMode = false;
  q.guiRefresh = modeInfo.fRefreshRate;
  q.guiLines = modeInfo.iScreenHeight;
  q.guiInterlaced = (modeInfo.dwFlags & D3DPRESENTFLAG_INTERLACED) != 0;
  q.gui3D = (modeInfo.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) != 0;

  const Verdict v = Decide(q);
  const std::string key =
      StringUtils::Format("{:.3f}|{}|{}|{:.3f}|{}|{}", fps, v.use, v.why ? v.why : "", v.rate,
                          static_cast<int>(v.pacing), static_cast<int>(videoMode));
  bool tell = false;
  // (refused only for the mode of the menus set with HDMI VRR off: the rest of this video keeps the
  // mode that Kodi chooses now; only "Always", which asks before Kodi's choice)
  const bool holdForModeSet = !v.use && !automatic && RefusedForModeSetOnly(q);
  {
    std::unique_lock lock(m_vrrLock);
    m_vrrWanted = {};
    if (v.use)
      m_vrrWanted = {true,
                     v.rate,
                     fps,
                     v.multiple,
                     v.pacing,
                     v.mediaTarget,
                     static_cast<double>(q.guiRefresh),
                     q.vrrMin};
    if (holdForModeSet)
      m_vrrHeldForModeSet = true;
    tell = key != m_vrrToldKey;
    m_vrrToldKey = key;
  }
  const std::string by =
      automatic ? StringUtils::Format(" (\"Where the display has no mode at the video's rate\": "
                                      "the display has no mode at its rate or twice it at any "
                                      "resolution, and the {:.3f} Hz of the menus is no whole "
                                      "multiple of it)",
                                      menusInfo.fRefreshRate)
                : std::string(" (\"Always\")");
  if (tell && v.use && inSized)
    CLog::Log(
        LOGINFO,
        "VRR video: {:.3f} fps goes at its own rate with VRR in the mode of its size ({}, in place "
        "of the {} of the menus: \"Adjust display resolution\" is on, and the display has that "
        "mode with VRR){}: one change of mode; each picture {} time(s), at {:.3f} Hz, in the "
        "display's VRR range of {} to {} Hz; {}",
        fps, modeInfo.strMode, menusInfo.strMode, by, v.multiple, v.rate, q.vrrMin, q.vrrMax,
        PacingName(v.pacing));
  else if (tell && v.use)
    CLog::Log(
        LOGINFO,
        "VRR video: {:.3f} fps goes at its own rate with VRR in the mode of the menus ({}){}: "
        "each picture {} time(s), at {:.3f} Hz, in the display's VRR range of {} to {} Hz; {}",
        fps, menusInfo.strMode, by, v.multiple, v.rate, q.vrrMin, q.vrrMax, PacingName(v.pacing));
  else if (tell && automatic)
    CLog::Log(LOGINFO,
              "VRR video: {:.3f} fps has no mode at its rate on this display, and cannot go at its "
              "own rate with VRR either ({}): it plays at {:.3f} Hz, as Kodi chose",
              fps, v.why ? v.why : "not chosen", menusInfo.fRefreshRate);
  else if (tell)
    CLog::Log(LOGINFO,
              "VRR video: {:.3f} fps cannot go at its own rate with VRR (\"Always\": {}): the mode "
              "is chosen as without VRR",
              fps, v.why ? v.why : "not chosen");
  if (tell && v.use && video == WholeMultipleVideo::DOLBY_VISION)
    CLog::Log(LOGINFO,
              "VRR video: the video is Dolby Vision that does not go out natively here: it goes "
              "out as HDR10, HDR10+ or SDR, which the driver sends next to the VRR packet ({} 1); "
              "native Dolby Vision would change the mode as always",
              HDR10PLUS_WITH_VRR);
  if (tell && video == WholeMultipleVideo::HDR10PLUS && drm &&
      drm->DriverName() == "amdgpu" && connector)
    CLog::Log(LOGINFO,
              "VRR video: {} HDR10+ with VRR, {} and direct HDMI {}, display {}, setting {}, "
              "requested {}",
              connector->GetName(), AMD_HDR10PLUS_VRR, amdSlots, amdReceiver, amdAllowed, v.use);
  if (tell && v.use && video == WholeMultipleVideo::HDR10PLUS && q.nvidia)
    CLog::Log(
        LOGINFO,
        "VRR video: HDR10+ goes out next to the VRR packet ({} 1): the kernel log says each "
        "packet, the VTEM of HDMI VRR in the generic slot and the HDR10+ InfoFrame in its own "
        "(\"shared generic slot 2\" on Ada, 9 on Blackwell), every frame",
        HDR10PLUS_WITH_VRR);
  if (v.use)
    gui = videoMode;
  return v.use;
}

int64_t CWinSystemGbm::ResolutionClockKHz(RESOLUTION res) const
{
  // (the mode of a resolution is the one at the place its strId says among the connector's,
  // CDRMUtils::GetConnectorModes(), as MenusClockKHz() reads it)
  if (!m_DRM || res <= RES_INVALID)
    return 0;
  const RESOLUTION_INFO info = GetGfxContext().GetResInfo(res);
  if (info.strId.empty())
    return 0;
  char* end = nullptr;
  const long place = std::strtol(info.strId.c_str(), &end, 10);
  if (!end || *end != '\0' || place < 0)
    return 0;
  const std::vector<drmModeModeInfo> modes = m_DRM->GetConnectorModes();
  if (place >= static_cast<long>(modes.size()))
    return 0;
  const drmModeModeInfo& mode = modes[static_cast<size_t>(place)];
  if (mode.hdisplay != info.iScreenWidth || mode.vdisplay != info.iScreenHeight)
    return 0;
  return mode.clock;
}

bool CWinSystemGbm::DoubledMode(RESOLUTION base, bool ntsc, RESOLUTION_INFO& made) const
{
  // (the mode it is made of is the one at the place its strId says among the connector's, as
  // ResolutionClockKHz() reads it)
  if (!m_DRM || base < RES_DESKTOP || CDisplaySettings::IsDoubled(base))
    return false;
  const RESOLUTION_INFO info = CDisplaySettings::GetInstance().GetResolutionInfo(base);
  if (info.strId.empty())
    return false;
  char* end = nullptr;
  const long place = std::strtol(info.strId.c_str(), &end, 10);
  if (!end || *end != '\0' || place < 0 || place > 4096)
    return false;
  RESOLUTION_INFO mode;
  if (!m_DRM->DoubledModeInfo(static_cast<int>(place), ntsc, mode) ||
      mode.iScreenWidth != info.iScreenWidth || mode.iScreenHeight != info.iScreenHeight)
    return false;
  // The resolution of that mode (its calibration, its size for the GUI), at the rate of the
  // mode made of it, which is in no list
  made = info;
  made.fRefreshRate = mode.fRefreshRate;
  made.strMode = mode.strMode;
  made.strId.clear();
  made.strDoubledFrom = mode.strDoubledFrom;
  return true;
}

int CWinSystemGbm::DoubledModeOutcome() const
{
  return m_DRM ? m_DRM->DoubledModeOutcome() : KODI::WINDOWING::MODE48::OUTCOME_PENDING;
}

KODI::WINDOWING::VIDEO_SIZE::VrrLink CWinSystemGbm::VideoModeLink() const
{
  namespace SIZE = KODI::WINDOWING::VIDEO_SIZE;
  SIZE::VrrLink link;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return link;
  // Use the same limits as TakeVideoAtOwnRate(), including the HDMI fallback.
  const bool nvidia =
      connector->SupportsProperty(CHdmiVrrOff::PROPERTY) ||
      (drm->GetCrtc() && drm->GetCrtc()->SupportsProperty(VRR_VIDEO::FLIP_TIME_RAW_NS));
  if (const auto info = DisplayInfo())
  {
    const auto range = VRR_VIDEO::PlaybackRange(
        nvidia, drm && drm->DriverName() == "amdgpu" && connector &&
                      connector->GetType() == "HDMI-A",
        {info->FreeSyncMin(), info->FreeSyncMax()}, {info->HdmiVrrMin(), info->HdmiVrrMax()});
    link.vrrMin = range.minHz;
    link.vrrMax = range.maxHz;
  }
  if (nvidia)
  {
    link.minRefresh = VRR_VIDEO::NVIDIA_VRR_MIN_REFRESH;
    link.minLines = VRR_VIDEO::NVIDIA_VRR_MIN_LINES;
    link.minFactor = VRR_VIDEO::NVIDIA_VRR_MIN_FACTOR;
  }
  // The link (nvidia-drm says it: NV_OUTPUT_LINK). Over FRL, where the menus need it, Kodi asks
  // NVKMS to keep the modes of videos on FRL from FRL_KEEP::MIN_KEPT_KHZ (FrlKeep.h): a mode under it
  // goes over TMDS, which a video at its own rate does not take, so that it changes no link. Over
  // TMDS, no mode for a video that TMDS does not carry: the change of the link from TMDS to FRL is
  // what hung an RTX 4080 SUPER (FrlModeChange.h).
  if (!connector->SupportsProperty("NV_OUTPUT_LINK"))
    return link;
  const auto linkNow = HOTPLUG_RELINK::LinkOf(connector->ReadPropertyValue("NV_OUTPUT_LINK"));
  if (linkNow == HOTPLUG_RELINK::Link::FRL &&
      connector->SupportsProperty(KODI::WINDOWING::GBM::FRL_KEEP::PROPERTY) && !m_frlKeepBlocked)
  {
    std::string menus;
    if (KODI::WINDOWING::GBM::FRL_KEEP::MenusNeedFrl(MenusClockKHz(menus)))
      link.floorKHz = KODI::WINDOWING::GBM::FRL_KEEP::MIN_KEPT_KHZ;
  }
  else if (linkNow == HOTPLUG_RELINK::Link::TMDS || linkNow == HOTPLUG_RELINK::Link::TMDS_SCRAMBLED)
    link.ceilingKHz = HOTPLUG_RELINK::TMDS_MAX_KHZ;
  return link;
}

void CWinSystemGbm::ForgetVideoAtOwnRate()
{
  std::unique_lock lock(m_vrrLock);
  m_vrrWanted = {};
}

void CWinSystemGbm::EndVideoAtOwnRate()
{
  std::unique_lock lock(m_vrrLock);
  m_vrrWanted = {};
  m_vrrToldKey.clear();
  m_vrrHeldForModeSet = false;
  m_vrrHeldSawVideo = false;
  // (a refusal holds for the video that had it, until no video is on its way to the screen
  // (PaceVrrVideo()): a full screen left and taken again while it plays does not try VRR, and
  // change the mode, again)
  if (!m_vrrRefused)
    m_vrrApplied = static_cast<int>(VRR_VIDEO::Applied::NONE);
}

bool CWinSystemGbm::VrrClockSlots(int64_t& first, double& period) const
{
  period = m_vrrSlotPeriod.load();
  first = m_vrrSlotFirst.load();
  return period > 0.0;
}

namespace
{
int64_t ClockNs(clockid_t clock)
{
  struct timespec ts;
  clock_gettime(clock, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}
} // namespace

void CWinSystemGbm::StageVrrMediaMode()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (!crtc || !drm->ModesetPending() || !crtc->SupportsProperty(VRR_VIDEO::VRR_MEDIA))
    return;
  // (where "Video at its own rate with VRR" takes this display: VrrVideoInModeSets(); never with
  // it off, the default)
  const uint64_t want = VrrVideoInModeSets() ? 1 : 0;
  if (crtc->GetPropertyValue(VRR_VIDEO::VRR_MEDIA) == want)
    return;
  if (drm->AddProperty(crtc, VRR_VIDEO::VRR_MEDIA, want))
    CLog::Log(LOGINFO, "VRR video: Media VRR is {} for the mode set of the menus ({} {})",
              want ? "asked for" : "no longer asked for", VRR_VIDEO::VRR_MEDIA, want);
}

void CWinSystemGbm::StartVrrVideo(const VrrWanted& wanted)
{
  using namespace VRR_VIDEO;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (!crtc)
    return;
  drm->AddProperty(crtc, "VRR_ENABLED", 1);
  if (wanted.pacing == Pacing::MEDIA)
    drm->AddProperty(crtc, MEDIA_TARGET, wanted.mediaTarget);
  m_vrrNow = wanted;
  m_vrrPacing = wanted.pacing;
  const double period = 1e9 / wanted.rate;
  m_vrrSchedule.Start(ClockNs(CLOCK_MONOTONIC) + static_cast<int64_t>(period), period);
  m_vrrRecent.Reset();
  m_vrrAll.Reset();
  m_vrrOffsetRecent.Reset();
  m_vrrOffsetAll.Reset();
  m_vrrFenceRecent.Reset();
  m_vrrFenceAll.Reset();
  VrrFenceReset();
  m_vrrFlipRate.Reset();
  m_vrrFlipRateByFences = false;
  m_vrrMeasuredHz = 0.0;
  m_vrrMultipleNow = wanted.multiple;
  m_vrrFlips = 0;
  m_vrrLate = 0;
  m_vrrLastAsked = 0;
  m_vrrLastNs = 0;
  m_vrrLastSeq = 0;
  m_vrrLastLog = std::chrono::steady_clock::now();
  m_vrrActive = true;
  m_vrrRefresh = static_cast<float>(wanted.rate);
  // (whether VRR comes on: its first second, JudgeVrrStart())
  m_vrrCheck.Start(ClockNs(CLOCK_MONOTONIC), wanted.rate, wanted.modeRefresh);
  m_vrrCheckRead = false;
  m_vrrCheckDone = false;
  m_vrrApplied = static_cast<int>(Applied::CHECKING);
  if (m_vrrPacing != Pacing::MEDIA)
  {
    m_vrrSlotFirst = m_vrrSchedule.First();
    m_vrrSlotPeriod = period;
  }
  CLog::Log(LOGINFO,
            "VRR video: on: {:.3f} fps at {:.3f} Hz, each picture {} time(s) (the display's VRR "
            "starts at {} Hz), {} (VRR_ENABLED 1{})",
            wanted.fps, wanted.rate, wanted.multiple, wanted.vrrMin, PacingName(m_vrrPacing),
            m_vrrPacing == Pacing::MEDIA
                ? StringUtils::Format(", {} {}", MEDIA_TARGET, wanted.mediaTarget)
                : std::string());
}

void CWinSystemGbm::StopVrrVideo(const char* why)
{
  using namespace VRR_VIDEO;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (crtc)
  {
    drm->AddProperty(crtc, "VRR_ENABLED", 0);
    if (crtc->SupportsProperty(MEDIA_TARGET))
      drm->AddProperty(crtc, MEDIA_TARGET, 0);
  }
  m_vrrActive = false;
  m_vrrSlotPeriod = 0.0;
  m_vrrSlotFirst = 0;
  m_vrrRefresh = 0.0f;
  m_vrrMeasuredHz = 0.0;
  m_vrrMultipleNow = 0;
  m_vrrSchedule.Stop();
  m_vrrApplied = static_cast<int>(Applied::NONE);
  CLog::Log(LOGINFO, "VRR video: off ({}) after {} flips, {} of them late for their time{}", why,
            m_vrrFlips, m_vrrLate, crtc ? "; VRR_ENABLED 0" : "");
  LogVrrIntervals(m_vrrAll, m_vrrOffsetAll, "the whole video");
  LogVrrFences(m_vrrFenceAll, "the whole video");
  if (m_vrrFlipRate.Count())
    CLog::Log(LOGINFO,
              "VRR video: the rate of the flips that the player information said, by the {} of the "
              "last {} flips asked one slot apart: {:.3f} Hz, for {:.3f} Hz asked",
              m_vrrFlipRateByFences ? "out-fences" : "vblanks", m_vrrFlipRate.Count(),
              m_vrrFlipRate.Hz(), m_vrrNow.rate);
  VrrFenceReset();
}

void CWinSystemGbm::LogVrrIntervals(const VRR_VIDEO::CIntervals& intervals,
                                    const VRR_VIDEO::CIntervals& offsets,
                                    const char* what) const
{
  using namespace VRR_VIDEO;
  if (intervals.Count())
  {
    const double p1 = intervals.QuantileUs(0.01);
    const double p50 = intervals.QuantileUs(0.5);
    const double p99 = intervals.QuantileUs(0.99);
    const bool exact = std::max(std::fabs(p1), std::fabs(p99)) <= EXACT_P99_US;
    CLog::Log(
        LOGINFO,
        "VRR video: {}: {} intervals between pictures against those asked for: error p1 {:.0f} "
        "us, median {:.0f} us, p99 {:.0f} us, from {:.0f} to {:.0f} us, {} over 1 ms; {} "
        "refreshes the display made by itself; {} ({})",
        what, intervals.Count(), p1, p50, p99, intervals.MinUs(), intervals.MaxUs(),
        intervals.Over1ms(), intervals.ExtraRefreshes(),
        exact ? "exact: 98 % within 1 ms" : "NOT exact: more than 1 % off by over 1 ms",
        PacingName(m_vrrPacing));
  }
  if (offsets.Count())
  {
    const double p1 = offsets.QuantileUs(0.01);
    const double p99 = offsets.QuantileUs(0.99);
    CLog::Log(
        LOGINFO,
        "VRR video: {}: the vblank of each of {} flips against the time asked for it: p1 {:.0f} "
        "us, median {:.0f} us, p99 {:.0f} us, from {:.0f} to {:.0f} us; spread p1 to p99 "
        "{:.0f} us (the median also holds the display's own delay from a flip to its vblank "
        "time)",
        what, offsets.Count(), p1, offsets.QuantileUs(0.5), p99, offsets.MinUs(), offsets.MaxUs(),
        p99 - p1);
  }
}

std::optional<int64_t> CWinSystemGbm::PaceVrrVideo()
{
  using namespace VRR_VIDEO;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  // (a video on its way to the screen, whichever way the renderer takes: Paced())
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool videoRendering = player && player->IsRenderingVideo();
  // (the refusal of a video whose VRR did not come on ends with it, JudgeVrrStart(): once no video
  // has been on its way to the screen for 3 s, which the change of mode it made does not take)
  const auto steady = std::chrono::steady_clock::now();
  if (videoRendering)
    m_vrrNoVideoSince.reset();
  else if (!m_vrrNoVideoSince)
    m_vrrNoVideoSince = steady;
  const bool videoGone = m_vrrNoVideoSince && steady - *m_vrrNoVideoSince >= std::chrono::seconds(3);
  VrrWanted wanted;
  {
    std::unique_lock lock(m_vrrLock);
    if (m_vrrRefused && videoGone)
    {
      m_vrrRefused = false;
      m_vrrApplied = static_cast<int>(Applied::NONE);
      m_vrrRefusedFps = 0.0;
    }
    // (the hold for the mode set ends with its video: once it has been on its way to the screen and
    // then gone for 3 s; a stream that takes long to bring its first picture keeps it)
    if (m_vrrHeldForModeSet && videoRendering)
      m_vrrHeldSawVideo = true;
    if (m_vrrHeldForModeSet && m_vrrHeldSawVideo && videoGone)
    {
      m_vrrHeldForModeSet = false;
      m_vrrHeldSawVideo = false;
    }
    wanted = m_vrrWanted;
  }
  const bool want = Paced(wanted.use, crtc != nullptr, GetGfxContext().IsFullScreenVideo(),
                          videoRendering, NativeDVOutputInUse());
  // (a commit with a change of mode is never paced: the mode set goes out as before, with VRR off)
  const bool modeset = !drm || drm->ModesetPending() || m_dispReset;
  if (!want || modeset)
  {
    if (m_vrrActive)
      StopVrrVideo(!want ? "the video ended, left the full screen or is no longer chosen"
                         : "a change of mode");
    return std::nullopt;
  }
  if (!m_vrrActive || m_vrrNow.rate != wanted.rate || m_vrrNow.pacing != wanted.pacing)
  {
    if (m_vrrActive)
      StopVrrVideo("another rate");
    StartVrrVideo(wanted);
  }
  if (m_vrrPacing == Pacing::MEDIA)
    return 0;

  // the time of this flip: the next slot, or the first one that is still ahead by half a millisecond
  const int64_t now = ClockNs(CLOCK_MONOTONIC);
  uint64_t skipped = 0;
  const int64_t slot = m_vrrSchedule.Time(m_vrrSchedule.Take(now, 500000, skipped));
  m_vrrLate += skipped;
  if (m_vrrPacing == Pacing::FLIP_TIME)
  {
    // in the clock of RM's GPU-CPU time correlation (CLOCK_MONOTONIC_RAW), read beside the other
    const int64_t mono = ClockNs(CLOCK_MONOTONIC);
    const int64_t raw = ClockNs(CLOCK_MONOTONIC_RAW);
    drm->AddProperty(crtc, FLIP_TIME_RAW_NS, static_cast<uint64_t>(slot - (mono - raw)));
  }
  else
  {
    struct timespec ts;
    ts.tv_sec = slot / 1000000000LL;
    ts.tv_nsec = slot % 1000000000LL;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR)
    {
    }
  }
  return slot;
}

void CWinSystemGbm::VrrVideoFlipped(std::optional<int64_t> asked)
{
  using namespace VRR_VIDEO;
  if (!asked || !m_vrrActive)
    return;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  // (a commit that the driver refused showed nothing: not a flip)
  if (!crtc || !m_DRM->LastBufferTaken())
  {
    m_vrrLastAsked = 0;
    JudgeVrrStart(ClockNs(CLOCK_MONOTONIC));
    return;
  }
  ++m_vrrFlips;
  // (Hades: when the flips reach the screen, by their out-fences: CStartCheck::FenceInterval())
  VrrVideoFenced(asked);
  // (Hades: VRR_ENABLED as the kernel has it, once the commit that asked for it went out: CStartCheck)
  if (!m_vrrCheckRead)
  {
    m_vrrCheckRead = true;
    m_vrrCheck.KernelSays(crtc->ReadPropertyValue("VRR_ENABLED"));
  }
  // (Hades: and, where the driver says it, whether VRR is active on the head for this flip: nvidia-drm
  // has no vblanks with its defaults, so this is what tells it there; read until it is judged)
  if (!m_vrrCheckDone && crtc->SupportsProperty(VRR_ACTIVE))
    m_vrrCheck.DriverSays(crtc->ReadPropertyValue(VRR_ACTIVE));
  uint64_t sequence = 0;
  uint64_t ns = 0;
  if (drmCrtcGetSequence(drm->GetFileDescriptor(), crtc->GetCrtcId(), &sequence, &ns) != 0 || !ns)
  {
    m_vrrLastAsked = 0;
    // (Hades: vblanks that cannot be read do not leave VRR unjudged: the driver says it, or
    // CStartCheck::UNMEASURED)
    JudgeVrrStart(ClockNs(CLOCK_MONOTONIC));
    return;
  }
  const double period = 1e9 / m_vrrNow.rate;
  if (m_vrrLastNs && sequence > m_vrrLastSeq)
  {
    const int64_t interval = static_cast<int64_t>(ns) - m_vrrLastNs;
    int64_t error = 0;
    uint64_t extra = 0;
    if (m_vrrPacing == Pacing::MEDIA)
    {
      // the display engine keeps the rate: each refresh a period long
      const uint64_t refreshes = sequence - m_vrrLastSeq;
      error = interval - static_cast<int64_t>(std::llround(refreshes * period));
    }
    else if (m_vrrLastAsked)
    {
      error = interval - (*asked - m_vrrLastAsked);
      extra = sequence - m_vrrLastSeq - 1;
    }
    m_vrrRecent.Add(error, extra);
    m_vrrAll.Add(error, extra);
    // (Hades: the rate of the flips for the player information, from the vblanks where no out-fence
    // measured it: one vblank between two flips asked one slot apart; CFlipRate)
    if (!m_vrrFlipRateByFences && m_vrrPacing != Pacing::MEDIA && m_vrrLastAsked &&
        sequence - m_vrrLastSeq == 1 &&
        m_vrrFlipRate.Add(interval, *asked - m_vrrLastAsked, period))
      m_vrrMeasuredHz = m_vrrFlipRate.Hz();
    // (Hades: the vblanks between the two flips, with Media VRR too: one where the refresh
    // follows the flips; and the time against the one asked for, where it is known, 0 where not)
    m_vrrCheck.Interval(sequence - m_vrrLastSeq, error);
  }
  // the vblank of this flip against the time asked for it: the presentation error itself (its
  // median also holds the display's own delay from a flip to its vblank time)
  if (m_vrrPacing != Pacing::MEDIA && *asked && (!m_vrrLastNs || sequence > m_vrrLastSeq))
  {
    m_vrrOffsetRecent.Add(static_cast<int64_t>(ns) - *asked, 0);
    m_vrrOffsetAll.Add(static_cast<int64_t>(ns) - *asked, 0);
  }
  m_vrrLastNs = static_cast<int64_t>(ns);
  m_vrrLastSeq = sequence;
  m_vrrLastAsked = *asked;

  // a driver that does not hold the flips until their time: Kodi waits for it from now on
  if (m_vrrPacing == Pacing::FLIP_TIME && m_vrrAll.Count() == FLIP_TIME_TRUST_AFTER &&
      m_vrrAll.QuantileUs(0.5) < FLIP_TIME_UNTRUSTED_US)
  {
    CLog::Log(LOGWARNING,
              "VRR video: the driver did not hold the flips until their time (median interval "
              "{:.0f} us shorter than asked): Kodi waits for each time itself from now on",
              -m_vrrAll.QuantileUs(0.5));
    m_vrrPacing = Pacing::TIMER;
    m_vrrAll.Reset();
    m_vrrRecent.Reset();
    m_vrrOffsetAll.Reset();
    m_vrrOffsetRecent.Reset();
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - m_vrrLastLog >= std::chrono::seconds(30))
  {
    m_vrrLastLog = now;
    LogVrrIntervals(m_vrrRecent, m_vrrOffsetRecent, "the last 30 seconds");
    LogVrrFences(m_vrrFenceRecent, "the last 30 seconds");
    m_vrrRecent.Reset();
    m_vrrOffsetRecent.Reset();
    m_vrrFenceRecent.Reset();
  }
  // Hades: whether VRR came on at all, from the first second (last: it may end the video at its
  // own rate)
  JudgeVrrStart(ClockNs(CLOCK_MONOTONIC));
}

namespace
{
// Hades: the time at which a fence that a commit gave (its out-fence) signalled, by the kernel's
// monotonic clock, where it has signalled by now; the fence is not waited for
std::optional<int64_t> FenceSignalledNs(int fd)
{
  struct pollfd waited = {fd, POLLIN, 0};
  if (poll(&waited, 1, 0) <= 0 || (waited.revents & POLLIN) == 0)
    return std::nullopt;
  struct sync_fence_info fence = {};
  struct sync_file_info info = {};
  info.num_fences = 1;
  info.sync_fence_info = static_cast<__u64>(reinterpret_cast<uintptr_t>(&fence));
  if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0 || info.num_fences != 1 || fence.timestamp_ns == 0)
    return std::nullopt;
  return static_cast<int64_t>(fence.timestamp_ns);
}
} // namespace

void CWinSystemGbm::VrrFenceReset()
{
  if (m_vrrFencePending >= 0)
    close(m_vrrFencePending);
  m_vrrFencePending = -1;
  m_vrrFencePendingAsked = 0;
  m_vrrFenceLastNs = 0;
  m_vrrFenceLastAsked = 0;
}

void CWinSystemGbm::VrrVideoFenced(std::optional<int64_t> asked)
{
  // The out-fence of the flip before this one, which has come by now (a fence that has not, or that
  // the kernel gives no time of, breaks the chain of intervals)
  if (m_vrrFencePending >= 0)
  {
    const auto signalled = FenceSignalledNs(m_vrrFencePending);
    close(m_vrrFencePending);
    m_vrrFencePending = -1;
    if (signalled && m_vrrFenceLastNs && m_vrrFencePendingAsked && m_vrrFenceLastAsked)
    {
      const int64_t error =
          (*signalled - m_vrrFenceLastNs) - (m_vrrFencePendingAsked - m_vrrFenceLastAsked);
      m_vrrCheck.FenceInterval(error);
      m_vrrFenceRecent.Add(error, 0);
      m_vrrFenceAll.Add(error, 0);
      // (Hades: and the rate of the flips that went out, for the player information: CFlipRate)
      if (m_vrrFlipRate.Add(*signalled - m_vrrFenceLastNs,
                            m_vrrFencePendingAsked - m_vrrFenceLastAsked, 1e9 / m_vrrNow.rate))
      {
        m_vrrFlipRateByFences = true;
        m_vrrMeasuredHz = m_vrrFlipRate.Hz();
      }
    }
    m_vrrFenceLastNs = signalled.value_or(0);
    m_vrrFenceLastAsked = signalled ? m_vrrFencePendingAsked : 0;
  }
  // ... and a copy of this flip's own, read with the next one (Media VRR asks no time: the slots of
  // its rate stand for it)
  const int fd = m_DRM ? m_DRM->OutFenceFd() : -1;
  if (fd < 0 || !asked)
    return;
  m_vrrFencePending = dup(fd);
  m_vrrFencePendingAsked = *asked ? *asked
                                  : static_cast<int64_t>(std::llround(
                                        static_cast<double>(m_vrrFlips) * 1e9 / m_vrrNow.rate));
}

void CWinSystemGbm::LogVrrFences(const VRR_VIDEO::CIntervals& fences, const char* what) const
{
  if (!fences.Count())
    return;
  const double p1 = fences.QuantileUs(0.01);
  const double p99 = fences.QuantileUs(0.99);
  const double refreshUs = m_vrrNow.modeRefresh > 0.0 ? 1e6 / m_vrrNow.modeRefresh : 0.0;
  CLog::Log(
      LOGINFO,
      "VRR video: {}: the out-fences of the flips (when the kernel saw each one done) against "
      "the times asked for: {} intervals, error p1 {:.0f} us, median {:.0f} us, p99 {:.0f} "
      "us, {} over 1 ms (a fixed refresh at the {:.3f} Hz of the mode would put them whole "
      "refreshes of {:.0f} us apart: {:.0f} % over 1 ms)",
      what, fences.Count(), p1, fences.QuantileUs(0.5), p99, fences.Over1ms(), m_vrrNow.modeRefresh,
      refreshUs, 100.0 * m_vrrCheck.FixedFenceOffShare());
}

void CWinSystemGbm::JudgeVrrStart(int64_t nowNs)
{
  using namespace VRR_VIDEO;
  if (!m_vrrActive || m_vrrCheckDone)
    return;
  const Applied applied = m_vrrCheck.Check(nowNs);
  if (applied == Applied::CHECKING || applied == Applied::NONE)
    return;
  m_vrrCheckDone = true;
  const auto readBack = m_vrrCheck.ReadBack();
  const std::string measured =
      m_vrrCheck.DriverKnown()
          ? StringUtils::Format(
                "the driver: VRR {} on the head (NV_VRR_ACTIVE) after {} flips, {} of them with "
                "VRR active; VRR_ENABLED read back {}; the signal, by the out-fences of the flips: "
                "{}",
                m_vrrCheck.DriverOn() >= CStartCheck::DRIVER_FLIPS ? "active" : "not active",
                m_vrrFlips, m_vrrCheck.DriverOn(),
                readBack ? std::to_string(*readBack) : std::string("not known"),
                !m_vrrCheck.FenceTells()
                    ? StringUtils::Format(
                          "not told apart here (a fixed refresh at the {:.3f} Hz of the mode would "
                          "put only {:.1f} % of the intervals off by over 1 ms: its rate is nearly "
                          "a "
                          "whole multiple of {:.3f} Hz, and shows the video nearly as evenly)",
                          m_vrrNow.modeRefresh, 100.0 * m_vrrCheck.FixedFenceOffShare(),
                          m_vrrNow.rate)
                    : StringUtils::Format(
                          "{} intervals, {:.0f} % of them off the times asked for by over 1 ms (a "
                          "fixed refresh at the {:.3f} Hz of the mode puts {:.0f} % off)",
                          m_vrrCheck.FenceIntervals(), 100.0 * m_vrrCheck.FenceOffShare(),
                          m_vrrNow.modeRefresh, 100.0 * m_vrrCheck.FixedFenceOffShare()))
          : StringUtils::Format(
                "{} intervals measured in its first second: {:.2f} refreshes of the output's own "
                "between two flips (a fixed refresh at the {:.3f} Hz of the mode makes {:.2f}), "
                "{:.0f} % of them off the time asked for by over 1 ms; VRR_ENABLED read back {}",
                m_vrrCheck.Intervals(), m_vrrCheck.ExtraPerInterval(), m_vrrNow.modeRefresh,
                m_vrrCheck.FixedExtra(), 100.0 * m_vrrCheck.OffShare(),
                readBack ? std::to_string(*readBack) : std::string("not known"));
  switch (applied)
  {
    case Applied::FOLLOWS:
      m_vrrApplied = static_cast<int>(applied);
      CLog::Log(
          LOGINFO,
          "VRR video: VRR is on at the output: its refreshes follow the flips ({}). Whether "
          "the display applies it is its own VRR setting, which it does not tell (it declares "
          "VRR in its EDID either way, and HDMI has no register for it); with it on, a display "
          "shows the rate of the flips ({:.3f} Hz, each picture {} time(s)) in its own "
          "information, and the player information says that rate as the out-fences measure it",
          measured, m_vrrNow.rate, m_vrrNow.multiple);
      return;
    case Applied::SAME_RATE:
      m_vrrApplied = static_cast<int>(applied);
      CLog::Log(LOGINFO,
                "VRR video: {:.3f} Hz is the refresh rate of the mode of the menus: a fixed "
                "refresh shows the video as VRR does, and nothing is measured",
                m_vrrNow.rate);
      return;
    default:
      break;
  }
  const char* why = applied == Applied::NOT_KEPT ? "the driver reads VRR_ENABLED back as off"
                    : applied == Applied::DRIVER_OFF
                        ? "the driver says that VRR is not active on the head (its flips go out at "
                          "the fixed refresh of the mode)"
                    : applied == Applied::OUTPUT_FIXED
                        ? "the driver says that VRR is active on the head, but the flips reached "
                          "the screen at the fixed refresh of the mode, by their out-fences"
                    : applied == Applied::UNMEASURED
                        ? "neither the vblanks of the output nor the out-fences of the flips could "
                          "be read, so it could not be told (not taken as on)"
                        : "the refreshes of the output stayed at the refresh rate of the mode";
  CLog::Log(
      LOGINFO,
      "VRR video: VRR did not come on: {} ({}). The video plays in the mode that Kodi chooses "
      "without VRR (the next video tries VRR again)",
      why, measured);
  {
    std::unique_lock lock(m_vrrLock);
    m_vrrRefused = true;
    m_vrrWanted = {};
  }
  m_vrrRefusedFps = m_vrrNow.fps;
  StopVrrVideo("VRR did not come on");
  m_vrrApplied = static_cast<int>(applied);
  if (const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>())
    player->TriggerUpdateResolution();
}

int64_t CWinSystemGbm::MenusClockKHz(std::string& text) const
{
  // (the menus as the VRR video has them: the resolution chosen in Settings, or the desktop's; the
  // mode of a resolution is the one at the place its strId says among the connector's,
  // CDRMUtils::GetConnectorModes())
  text.clear();
  RESOLUTION menus = RES_DESKTOP;
  if (CDisplaySettings::GetInstance().GetCurrentResolution() > RES_DESKTOP)
    menus = CDisplaySettings::GetInstance().GetCurrentResolution();
  const RESOLUTION_INFO info = GetGfxContext().GetResInfo(menus);
  text = StringUtils::Format("{}x{} @ {:.3f} Hz", info.iScreenWidth, info.iScreenHeight,
                             info.fRefreshRate);
  if (!m_DRM || info.strId.empty())
    return 0;
  char* end = nullptr;
  const long place = std::strtol(info.strId.c_str(), &end, 10);
  if (!end || *end != '\0' || place < 0)
    return 0;
  const std::vector<drmModeModeInfo> modes = m_DRM->GetConnectorModes();
  if (place >= static_cast<long>(modes.size()))
    return 0;
  const drmModeModeInfo& mode = modes[static_cast<size_t>(place)];
  if (mode.hdisplay != info.iScreenWidth || mode.vdisplay != info.iScreenHeight)
    return 0;
  return mode.clock;
}

void CWinSystemGbm::StageFrlKeep()
{
  namespace KEEP = KODI::WINDOWING::GBM::FRL_KEEP;
  m_frlKeepStaged.reset();
  m_frlKeepModeset = false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(KEEP::PROPERTY))
    return;
  // (a change of it alone is no mode set: it is staged with one, and holds from it)
  if (!drm->ModesetPending())
    return;
  m_frlKeepModeset = true;
  m_frlKeepMenusKHz = MenusClockKHz(m_frlKeepMenus);
  m_frlKeepWhy = KEEP::Wanted(KEEP::MenusNeedFrl(m_frlKeepMenusKHz), m_frlKeepBlocked);
  // (Hades: ... and not for a mode under FRL_KEEP::MIN_KEPT_KHZ, which goes over TMDS: ForMode())
  const drmModeModeInfo* mode = drm->GetSelectedMode();
  m_frlKeepModeKHz = mode ? mode->clock : 0;
  m_frlKeepMode =
      mode ? StringUtils::Format("{}x{} @ {:.3f} Hz", mode->hdisplay, mode->vdisplay,
                                 mode->htotal && mode->vtotal
                                     ? mode->clock * 1000.0 /
                                           (static_cast<double>(mode->htotal) * mode->vtotal)
                                     : 0.0)
           : std::string();
  m_frlKeepWhy = KEEP::ForMode(m_frlKeepWhy, m_frlKeepModeKHz);
  const auto value = KEEP::Stage(true, m_frlKeepWhy, connector->GetPropertyValue(KEEP::PROPERTY),
                                 NativeDVOutputInUse());
  if (value && drm->AddProperty(connector, KEEP::PROPERTY, *value))
    m_frlKeepStaged = value;
}

void CWinSystemGbm::FrlKeepCommitted()
{
  namespace KEEP = KODI::WINDOWING::GBM::FRL_KEEP;
  const auto staged = std::exchange(m_frlKeepStaged, std::nullopt);
  const bool modeset = std::exchange(m_frlKeepModeset, false);
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return;
  // the block of the way to a TMDS mode ends once the output is over TMDS
  if (m_frlKeepBlocked && connector->SupportsProperty("NV_OUTPUT_LINK") &&
      KEEP::Unblock(true, modeset, connector->ReadPropertyValue("NV_OUTPUT_LINK")))
  {
    m_frlKeepBlocked = false;
    CLog::Log(LOGINFO,
              "HDMI FRL: the output went over TMDS after the hang: the modes of videos are kept on "
              "FRL again from the next change of mode that finds the menus over FRL ({})",
              KEEP::PROPERTY);
  }
  if (!staged)
    return;
  const auto kernel = connector->GetPropertyValue(KEEP::PROPERTY);
  if (kernel != staged)
  {
    CLog::Log(LOGWARNING,
              "HDMI FRL: the driver did not take {} {} with this change of mode: the link of the "
              "modes of videos is the driver's, TMDS where it carries them, as before",
              KEEP::PROPERTY, *staged);
    return;
  }
  if (*staged == 1)
    CLog::Log(
        LOGINFO,
        "HDMI FRL: the menus ({}, {} kHz) need FRL, more than TMDS carries ({} kHz in RGB at "
        "8 bits): the modes of videos stay on FRL while the output is on it ({} 1), so that a "
        "video and the way back to the menus do not change the link between TMDS and FRL "
        "(the change back to FRL left an RTX 4080 SUPER without a picture 4 "
        "times in 35: FrlKeep.h); the kernel log says \"kept on FRL\" in each such mode set",
        m_frlKeepMenus, m_frlKeepMenusKHz, HOTPLUG_RELINK::TMDS_MAX_KHZ, KEEP::PROPERTY);
  else if (m_frlKeepWhy == KEEP::Why::UNDER_MIN)
    CLog::Log(LOGINFO,
              "HDMI FRL: {} ({} kHz) is not kept on FRL ({} 0): a mode under {} kHz goes over the "
              "link that the driver chooses, TMDS; the way back to the menus over FRL turns the "
              "output off first, and where its flips do not come back the menus go to a TMDS mode "
              "of their size (FrlModeChange.h)",
              m_frlKeepMode, m_frlKeepModeKHz, KEEP::PROPERTY, KEEP::MIN_KEPT_KHZ);
  else
    CLog::Log(LOGINFO, "HDMI FRL: the link of the modes of videos is the driver's again ({} 0): {}",
              KEEP::PROPERTY,
              m_frlKeepWhy == KEEP::Why::TMDS_FALLBACK
                  ? "the menus go to a TMDS mode after a hang"
                  : StringUtils::Format("the menus ({}) fit TMDS, or their mode is not known",
                                        m_frlKeepMenus));
}

bool CWinSystemGbm::HdmiVrrAllowedBySetting() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // ("HDMI variable refresh rate (VRR)", off by default; and "Video at its own rate with VRR", off
  // by default, where it takes this display: VrrVideoInModeSets())
  const auto on = [&settings](const char* id)
  { return settings && settings->GetSetting(id) && settings->GetBool(id); };
  return CHdmiVrrOff::Allowed(on(CSettings::SETTING_VIDEOSCREEN_HADESHDMIVRR),
                              VrrVideoInModeSets());
}

bool CWinSystemGbm::SupportsAmdHdr10PlusVrr() const
{
  if (!m_amdHdr10PlusSlots)
    return false;
  const auto info = DisplayInfo();
  return info && info->SupportsHDR10Plus();
}

bool CWinSystemGbm::SupportsDVTryDisplayChoice() const
{
  // (the display as its EDID says it, not as tried: DVDisplayInfo())
  std::unique_lock lock(m_infoLock);
  return m_dvTryDisplayChoice && m_dvInfo && m_dvInfo->DolbyVisionUnknownVersion() &&
         m_dvInfo->SupportsRGBQuantizationSelection();
}

bool CWinSystemGbm::SupportsHdr10PlusDpChoice() const
{
  if (!m_hdr10PlusDpChoice)
    return false;
  const auto info = DisplayInfo();
  return info && info->SupportsHDR10Plus();
}

KODI::WINDOWING::GBM::VRR_VIDEO::Mode CWinSystemGbm::VrrVideoMode() const
{
  // (off, the default, where it cannot be read)
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE))
    return VRR_VIDEO::Mode::OFF;
  return VRR_VIDEO::ModeOf(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE));
}

bool CWinSystemGbm::VrrVideoInModeSets() const
{
  const VRR_VIDEO::Mode mode = VrrVideoMode();
  if (mode == VRR_VIDEO::Mode::OFF)
    return false;
  const auto info = DisplayInfo();
  const bool vrr = info && (info->HdmiVrrMin() > 0 || info->FreeSyncMin() > 0);
  return VRR_VIDEO::VrrInModeSets(mode, vrr, DisplayRefreshes());
}

std::vector<double> CWinSystemGbm::DisplayRefreshes() const
{
  // (every mode of the display, progressive and 2D, at any resolution)
  std::vector<double> refreshes;
  auto& displays = CDisplaySettings::GetInstance();
  for (size_t i = RES_DESKTOP; i < displays.ResolutionInfoSize(); ++i)
  {
    const RESOLUTION_INFO info = displays.GetResolutionInfo(i);
    if (!(info.dwFlags &
          (D3DPRESENTFLAG_INTERLACED | D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) &&
        info.fRefreshRate > 0.0f)
      refreshes.push_back(info.fRefreshRate);
  }
  return refreshes;
}

bool CWinSystemGbm::AutoVrrDisplay() const
{
  // (Hades: "Video at its own rate with VRR" is "Where the display has no mode at the video's
  // rate", the display declares VRR, and it has no mode of the rate of films or twice it:
  // VRR_VIDEO::AutoForDisplay(); NVKMS takes the VRR of an HDMI display from its HDMI Forum block)
  const bool setting = VrrVideoMode() == VRR_VIDEO::Mode::NO_MODE;
  const auto info = DisplayInfo();
  if (!setting || !info)
    return false;
  const bool vrr = info->HdmiVrrMin() > 0 || info->FreeSyncMin() > 0;
  return VRR_VIDEO::AutoForDisplay(setting, vrr, DisplayRefreshes());
}

void CWinSystemGbm::StageHdmiVrrOff()
{
  m_hdmiVrrOffStaged.reset();
  m_hdmiVrrOffBySetting = false;
  m_hdmiVrrOffForSetting = false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(CHdmiVrrOff::PROPERTY))
  {
    m_hdmiVrrOffWanted = false;
    return;
  }
  // Hades: the two settings as they are now (off where they cannot be read): a change of them while
  // the menus show goes out at once, in a mode set of its own (CHdmiVrrOff::ModesetForSetting());
  // the first frame only takes note of them, as its mode set already had them
  std::pair<bool, int> settingsNow{false, 0};
  if (const auto component = CServiceBroker::GetSettingsComponent())
    if (const auto settings = component->GetSettings())
    {
      if (settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDMIVRR))
        settingsNow.first = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDMIVRR);
      if (settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE))
        settingsNow.second = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE);
    }
  if (!m_hdmiVrrSettingsSeen)
    m_hdmiVrrSettingsSeen = settingsNow;
  const bool settingsChanged = *m_hdmiVrrSettingsSeen != settingsNow;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool forSetting =
      CHdmiVrrOff::ModesetForSetting(settingsChanged, drm->ModesetPending(), NativeDVOutputInUse(),
                                     player && player->IsPlayingVideo());
  // (a mode set takes the settings as they are now, whichever asks for it)
  if (drm->ModesetPending() || forSetting)
    m_hdmiVrrSettingsSeen = settingsNow;
  // (a change of it needs a mode set: without one, and without a change of the settings that asks
  // for one, there is nothing to stage)
  if (!drm->ModesetPending() && !forSetting)
    return;
  // the setting holds for every mode set that Kodi makes; HDR10+ for the commit of its video's mode
  const auto why = CHdmiVrrOff::Reason(HdmiVrrAllowedBySetting(), m_hdmiVrrOffWanted);
  const auto value =
      CHdmiVrrOff::Stage(true, why != CHdmiVrrOff::Why::NONE,
                         connector->GetPropertyValue(CHdmiVrrOff::PROPERTY), NativeDVOutputInUse());
  if (value && drm->AddProperty(connector, CHdmiVrrOff::PROPERTY, *value))
  {
    m_hdmiVrrOffStaged = value;
    m_hdmiVrrOffBySetting = why == CHdmiVrrOff::Why::SETTING;
    if (forSetting)
    {
      m_hdmiVrrOffForSetting = true;
      drm->AllowModeset();
      CLog::Log(
          LOGINFO,
          "HDMI VRR: the settings of VRR changed while the menus show (\"HDMI variable refresh "
          "rate (VRR)\" {}, \"Video at its own rate with VRR\" {}): {} {} goes to {} with a "
          "mode set of its own, so that the next video finds the mode it counts on",
          settingsNow.first ? "on" : "off", settingsNow.second, CHdmiVrrOff::PROPERTY, *value,
          connector->GetName());
    }
  }
}

void CWinSystemGbm::HdmiVrrOffCommitted()
{
  const bool wanted = std::exchange(m_hdmiVrrOffWanted, false);
  const bool bySetting = std::exchange(m_hdmiVrrOffBySetting, false);
  const auto staged = std::exchange(m_hdmiVrrOffStaged, std::nullopt);
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!staged || !connector)
    return;
  const auto kernel = connector->GetPropertyValue(CHdmiVrrOff::PROPERTY);
  const auto* mode = m_DRM->GetSelectedMode();
  const double refresh = mode && mode->htotal && mode->vtotal
                             ? mode->clock * 1000.0 / (mode->htotal * mode->vtotal)
                             : 0;
  if (*staged == 1 && kernel == 1u && bySetting)
    CLog::Log(
        LOGINFO,
        "HDMI VRR: left off in this mode set ({}x{} at {:.3f} Hz, {} 1): \"HDMI variable "
        "refresh rate (VRR)\" is off in System > Display; Kodi does not flip with VRR then, so the "
        "picture is the same, and the display is told that VRR is off",
        mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, refresh, CHdmiVrrOff::PROPERTY);
  else if (*staged == 1 && kernel == 1u)
    CLog::Log(LOGINFO,
              "HDR10+: HDMI VRR is left off in the mode set of this video ({}x{} at {:.3f} Hz, "
              "{} 1): on Turing and Ampere the EMP of HDMI VRR would take the InfoFrame slot of "
              "HDR10+; Kodi does not flip with VRR, and the next mode set allows it again",
              mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, refresh, CHdmiVrrOff::PROPERTY);
  else if (*staged == 1 && bySetting)
    CLog::Log(LOGWARNING,
              "HDMI VRR: the driver refused HDMI VRR off in this mode set ({} 1, at {:.3f} Hz): "
              "the mode goes out as the driver sets it, with HDMI VRR where it turns it on ({})",
              CHdmiVrrOff::PROPERTY, refresh,
              wanted ? "the commit fell back" : "the request changed meanwhile");
  else if (*staged == 1)
    CLog::Log(LOGWARNING,
              "HDR10+: the driver refused HDMI VRR off in the mode set of this video ({} 1, at "
              "{:.3f} Hz): the video goes out as without it, as HDR10 at this rate ({})",
              CHdmiVrrOff::PROPERTY, refresh,
              wanted ? "the commit fell back" : "the request changed meanwhile");
  else if (kernel == 0u)
    CLog::Log(
        LOGINFO,
        "HDMI VRR: allowed again with this mode set{} ({} 0): the driver turns it on where the "
        "display declares it, from 50 Hz up{}",
        std::exchange(m_hdmiVrrOffForSetting, false) ? ", one of its own for the change of the "
                                                       "setting"
                                                     : "",
        CHdmiVrrOff::PROPERTY,
        VrrVideoMode() == VRR_VIDEO::Mode::ALWAYS
            ? " (\"Video at its own rate with VRR\" is \"Always\")"
        : AutoVrrDisplay() ? " (the display has no mode of 23.976 Hz or twice it at any "
                             "resolution: a video of a rate it has no mode of goes at its "
                             "own rate with VRR)"
                           : "");
}

void CWinSystemGbm::ReadRgbRangeOutput()
{
  m_rgbRangeStaged.reset();
  m_rgbRange = {};
  m_rgbRangeApplied = -1;
  m_rgbRangeSetting.reset();
  m_rgbRangeTold.clear();
  m_rgbRangeDriver.clear();
  m_hdrRangeChoice =
      m_DRM && CRgbRange::HdrChoiceMade(RgbRangeOf(m_DRM->GetConnector()));
  if (!m_DRM)
    return;
  if (drmVersionPtr version = drmGetVersion(m_DRM->GetFileDescriptor()))
  {
    if (version->name)
      m_rgbRangeDriver = version->name;
    drmFreeVersion(version);
  }
}

void CWinSystemGbm::StageRgbRange()
{
  m_rgbRangeStaged.reset();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  // (a change of the choice is asked again on an output where the driver refused the other)
  if (const auto settings = std::make_pair(RangeChoice(), HdrRangeChoice());
      m_rgbRangeSetting != settings)
  {
    m_rgbRangeSetting = settings;
    m_rgbRange.NewSetting();
  }
  const CRgbRange::Connector range = RgbRangeOf(connector);
  // Hades: the range of HDR goes in the commit that starts the signalling of HDR, and that of SDR in
  // the one that ends it (both allow a mode set: SetHDR())
  const CRgbRange::InEffect inEffect = RangeChoiceNow(range);
  const CRgbRange::Choice setting = inEffect.choice;
  // (who compresses follows the setting once the kernel has what it asks for: UseLimitedColor())
  if (CRgbRange::Settled(setting, range, m_rgbRange))
    m_rgbRangeApplied = static_cast<int>(inEffect.Applied());
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const CRgbRange::Step step =
      CRgbRange::Stage(setting, range, m_rgbRange, NativeDVOutputInUse(),
                       drm->RequestValue(connector, CRgbRange::PROPERTY).has_value(),
                       drm->ModesetPending(), player && player->IsPlayingVideo());
  if (!step.value || !drm->AddProperty(connector, CRgbRange::PROPERTY, *step.value))
    return;
  m_rgbRangeStaged = step.value;
  m_rgbRangeStagedOfHdr = inEffect.ofHdr;
  if (!step.allowModeset)
    return;
  drm->AllowModeset();
  const auto name = connector->GetPropertyEnumName(CRgbRange::PROPERTY, *step.value);
  CLog::Log(LOGINFO,
            "RGB range: Broadcast RGB \"{}\" goes to {} with a mode set of its own, as the "
            "colour range is {}{}",
            name.value_or("?"), connector->GetName(), RangeChoiceName(setting),
            setting == CRgbRange::Choice::LIMITED && range.full && *step.value == *range.full
                ? " and the driver refused \"Limited 16:235\": Kodi compresses its picture itself"
                : "");
}

CONTENT_TYPE::Choice CWinSystemGbm::ContentTypeChoice() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESCONTENTTYPE))
    return CONTENT_TYPE::Choice::AUTOMATIC;
  return CONTENT_TYPE::ChoiceOf(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESCONTENTTYPE));
}

std::optional<CONTENT_TYPE::Type> CWinSystemGbm::ContentTypeKernel() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto value = connector ? connector->GetPropertyValue(CONTENT_TYPE::PROPERTY) : std::nullopt;
  if (!value)
    return std::nullopt;
  const auto name = connector->GetPropertyEnumName(CONTENT_TYPE::PROPERTY, *value);
  return name ? CONTENT_TYPE::TypeOfName(*name) : std::nullopt;
}

namespace
{
// Hades: what the AVI InfoFrame says of a content type, for kodi.log
std::string ContentTypeAviText(const std::optional<CONTENT_TYPE::Avi>& avi)
{
  if (!avi)
    return "as the driver makes it (not known for this driver)";
  if (avi->itc == 0)
    return "no content type (ITC 0)";
  static const char* const names[] = {"graphics", "photo", "cinema", "game"};
  return StringUtils::Format("ITC 1, CN {} ({})", avi->cn, names[avi->cn & 3]);
}
} // namespace

void CWinSystemGbm::ReadContentTypeOutput()
{
  m_contentTypeAsked.reset();
  m_contentTypeOwn.reset();
  m_contentTypeWaitTold.clear();
  m_contentTypeDeclared = {};
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  m_contentTypeChoice = connector && connector->SupportsProperty(CONTENT_TYPE::PROPERTY);
  m_contentTypeLogged = ContentTypeKernel();
  if (!m_contentTypeChoice)
    return;
  m_contentTypeDeclared = CONTENT_TYPE::DeclaredOf(connector->GetEDID());
  const auto& d = m_contentTypeDeclared;
  std::string declared;
  for (const auto& [on, name] : {std::pair{d.graphics, "Graphics"}, std::pair{d.photo, "Photo"},
                                 std::pair{d.cinema, "Cinema"}, std::pair{d.game, "Game"}})
    if (on)
      declared += (declared.empty() ? "" : ", ") + std::string(name);
  CLog::Log(
      LOGINFO,
      "Content type: {} ({}) has \"{}\"; the display declares {} in its EDID (CNC of its HDMI "
      "VSDB); \"Content type\" (System > Display) is {}: {}",
      connector->GetName(), m_rgbRangeDriver.empty() ? "unknown driver" : m_rgbRangeDriver,
      m_contentTypeLogged ? CONTENT_TYPE::EnumName(*m_contentTypeLogged) : "?",
      declared.empty() ? std::string("no content type") : declared,
      ContentTypeChoice() == CONTENT_TYPE::Choice::AUTOMATIC ? "Automatic" : "As LibreELEC",
      ContentTypeChoice() == CONTENT_TYPE::Choice::AS_LIBREELEC
          ? "Kodi does not set it"
          : (d.cinema ? "a video is said to be Cinema"
                      : "a video is not said to be Cinema (the display does not declare it)") +
                std::string(d.game ? ", a game Game" : "") +
                ", with the change of mode that it makes anyway");
}

void CWinSystemGbm::StageContentType()
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !m_contentTypeChoice)
    return;
  const auto kernel = ContentTypeKernel();
  if (!kernel)
    return;
  using namespace CONTENT_TYPE;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  Situation situation = Situation::MENUS;
  if (player && player->IsPlayingGame())
    situation = Situation::GAME;
  else if (player && player->IsPlayingVideo())
    situation = Situation::VIDEO;
  const auto want =
      Wanted(ContentTypeChoice(), situation, m_contentTypeDeclared, *kernel, m_contentTypeOwn);
  if (!want)
  {
    m_contentTypeWaitTold.clear();
    return;
  }
  const auto* onOutput = drm->ModeOnOutput();
  const auto* selected = drm->GetSelectedMode();
  const bool modeChanges =
      onOutput && selected && !CCommittedMode<drmModeModeInfo>::SameTiming(*onOutput, *selected);
  const bool inRequest = drm->RequestValue(connector, PROPERTY).has_value();
  const bool nativeDV = NativeDVOutputInUse();
  if (!Carried(drm->ModesetPending(), modeChanges, inRequest, nativeDV))
  {
    // once for each value that waits, while it waits (native Dolby Vision decides its own)
    const std::string key = std::string(EnumName(*want)) + "|" + EnumName(*kernel);
    if (!nativeDV && !inRequest && key != m_contentTypeWaitTold)
    {
      m_contentTypeWaitTold = key;
      CLog::Log(LOGINFO,
                "Content type: \"{}\" waits for the next change of mode of {} (it has \"{}\"): "
                "the content type changes only in a change of mode that is made anyway, never in "
                "one of its own (a video in the mode of the menus keeps theirs)",
                EnumName(*want), connector->GetName(), EnumName(*kernel));
    }
    return;
  }
  const auto value = connector->GetPropertyEnumValue(PROPERTY, EnumName(*want));
  if (!value || !drm->AddProperty(connector, PROPERTY, *value))
    return;
  m_contentTypeAsked = want;
  m_contentTypeWaitTold.clear();
}

void CWinSystemGbm::ContentTypeCommitted()
{
  const auto asked = std::exchange(m_contentTypeAsked, std::nullopt);
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !m_contentTypeChoice)
    return;
  const auto kernel = ContentTypeKernel();
  if (!kernel)
    return;
  using namespace CONTENT_TYPE;
  const bool nativeDV = NativeDVOutputInUse();
  if (asked && *asked == *kernel)
  {
    // Kodi's own value, which As LibreELEC takes back; the "No Data" of the transport of native
    // Dolby Vision does not take it away (its end gives back what it found)
    if (*kernel != Type::NO_DATA)
      m_contentTypeOwn = *kernel;
    else if (!nativeDV)
      m_contentTypeOwn.reset();
  }
  else if (asked && drm->LastCommitRefused())
    CLog::Log(LOGWARNING,
              "Content type: the driver refused the commit with \"{}\" on {}: it is asked again "
              "with the next change of mode",
              EnumName(*asked), connector->GetName());
  // a line of kodi.log for each change of what the kernel has
  if (m_contentTypeLogged == kernel)
    return;
  m_contentTypeLogged = kernel;
  const auto* mode = drm->GetSelectedMode();
  const double refresh =
      mode && mode->htotal && mode->vtotal
          ? mode->clock * 1000.0 / (static_cast<double>(mode->htotal) * mode->vtotal)
          : 0.0;
  CLog::Log(LOGINFO,
            "Content type: {} has \"{}\" ({}x{} at {:.3f} Hz{}): the AVI InfoFrame says {}{}",
            connector->GetName(), EnumName(*kernel), mode ? mode->hdisplay : 0,
            mode ? mode->vdisplay : 0, refresh, nativeDV ? ", native Dolby Vision" : "",
            ContentTypeAviText(AviOf(DriverOf(m_rgbRangeDriver), *kernel, nativeDV)),
            *kernel == Type::CINEMA ? "; a TV with Filmmaker Mode Auto Start goes to Filmmaker Mode"
            : *kernel == Type::GAME ? "; a TV that switches by it goes to its game mode"
                                    : "");
}

const char* CWinSystemGbm::ContentTypeForTransport(bool lowLatency, bool hdrTunnel)
{
  if (!m_contentTypeChoice)
    return nullptr;
  const auto kernel = ContentTypeKernel();
  if (!kernel)
    return nullptr;
  const auto value = CONTENT_TYPE::ForTransport(ContentTypeChoice(), lowLatency, hdrTunnel,
                                                m_contentTypeDeclared, *kernel, m_contentTypeOwn);
  if (!value)
    return nullptr;
  m_contentTypeAsked = *value;
  return CONTENT_TYPE::EnumName(*value);
}

#ifdef HAVE_DVBRIDGE
void CWinSystemGbm::HandBackIntents(COutputHandover& state)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  std::vector<std::pair<std::string, uint64_t>> intents;
  if (connector)
  {
    // Hades: the content type (ContentType.h): what the menus are to have by the setting now,
    // of the value that the end puts back (what was found); the end of native Dolby Vision is the
    // change of mode that the menus need
    if (const auto found = state.FoundValue(CONTENT_TYPE::PROPERTY); found && m_contentTypeChoice)
    {
      const auto name = connector->GetPropertyEnumName(CONTENT_TYPE::PROPERTY, *found);
      const auto type = name ? CONTENT_TYPE::TypeOfName(*name) : std::nullopt;
      const auto want =
          type ? CONTENT_TYPE::Wanted(ContentTypeChoice(), CONTENT_TYPE::Situation::MENUS,
                                      m_contentTypeDeclared, *type, m_contentTypeOwn)
               : std::nullopt;
      const auto value = want ? connector->GetPropertyEnumValue(CONTENT_TYPE::PROPERTY,
                                                                CONTENT_TYPE::EnumName(*want))
                              : std::nullopt;
      if (value)
      {
        intents.emplace_back(CONTENT_TYPE::PROPERTY, *value);
        m_contentTypeAsked = want;
      }
    }
    // The colour range: what CRgbRange says of the value that the end puts back (what was found),
    // for the setting now
    if (const auto found = state.FoundValue(CRgbRange::PROPERTY))
    {
      CRgbRange::Connector range = RgbRangeOf(connector);
      range.kernel = found;
      if (const auto value = CRgbRange::AtHandBack(RangeChoiceNow(range).choice, range, m_rgbRange))
      {
        intents.emplace_back(CRgbRange::PROPERTY, *value);
        // (Kodi's own "Full", chosen or in place of "Limited 16:235": taken back with Auto)
        if (range.full && *value == *range.full)
          m_rgbRange.ownFull = true;
      }
    }
    // The colour format: what OUTPUT_FORMAT::Stage() says for a request with a mode set
    if (m_outputFormatChoice && !m_formatProperty.empty())
    {
      OUTPUT_FORMAT::Format format = OUTPUT_FORMAT::Format::AUTO;
      const auto chosen = ChosenOutputFormat(*connector, format);
      const std::string key = OutputModeKey() + ":" + std::to_string(static_cast<int>(format));
      if (const auto value = OUTPUT_FORMAT::Stage(true, false, true, chosen,
                                                  state.FoundValue(m_formatProperty.c_str()),
                                                  m_formatRefusedKey == key))
        intents.emplace_back(m_formatProperty, *value);
    }
    // HDMI VRR: what the settings ask of Kodi's mode sets now (CHdmiVrrOff::AtHandBack()), in place
    // of what was found when the video started. Put back as found, the end of native output left
    // HDMI VRR off where the settings had turned it on meanwhile, and the next frame's commit made
    // a second change of mode to allow it (an LG C5 with "Always":
    // two mode sets over FRL 273 ms apart, after which the TV stayed black). Now the
    // mode set that ends native output is the one that the menus need.
    if (const auto found = state.FoundValue(CHdmiVrrOff::PROPERTY))
    {
      const uint64_t want = CHdmiVrrOff::AtHandBack(HdmiVrrAllowedBySetting());
      intents.emplace_back(CHdmiVrrOff::PROPERTY, want);
      if (want != *found)
        CLog::Log(
            LOGINFO,
            "DVBridge: the end of native output puts {} back as the settings of VRR ask for it "
            "now ({}, it was {} when the video started): the change of mode that ends it is "
            "the one that the menus need, and no other follows it",
            CHdmiVrrOff::PROPERTY, want, *found);
    }
    // Hades: the HDR metadata: what Kodi's own HDR state has (CHDRSignal: what SetHDR() asked for
    // last, which SettleHDR() then compares with what the kernel has), in place of the blob found.
    // Kodi takes the HDR metadata of the video before away for native Dolby Vision (SetHDR() is
    // given no picture for it) in its request, and the capture reads the kernel: where that request
    // had not gone out yet (a Dolby Vision video opened while an HDR10 one was paused, amdgpu: the
    // capture 265 ms after the request, with no commit between), the capture found the metadata of
    // the video before, and the end gave them back. The menus went on with them, SettleHDR() found
    // "other HDR metadata than Kodi asked for", and only the next change of mode took them away.
    // The capture itself is left as it is: the same request carries the video's own colorimetry
    // and depth, which the end must not give the menus. Where the two agree (every start without
    // such a request waiting) nothing changes. HDR over the tunnel never captures the property.
    if (m_queuedHdrMetadata)
    {
      intents.emplace_back("HDR_OUTPUT_METADATA", *m_queuedHdrMetadata);
      const auto found = state.FoundBlob("HDR_OUTPUT_METADATA");
      if (found && *found != *m_queuedHdrMetadata && state.TakeHdrIntentNotice())
        CLog::Log(LOGINFO,
                  "DVBridge: the end of native output gives the output the HDR metadata that Kodi "
                  "asks for now ({}), not what it had when native output started ({}): Kodi had "
                  "changed them in a request that had not gone out yet then, or has since",
                  *m_queuedHdrMetadata ? "its own" : "none",
                  *found ? "HDR metadata" : "none");
    }
  }
  state.SetHandBackIntents(intents);
}
#endif

void CWinSystemGbm::RgbRangeCommitted()
{
  const auto staged = std::exchange(m_rgbRangeStaged, std::nullopt);
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  const CRgbRange::Connector range = RgbRangeOf(connector);
  const auto name = [connector](std::optional<uint64_t> value)
  {
    const auto text =
        value ? connector->GetPropertyEnumName(CRgbRange::PROPERTY, *value) : std::nullopt;
    return text ? "\"" + *text + "\"" : std::string("nothing readable");
  };
  const auto outcome = CRgbRange::AfterCommit(staged, range.kernel, drm->LastCommitRefused());
  CRgbRange::Count(outcome, staged, range, m_rgbRange, m_rgbRangeStagedOfHdr);
  // (after the count: a range of HDR that the driver refused leaves the one of SDR)
  const CRgbRange::InEffect inEffect = RangeChoiceNow(range);
  const CRgbRange::Choice setting = inEffect.choice;
  const bool limited = setting == CRgbRange::Choice::LIMITED;
  if (outcome == CRgbRange::Outcome::REFUSED && m_rgbRangeStagedOfHdr)
    CLog::Log(LOGWARNING,
              "RGB range: the driver refused the commit with Broadcast RGB {} for HDR on {}: {}",
              name(staged), connector->GetName(),
              m_rgbRange.HdrGivenUp() ? "HDR goes out with the colour range of SDR on this output"
                                      : "it is asked again with the next mode set");
  else if (outcome == CRgbRange::Outcome::REFUSED)
  {
    const bool full = range.full && *staged == *range.full;
    if (full && m_rgbRange.FullGivenUp() && setting == CRgbRange::Choice::FULL)
      CLog::Log(LOGWARNING,
                "RGB range: the driver refused Broadcast RGB {} on {} ({} commits): it chooses the "
                "range itself with Broadcast RGB as the kernel has it ({}), and Kodi draws full "
                "range",
                name(staged), connector->GetName(), m_rgbRange.fullRefused, name(range.kernel));
    else if (full && m_rgbRange.FullGivenUp())
      CLog::Log(LOGWARNING,
                "RGB range: the driver refused Broadcast RGB {} on {} too ({} commits): Kodi "
                "compresses its picture to 16-235 itself with Broadcast RGB as the kernel has it "
                "({}), as before",
                name(staged), connector->GetName(), m_rgbRange.fullRefused, name(range.kernel));
    else if (!full && m_rgbRange.GivenUp() && limited && range.full)
      CLog::Log(LOGWARNING,
                "RGB range: the driver refused Broadcast RGB {} on {} ({} commits): Kodi "
                "compresses its picture to 16-235 itself, and asks for \"{}\" in its place with "
                "the next mode set, so that the driver does not compress it a second time",
                name(staged), connector->GetName(), m_rgbRange.refused, CRgbRange::FULL);
    else if (!full && m_rgbRange.GivenUp())
      CLog::Log(LOGWARNING,
                "RGB range: the driver refused Broadcast RGB {} on {} ({} commits): Kodi makes "
                "the range itself on this output, as before (the kernel has {})",
                name(staged), connector->GetName(), m_rgbRange.refused, name(range.kernel));
    else
      CLog::Log(LOGWARNING,
                "RGB range: the driver refused the commit with Broadcast RGB {} on {}: it is "
                "asked again with the next mode set",
                name(staged), connector->GetName());
  }
  // who compresses follows the choice once the kernel has what it asks for (UseLimitedColor())
  if (CRgbRange::Settled(setting, range, m_rgbRange))
    m_rgbRangeApplied = static_cast<int>(inEffect.Applied());

  // Once for each mode and range: what Kodi asks for, the property and its value, and who
  // compresses the range. (Native Dolby Vision says what its transport sends.)
  if (NativeDVOutputInUse())
    return;
  const int applied = m_rgbRangeApplied;
  const bool kodiCompresses =
      CRgbRange::KodiCompresses(applied < 0 ? inEffect.Applied() : CRgbRange::ChoiceOf(applied), range);
  const auto* mode = m_DRM->GetSelectedMode();
  const std::string told = StringUtils::Format(
      "{}|{}|{}x{}|{}|{}x{}|{}|{}|{}|{}|{}", connector->GetName(), m_rgbRangeDriver,
      mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, mode ? mode->clock : 0,
      mode ? mode->htotal : 0, mode ? mode->vtotal : 0, range.kernel.value_or(UINT64_MAX),
      static_cast<int>(setting) + (inEffect.ofHdr ? 10 : 0),
      m_rgbRange.GivenUp(), m_rgbRange.FullGivenUp(), kodiCompresses);
  if (told == m_rgbRangeTold)
    return;
  m_rgbRangeTold = told;
  const double refresh = mode && mode->htotal && mode->vtotal
                             ? mode->clock * 1000.0 / (mode->htotal * mode->vtotal)
                             : 0;
  const std::string where =
      StringUtils::Format("RGB range: {} ({}), {}x{} at {:.3f} Hz: the colour range is {}{}",
                          connector->GetName(),
                          m_rgbRangeDriver.empty() ? "unknown driver" : m_rgbRangeDriver,
                          mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, refresh,
                          RangeChoiceName(setting), inEffect.ofHdr ? " for HDR" : "");
  const bool automatic = range.automatic && range.kernel && *range.kernel == *range.automatic;
  const char* const automaticRule =
      automatic ? " (at \"Automatic\": Intel's limited range on every TV mode, AMD's on the TV modes "
                  "of a display that cannot select the range, full range elsewhere)"
                : "";
  const bool nvidia = m_rgbRangeDriver == "nvidia-drm";
  const auto info = DisplayInfo();
  const bool qs = info && info->SupportsRGBQuantizationSelection();
  // what the setting asks of the driver and the kernel does not have yet (a commit with a mode set
  // brings it, at the end of a video at the latest)
  const auto want = CRgbRange::Wanted(setting, range, m_rgbRange);
  const bool waits = want && range.kernel && *want != *range.kernel;
  const char* const takenBack = waits ? "until it goes back to \"Automatic\" with a commit with a "
                                        "mode set (at the end of a video at the latest)"
                                      : "as the driver refused to take it back to \"Automatic\"";
  if (!range.kernel || !range.limited || !range.automatic)
  {
    if (limited)
      CLog::Log(LOGINFO,
                "{}; the driver has no Broadcast RGB on this connector: Kodi compresses its "
                "picture to 16-235 itself{}",
                where,
                nvidia && qs ? "; the display can select the RGB range, and nvidia-drm tells it "
                               "full range in the AVI InfoFrame: unless its black level is set "
                               "to limited, it shows this picture with raised blacks"
                             : "");
    else
      CLog::Log(LOGINFO,
                "{}; the driver has no Broadcast RGB on this connector: Kodi draws full range, "
                "and the driver sends the range it chooses{}",
                where,
                nvidia && !qs ? " (nvidia-drm: full range, which a display that cannot select "
                                "the range takes as limited at its TV modes: with crushed "
                                "shadows, choose Limited)"
                              : "");
  }
  else if (setting == CRgbRange::Choice::FULL && range.full && *range.kernel == *range.full)
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is \"{}\": the driver sends full range and says so where the "
              "display can be told, and Kodi draws full range",
              where, CRgbRange::FULL);
  else if (setting == CRgbRange::Choice::FULL)
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is {}: {}, and Kodi draws full range{}", where, name(range.kernel),
              waits ? StringUtils::Format("{} goes to the driver with a commit with a mode set (at "
                                          "the end of a video at the latest)",
                                          name(want))
                    : std::string("the driver refused \"Full\" or has none, and chooses the range"),
              automaticRule);
  else if (limited && CRgbRange::KernelLimits(range))
    CLog::Log(LOGINFO,
              "{}, and the driver makes it: Broadcast RGB is \"{}\", so the driver compresses "
              "everything on the output to 16-235 once, and Kodi draws full range",
              where, CRgbRange::LIMITED);
  else if (limited && CRgbRange::KernelHasOwnFull(range, m_rgbRange))
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is \"{}\", in place of \"{}\", which the driver refused: Kodi "
              "compresses its picture to 16-235 itself, and the driver sends it as it is, so that "
              "it is compressed once",
              where, CRgbRange::FULL, CRgbRange::LIMITED);
  else if (limited && !kodiCompresses)
    CLog::Log(
        LOGINFO,
        "{}; Broadcast RGB is {}: {} goes to the driver with a commit with a mode set (at the "
        "end of the video at the latest), and until then Kodi draws full range, as it did{}",
        where, name(range.kernel), name(want), automaticRule);
  else if (limited)
    CLog::Log(
        LOGINFO, "{}; Broadcast RGB is {}: Kodi compresses its picture to 16-235 itself{}{}", where,
        name(range.kernel),
        !waits ? StringUtils::Format(", as the driver refused \"{}\"{}", CRgbRange::LIMITED,
                                     m_rgbRange.FullGivenUp() ? " and \"Full\"" : "")
        : m_rgbRange.GivenUp()
            ? StringUtils::Format(", and {} goes to the driver with a commit with a mode set, "
                                  "in place of \"{}\", which it refused",
                                  name(want), CRgbRange::LIMITED)
            : StringUtils::Format(", until a commit with a mode set carries {}", name(want)),
        automaticRule);
  else if (CRgbRange::KernelLimits(range))
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is still \"{}\", Kodi's: the driver compresses everything on the "
              "output to 16-235 once, and Kodi draws full range, {}",
              where, CRgbRange::LIMITED, takenBack);
  else if (CRgbRange::KernelHasOwnFull(range, m_rgbRange))
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is still \"{}\", Kodi's in place of \"{}\": the driver sends the "
              "picture as it is, and Kodi draws {}, {}",
              where, CRgbRange::FULL, CRgbRange::LIMITED,
              kodiCompresses ? "it in 16-235 as it did" : "full range", takenBack);
  else
    CLog::Log(LOGINFO,
              "{}; Broadcast RGB is {}: the driver chooses the range{}, and Kodi draws full range",
              where, name(range.kernel), automaticRule);
}

bool CWinSystemGbm::HDR10PlusChangesAviAfterMode() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const auto info = DisplayInfo();
  return connector && mode && info &&
         CDVPlusModeStart::NeededForNvidia(
             connector->SupportsProperty(CDVPlusModeStart::NVIDIA_PROPERTY),
             info->GetHdmiVicSink(), mode->hdisplay, mode->vdisplay,
             KODI::UTILS::RRx1kOf(mode->clock, mode->htotal, mode->vtotal));
}

bool CWinSystemGbm::HDR10PlusWithModeNow() const
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  return connector && m_hdr10Plus.WithMode(drm->ModesetPending(),
                                           drm->RequestValue(connector, "HDR_OUTPUT_METADATA"));
}

CDVPlusModeStart::MidVideo CWinSystemGbm::HDR10PlusStartMidVideo(std::string& what)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* mode = drm ? drm->GetSelectedMode() : nullptr;
  if (!drm || !drm->GetConnector() || !mode)
    return CDVPlusModeStart::MidVideo::FLIP;
  std::string driver;
  if (drmVersionPtr version = drmGetVersion(drm->GetFileDescriptor()))
  {
    if (version->name)
      driver = version->name;
    drmFreeVersion(version);
  }
  const double refresh =
      mode->htotal && mode->vtotal ? mode->clock * 1000.0 / (mode->htotal * mode->vtotal) : 0;
  what =
      StringUtils::Format("{} at {}x{} {:.3f} Hz", driver, mode->hdisplay, mode->vdisplay, refresh);
  const CDVPlusModeStart::MidVideo how = CDVPlusModeStart::ForMidVideo(
      !HDR10PlusOnRequest(*drm->GetConnector()) &&
          CDVPlusModeStart::NeededFor(driver, mode->hdisplay, mode->vdisplay, refresh),
      HDR10PlusChangesAviAfterMode(), m_ctaVicKept.Kept(CtaVicMode()));
  if (how == CDVPlusModeStart::MidVideo::MODE_AGAIN)
  {
    m_hdr10Plus.NewVideo();
    // (the HDR signalling, the colorimetry and the depth of the link as they are queued, and a mode
    // set allowed: the commit that the next frame makes)
    RequeueOutputProperties();
    m_hdr10Plus.HeldModeReleased(true);
  }
  return how;
}

CCtaVicKept::Mode CWinSystemGbm::CtaVicMode() const
{
  CCtaVicKept::Mode now;
  const auto* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  if (!crtc || !mode)
    return now;
  now.crtc = crtc->GetCrtcId();
  now.width = mode->hdisplay;
  now.height = mode->vdisplay;
  now.clock = static_cast<int>(mode->clock);
  now.htotal = mode->htotal;
  now.vtotal = mode->vtotal;
  now.flags = mode->flags;
  now.hotplugs = m_displayWatch ? m_displayWatch->Hotplugs() : 0;
  return now;
}

int CWinSystemGbm::HDR10PlusOutputVersion() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto info = DisplayInfo();
  if (!info || !info->DeclaresHDR10Plus() || !connector || !HDR10PlusSends(*connector))
    return -1;
  return std::min(info->HDR10PlusVersion(), 1);
}

bool CWinSystemGbm::HDR10PlusOnRequest(CDRMConnector& connector) const
{
  return CHDR10PlusOutput::OnRequest(m_DRM->DriverName(), connector.GetType());
}

bool CWinSystemGbm::HDR10PlusSends(CDRMConnector& connector) const
{
  return connector.SupportsProperty(CHDR10PlusOutput::PROPERTY) &&
         (!HDR10PlusOnRequest(connector) || TriedSettingOn(DV_TRIAL::Way::HDR10PLUS_DP));
}

void CWinSystemGbm::ResetHDR10Plus()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  // (also when the kernel has one that this did not queue: a commit before refused to clear it)
  const bool clear = connector && connector->SupportsProperty(CHDR10PlusOutput::PROPERTY) &&
                     (m_hdr10Plus.Active() ||
                      connector->GetPropertyValue(CHDR10PlusOutput::PROPERTY).value_or(0) != 0);
  m_hdr10Plus.NewVideo();
  if (clear)
  {
    if (drm->AddProperty(connector, CHDR10PlusOutput::PROPERTY, 0))
      m_hdr10Plus.Queued(0, std::nullopt);
    else
      m_hdr10Plus.ClearFailed();
  }
  m_hdr10PlusTold = 0;
  m_hdr10PlusInVideo = false;
}

std::optional<std::array<uint8_t, 27>> CWinSystemGbm::HDR10PlusSent() const
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(CHDR10PlusOutput::PROPERTY))
    return std::nullopt;
  return m_hdr10Plus.Sent(connector->GetPropertyValue(CHDR10PlusOutput::PROPERTY));
}

std::string CWinSystemGbm::HDR10PlusNotSentWhy() const
{
  const auto info = DisplayInfo();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!m_hdr10PlusInVideo || !info || !connector)
    return "";
  // (as SetHDR10Plus() decides it)
  const drmModeModeInfo* selected = drm->GetSelectedMode();
  const bool layout =
      selected &&
      STEREO::RefusesVendorInfoFrames(STEREO::LayoutOf(selected->flags) != STEREO::Layout::NONE,
                                      connector->SupportsProperty("NV_HDMI_VSIF_METADATA"));
  return CHDR10PlusOutput::NotSentWhy(
      info->DeclaresHDR10Plus(), connector->SupportsProperty(CHDR10PlusOutput::PROPERTY),
      m_hdr10Plus.Refused(), HDR10PlusSends(*connector), layout, m_hdr10PlusVersion,
      info->HDR10PlusVersion());
}

void CWinSystemGbm::SetHDR10Plus(const std::optional<std::array<uint8_t, 27>>& ownPayload)
{
  m_hdr10PlusInVideo = ownPayload.has_value(); // (Hades: for the player information)
  m_hdr10PlusVersion = ownPayload ? CHDR10PlusOutput::PayloadVersion(*ownPayload) : -1;
  // No connector work without a packet, a pending clear or an expected packet
  // (the first commit of a mode may need a slot reserved for it).
  if (!ownPayload && !m_hdr10Plus.Active() && !m_hdr10Plus.NeedsClear() && !HDR10PlusExpected())
    return;
  // Hades: the graphics overlay flag of HDR10+, while Kodi composes its GUI (OSD, dialogs, menus)
  // over the video; subtitles are no GUI controls (CGUIWindowManager::HasVisibleControls())
  std::optional<std::array<uint8_t, 27>> payload = ownPayload;
  if (payload)
  {
    CGUIComponent* gui = CServiceBroker::GetGUI();
    *payload = KODI::UTILS::HDR10PLUS::WithGraphicsOverlay(
        *payload, gui && gui->GetWindowManager().HasVisibleControls());
  }

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;

  // Hades: (issue #33) not in a mode of a 3D layout on nvidia-drm, which refuses that mode with
  // HDR10+ metadata on the connector (STEREO::RefusesVendorInfoFrames()); the commit of the mode
  // took them away (CDRMAtomic::AddLayoutModeInfoFramesOff()). Queued there, each commit was
  // refused and made again without them.
  if (const drmModeModeInfo* selected = drm->GetSelectedMode();
      payload && selected &&
      STEREO::RefusesVendorInfoFrames(STEREO::LayoutOf(selected->flags) != STEREO::Layout::NONE,
                                      connector->SupportsProperty("NV_HDMI_VSIF_METADATA")))
  {
    payload.reset();
    if (!(m_hdr10PlusTold & TOLD_LAYOUT_MODE))
    {
      m_hdr10PlusTold |= TOLD_LAYOUT_MODE | TOLD_MISSING;
      CLog::Log(LOGINFO, "HDR10+: the dynamic metadata of this video are not sent in a mode of a 3D "
                         "layout (frame packing): the driver tells the display of the layout with "
                         "a vendor InfoFrame of its own, which theirs would take the place of; "
                         "the video goes out as HDR10");
    }
  }

  const auto info = DisplayInfo();
  CHDR10PlusOutput::Output output;
  output.pq = m_eotf == KODI::UTILS::Eotf::PQ;
  // (Hades: a block of any application version, and the payload only of one it takes)
  output.display = info && info->DeclaresHDR10Plus();
  output.receiverVersion = info ? info->HDR10PlusVersion() : -1;
  output.driver = HDR10PlusSends(*connector);
  const bool modeset = drm->ModesetPending();
  const auto hdr = drm->RequestValue(connector, "HDR_OUTPUT_METADATA");
  // A light-only update can share the packet. Its fallback preserves the packet.
  output.alone = !modeset && (!hdr || (m_frameLight.next && hdr == m_frameLight.next)) &&
                 !drm->RequestValue(connector, "Colorspace");
  // (the commit that the hold of the change of mode of the video releases: i915 needs HDR10+ there)
  output.withMode = m_hdr10Plus.WithMode(modeset, hdr);

  // Hades: HDMI VRR left off in that commit, where its EMP would take the slot of HDR10+ (Turing
  // and Ampere; not where the driver says that HDR10+ has a slot next to it, NV_HDR10PLUS_WITH_VRR:
  // Ada and Blackwell, CHdmiVrrOff::Wanted()), for a video that sends HDR10+ to this display
  if (output.withMode && connector->SupportsProperty(CHdmiVrrOff::PROPERTY))
  {
    const auto* mode = drm->GetSelectedMode();
    const bool sends =
        output.pq && output.display && output.driver &&
        (payload ? CHDR10PlusOutput::VersionFits(*payload, output.receiverVersion)
                 : HDR10PlusExpected());
    m_hdmiVrrOffWanted =
        m_hdmiVrrOffWanted ||
        CHdmiVrrOff::Wanted(
            true, true, sends, info && info->SupportsHdmiVrr(), mode ? mode->vdisplay : 0,
            mode ? CHdmiVrrOff::RefreshMilliHz(mode->clock, mode->htotal, mode->vtotal) : 0,
            connector->GetPropertyValue(VRR_VIDEO::HDR10PLUS_WITH_VRR) == 1u);
  }

  if (payload && output.pq && output.display && !output.driver &&
      !(m_hdr10PlusTold & TOLD_NO_DRIVER))
  {
    m_hdr10PlusTold |= TOLD_NO_DRIVER;
    if (connector->SupportsProperty(CHDR10PlusOutput::PROPERTY))
      CLog::Log(LOGINFO, "HDR10+: the display declares HDR10+, and it goes out over DisplayPort only "
                         "where \"HDR10+ over DisplayPort\" is on for this display: the video goes "
                         "out as HDR10");
    else
      CLog::Log(LOGINFO, "HDR10+: the display declares HDR10+, but its driver has no {} on this "
                         "connector: the video goes out as HDR10",
                CHDR10PlusOutput::PROPERTY);
  }

  // Hades: metadata of a version the display does not take go out as nothing (VersionFits())
  if (payload && output.pq && output.display && output.driver &&
      !CHDR10PlusOutput::VersionFits(*payload, output.receiverVersion) &&
      !(m_hdr10PlusTold & TOLD_VERSION))
  {
    m_hdr10PlusTold |= TOLD_VERSION;
    CLog::Log(LOGINFO,
              "HDR10+: the display declares HDR10+ application version {}, and the metadata of "
              "this video are of version {}{}: they are not sent to it, and the video goes out as "
              "HDR10",
              output.receiverVersion, CHDR10PlusOutput::PayloadVersion(*payload),
              CHDR10PlusOutput::PayloadVersion(*payload) == 1
                  ? ", whose places of 5 and 10 % are not the percentiles that a display of "
                    "version 0 reads there"
                  : "");
  }

  switch (m_hdr10Plus.Next(output, payload))
  {
    case CHDR10PlusOutput::Step::SEND:
    {
      CDRMPropertyBlob& blob = m_hdr10PlusBlobs[m_hdr10PlusNextBlob];
      blob = CDRMPropertyBlob(drm->GetFileDescriptor(), payload->data(), payload->size());
      m_hdr10PlusNextBlob = (m_hdr10PlusNextBlob + 1) % m_hdr10PlusBlobs.size();
      if (!blob.IsValid() || !drm->TryHDR10Plus(blob.Get()))
      {
        // The kernel keeps the value of the last commit: the metadata queued before would go out
        // with this frame. They are taken away, as for a frame without metadata (Step::CLEAR), and
        // the next frame sends its own.
        const bool before =
            m_hdr10Plus.Active() ||
            connector->GetPropertyValue(CHDR10PlusOutput::PROPERTY).value_or(0) != 0;
        const bool cleared = before && drm->AddProperty(connector, CHDR10PlusOutput::PROPERTY, 0);
        if (cleared)
          m_hdr10Plus.Queued(0, std::nullopt);
        if (before && !cleared)
          m_hdr10Plus.ClearFailed();
        CLog::Log(LOGWARNING, "HDR10+: the metadata of a frame could not be queued: {}",
                  !before || cleared ? "it goes out as HDR10"
                                     : "the previous packet could not be removed either");
        break;
      }
      m_hdr10Plus.Queued(blob.Get(), payload);
      if (!(m_hdr10PlusTold & TOLD_SENDING))
      {
        m_hdr10PlusTold |= TOLD_SENDING;
        CLog::Log(LOGINFO, "HDR10+: the dynamic metadata of each frame goes out with it ({}; the "
                           "display declares application version {})",
                  CHDR10PlusOutput::PROPERTY, info->HDR10PlusVersion());
      }
      break;
    }
    case CHDR10PlusOutput::Step::CLEAR:
      if (drm->AddProperty(connector, CHDR10PlusOutput::PROPERTY, 0))
        m_hdr10Plus.Queued(0, std::nullopt);
      else
        m_hdr10Plus.ClearFailed();
      if (!payload && output.pq && !(m_hdr10PlusTold & TOLD_MISSING))
      {
        m_hdr10PlusTold |= TOLD_MISSING;
        CLog::Log(LOGINFO, "HDR10+: a frame without HDR10+ metadata goes out as HDR10 (the next "
                           "one with metadata sends it again)");
      }
      break;
    case CHDR10PlusOutput::Step::NOTHING:
      break;
  }
}

void CWinSystemGbm::HDR10PlusCommitted()
{
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(CHDR10PlusOutput::PROPERTY))
    return;
  // Hades: a test that the driver refused with the metadata in it (CDRMAtomic tested it again
  // without), so that the log says it was the driver's refusal, and its error
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    if (const auto error = drm->TakeHDR10PlusTestError())
      m_hdr10Plus.TestFailed(*error);
  }
  const bool refused =
      m_hdr10Plus.Committed(connector->GetPropertyValue(CHDR10PlusOutput::PROPERTY));
  // Hades: the trial of HDR10+ over DisplayPort waits for it, and says why not
  if (m_dvTrial.load() == DV_TRIAL::Way::HDR10PLUS_DP)
    NoteDVTrial(HDR10PlusSent().has_value(), refused ? "refused" : HdrNotSentCode());
  if (!refused)
    return;
  // Hades: where the commit of the mode went without metadata on a driver that signals the mode
  // otherwise with HDR10+, that is the likely reason (CDVPlusModeStart)
  std::string likely;
  if (m_hdr10Plus.TestError() != 0 && m_hdr10Plus.ModeCommitWithout())
  {
    std::string driver;
    if (drmVersionPtr version = drmGetVersion(m_DRM->GetFileDescriptor()))
    {
      if (version->name)
        driver = version->name;
      drmFreeVersion(version);
    }
    const auto* mode = m_DRM->GetSelectedMode();
    const double refresh = mode && mode->htotal && mode->vtotal
                               ? mode->clock * 1000.0 / (mode->htotal * mode->vtotal)
                               : 0;
    if (mode && !HDR10PlusOnRequest(*connector) &&
        CDVPlusModeStart::NeededFor(driver, mode->hdisplay, mode->vdisplay, refresh))
      likely = StringUtils::Format(
          ". The likely reason: {} ({}x{} at {:.3f} Hz), and {} sends HDR10+ at this mode only "
          "where a commit of the mode carries it (it then names the mode by its CTA VIC in place "
          "of the HDMI VIC, which no commit after it can change)",
          m_hdr10Plus.ModeCommitSeen()
              ? "the commit of the mode of the video went without HDR10+ metadata"
              : "the video made no change of mode, so no commit of the mode carried HDR10+ "
                "metadata",
          mode->hdisplay, mode->vdisplay, refresh, driver);
  }
  if (m_hdr10Plus.TestError() != 0)
    CLog::Log(LOGWARNING,
              "HDR10+: the driver refused the dynamic metadata in the test of {} commits ({}; "
              "its reason, where it gives one, is in the kernel log): the video goes on as "
              "HDR10{}",
              CHDR10PlusOutput::REFUSED_AFTER, strerror(m_hdr10Plus.TestError()), likely);
  else
    CLog::Log(LOGWARNING,
              "HDR10+: the driver took {} commits without keeping the dynamic metadata of any: the "
              "video goes on as HDR10",
              CHDR10PlusOutput::REFUSED_AFTER);
}

std::string CWinSystemGbm::HdrNotSentCode() const
{
  const int told = m_hdrNotSent.load(std::memory_order_relaxed);
  if (told == HDR_NOT_SENT_SETTING)
    return "setting";
  if (told <= 0)
    return "";
  switch (static_cast<CHDRSignal::Reason>(told - 1))
  {
    case CHDRSignal::Reason::NO_PROPERTY:
      return "noprop";
    case CHDRSignal::Reason::NO_DISPLAY_INFO:
      return "noedid";
    case CHDRSignal::Reason::NO_STATIC_HDR:
      return "nostatic";
    case CHDRSignal::Reason::NO_EOTF:
      return "noeotf";
    case CHDRSignal::Reason::NO_BLOB:
      return "noblob";
    case CHDRSignal::Reason::NOT_QUEUED:
      return "notqueued";
    default:
      return "";
  }
}

CWinSystemGbm::SourceColour CWinSystemGbm::GetSourceColour() const
{
  std::unique_lock lock(m_sourceColourLock);
  return m_sourceColour;
}

void CWinSystemGbm::NoteSourceColour(const VideoPicture* picture)
{
  SourceColour now;
  if (picture)
  {
    using namespace KODI::UTILS::PLAYERINFO;
    // (the primaries that the stream did not say and Kodi chose by the size of the picture, as
    // CDVDVideoCodecFFmpeg does: VideoPicture::m_originalColorPrimaries is what the stream said)
    now.known = true;
    now.primaries = static_cast<int>(picture->color_primaries);
    now.fullRange = picture->color_range != 0;
    now.primariesAssumed = picture->m_originalColorPrimaries == AVCOL_PRI_UNSPECIFIED &&
                           picture->color_primaries != AVCOL_PRI_UNSPECIFIED;
    now.matrix = MatrixText(static_cast<int>(picture->color_space));
    now.transfer = static_cast<int>(picture->color_transfer);
    if (const AVMasteringDisplayMetadata* mastering = KODI::UTILS::GetMasteringDisplayMetadata(*picture);
        mastering && mastering->has_luminance)
      // (Hades: least / most, as the source display of Dolby Vision is said in the same place of the player
      // information, and as the mastering display is commonly written)
      now.mastering = StringUtils::Format("{:.4f} / {}", av_q2d(mastering->min_luminance),
                                          std::lround(av_q2d(mastering->max_luminance)));
    if (const AVContentLightMetadata* light = KODI::UTILS::GetContentLightMetadata(*picture))
    {
      now.maxCll = static_cast<int>(light->MaxCLL);
      now.maxFall = static_cast<int>(light->MaxFALL);
    }
  }
  std::unique_lock lock(m_sourceColourLock);
  m_sourceColour = std::move(now);
}

bool CWinSystemGbm::SetHDR(const VideoPicture* videoPicture)
{
  // Hades: no HDR is signalled until this request says otherwise (FillCaptureHdrMetadata())
  m_masteringKept = false;
  m_frameLight = {};
  NoteOutputHdrMetadata(nullptr, false);
  VideoSeen();
  // Hades: a video that ends, before what it said of itself goes (GetSourceColour())
  if (!videoPicture)
    HdrFilmEnded();
  // Hades: what the video says of itself, for the player information
  NoteSourceColour(videoPicture);
  // Hades: HDR10+ starts again with what this asks for (SetHDR10Plus() sends it with each frame)
  ResetHDR10Plus();

  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  if (!settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
  {
    // (Hades: the HDR of a PQ or HLG video is not signalled because HDR is off in the settings:
    // the player information says so)
    m_hdrNotSent.store(videoPicture && (videoPicture->color_transfer == AVCOL_TRC_SMPTE2084 ||
                                        videoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67)
                           ? HDR_NOT_SENT_SETTING
                           : 0,
                       std::memory_order_relaxed);
    // (Hades: the depth of the link for the picture, as below; HDR signalling is never sent then)
    const bool signalled = m_queuedHdrMetadata.value_or(0) != 0;
    QueuePictureLinkDepth(videoPicture, false, signalled, signalled);
    return false;
  }

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;
  // (Hades: from what the kernel has, where a change before this one is not settled yet)
  SettleHDR();

  // Only enable HDR for PQ (HDR10/HDR10+/DV) or HLG transfer functions
  // (Hades: and not for a picture that the user chose to send as SDR, HdrSentAsSdr(): it is taken
  // as an SDR picture is, and HDR signalling queued before for the output is taken away)
  std::optional<KODI::UTILS::Eotf> want;
  if (videoPicture &&
      (videoPicture->color_transfer == AVCOL_TRC_SMPTE2084 ||
       videoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67) &&
      !HdrSentAsSdr(*videoPicture))
    want = KODI::UTILS::GetEOTF(*videoPicture);
  const KODI::UTILS::Eotf eotf = want.value_or(KODI::UTILS::Eotf::TRADITIONAL_SDR);

  // Hades: what the output signals (GetEotf(), the blob, what a modeset queues again) changes
  // only with what the request carries (CHDRSignal). An HDR picture that the display does not
  // take, or whose metadata is not queued, goes out without HDR signalling, and the log says why.
  CHDRSignal::Display display;
  display.property = connector->SupportsProperty("HDR_OUTPUT_METADATA");
  if (want)
  {
    const auto info = DisplayInfo();
    display.info = info != nullptr;
    display.staticHdr = info && info->SupportsHDRStaticMetadataType1();
    display.eotf = info && info->SupportsEOTF(eotf);
  }

  hdr_output_metadata hdr_metadata = {};
  if (want && CHDRSignal::Admit(display) == CHDRSignal::Reason::SENT)
  {
    hdr_metadata.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
    hdr_metadata.hdmi_metadata_type1.eotf = static_cast<uint8_t>(eotf);
    hdr_metadata.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;

    if (hdr_metadata.hdmi_metadata_type1.eotf)
    {
      // Hades: in the codes that a change of them while the video plays takes too (SetHDRLight())
      m_frameLight.source = HDRLight::Of(*videoPicture);
      auto& frame = hdr_metadata.hdmi_metadata_type1;
      m_frameLight.source.Fill(frame);
      if (m_frameLight.source.display.primaries)
      {
        for (int i = 0; i < 3; i++)
        {
          CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].x: {}",
                    __FUNCTION__, i, frame.display_primaries[i].x);
          CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].y: {}",
                    __FUNCTION__, i, frame.display_primaries[i].y);
        }
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.x: {}", __FUNCTION__,
                  frame.white_point.x);
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.y: {}", __FUNCTION__,
                  frame.white_point.y);
      }
      if (m_frameLight.source.display.luminance)
      {
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_display_mastering_luminance: {}",
                  __FUNCTION__, frame.max_display_mastering_luminance);
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - min_display_mastering_luminance: {}",
                  __FUNCTION__, frame.min_display_mastering_luminance);
      }
      if (m_frameLight.source.given)
      {
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_cll: {}", __FUNCTION__,
                  frame.max_cll);
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_fall: {}", __FUNCTION__,
                  frame.max_fall);
      }
      // Hades: the luminance told to the display limited (videoscreen.hadeshdr10limiton), for a
      // projector, or a display that adapts its picture to those values: the peak of the mastering
      // display, MaxCLL and MaxFALL at most the one set (0, not given, stays 0). The picture is not
      // changed, only what is said of it. Told once for each set of values.
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDR10LIMITON) &&
          settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDR10LIMITON) &&
          settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDR10LIMIT))
      {
        auto& t = hdr_metadata.hdmi_metadata_type1;
        const uint16_t limit = static_cast<uint16_t>(
            std::clamp(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR10LIMIT), 100, 4000));
        m_frameLight.limit = limit;
        const std::array<uint16_t, 3> given{t.max_display_mastering_luminance, t.max_cll, t.max_fall};
        t.max_display_mastering_luminance = std::min(t.max_display_mastering_luminance, limit);
        t.max_cll = std::min(t.max_cll, limit);
        t.max_fall = std::min(t.max_fall, limit);
        const std::array<uint16_t, 4> told{limit, given[0], given[1], given[2]};
        if (told != m_hdrLimitTold)
        {
          m_hdrLimitTold = told;
          CLog::Log(LOGINFO,
                    "HDR: the display is told at most {} cd/m2 (videoscreen.hadeshdr10limiton): the "
                    "mastering display {} -> {}, MaxCLL {} -> {}, MaxFALL {} -> {} cd/m2; the picture "
                    "is not changed",
                    limit, given[0], t.max_display_mastering_luminance, given[1], t.max_cll, given[2],
                    t.max_fall);
        }
      }
    }
  }
  else if (!videoPicture && display.property)
    CLog::LogF(LOGDEBUG, "clearing HDR_OUTPUT_METADATA");

  // The request, as CHDRSignal::Request() uses it
  struct HdrRequest
  {
    CWinSystemGbm& gbm;
    CDRMAtomic& drm;
    CDRMConnector& connector;
    const hdr_output_metadata& metadata;
    CSettings& settings;

    CDRMPropertyBlob Make() const
    {
      return CDRMPropertyBlob(drm.GetFileDescriptor(), &metadata, sizeof(metadata));
    }
    bool Queue(uint64_t value) const
    {
      return drm.AddProperty(&connector, "HDR_OUTPUT_METADATA", value);
    }
    void Modeset() const { drm.SetActive(true); }
    void Along() const
    {
      // Hades: the HDMI vendor InfoFrame that says "no 3D", where the driver still has it from
      // here (nvidia-drm, after a half 3D layout), goes with the commit that signals HDR: NVKMS
      // takes no HDR signalling next to a vendor InfoFrame of its user on most graphics cards.
      gbm.DropEndedStereoInfoFrame();

      // Hades: ... and, where the driver takes it (i915 and amdgpu with the Hades patches), the
      // choice of the user for HDR where RGB would be 8 bits: YCbCr 4:2:0 at 10 bits ("deep",
      // the driver's default), also through a DisplayPort to HDMI converter ("converter"), or
      // RGB at 8 ("never"). It acts only with HDR metadata, and the driver keeps it with the
      // connector's state: it is set with each video, as the setting is then.
      if (connector.SupportsProperty(DVBRIDGE::LINK::HDR_YCBCR420))
      {
        // (a colour format that the user chose is theirs: the rule of the driver steps aside)
        const bool chosen = gbm.m_outputFormatChoice &&
                            settings.GetInt(CSettings::SETTING_VIDEOSCREEN_HADESCOLORFORMAT) != 0;
        const char* const name = DVBRIDGE::LINK::Hdr420Value(
            settings.GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR420), chosen,
            connector.GetPropertyEnumValue(DVBRIDGE::LINK::HDR_YCBCR420, "converter").has_value());
        if (const auto value = connector.GetPropertyEnumValue(DVBRIDGE::LINK::HDR_YCBCR420, name))
          drm.AddProperty(&connector, DVBRIDGE::LINK::HDR_YCBCR420, *value);
      }
    }
  } request{*this, *drm, *connector, hdr_metadata, *settings};

  // (Hades: whether HDR is signalled before this request, for the depth of the link below; the HDR
  // InfoFrame that says SDR is none, SetSdrSignal())
  const bool sdrSignalBefore = SdrSignalQueued();
  const bool signalledBefore = m_queuedHdrMetadata.value_or(0) != 0 && !sdrSignalBefore;
  const CHDRSignal::Outcome outcome =
      CHDRSignal::Request(m_eotf, m_hdrBlob, m_queuedHdrMetadata, want, display, !videoPicture,
                          request, &m_hdrBefore, drm->RequestGeneration());
  // Hades: the end of the HDR signalling is followed until the kernel has it; a video that starts
  // stops that (CHDRSignal::EndRetry). Not for the request that asks for it again.
  if (!m_hdrEndAgain)
    m_hdrEndRetry.Requested(videoPicture != nullptr, outcome.cleared);
  if (CHDRSignal::Tell(want, outcome, m_hdrTold))
    CLog::Log(LOGINFO, "HDR output: no HDR signalling for this {} video: {}",
              eotf == KODI::UTILS::Eotf::HLG ? "HLG" : "PQ", CHDRSignal::Why(outcome.reason));
  // (Hades: for the player information: while an HDR picture goes out without HDR signalling)
  m_hdrNotSent.store(want && !outcome.Sent() ? static_cast<int>(outcome.reason) + 1 : 0,
                     std::memory_order_relaxed);
  if (outcome.cleared)
    CLog::Log(LOGINFO, "HDR output: {} is taken away",
              sdrSignalBefore ? "the HDR InfoFrame that said SDR (SDR in BT.2020)"
                              : "the HDR metadata of the video before");
  if (outcome.kept)
    CLog::Log(LOGWARNING, "HDR output: the HDR metadata queued before could not be taken away "
                          "(HDR_OUTPUT_METADATA was not added to the request): the output keeps "
                          "it, and so does the state of Kodi");

  // Hades: the depth of the link for what this request leaves on the output (LinkDepth.h): HDR (8
  // bits where the user chose that: videoscreen.hadeshdrdepth), an SDR picture of 8 bits or of
  // more, or the GUI once the video goes. A lower one goes with the request that turns the HDR
  // signalling on or off, or with the change of mode that waits for it, which set the head again
  // anyway.
  QueuePictureLinkDepth(videoPicture, outcome.Sent(), signalledBefore,
                        m_queuedHdrMetadata.value_or(0) != 0 && !SdrSignalQueued());

  // Hades: ... and for the question at the end of it (HdrFilmEnded()). An HDR picture that is mapped
  // to SDR is given here as the SDR one that it is by then: what the display declares is read for PQ
  if (videoPicture)
  {
    const auto info = DisplayInfo();
    m_hdrFilm.missing = !display.property;
    m_hdrFilm.sent = outcome.Sent();
    m_hdrFilm.declared = info && info->SupportsHDRStaticMetadataType1() &&
                         info->SupportsEOTF(KODI::UTILS::Eotf::PQ);
    if (!m_hdrFilmSince)
      m_hdrFilmSince = std::chrono::steady_clock::now();
  }

  // Hades: the metadata of the picture whose HDR this signals, for a capture mapped to SDR
  NoteOutputHdrMetadata(videoPicture, outcome.Sent());
  if (outcome.Sent())
  {
    static_assert(sizeof(hdr_metadata) == CHDROutputRead::BLOB_SIZE);
    memcpy(m_frameLight.metadata.data(), &hdr_metadata, sizeof(hdr_metadata));
    m_frameLight.id = m_hdrBlob.Get();
    m_frameLight.sent = m_frameLight.source.Limited(m_frameLight.limit);
    m_frameLight.first = m_frameLight.sent.display;
  }

  return outcome.Sent();
}

void CWinSystemGbm::HdrFilmEnded()
{
  if (!m_hdrFilmSince)
    return;
  m_hdrFilm.lasted = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - *m_hdrFilmSince);
  m_hdrFilmSince.reset();
  const int transfer = GetSourceColour().transfer;
  m_hdrFilm.hdr = transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67;
  if (!m_hdrFilm.hdr || !m_bootOptions.Offers(CSettings::SETTING_VIDEOSCREEN_HADESHDRGMP))
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto connector = drm ? drm->GetConnector() : nullptr;
  if (connector)
    m_bootOptions.VideoEnded(m_hdrFilm, DVConverterDisplayKey(connector->GetEDID()));
}

void CWinSystemGbm::SetHDRFrame(const KODI::WINDOWING::HDRFrame& frame)
{
  // Send the dynamic packet first. A change of the levels alone is optional, tried with
  // that packet and the same picture, and never asks for a modeset (CDRMAtomic).
  SetHDR10Plus(frame.plus);
  SetHDRLight(frame.light, false);
}

void CWinSystemGbm::SetHDRLight(const KODI::WINDOWING::HDRLight& light, bool tunnel)
{
  auto& levels = m_frameLight;
  // Tunnel frames do not pass through the ordinary FlipPage settlement.
  if (tunnel && levels.next)
    SettleHDR();
  if (!levels.id || (!levels.deferred && light == levels.source))
    return;

  if (light != levels.source)
  {
    // The source and captures describe the pixels, before any projector limit. Absence
    // matters too, even if it follows a clip with the same mastering display.
    const bool display = light.display != levels.source.display;
    levels.source = light;
    {
      std::unique_lock lock(m_sourceColourLock);
      m_sourceColour.maxCll = light.given ? light.cll : -1;
      m_sourceColour.maxFall = light.given ? light.fall : -1;
      if (display)
        m_sourceColour.mastering =
            light.display.luminance
                ? StringUtils::Format("{:.4f} / {}", light.display.min / 10000.0, light.display.max)
                : "";
    }
    {
      std::unique_lock lock(m_outputHdrLock);
      if (m_outputHdr)
      {
        m_outputHdr->hasLight = light.given;
        m_outputHdr->lightRemoved = !light.given;
        m_outputHdr->light.MaxCLL = light.cll;
        m_outputHdr->light.MaxFALL = light.fall;
        if (display)
        {
          const HDRMastering& from = light.display;
          AVMasteringDisplayMetadata& to = m_outputHdr->display;
          m_outputHdr->hasDisplay = from.primaries || from.luminance;
          to = {};
          to.has_primaries = from.primaries;
          to.has_luminance = from.luminance;
          for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 2; ++j)
              (i < 3 ? to.display_primaries[i][j] : to.white_point[j]) =
                  AVRational{from.xy[2 * i + j], 50000};
          to.max_luminance = AVRational{from.max, 1};
          to.min_luminance = AVRational{from.min, 10000};
        }
      }
    }
  }

  // FlipPage normally settles the preceding flip. If the very next picture has
  // different levels, its draw gets here first. Only defer within the same request.
  if (m_hdrBefore)
    SettleHDR();
  levels.deferred = true;
  if (m_hdrBefore)
    return;
  levels.deferred = false;
  const auto want = levels.source.Limited(levels.limit);
  if (want.display == levels.sent.display)
    m_masteringKept = false;
  if (want == levels.sent || levels.id != m_hdrBlob.Get() || levels.id != m_queuedHdrMetadata ||
      (m_eotf != KODI::UTILS::Eotf::PQ && m_eotf != KODI::UTILS::Eotf::HLG))
    return;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || connector->GetPropertyValue("HDR_OUTPUT_METADATA") != levels.id ||
      !drm->IsActive() || (!tunnel && NativeDVOutputInUse()))
    return;
  if (drm->ModesetPending() || drm->RequestValue(connector, "HDR_OUTPUT_METADATA"))
  {
    levels.deferred = true;
    return;
  }

  hdr_output_metadata metadata{};
  memcpy(&metadata, levels.metadata.data(), sizeof(metadata));
  want.Fill(metadata.hdmi_metadata_type1);
  const bool display = want.display != levels.sent.display;
  CDRMPropertyBlob made(drm->GetFileDescriptor(), &metadata, sizeof(metadata));
  if (!made.IsValid() || !drm->TryFrameLight(made.Get(), levels.id))
  {
    CLog::Log(LOGWARNING, "HDR: could not queue the new light levels. The previous ones stay");
    if (display)
      MasteringKept();
    return;
  }
  if (display)
    CLog::Log(LOGDEBUG,
              "HDR: the video goes on in one mastered on another display: {:.4f} / {} -> "
              "{:.4f} / {} cd/m2",
              levels.sent.display.min / 10000.0, levels.sent.display.max,
              want.display.min / 10000.0, want.display.max);

  levels.pending = want;
  levels.next = made.Get();
  m_hdrBefore.emplace(m_eotf, std::move(m_hdrBlob), m_queuedHdrMetadata, drm->RequestGeneration());
  m_queuedHdrMetadata = made.Get();
  m_hdrBlob = std::move(made);
}

void CWinSystemGbm::MasteringKept()
{
  // (one like that of the renderer is only another for the output where it took one in between)
  m_masteringKept = m_frameLight.sent.display != m_frameLight.first;
  if (m_liveHdrMetadata.exchange(false))
    CLog::Log(LOGWARNING, "HDR: the output did not take another mastering display in the middle of a "
                          "video: from now on the output is set up again for each");
}

void CWinSystemGbm::NoteOutputHdrMetadata(const VideoPicture* picture, bool sent)
{
  std::optional<OutputHdrMetadata> metadata;
  if (picture && sent)
  {
    metadata.emplace();
    if (const AVMasteringDisplayMetadata* display =
            KODI::UTILS::GetMasteringDisplayMetadata(*picture))
    {
      metadata->hasDisplay = true;
      metadata->display = *display;
    }
    if (const AVContentLightMetadata* light = KODI::UTILS::GetContentLightMetadata(*picture))
    {
      metadata->hasLight = true;
      metadata->light = *light;
    }
  }
  std::unique_lock lock(m_outputHdrLock);
  m_outputHdr = metadata;
}

bool CWinSystemGbm::FillCaptureHdrMetadata(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  std::unique_lock lock(m_outputHdrLock);
  // (a picture that says nothing of itself: whoever asks keeps what it knows, the video's own)
  if (!m_outputHdr || (!m_outputHdr->hasDisplay && !m_outputHdr->hasLight &&
                       !m_outputHdr->lightRemoved))
    return false;
  result.hasDisplayMetadata = m_outputHdr->hasDisplay;
  result.displayMetadata = m_outputHdr->display;
  result.hasLightMetadata = m_outputHdr->hasLight;
  result.lightMetadata = m_outputHdr->light;
  return true;
}

void CWinSystemGbm::SetSdrSignal(bool on)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return;
  // (from what the kernel has, where a change before this one is not settled yet)
  SettleHDR();

  // the request, as CHDRSignal::Request() uses it: nothing goes along with it
  struct SdrRequest
  {
    CDRMAtomic& drm;
    CDRMConnector& connector;
    const hdr_output_metadata& metadata;

    CDRMPropertyBlob Make() const
    {
      return CDRMPropertyBlob(drm.GetFileDescriptor(), &metadata, sizeof(metadata));
    }
    bool Queue(uint64_t value) const
    {
      return drm.AddProperty(&connector, "HDR_OUTPUT_METADATA", value);
    }
    void Modeset() const { drm.SetActive(true); }
    void Along() const {}
  };
  hdr_output_metadata sdr = {};
  sdr.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  sdr.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  sdr.hdmi_metadata_type1.eotf = static_cast<uint8_t>(KODI::UTILS::Eotf::TRADITIONAL_SDR);
  SdrRequest request{*drm, *connector, sdr};

  CHDRSignal::Display display;
  display.property = true;
  CHDRSignal::SdrFacts facts;
  if (on)
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    facts.hdrDisplay = settings && settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY);
    facts.driverTells = m_DRM->DriverName() == "nvidia-drm";
    const auto info = DisplayInfo();
    display.info = info != nullptr;
    display.staticHdr = info && info->SupportsHDRStaticMetadataType1();
    display.eotf = info && info->SupportsEOTF(KODI::UTILS::Eotf::TRADITIONAL_SDR);
  }
  const bool was = SdrSignalQueued();
  const char* why =
      CHDRSignal::SdrSignal(on, m_eotf, m_hdrBlob, m_queuedHdrMetadata, m_sdrSignalId, facts,
                            display, request, &m_hdrBefore, drm->RequestGeneration());
  if (why)
  {
    // why the display is not told SDR, once until it is
    if (why != m_sdrSignalTold)
      CLog::Log(LOGINFO, "SDR in BT.2020: the display is not told SDR by an HDR InfoFrame: {}", why);
    m_sdrSignalTold = why;
    return;
  }
  m_sdrSignalTold.clear();
  if (!was && SdrSignalQueued())
    CLog::Log(LOGINFO, "SDR in BT.2020: the display is told SDR by an HDR InfoFrame of the EOTF of "
                       "SDR (traditional gamma), its metadata otherwise zero, while the picture goes "
                       "out in BT.2020: a display that keeps the gamut of HDR10 is not left in PQ");
  else if (was && !SdrSignalQueued())
    CLog::Log(LOGINFO, "HDR output: the HDR InfoFrame that said SDR is taken away: no SDR picture "
                       "goes out in BT.2020 now");
}

void CWinSystemGbm::QueuePictureLinkDepth(const VideoPicture* picture,
                                          bool hdrSent,
                                          bool signalledBefore,
                                          bool signalledAfter)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;
  // (more than 8 bits: the picture, or the buffer it is drawn in; where a video of 10 bits is drawn
  // in a buffer of 8, its link keeps the drivers' choice all the same, which loses nothing)
  const bool deep = picture && (picture->colorBits > 8 || OutputBufferDeep());
  const LinkContent content = LinkContentOfPicture(picture != nullptr, hdrSent, deep);
  // (Hades, 1.3: what a change of mode during the video carries too, LinkContentOfMode())
  m_pictureLinkContent = picture ? std::optional<LinkContent>(content) : std::nullopt;
  QueueLinkDepth(content,
                 HDRRequestSetsHead(signalledBefore, signalledAfter, !drm->SelectedModeOnOutput()),
                 picture ? "with the output of the video" : "as the video goes");
}

// Hades: what a program that had the display before Kodi left on the CRTC and Kodi never sets
// (ForeignOutputState.h), put back with the first commit on the output; the depth of the link
// ("max bpc") is the business of QueueLinkDepth(), the HDR metadata and the colorimetry that of
// SetHDR() and SetColorimetry() (each of them sets its own with the first commit, never from what
// was read), and the range that of CRgbRange (which reads what the kernel has)
void CWinSystemGbm::ClearForeignOutputState(CDRMAtomic& drm)
{
  CDRMCrtc* crtc = drm.GetCrtc();
  CDRMConnector* connector = drm.GetConnector();
  if (!crtc || !connector)
    return;
  FOREIGN_STATE::CrtcValues found;
  for (size_t i = 0; i < found.size(); ++i)
    found[i] = crtc->GetPropertyValue(FOREIGN_STATE::CRTC_PROPERTIES[i]);
  std::string told;
  for (const auto name : FOREIGN_STATE::ToClear(found))
  {
    const std::string property(name);
    if (!drm.AddProperty(crtc, property.c_str(), 0))
    {
      CLog::Log(LOGWARNING, "Output state: {} could not be added to the request on {}: it stays",
                property, connector->GetName());
      continue;
    }
    told += (told.empty() ? "" : ", ") + property;
  }
  if (!told.empty())
    CLog::Log(LOGWARNING,
              "Output state: {} set on the CRTC of {} when Kodi took the output (a program that "
              "had it before, such as a Wayland session, left it): cleared with the first mode "
              "set, so that it does not change the picture",
              told, connector->GetName());
}

// Hades: what the output offers of the colour format and the bits that the user can choose
void CWinSystemGbm::ReadOutputFormat(CDRMConnector& connector)
{
  m_formatStaged.reset();
  m_formatStagedKey.clear();
  m_formatRefusedKey.clear();
  m_formatToldKey.clear();
  m_bitsStagedKey.clear();
  m_bitsRefusedKey.clear();
  m_formatProperty.clear();
  m_formatNvidia = false;
  m_formatNoValueTold.clear();
  if (connector.SupportsProperty(OUTPUT_FORMAT::PROPERTY_NVIDIA) &&
      connector.GetPropertyEnumValue(OUTPUT_FORMAT::PROPERTY_NVIDIA, "auto"))
  {
    m_formatProperty = OUTPUT_FORMAT::PROPERTY_NVIDIA;
    m_formatNvidia = true;
  }
  else if (connector.SupportsProperty(OUTPUT_FORMAT::PROPERTY) &&
           connector.GetPropertyEnumValue(OUTPUT_FORMAT::PROPERTY, "AUTO"))
    m_formatProperty = OUTPUT_FORMAT::PROPERTY;
  m_outputFormatChoice = !m_formatProperty.empty();
  m_hdr10TunnelProperty = connector.SupportsProperty("DVBRIDGE_HDR10_TUNNEL_LAB");
  const auto limits = connector.GetRangePropertyLimits("max bpc");
  m_maxBitsChoice = limits && limits->second >= 8 && !m_hdrDepthChoice;
  if (m_outputFormatChoice || m_maxBitsChoice)
  {
    const auto format =
        m_outputFormatChoice ? connector.ReadPropertyValue(m_formatProperty) : std::nullopt;
    const auto name =
        format ? connector.GetPropertyEnumName(m_formatProperty, *format) : std::nullopt;
    CLog::Log(
        LOGINFO,
        "Output format: {}: the choice of the colour format is {}{}; the choice of the depth of "
        "the link is {} (\"max bpc\" {} to {}); \"Automatic\" adds nothing to any request",
        connector.GetName(),
        m_outputFormatChoice ? (std::string("there (") + m_formatProperty + ")")
                             : std::string("not there (no \"color format\")"),
        name ? std::string(", the connector has \"") + *name + "\"" : std::string(),
        m_maxBitsChoice ? "there" : "not there", limits ? limits->first : 0,
        limits ? limits->second : 0);
  }
  // Hades: the output offers VRR (vrr_capable 1): "Video at its own rate with VRR" is shown
  // (VrrVideo.h)
  m_vrrVideoChoice = connector.GetPropertyValue("vrr_capable") == 1u;
  m_amdHdr10PlusSlots = VRR_VIDEO::AmdPacketSlots(
      m_DRM->DriverName(), connector.GetType(),
      connector.GetPropertyValue(VRR_VIDEO::AMD_HDR10PLUS_VRR),
      connector.SupportsProperty(CHDR10PlusOutput::PROPERTY), m_vrrVideoChoice);
  // Hades: it sends HDR10+, on request only: the setting for it is shown (SupportsHdr10PlusDpChoice())
  m_hdr10PlusDpChoice =
      connector.SupportsProperty(CHDR10PlusOutput::PROPERTY) && HDR10PlusOnRequest(connector);
  if (connector.SupportsProperty("vrr_capable"))
    CLog::Log(LOGINFO, "VRR video: {} {} variable refresh (vrr_capable {})", connector.GetName(),
              m_vrrVideoChoice ? "offers" : "does not offer",
              connector.GetPropertyValue("vrr_capable").value_or(0));
  // Hades: Kodi can leave HDMI VRR off on this connector by the user's choice (CHdmiVrrOff): the
  // setting for it is shown
  m_hdmiVrrChoice = connector.SupportsProperty(CHdmiVrrOff::PROPERTY);
  if (m_hdmiVrrChoice)
  {
    const bool allowed = HdmiVrrAllowedBySetting();
    CLog::Log(LOGINFO,
              "HDMI VRR: {} has {}: Kodi flips with VRR only for a video at its own rate; \"HDMI "
              "variable refresh rate (VRR)\" "
              "(System > Display, or \"Video at its own rate with VRR\") is {}: {}; Dolby Vision "
              "always leaves it off",
              connector.GetName(), CHdmiVrrOff::PROPERTY, allowed ? "on" : "off",
              allowed ? "the driver turns it on where the display declares it, from 50 Hz up"
                      : "every mode set that Kodi makes leaves it off");
  }
}

std::string CWinSystemGbm::FormatValueName(OUTPUT_FORMAT::Format format) const
{
  return std::string(m_formatNvidia ? OUTPUT_FORMAT::NvidiaName(format)
                                    : OUTPUT_FORMAT::KernelName(format));
}

std::string CWinSystemGbm::OutputModeKey() const
{
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  return mode ? std::to_string(mode->hdisplay) + "x" + std::to_string(mode->vdisplay) + "@" +
                    std::to_string(mode->clock)
              : std::string("none");
}

std::optional<uint64_t> CWinSystemGbm::ChosenOutputFormat(CDRMConnector& connector,
                                                          OUTPUT_FORMAT::Format& format)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  format = OUTPUT_FORMAT::Format::AUTO;
  if (!settings)
    return std::nullopt;
  format = OUTPUT_FORMAT::FormatOfSetting(
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESCOLORFORMAT));
  const std::string valueName = FormatValueName(format);
  const auto chosen = valueName.empty()
                          ? std::nullopt
                          : connector.GetPropertyEnumValue(m_formatProperty, valueName);
  if (!chosen && format != OUTPUT_FORMAT::Format::AUTO)
  {
    const std::string told = std::string(OUTPUT_FORMAT::LogName(format));
    if (m_formatNoValueTold != told)
    {
      m_formatNoValueTold = told;
      CLog::Log(
          LOGWARNING,
          "Output format: the driver of {} has no {} for \"{}\" ({}): the output goes as with "
          "\"Automatic\"",
          connector.GetName(), m_formatProperty, told,
          m_formatNvidia ? "NVIDIA's property has RGB, YCbCr 4:4:4 and 4:2:2 only; the driver "
                           "chooses 4:2:0 itself where a mode needs it"
                         : "not among its values");
    }
  }
  return chosen;
}

void CWinSystemGbm::StageOutputFormat()
{
  m_formatStaged.reset();
  if (!m_outputFormatChoice)
    return;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  // (this is asked with each frame: only a request with a mode set takes the colour format, and
  // not while native output owns it, OUTPUT_FORMAT::Stage(); nothing of the settings or of the
  // mode is looked at for the others)
  if (!drm || !drm->ModesetPending() || NativeDVOutputInUse())
    return;
  CDRMConnector* connector = drm->GetConnector();
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!connector || !settings)
    return;
  // (a request that carries it already, from another part of it, is not changed here)
  if (drm->RequestValue(connector, m_formatProperty.c_str()))
    return;
  OUTPUT_FORMAT::Format format = OUTPUT_FORMAT::Format::AUTO;
  const auto chosen = ChosenOutputFormat(*connector, format);
  const std::string key = OutputModeKey() + ":" + std::to_string(static_cast<int>(format));
  const auto value = OUTPUT_FORMAT::Stage(drm->ModesetPending(), NativeDVOutputInUse(), true,
                                          chosen, connector->GetPropertyValue(m_formatProperty),
                                          m_formatRefusedKey == key);
  const auto autoValue =
      connector->GetPropertyEnumValue(m_formatProperty, m_formatNvidia ? "auto" : "AUTO");
  if (value && autoValue &&
      drm->AddSoftProperty(connector, m_formatProperty.c_str(), *value, *autoValue))
  {
    m_formatStaged = value;
    m_formatStagedKey = key;
  }
}

void CWinSystemGbm::OutputFormatCommitted()
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  for (const auto& [name, value] : drm->TakeSoftRefused())
  {
    if (name == m_formatProperty)
    {
      m_formatRefusedKey = m_formatStagedKey;
      CLog::Log(LOGWARNING,
                "Output format: the driver refused the colour format ({}) for {}: "
                "this mode goes out as with \"Automatic\", and it is not asked for again in it",
                connector->GetPropertyEnumName(m_formatProperty, value).value_or("?"),
                OutputModeKey());
    }
    else if (name == "max bpc")
    {
      m_bitsRefusedKey = m_bitsStagedKey;
      CLog::Log(LOGWARNING,
                "Output depth: the driver refused \"max bpc\" {} of the setting for {}: this mode "
                "goes out as with \"Automatic\", and it is not asked for again in it",
                value, OutputModeKey());
    }
  }
  if (m_formatStaged && m_formatStagedKey != m_formatToldKey &&
      connector->GetPropertyValue(m_formatProperty) == m_formatStaged)
  {
    m_formatToldKey = m_formatStagedKey;
    CLog::Log(LOGINFO,
              "Output format: {} goes out with the colour format \"{}\" ({} of the setting); the "
              "kernel log says how the link goes",
              connector->GetName(),
              connector->GetPropertyEnumName(m_formatProperty, *m_formatStaged).value_or("?"),
              OutputModeKey());
  }
  m_formatStaged.reset();
}

namespace
{
// Hades (2.0): "Deep colour through a passive DisplayPort adaptor" is on (LinkDepth.h)
bool PassiveDeepChosen()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPASSIVEDEEP);
}
} // namespace

// Hades: what Kodi does with the depth of the link of this output (LinkDepth.h), read when it takes
// the output, as m_hdrDepthChoice is
void CWinSystemGbm::ReadLinkDepthOutput(CDRMConnector& connector)
{
  m_linkDepth = {};
  m_linkBpc.reset();
  m_linkHeldForHdr = false;
  m_linkNewOutput = true;
  m_linkWaitTold = false;
  m_linkPassiveDeepTold = false;
  m_linkNextContent.reset();
  m_linkAmdgpuDualMode = false;
  const auto limits = connector.GetRangePropertyLimits("max bpc");
  if (!limits || limits->second < 8)
    return;
  std::string driver;
  if (drmVersionPtr version = drmGetVersion(m_DRM->GetFileDescriptor()))
  {
    if (version->name)
      driver = version->name;
    drmFreeVersion(version);
  }
  const std::string type = connector.GetType();
  if (m_hdrDepthChoice)
  {
    // nvidia-drm with NV_OUTPUT_BPC: an HDMI connector, or a dual-mode DisplayPort one that it
    // drives as HDMI (read again with each request: QueueLinkDepth())
    m_linkDepth.managed = true;
    const auto dualMode = type == "DP" && connector.SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
                              ? connector.ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
                              : std::nullopt;
    m_linkDepth.sdrAt8 = NVIDIA_DUAL_MODE::DrivenAsHdmi(type, dualMode);
  }
  else if ((driver == "i915" || driver == "xe") && type == "HDMI-A" && limits->first <= 8)
  {
    m_linkDepth.managed = true;
    m_linkDepth.sdrAt8 = true;
  }
  else if (driver == "amdgpu" && type == "DP" && limits->first <= 8 &&
           connector.SupportsProperty(DV_DUAL_MODE::PROPERTY))
  {
    // Hades: amdgpu on a DisplayPort connector: SDR of 8 bits at 8 bits while a passive dual-mode
    // adaptor is behind it (LinkDepth.h, issue 26), read again with each request (QueueLinkDepth())
    m_linkDepth.managed = true;
    m_linkAmdgpuDualMode = true;
    m_linkDepth.sdrAt8 =
        PassiveAdaptorSdrAt8(true, connector.ReadPropertyValue(DV_DUAL_MODE::PROPERTY));
    m_linkDepth.deepAt8 = PassiveAdaptorDeepAt8(m_linkDepth.sdrAt8, PassiveDeepChosen());
  }
  m_linkDepth.maximum = limits->second;
  // (the drivers that give a connector the top of its range of "max bpc" and keep it there: what a
  // program that had the output before Kodi left lower is put back with the first commit, as
  // QueueLinkDepth() does)
  m_linkDepth.defaultsToMaximum = driver == "amdgpu" || driver == "i915" || driver == "xe";
  const auto value = connector.ReadPropertyValue("max bpc");
  if (!m_linkDepth.managed)
    CLog::Log(LOGINFO, "Output depth: {} ({}): \"max bpc\" is left as the driver has it ({})",
              connector.GetName(), driver.empty() ? "unknown driver" : driver,
              value ? std::to_string(*value) : std::string("not readable"));
  else
    CLog::Log(LOGINFO,
              "Output depth: {} ({}): Kodi sets \"max bpc\" for what it shows: {}; {} at the "
              "depth the driver takes ({}); it has {} now",
              connector.GetName(), driver.empty() ? "unknown driver" : driver,
              m_linkAmdgpuDualMode
                  ? (m_linkDepth.deepAt8
                         ? "SDR at 8 bits through the passive dual-mode adaptor behind this "
                           "DisplayPort output, as Windows and Intel graphics send it there (a "
                           "picture of more than 8 bits dithered to 8 by the driver: \"Deep colour "
                           "through a passive DisplayPort adaptor\" is off)"
                     : m_linkDepth.sdrAt8
                         ? "SDR of 8 bits at 8 bits through the passive dual-mode adaptor behind "
                           "this DisplayPort output, as Windows and Intel graphics send it there"
                         : "SDR at the depth the driver takes (no passive dual-mode adaptor behind "
                           "this DisplayPort output now)")
              : m_linkDepth.sdrAt8 ? "SDR of 8 bits at 8 bits, as Windows sends it"
                                   : "SDR at the depth the driver takes (no HDMI link)",
              m_linkDepth.deepAt8 ? "HDR" : "HDR, and SDR of more than 8 bits,",
              m_linkDepth.maximum,
              value ? std::to_string(*value) : std::string("nothing readable"));
}

LinkContent CWinSystemGbm::CurrentLinkContent() const
{
  // (Hades: the HDR InfoFrame that says SDR is no HDR: SetSdrSignal())
  if (m_queuedHdrMetadata.value_or(0) != 0 && !SdrSignalQueued())
    return LinkContent::HDR;
  return OutputBufferDeep() ? LinkContent::SDR_DEEP : LinkContent::SDR;
}

bool CWinSystemGbm::SupportsHDRMoreBits() const
{
  return HDR_MORE_BITS::Supported();
}

bool CWinSystemGbm::SupportsHDRDeepColour() const
{
  return HDR_MORE_BITS::DeepColourSupported();
}

bool CWinSystemGbm::SupportsAviUnderscan() const
{
  return AVI_UNDERSCAN::Supported();
}

void CWinSystemGbm::ApplyHdrMoreBits()
{
  using namespace HDR_MORE_BITS;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !Supported())
    return;
  const std::string key = OutputModeKey();
  const auto cap = m_hdrMoreBitsCap.find(key);
  const Level wanted = Wanted(settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDRMOREBITS),
                              settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDRDEEPCOLOUR));
  const Level level = Allowed(wanted, cap != m_hdrMoreBitsCap.end()
                                          ? std::optional<Level>(cap->second)
                                          : std::nullopt);
  Apply(ParamsOf(level),
        level != wanted ? "in " + key + ", where the display did not lock onto more earlier in this "
                                        "session"
                        : std::string());
  m_hdrMoreBitsKey = key;
  m_hdrMoreBitsAsked = level;
}

void CWinSystemGbm::QueueLinkDepth(LinkContent content,
                                   bool setsHead,
                                   const char* with,
                                   bool transportEnds)
{
  // Hades: nvidia-modeset is told the settings before the mode set of an HDR video, as far as the
  // display took them in this mode (HdrMoreBits.h)
  if (content == LinkContent::HDR)
    ApplyHdrMoreBits();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  // Hades: the depth of the link that the user chose (OutputFormat.h): theirs, in the request that
  // sets
  // the head, instead of what is decided below
  if (connector && m_maxBitsChoice)
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    const auto limits = connector->GetRangePropertyLimits("max bpc");
    const uint64_t wanted = settings && limits
                                ? OUTPUT_FORMAT::BitsWanted(
                                      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMAXBPC),
                                      limits->first, limits->second)
                                : 0;
    if (wanted)
    {
      if (NativeDVOutputInUse() && !transportEnds)
        return;
      const bool firstCommit = std::exchange(m_linkNewOutput, false);
      const uint64_t current =
          drm->RequestValue(connector, "max bpc")
              .value_or(connector->GetPropertyValue("max bpc").value_or(m_linkDepth.maximum));
      const std::string key = OutputModeKey() + ":" + std::to_string(wanted);
      const auto step =
          OUTPUT_FORMAT::BitsFor(wanted, current, setsHead || firstCommit, m_bitsRefusedKey == key);
      if (step.maxBpc && drm->AddSoftProperty(connector, "max bpc", *step.maxBpc, current))
      {
        m_linkBpc = *step.maxBpc;
        m_bitsStagedKey = key;
        CLog::Log(
            LOGINFO,
            "Output depth: \"max bpc\" {} on {} by the setting (it had {}) {}; the kernel log "
            "says how the link goes",
            *step.maxBpc, connector->GetName(), current, with);
      }
      return;
    }
  }
  if (!connector || (!m_linkDepth.managed && !m_linkDepth.defaultsToMaximum))
    return;
  // (native Dolby Vision stages the depth of its transport with each frame, and puts back the one
  // it found: the renderer of its video that goes, SetHDR(nullptr), does not change it meanwhile)
  if (NativeDVOutputInUse() && !transportEnds)
    return;
  // (the first commit on an output sets its head again: the one at Kodi's start, or after a move)
  const bool firstCommit = std::exchange(m_linkNewOutput, false);
  setsHead = setsHead || firstCommit;
  // (a dual-mode DisplayPort connector of nvidia-drm is driven as HDMI or as DisplayPort by what is
  // plugged into it)
  if (m_hdrDepthChoice && connector->GetType() == "DP")
  {
    const auto dualMode = connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
                              ? connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
                              : std::nullopt;
    m_linkDepth.sdrAt8 = NVIDIA_DUAL_MODE::DrivenAsHdmi("DP", dualMode);
  }
  // (Hades: ... and one of amdgpu has a passive dual-mode adaptor behind it or not by what is
  // plugged into it)
  if (m_linkAmdgpuDualMode)
  {
    const bool before = m_linkDepth.sdrAt8;
    const bool deepBefore = m_linkDepth.deepAt8;
    m_linkDepth.sdrAt8 =
        PassiveAdaptorSdrAt8(true, connector->ReadPropertyValue(DV_DUAL_MODE::PROPERTY));
    m_linkDepth.deepAt8 = PassiveAdaptorDeepAt8(m_linkDepth.sdrAt8, PassiveDeepChosen());
    if (before != m_linkDepth.sdrAt8)
      CLog::Log(LOGINFO,
                "Output depth: {} now has {} passive dual-mode adaptor behind it: SDR of 8 bits "
                "goes out {}",
                connector->GetName(), m_linkDepth.sdrAt8 ? "a" : "no",
                m_linkDepth.sdrAt8 ? "at 8 bits" : "at the depth the driver takes");
    if (deepBefore != m_linkDepth.deepAt8)
      CLog::Log(LOGINFO,
                "Output depth: {}: SDR of more than 8 bits goes out {}",
                connector->GetName(),
                m_linkDepth.deepAt8
                    ? "at 8 bits through the passive dual-mode adaptor, dithered by the driver "
                      "(\"Deep colour through a passive DisplayPort adaptor\" is off)"
                    : "at the depth the driver takes");
  }
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const int hdrSetting = m_hdrDepthChoice && settings
                             ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRDEPTH)
                             : 0;
  const uint64_t current =
      drm->RequestValue(connector, "max bpc")
          .value_or(connector->GetPropertyValue("max bpc").value_or(m_linkDepth.maximum));
  // Hades: a mode whose deep colour above 340 MHz the display did not lock onto in this session goes
  // out at 8 bits (DeepColourLock.h)
  const bool deepCapped = m_deepCapped.count(OutputModeKey()) > 0;
  LinkDepthOutput linkDepth = m_linkDepth;
  if (deepCapped && content != LinkContent::DV && linkDepth.maximum > 8)
    linkDepth.maximum = 8;
  const LinkDepthStep step =
      LinkDepthFor(linkDepth, content, hdrSetting, current, setsHead, firstCommit);
  // (Hades, 2.0: a picture of more than 8 bits that the rule of the passive adaptor keeps at 8 bits,
  // said once while such pictures go out; the request that lowers the depth says it itself)
  if (content != LinkContent::SDR_DEEP || !linkDepth.deepAt8)
    m_linkPassiveDeepTold = false;
  else if (!step.maxBpc && !step.waits && LinkHeldAt8(current) &&
           !std::exchange(m_linkPassiveDeepTold, true))
    CLog::Log(LOGINFO,
              "Output depth: a picture of more than 8 bits stays at 8 bits on {} {}: it goes "
              "through the passive dual-mode adaptor behind this DisplayPort output, dithered by "
              "the driver (\"Deep colour through a passive DisplayPort adaptor\" is off); the "
              "kernel log says how the link goes",
              connector->GetName(), with);
  const char* const what = content == LinkContent::HDR  ? "HDR"
                           : content == LinkContent::DV ? "native Dolby Vision"
                                                        : "SDR";
  if (step.waits)
  {
    if (!std::exchange(m_linkWaitTold, true))
      CLog::Log(LOGINFO,
                "Output depth: {} would go out at 8 bits on {}; the link keeps its depth (\"max "
                "bpc\" {}) until the next change of mode or of the HDR signalling, so that this "
                "commit does not set the display up again",
                what, connector->GetName(), current);
    return;
  }
  bool heldAt8 = LinkHeldAt8(current);
  if (step.maxBpc)
  {
    if (!drm->AddProperty(connector, "max bpc", *step.maxBpc))
    {
      CLog::Log(LOGWARNING,
                "Output depth: \"max bpc\" {} could not be added to the request on {}: the link "
                "keeps its depth ({})",
                *step.maxBpc, connector->GetName(), current);
      return;
    }
    m_linkBpc = *step.maxBpc;
    m_linkWaitTold = false;
    heldAt8 = LinkHeldAt8(*step.maxBpc);
    if (step.raises)
      drm->AllowModeset();
    if (step.restores)
      CLog::Log(
          LOGWARNING,
          "Output depth: \"max bpc\" was {} on {} when Kodi took the output (the driver gives "
          "{}: a program that had the output before Kodi, such as a Wayland session, left it "
          "lower, which holds HDR at RGB of 8 bits): it is put back to {} with the first mode "
          "set",
          current, connector->GetName(), m_linkDepth.maximum, *step.maxBpc);
    else if (content == LinkContent::HDR && hdrSetting == 8)
      CLog::Log(LOGINFO, "HDR output: the link is held at 8 bits for HDR, as the setting \"HDR "
                         "output depth\" asks");
    else if (heldAt8)
      CLog::Log(LOGINFO,
                "Output depth: {} goes out at 8 bits on {} (\"max bpc\" 8, it had {}) {}: {}; the "
                "kernel log says how the link goes",
                what, connector->GetName(), current, with,
                content == LinkContent::DV
                    ? "the depth of the transport of native Dolby Vision, which sets it itself"
                : content == LinkContent::SDR_DEEP && linkDepth.deepAt8
                    ? "its picture has more than 8 bits per component and goes through the passive "
                      "dual-mode adaptor behind this DisplayPort output, dithered to 8 by the "
                      "driver (\"Deep colour through a passive DisplayPort adaptor\" is off)"
                    : "its picture has 8 bits per component, which go out as they are, as Windows "
                      "sends SDR");
    else
      CLog::Log(
          LOGINFO,
          "Output depth: {} goes out on {} at the depth the driver takes for the display and "
          "the mode (\"max bpc\" {}, it had {}) {}{}{}; the kernel log says how the link goes",
          what, connector->GetName(), *step.maxBpc, current, with,
          content == LinkContent::SDR_DEEP ? ": the picture has more than 8 bits per component"
                                           : "",
          step.raises ? ", which makes this commit a modeset" : "");
  }
  m_linkHeldForHdr = content == LinkContent::HDR && hdrSetting == 8 && heldAt8;

  // Hades: a link of deep colour above 340 MHz that goes out with a mode set: the display is looked
  // at a moment later (DeepColourLock.h, CWinSystemGbmGLESContext::LookForDeepLock())
  if (setsHead || step.raises)
  {
    const uint64_t bpc = step.maxBpc ? *step.maxBpc : current;
    const drmModeModeInfo* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
    m_deepLockArmed = DEEP_LOCK::Wanted(m_linkDepth.managed && m_linkDepth.sdrAt8,
                                        connector->SupportsProperty("NV_OUTPUT_BPC"), bpc,
                                        mode ? static_cast<int>(mode->clock) : 0, deepCapped);
    if (m_deepLockArmed)
    {
      m_deepLockAt = std::chrono::steady_clock::now();
      m_deepLockKey = OutputModeKey();
      m_deepLockBpc = bpc;
    }
    else if (deepCapped && content != LinkContent::DV && content != LinkContent::SDR)
      CLog::Log(LOGINFO,
                "Output depth: {} goes out at 8 bits on {} in {}: the display did not lock onto "
                "deep colour above 340 MHz in this mode earlier in this session (DeepColourLock.h)",
                what, connector->GetName(), OutputModeKey());
  }
}

void CWinSystemGbm::RequeueOutputProperties()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;

  if (m_queuedColorspace)
    drm->AddProperty(connector, "Colorspace", *m_queuedColorspace);
  if (m_queuedHdrMetadata)
  {
    drm->AddProperty(connector, "HDR_OUTPUT_METADATA", *m_queuedHdrMetadata);
    // (Hades: a change of it that waits is carried by this request now)
    CHDRSignal::Requeued(m_hdrBefore, drm->RequestGeneration());
  }
  // (Hades: ... and with HDR metadata, what SetHDR() takes away with them)
  if (m_queuedHdrMetadata && *m_queuedHdrMetadata)
    DropEndedStereoInfoFrame();
  // (Hades: ... and the depth of the link that Kodi asked for last, LinkDepth.h. Not while native
  // Dolby Vision has the output: its transport stages its own with each frame, and its end puts the
  // depth after it, QueueLinkDepth().)
  if (m_linkBpc && !NativeDVOutputInUse())
    drm->AddProperty(connector, "max bpc", *m_linkBpc);
  drm->AllowModeset();
}

CHDROutputRead::Eotf CWinSystemGbm::ReadOutputEotf()
{
  // (the layout that CHDROutputRead::Parse() reads, as the kernel has it)
  static_assert(sizeof(hdr_output_metadata) == CHDROutputRead::BLOB_SIZE);
  static_assert(offsetof(hdr_output_metadata, metadata_type) == CHDROutputRead::TYPE_OFFSET);
  static_assert(offsetof(hdr_output_metadata, hdmi_metadata_type1.eotf) ==
                CHDROutputRead::EOTF_OFFSET);
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return CHDROutputRead::Eotf::NO_PROPERTY;
  // (the value as the kernel took it with the last commit that it accepted: no call to the kernel)
  return ReadOutputEotfOf(connector->GetPropertyValue("HDR_OUTPUT_METADATA"));
}

CHDROutputRead::Eotf CWinSystemGbm::ReadOutputEotfOf(std::optional<uint64_t> id)
{
  const int fd = m_DRM ? m_DRM->GetFileDescriptor() : -1;
  return m_outputEotf.Get(
      id,
      [fd](uint64_t blobId)
      {
        std::unique_ptr<drmModePropertyBlobRes, decltype(&drmModeFreePropertyBlob)> blob(
            fd >= 0 ? drmModeGetPropertyBlob(fd, static_cast<uint32_t>(blobId)) : nullptr,
            &drmModeFreePropertyBlob);
        return blob ? CHDROutputRead::Parse(static_cast<const uint8_t*>(blob->data), blob->length)
                    : CHDROutputRead::Eotf::UNREADABLE;
      });
}

void CWinSystemGbm::SettleHDR()
{
  if (!m_hdrBefore)
    return;
#ifdef HAVE_DVBRIDGE
  // The commit of a held change of mode with the output of the video was refused, and the mode
  // goes out alone first (HeldModeChangeCommitted(): MODE_ALONE). The kernel has the HDR state
  // before the change then, but the change is not refused: OUTPUT_AFTER queues it again after the
  // mode. Settled now, the state would go back to the one before, and that is what OUTPUT_AFTER
  // queued again: the video went on without its HDR signalling while the log said it goes with
  // the next commit. It is settled once the request that carries it again is finished.
  if (m_modeAnnounce.Alone())
    return;
#endif
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;
  const auto* connector = drm->GetConnector();
  const KODI::UTILS::Eotf asked = m_eotf;
  // (Hades: what the request asked for, for CHDRSignal::EndRetry)
  const std::optional<uint64_t> askedValue = m_queuedHdrMetadata;
  const auto settled = CHDRSignal::Settle(
      m_eotf, m_hdrBlob, m_queuedHdrMetadata, m_hdrBefore, drm->RequestGeneration(),
      [this, connector]
      {
        const auto id = connector ? connector->ReadPropertyValue("HDR_OUTPUT_METADATA")
                                  : std::optional<uint64_t>{};
        // A rejected optional change can still flip its picture. If readback fails,
        // the property cache has the value of the request the driver actually took.
        if (!id && connector && m_frameLight.next)
          return connector->GetPropertyValue("HDR_OUTPUT_METADATA");
        // (Hades: where the kernel is asked, its blob is read too, once for
        // each id: what the labels of the output say, ReadOutputEotf())
        if (id)
          ReadOutputEotfOf(id);
        return id;
      });
  const bool lightOnly = m_frameLight.next != 0;
  if (settled != CHDRSignal::Settled::NOTHING && lightOnly)
  {
    if (m_frameLight.next == m_queuedHdrMetadata)
    {
      m_frameLight.id = m_frameLight.next;
      m_frameLight.sent = m_frameLight.pending;
      m_frameLight.refusalTold = false;
      m_masteringKept = false;
    }
    // (the light levels alone never set the output up again; a mastering display does, as before)
    else if (settled == CHDRSignal::Settled::REFUSED &&
             m_frameLight.pending.display != m_frameLight.sent.display)
      MasteringKept();
    m_frameLight.next = 0;
  }
  const auto name = [](KODI::UTILS::Eotf eotf)
  {
    return eotf == KODI::UTILS::Eotf::PQ    ? "PQ"
           : eotf == KODI::UTILS::Eotf::HLG ? "HLG"
                                            : "no HDR";
  };
  if (settled == CHDRSignal::Settled::REFUSED && lightOnly)
  {
    if (!std::exchange(m_frameLight.refusalTold, true))
      CLog::Log(LOGWARNING,
                "HDR: the driver kept MaxCLL {} and MaxFALL {} cd/m2. A change of the light "
                "levels alone will not force a modeset",
                m_frameLight.sent.cll, m_frameLight.sent.fall);
  }
  else if (settled == CHDRSignal::Settled::REFUSED)
    CLog::Log(LOGWARNING,
              "HDR output: the commit that carried the HDR signalling ({}) did not go out (the "
              "driver refused it): the output signals what it did before ({}), and so does the "
              "state of Kodi",
              name(asked), name(m_eotf));
  else if (settled == CHDRSignal::Settled::OTHER)
    CLog::Log(LOGWARNING,
              "HDR output: the connector has other HDR metadata than Kodi asked for ({}): the state "
              "of Kodi is what it has ({})",
              name(asked), name(m_eotf));
  // (Hades: the HDR InfoFrame that says SDR is gone for good once neither the request nor what
  // waits for it holds it: SetSdrSignal())
  CHDRSignal::SdrSignalSettled(m_sdrSignalId, m_hdrBefore.has_value(), m_queuedHdrMetadata);
  // Hades: the end of the HDR signalling, refused, is asked for again (AskHDREndAgain())
  switch (m_hdrEndRetry.Found(settled, askedValue, m_queuedHdrMetadata,
                              CHDRSignal::EndRetry::Clock::now()))
  {
    case CHDRSignal::EndRetry::Then::AGAIN:
      if (m_hdrEndRetry.Refusals() == 1)
        CLog::Log(LOGWARNING,
                  "HDR output: the end of the HDR signalling was refused, and the display still "
                  "signals HDR: it is asked for again with the next frames, then every {} s, {} "
                  "times in all (after a change of mode that waits, if one does)",
                  CModesetRetry::SPACING.count() / 1000, CModesetRetry::ATTEMPTS);
      break;
    case CHDRSignal::EndRetry::Then::GIVEN_UP:
      CLog::Log(LOGERROR,
                "HDR output: the end of the HDR signalling was refused {} times: given up, the "
                "display signals HDR until the next video or the next change of the output",
                m_hdrEndRetry.Refusals());
      break;
    case CHDRSignal::EndRetry::Then::TAKEN:
      if (m_hdrEndRetry.Refusals())
        CLog::Log(LOGINFO,
                  "HDR output: the end of the HDR signalling went out after {} refusal(s): the "
                  "display signals no HDR",
                  m_hdrEndRetry.Refusals());
      break;
    case CHDRSignal::EndRetry::Then::NOTHING:
      break;
  }
}

void CWinSystemGbm::AskHDREndAgain()
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_hdrEndRetry.AsksAgain(CHDRSignal::EndRetry::Clock::now(), NativeDVOutputInUse(),
                                       drm->IsActive(), drm->ModesetRetryPending()))
    return;
  CLog::Log(LOGINFO, "HDR output: the end of the HDR signalling is asked for again ({} refused)",
            m_hdrEndRetry.Refusals());
  // As at the end of a video: no HDR metadata, no HDR10+ InfoFrame, the depth of the link for the
  // GUI (SetHDR()), and the colorimetry that Kodi asked for last, which the refused request
  // carried too (RequeueOutputProperties(), with a modeset)
  m_hdrEndAgain = true;
  SetHDR(nullptr);
  m_hdrEndAgain = false;
  if (m_hdrBefore)
    RequeueOutputProperties();
  m_hdrEndRetry.AskedAgain(m_hdrBefore.has_value());
}

std::shared_ptr<const KODI::UTILS::CDisplayInfo> CWinSystemGbm::DisplayInfo() const
{
  std::unique_lock lock(m_infoLock);
  return m_info;
}

std::shared_ptr<const KODI::UTILS::CDisplayInfo> CWinSystemGbm::DVDisplayInfo() const
{
  std::shared_ptr<const UTILS::CDisplayInfo> info;
  {
    std::unique_lock lock(m_infoLock);
    info = m_dvInfo;
  }
  // Hades: a display whose Dolby Vision block is not known, while its user tries it and once they saw
  // Dolby Vision on it: as one that takes the Standard mode. (Every other display: the block alone is
  // asked, no setting is read. m_infoLock is not held while the setting is.)
  if (!info || !info->DolbyVisionUnknownVersion() || !TriedSettingOn(DV_TRIAL::Way::DISPLAY))
    return info;
  std::unique_lock lock(m_infoLock);
  if (m_dvTriedOf != info)
  {
    std::shared_ptr<UTILS::CDisplayInfo> tried = UTILS::CDisplayInfo::Create(info->Edid(), false);
    if (!tried)
      return info;
    tried->TakeDolbyVisionAsTried();
    m_dvTried = tried;
    m_dvTriedOf = info;
  }
  return m_dvTried;
}

unsigned int CWinSystemGbm::DVMenusHotplugs() const
{
  return m_displayWatch ? m_displayWatch->Hotplugs() : 0;
}

bool CWinSystemGbm::DVMenusDisplayLooked() const
{
  return (!m_displayWatch || m_displayWatch->Hotplugs() == m_lookHotplugs) && !m_displayGone &&
         !m_dvEdidUnread;
}

bool CWinSystemGbm::ModesLookDue() const
{
  // (as LookAtModes() finds a look due; RefreshModes() takes the count of the events that it looked for)
  return (m_displayWatch && m_displayWatch->Hotplugs() != m_modesHotplugs) || GoneLookDue();
}

bool CWinSystemGbm::DVMenusLookAtDisplay(int64_t settleMs, bool& another)
{
  another = false;
  if (!m_displayWatch || m_displayWatch->SinceHotplugMs() < settleMs)
    return false;
  std::unique_lock lock(m_displayLookLock);
  CheckDisplayChange(another);
  CLog::Log(LOGINFO,
            "DVBridge: the display was looked at again after a hot-plug event, for the menus in Dolby "
            "Vision{}",
            another ? ": it is connected again, or has another EDID" : "");
  return true;
}

bool CWinSystemGbm::SupportsDVMenusChoice() const
{
#ifdef HAVE_DVBRIDGE
  const auto info = DVDisplayInfo();
  const RESOLUTION_INFO& gui = CDisplaySettings::GetInstance().GetCurrentResolutionInfo();
  // (Hades: any display that takes Dolby Vision: the menus go out in the signal that a video would,
  // Standard, Low-Latency or the HDMI 1.4b signalling)
  return info && info->SupportsDolbyVision() && gui.iScreenWidth == 3840 &&
         gui.iScreenHeight == 2160;
#else
  return false;
#endif
}

bool CWinSystemGbm::TakesDVTiming(const RESOLUTION_INFO& res) const
{
  // (nvidia-drm takes a mode without a CTA VIC, and says VIC 0 in the AVI InfoFrame)
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const int index = res.strId.empty() ? -1 : std::atoi(res.strId.c_str());
  return !connector || !connector->SupportsProperty("DVBRIDGE_DV_STANDARD_LAB") || index < 0 ||
         index >= connector->GetModesCount() ||
         CTA_TIMING::HasTunnelVic(*connector->GetModeForIndex(index));
}

bool CWinSystemGbm::SupportsDVDisplay() const
{
#ifdef HAVE_DVBRIDGE
  const auto info = DVDisplayInfo();
  return info && info->SupportsDolbyVision();
#else
  return false;
#endif
}

bool CWinSystemGbm::SupportsDVHdmi14bChoice() const
{
#ifdef HAVE_DVBRIDGE
  return DV_DISPLAY::OffersHdmi14b(DVDisplayInfo().get());
#else
  return false;
#endif
}

bool CWinSystemGbm::IsHDRDisplay()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;

  const auto info = DisplayInfo();
  return connector->SupportsProperty("HDR_OUTPUT_METADATA") && info &&
         info->SupportsHDRStaticMetadataType1();
}

CHDRCapabilities CWinSystemGbm::GetDisplayHDRCapabilities() const
{
  const auto info = DisplayInfo();
  if (!info)
    return {};

  CHDRCapabilities caps;

  if (info->SupportsEOTF(UTILS::Eotf::PQ))
    caps.SetHDR10();

  if (info->SupportsEOTF(UTILS::Eotf::HLG))
    caps.SetHLG();

  // Hades: HDR10+ where its dynamic metadata goes out with each frame (SetHDR10Plus())
  CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (info->SupportsHDR10Plus() && connector && HDR10PlusSends(*connector))
    caps.SetHDR10Plus();

#ifdef HAVE_DVBRIDGE
  // Dolby Vision is reported (System.SupportedHDRTypes, which add-ons may use to choose streams)
  // where the display is sent Dolby Vision: where native output can be had with the settings as
  // they are, not for any Dolby Vision block. Elsewhere a Dolby Vision stream is rebuilt and sent
  // as HDR10, or mapped to SDR (profile 5), or plays by its base layer, the version made for
  // displays without Dolby Vision: an add-on that is told so can pick that version, or an HDR10
  // stream, for it. (Hades: also not where a refresh rate that is not adjusted to the video keeps
  // every video from a transport mode, NativeDVOutputReachable(); before, it was reported there.)
  // (Hades: still reported after a video whose native output failed: that is no property of the
  // display, and the next video tries it again; it was left out until then.)
  if (NativeDVOutputReachable())
    caps.SetDolbyVision();
#else
  if (info->SupportsDolbyVision())
    caps.SetDolbyVision();
#endif

  return caps;
}
