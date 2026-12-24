/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SettingConditions.h"

#include "GUIPassword.h"
#include "LockMode.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonType.h"
#include "application/AppParams.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESettings.h"
#include "cores/AudioEngine/Utils/GpuClockHold.h"
#if defined(HAS_WEB_SERVER)
#include "network/WebServer.h"
#endif
#include "peripherals/Peripherals.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingAddon.h"
#include "settings/SettingsComponent.h"
#include "utils/FontUtils.h"
#include "utils/StringUtils.h"
#include "view/ViewStateSettings.h"
#include "windowing/MonitorChoice.h"
#include "windowing/WinSystem.h"

#if defined(TARGET_LINUX)
#include "platform/linux/HadesFirmwareBoot.h"
#endif

namespace
{
bool AddonHasSettings(const std::string& condition,
                      const std::string& value,
                      const SettingConstPtr& setting)
{
  if (!setting)
    return false;

  std::shared_ptr<const CSettingAddon> settingAddon = std::dynamic_pointer_cast<const CSettingAddon>(setting);
  if (!settingAddon)
    return false;

  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(settingAddon->GetValue(), addon,
                                              settingAddon->GetAddonType(),
                                              ADDON::OnlyEnabled::CHOICE_YES) ||
      !addon)
    return false;

  if (addon->Type() == ADDON::AddonType::SKIN)
    return ((ADDON::CSkinInfo*)addon.get())->HasSkinFile("SkinSettings.xml");

  return addon->CanHaveAddonOrInstanceSettings();
}

bool CheckMasterLock(const std::string& /*condition*/,
                     const std::string& value,
                     const SettingConstPtr& /*setting*/)
{
  return g_passwordManager.IsMasterLockUnlocked(StringUtils::EqualsNoCase(value, "true"));
}

bool HasPeripherals(const std::string& /*condition*/,
                    const std::string& /*value*/,
                    const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetPeripherals().GetNumberOfPeripherals() > 0;
}

bool HasPeripheralLibraries(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetAddonMgr().HasInstalledAddons(ADDON::AddonType::PERIPHERALDLL);
}

bool HasRumbleFeature(const std::string& /*condition*/,
                      const std::string& /*value*/,
                      const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetPeripherals().SupportsFeature(PERIPHERALS::FEATURE_RUMBLE);
}

bool HasRumbleController(const std::string& /*condition*/,
                         const std::string& /*value*/,
                         const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetPeripherals().HasPeripheralWithFeature(PERIPHERALS::FEATURE_RUMBLE);
}

bool HasPowerOffFeature(const std::string& /*condition*/,
                        const std::string& /*value*/,
                        const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetPeripherals().SupportsFeature(PERIPHERALS::FEATURE_POWER_OFF);
}

bool HasSystemSdrPeakLuminance(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetWinSystem()->HasSystemSdrPeakLuminance();
}

bool HasMultipleMonitors(const std::string& /*condition*/,
                         const std::string& /*value*/,
                         const SettingConstPtr& setting)
{
  CWinSystemBase* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return false;
  const size_t physical = winSystem->GetPhysicalOutputCount();
  if (physical > 1)
    return true;
  // Hades: ... or the setting (videoscreen.monitor, which the condition names) names a monitor that
  // is not connected: Default can be chosen again (MonitorChoice.h)
  const auto monitor = std::dynamic_pointer_cast<const CSettingString>(setting);
  return monitor && KODI::WINDOWING::MonitorChoiceOpen(physical, monitor->GetValue(),
                                                       winSystem->GetConnectedOutputs());
}

bool SupportsVideoSuperResolution(const std::string& /*condition*/,
                                  const std::string& /*value*/,
                                  const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetWinSystem()->SupportsVideoSuperResolution();
}

bool SupportsDolbyVision(const std::string& /*condition*/,
                         const std::string& /*value*/,
                         const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetWinSystem()->GetDisplayHDRCapabilities().SupportsDolbyVision();
}

bool SupportsScreenMove(const std::string& /*condition*/,
                        const std::string& /*value*/,
                        const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetWinSystem()->SupportsScreenMove();
}

bool IsHDRDisplay(const std::string& /*condition*/,
                  const std::string& /*value*/,
                  const SettingConstPtr& /*setting*/)
{
  return CServiceBroker::GetWinSystem()->IsHDRDisplay();
}

bool SupportsFloatOutput(const std::string& /*condition*/,
                         const std::string& /*value*/,
                         const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsFloatOutput();
}

// Hades: the setting of HDR where RGB would be 8 bits, where the driver of the output takes it
bool SupportsHDRYCbCr420Choice(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHDRYCbCr420Choice();
}

// Hades: the settings of the colour format and the bits of the link, where the output has them
bool SupportsOutputFormatChoice(const std::string& /*condition*/,
                                const std::string& /*value*/,
                                const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsOutputFormatChoice();
}

bool SupportsHdrRangeChoice(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHdrRangeChoice();
}

bool SupportsMaxBitsChoice(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsMaxBitsChoice();
}

// Hades (2.0): "Deep colour through a passive DisplayPort adaptor", where an output of amdgpu says
// whether a passive dual-mode adaptor is behind it
bool SupportsPassiveDeepChoice(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsPassiveDeepChoice();
}

// Hades: "Video at its own rate with VRR", where the output offers VRR
bool SupportsVrrVideoChoice(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsVrrVideoChoice();
}

bool SupportsAmdHdr10PlusVrr(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsAmdHdr10PlusVrr();
}

bool SupportsHdr10PlusDpChoice(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHdr10PlusDpChoice();
}

// Hades: Dolby Vision tried on the display, where its Dolby Vision block is of a version not known
bool SupportsDVTryDisplayChoice(const std::string& /*condition*/,
                                const std::string& /*value*/,
                                const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDVTryDisplayChoice();
}

// Hades: the setting of HDMI VRR in Kodi's mode sets, where the connector has NV_HDMI_VRR_OFF
bool SupportsHdmiVrrChoice(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHdmiVrrChoice();
}

// Hades: the setting of the content type of the AVI InfoFrame, where the output has the property
bool SupportsContentTypeChoice(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsContentTypeChoice();
}

// Hades: the setting of HDR over the tunnel as YCbCr 4:2:2 at 12 bits, where the output has it
bool SupportsHdr10TunnelChoice(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHdr10TunnelChoice();
}

// Hades (2.0): the setting of HDR as RGB at 12 bits, where the output may have it (DeepRgb.h)
bool SupportsDeepRgbChoice(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDeepRgbChoice();
}

// Hades: the setting of Dolby Vision through the converter of the board, where the output has one
bool SupportsDVConverterChoice(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDVConverterChoice();
}

// Hades: the settings of the kernel options of the boot menus, where the connector of the output
// names them (HADES_BOOT_OPTION: windowing/gbm/drm/BootOption.h)
bool OffersBootOptionHdrGmp(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->OffersBootOption("videoscreen.hadeshdrgmp");
}

bool OffersBootOptionDVDce(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->OffersBootOption("videoscreen.hadesdvdce");
}

bool OffersBootOptionPconAudio(const std::string& /*condition*/,
                               const std::string& /*value*/,
                               const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->OffersBootOption("audiooutput.hadespconaudio");
}

// Hades: the setting of the HDMI 1.4b Dolby Vision signalling, where the display asks for it
bool SupportsDVHdmi14bChoice(const std::string& /*condition*/,
                             const std::string& /*value*/,
                             const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDVHdmi14bChoice();
}

// Hades: Windows or another system that the next start of this PC can be set to
bool HasOtherSystem(const std::string& /*condition*/,
                    const std::string& /*value*/,
                    const SettingConstPtr& /*setting*/)
{
#if defined(TARGET_LINUX)
  return KODI::PLATFORM::LINUX::HADESBOOT::CanRebootToWindows() ||
         !KODI::PLATFORM::LINUX::HADESBOOT::OtherSystems().empty();
#else
  return false;
#endif
}

// Hades: the Expert level of the settings, where the settings for a display with Dolby Vision or HDR
// are shown also while the display has none (another display may have it, or this one may not have
// answered when Kodi started)
bool IsSettingLevelExpert(const std::string& /*condition*/,
                          const std::string& /*value*/,
                          const SettingConstPtr& /*setting*/)
{
  return CViewStateSettings::GetInstance().GetSettingLevel() >= SettingLevel::Expert;
}

// Hades: the settings about what is sent to a display that takes Dolby Vision, where the display
// declares it
bool SupportsDVDisplay(const std::string& /*condition*/,
                       const std::string& /*value*/,
                       const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDVDisplay();
}

// Hades: the setting of Dolby Vision for the menus, where the display takes Dolby Vision Standard and the GUI
// is at 3840x2160
bool SupportsDVMenusChoice(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsDVMenusChoice();
}

// Hades: the setting of the depth of HDR on the link, where the output has the choice
bool SupportsHDRDepthChoice(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHDRDepthChoice();
}

// Hades: HDR at more than 8 bits where the graphics send RGB at 8 bits at most (HdrMoreBits.h)
bool SupportsHDRMoreBits(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHDRMoreBits();
}

// Hades: ... and RGB at 12 bits first, where the driver has it (HdrMoreBits.h)
bool SupportsHDRDeepColour(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsHDRDeepColour();
}

// Hades: "underscanned" in the AVI InfoFrame of every picture, where the driver has it
// (windowing/gbm/AviUnderscan.h)
bool SupportsAviUnderscan(const std::string& /*condition*/,
                          const std::string& /*value*/,
                          const SettingConstPtr& /*setting*/)
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->SupportsAviUnderscan();
}

// Hades: an NVIDIA graphics card that the driver "nvidia" runs, for "Keep the graphics card at full
// speed while HD audio plays through" (GpuClockHold.h)
bool SupportsGpuClockHold(const std::string& /*condition*/,
                          const std::string& /*value*/,
                          const SettingConstPtr& /*setting*/)
{
  return AE::GPUHOLD::NvidiaGpuPresent(std::string());
}

bool IsMasterUser(const std::string& /*condition*/,
                  const std::string& /*value*/,
                  const SettingConstPtr& /*setting*/)
{
  return g_passwordManager.bMasterUser;
}

bool HasSubtitlesFontExtensions(const std::string& /*condition*/,
                                const std::string& /*value*/,
                                const SettingConstPtr& setting)
{
  const auto settingStr = std::dynamic_pointer_cast<const CSettingString>(setting);
  if (!settingStr)
    return false;

  return KODI::UTILS::FONT::IsSupportedFontExtension(settingStr->GetValue());
}

bool ProfileCanWriteDatabase(const std::string& /*condition*/,
                             const std::string& /*value*/,
                             const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().canWriteDatabases();
}

bool ProfileCanWriteSources(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().canWriteSources();
}

bool ProfileHasAddons(const std::string& /*condition*/,
                      const std::string& /*value*/,
                      const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().hasAddons();
}

bool ProfileHasDatabase(const std::string& /*condition*/,
                        const std::string& /*value*/,
                        const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().hasDatabases();
}

bool ProfileHasSources(const std::string& /*condition*/,
                       const std::string& /*value*/,
                       const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().hasSources();
}

bool ProfileHasAddonManagerLocked(const std::string& /*condition*/,
                                  const std::string& /*value*/,
                                  const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().addonmanagerLocked();
}

bool ProfileHasFilesLocked(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().filesLocked();
}

bool ProfileHasMusicLocked(const std::string& /*condition*/,
                           const std::string& /*value*/,
                           const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().musicLocked();
}

bool ProfileHasPicturesLocked(const std::string& /*condition*/,
                              const std::string& /*value*/,
                              const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().picturesLocked();
}

bool ProfileHasProgramsLocked(const std::string& /*condition*/,
                              const std::string& /*value*/,
                              const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().programsLocked();
}

bool ProfileHasSettingsLocked(const std::string& /*condition*/,
                              const std::string& value,
                              const SettingConstPtr& /*setting*/)
{
  SettingsLock slValue = SettingsLock::ALL;
  if (StringUtils::EqualsNoCase(value, "none"))
    slValue = SettingsLock::NONE;
  else if (StringUtils::EqualsNoCase(value, "standard"))
    slValue = SettingsLock::STANDARD;
  else if (StringUtils::EqualsNoCase(value, "advanced"))
    slValue = SettingsLock::ADVANCED;
  else if (StringUtils::EqualsNoCase(value, "expert"))
    slValue = SettingsLock::EXPERT;
  return slValue <= CSettingConditions::GetCurrentProfile().settingsLockLevel();
}

bool ProfileHasVideosLocked(const std::string& /*condition*/,
                            const std::string& /*value*/,
                            const SettingConstPtr& /*setting*/)
{
  return CSettingConditions::GetCurrentProfile().videoLocked();
}

bool ProfileLockMode(const std::string& /*condition*/,
                     const std::string& value,
                     const SettingConstPtr& /*setting*/)
{
  char* tmp = nullptr;
  const auto lockMode = static_cast<LockMode>(std::strtol(value.c_str(), &tmp, 0));
  if (tmp && *tmp != '\0')
    return false;

  return CSettingConditions::GetCurrentProfile().getLockMode() == lockMode;
}

bool GreaterThan(const std::string& /*condition*/,
                 const std::string& value,
                 const SettingConstPtr& setting)
{
  if (!setting)
    return false;

  std::shared_ptr<const CSettingInt> settingInt = std::dynamic_pointer_cast<const CSettingInt>(setting);
  if (!settingInt)
    return false;

  char* tmp = nullptr;

  int lhs = settingInt->GetValue();
  int rhs =
      StringUtils::IsInteger(value) ? static_cast<int>(std::strtol(value.c_str(), &tmp, 0)) : 0;

  return lhs > rhs;
}

bool GreaterThanOrEqual(const std::string& /*condition*/,
                        const std::string& value,
                        const SettingConstPtr& setting)
{
  if (!setting)
    return false;

  std::shared_ptr<const CSettingInt> settingInt = std::dynamic_pointer_cast<const CSettingInt>(setting);
  if (!settingInt)
    return false;

  char* tmp = nullptr;

  int lhs = settingInt->GetValue();
  int rhs =
      StringUtils::IsInteger(value) ? static_cast<int>(std::strtol(value.c_str(), &tmp, 0)) : 0;

  return lhs >= rhs;
}

bool LessThan(const std::string& /*condition*/,
              const std::string& value,
              const SettingConstPtr& setting)
{
  if (!setting)
    return false;

  std::shared_ptr<const CSettingInt> settingInt = std::dynamic_pointer_cast<const CSettingInt>(setting);
  if (!settingInt)
    return false;

  char* tmp = nullptr;

  int lhs = settingInt->GetValue();
  int rhs =
      StringUtils::IsInteger(value) ? static_cast<int>(std::strtol(value.c_str(), &tmp, 0)) : 0;

  return lhs < rhs;
}

bool LessThanOrEqual(const std::string& /*condition*/,
                     const std::string& value,
                     const SettingConstPtr& setting)
{
  if (!setting)
    return false;

  std::shared_ptr<const CSettingInt> settingInt = std::dynamic_pointer_cast<const CSettingInt>(setting);
  if (!settingInt)
    return false;

  char* tmp = nullptr;

  int lhs = settingInt->GetValue();
  int rhs =
      StringUtils::IsInteger(value) ? static_cast<int>(std::strtol(value.c_str(), &tmp, 0)) : 0;

  return lhs <= rhs;
}
}; // anonymous namespace

const CProfileManager* CSettingConditions::m_profileManager = nullptr;
CSettingConditions::SimpleConditions CSettingConditions::m_simpleConditions;
CSettingConditions::ComplexConditions CSettingConditions::m_complexConditions;

void CSettingConditions::Initialize()
{
  if (!m_simpleConditions.empty())
    return;

  // add simple conditions
  m_simpleConditions.emplace("true");
#ifdef HAS_UPNP
  m_simpleConditions.emplace("has_upnp");
#endif
#ifdef HAS_AIRPLAY
  m_simpleConditions.emplace("has_airplay");
#endif
#ifdef HAVE_X11
  m_simpleConditions.emplace("have_x11");
#endif
#ifdef HAVE_WAYLAND
  m_simpleConditions.emplace("have_wayland");
#endif
#ifdef HAVE_GBM
  m_simpleConditions.emplace("have_gbm");
#endif
#ifdef HAS_GL
  m_simpleConditions.emplace("has_gl");
#endif
#ifdef HAS_GLES
  m_simpleConditions.emplace("has_gles");
#endif
#if HAS_GLES >= 2
  m_simpleConditions.emplace("has_glesv2");
#endif
#ifdef HAS_TIME_SERVER
  m_simpleConditions.emplace("has_time_server");
#endif
#ifdef HAS_WEB_SERVER
  m_simpleConditions.emplace("has_web_server");
#endif
#ifdef HAVE_DVBRIDGE
  // Hades: the page in a phone's browser (CHadesWeb) comes with the build that has the bridge
  m_simpleConditions.emplace("has_hades_web");
#endif
#ifdef HAS_FILESYSTEM_SMB
  m_simpleConditions.emplace("has_filesystem_smb");
#endif
#ifdef HAS_FILESYSTEM_NFS
  m_simpleConditions.emplace("has_filesystem_nfs");
#endif
#ifdef HAS_ZEROCONF
  m_simpleConditions.emplace("has_zeroconf");
#endif
#ifdef HAVE_LIBVA
  m_simpleConditions.emplace("have_libva");
#endif
#ifdef HAVE_LIBVDPAU
  m_simpleConditions.emplace("have_libvdpau");
#endif
#ifdef TARGET_ANDROID
  m_simpleConditions.emplace("has_mediacodec");
#endif
#ifdef TARGET_DARWIN
  m_simpleConditions.emplace("HasVTB");
#endif
#ifdef TARGET_DARWIN_OSX
  m_simpleConditions.emplace("have_osx");
#endif
#ifdef TARGET_DARWIN_IOS
  m_simpleConditions.emplace("have_ios");
#endif
#ifdef TARGET_DARWIN_TVOS
  m_simpleConditions.emplace("have_tvos");
#endif
#if defined(TARGET_WINDOWS)
  m_simpleConditions.emplace("has_dx");
  m_simpleConditions.emplace("hasdxva2");
#endif
#ifdef TARGET_WINDOWS_STORE
  m_simpleConditions.emplace("has_uwp");
#endif
#if defined(TARGET_WEBOS)
  m_simpleConditions.emplace("have_webos");
#endif

#ifdef HAVE_LCMS2
  m_simpleConditions.emplace("have_lcms2");
#endif

#ifdef TARGET_ANDROID
  m_simpleConditions.emplace("isstandalone");
#else
  if (CServiceBroker::GetAppParams()->IsStandAlone())
    m_simpleConditions.emplace("isstandalone");
#endif

  m_simpleConditions.emplace("has_ae_quality_levels");

#ifdef HAS_WEB_SERVER
  if (CWebServer::WebServerSupportsSSL())
    m_simpleConditions.emplace("webserver_has_ssl");
#endif

#ifdef HAVE_LIBBLURAY
  m_simpleConditions.emplace("have_libbluray");
#endif

#ifdef HAS_CDDA_RIPPER
  m_simpleConditions.emplace("has_cdda_ripper");
#endif

#ifdef HAS_OPTICAL_DRIVE
  m_simpleConditions.emplace("has_optical_drive");
#endif

  // add complex conditions

  m_complexConditions.try_emplace("addonhassettings", AddonHasSettings);
  m_complexConditions.try_emplace("checkmasterlock", CheckMasterLock);
  m_complexConditions.try_emplace("hasperipherals", HasPeripherals);
  m_complexConditions.try_emplace("hasperipherallibraries", HasPeripheralLibraries);
  m_complexConditions.try_emplace("hasrumblefeature", HasRumbleFeature);
  m_complexConditions.try_emplace("hasrumblecontroller", HasRumbleController);
  m_complexConditions.try_emplace("haspowerofffeature", HasPowerOffFeature);
  m_complexConditions.try_emplace("hassystemsdrpeakluminance", HasSystemSdrPeakLuminance);
  m_complexConditions.try_emplace("hasmultiplemonitors", HasMultipleMonitors);
  m_complexConditions.try_emplace("supportsscreenmove", SupportsScreenMove);
  m_complexConditions.try_emplace("supportsvideosuperresolution", SupportsVideoSuperResolution);
  m_complexConditions.try_emplace("supportsdolbyvision", SupportsDolbyVision);
  m_complexConditions.try_emplace("ishdrdisplay", IsHDRDisplay);
  m_complexConditions.try_emplace("supportsfloatoutput", SupportsFloatOutput);
  m_complexConditions.try_emplace("supportshdrycbcr420", SupportsHDRYCbCr420Choice);
  m_complexConditions.try_emplace("supportshdrdepthchoice", SupportsHDRDepthChoice);
  m_complexConditions.try_emplace("supportshdrmorebits", SupportsHDRMoreBits);
  m_complexConditions.try_emplace("supportshdrdeepcolour", SupportsHDRDeepColour);
  m_complexConditions.try_emplace("supportsaviunderscan", SupportsAviUnderscan);
  m_complexConditions.try_emplace("supportsgpuclockhold", SupportsGpuClockHold);
  m_complexConditions.try_emplace("supportsdvhdmi14b", SupportsDVHdmi14bChoice);
  m_complexConditions.try_emplace("supportsdvconverter", SupportsDVConverterChoice);
  m_complexConditions.try_emplace("offershdrgmp", OffersBootOptionHdrGmp);
  m_complexConditions.try_emplace("offersdvdce", OffersBootOptionDVDce);
  m_complexConditions.try_emplace("offerspconaudio", OffersBootOptionPconAudio);
  m_complexConditions.try_emplace("supportsoutputformat", SupportsOutputFormatChoice);
  m_complexConditions.try_emplace("supportshdrrange", SupportsHdrRangeChoice);
  m_complexConditions.try_emplace("supportshdr10tunnel", SupportsHdr10TunnelChoice);
  m_complexConditions.try_emplace("supportsdeeprgb", SupportsDeepRgbChoice);
  m_complexConditions.try_emplace("supportsmaxbits", SupportsMaxBitsChoice);
  m_complexConditions.try_emplace("supportspassivedeep", SupportsPassiveDeepChoice);
  m_complexConditions.try_emplace("supportshdmivrroff", SupportsHdmiVrrChoice);
  m_complexConditions.try_emplace("supportscontenttype", SupportsContentTypeChoice);
  m_complexConditions.try_emplace("supportsvrrvideo", SupportsVrrVideoChoice);
  m_complexConditions.try_emplace("supportsamdhdr10plusvrr", SupportsAmdHdr10PlusVrr);
  m_complexConditions.try_emplace("supportshdr10plusdp", SupportsHdr10PlusDpChoice);
  m_complexConditions.try_emplace("supportsdvtrydisplay", SupportsDVTryDisplayChoice);
  m_complexConditions.try_emplace("supportsdvmenus", SupportsDVMenusChoice);
  m_complexConditions.try_emplace("supportsdv", SupportsDVDisplay);
  m_complexConditions.try_emplace("hadesexpertlevel", IsSettingLevelExpert);
  m_complexConditions.try_emplace("hadeshasothersystem", HasOtherSystem);
  m_complexConditions.try_emplace("ismasteruser", IsMasterUser);
  m_complexConditions.try_emplace("hassubtitlesfontextensions", HasSubtitlesFontExtensions);
  m_complexConditions.try_emplace("profilecanwritedatabase", ProfileCanWriteDatabase);
  m_complexConditions.try_emplace("profilecanwritesources", ProfileCanWriteSources);
  m_complexConditions.try_emplace("profilehasaddons", ProfileHasAddons);
  m_complexConditions.try_emplace("profilehasdatabase", ProfileHasDatabase);
  m_complexConditions.try_emplace("profilehassources", ProfileHasSources);
  m_complexConditions.try_emplace("profilehasaddonmanagerlocked", ProfileHasAddonManagerLocked);
  m_complexConditions.try_emplace("profilehasfileslocked", ProfileHasFilesLocked);
  m_complexConditions.try_emplace("profilehasmusiclocked", ProfileHasMusicLocked);
  m_complexConditions.try_emplace("profilehaspictureslocked", ProfileHasPicturesLocked);
  m_complexConditions.try_emplace("profilehasprogramslocked", ProfileHasProgramsLocked);
  m_complexConditions.try_emplace("profilehassettingslocked", ProfileHasSettingsLocked);
  m_complexConditions.try_emplace("profilehasvideoslocked", ProfileHasVideosLocked);
  m_complexConditions.try_emplace("profilelockmode", ProfileLockMode);
  m_complexConditions.try_emplace("aesettingvisible",
                                  ActiveAE::CActiveAESettings::IsSettingVisible);
  m_complexConditions.try_emplace("gt", GreaterThan);
  m_complexConditions.try_emplace("gte", GreaterThanOrEqual);
  m_complexConditions.try_emplace("lt", LessThan);
  m_complexConditions.try_emplace("lte", LessThanOrEqual);
}

void CSettingConditions::Deinitialize()
{
  m_profileManager = nullptr;
}

const CProfile& CSettingConditions::GetCurrentProfile()
{
  if (!m_profileManager)
    m_profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager().get();

  if (m_profileManager)
    return m_profileManager->GetCurrentProfile();

  static CProfile emptyProfile;
  return emptyProfile;
}

bool CSettingConditions::Check(const std::string& condition,
                               const std::string& value /* = "" */,
                               const SettingConstPtr& setting /* = nullptr */)
{
  if (m_simpleConditions.contains(condition))
    return true;

  const auto itCondition = m_complexConditions.find(condition);
  if (itCondition != m_complexConditions.end())
    return itCondition->second(condition, value, setting);

  return Check(condition);
}
