/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogVideoSettings.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/StereoPictureDepth.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoOutputChoice.h"
#include "guilib/StereoscopicsManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "network/ProjectorControl.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/lib/SettingsManager.h"
#include "utils/Screenshot.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoStreamSelect.h"
#include "video/ViewModeSettings.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerChoice.h"
#include "dialogs/GUIDialogHadesCompare.h"
#include "dialogs/GUIDialogHadesPicture.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindow.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/PictureDefaultsSetting.h"
#endif

#include <algorithm>
#include <utility>

#define SETTING_VIDEO_VIEW_MODE           "video.viewmode"
#define SETTING_VIDEO_ZOOM                "video.zoom"
#define SETTING_VIDEO_PIXEL_RATIO         "video.pixelratio"
#define SETTING_VIDEO_BRIGHTNESS          "video.brightness"
#define SETTING_VIDEO_CONTRAST            "video.contrast"
#define SETTING_VIDEO_GAMMA               "video.gamma"
#define SETTING_VIDEO_NONLIN_STRETCH      "video.nonlinearstretch"
#define SETTING_VIDEO_POSTPROCESS         "video.postprocess"
#define SETTING_VIDEO_VERTICAL_SHIFT      "video.verticalshift"
#define SETTING_VIDEO_TONEMAP_METHOD      "video.tonemapmethod"
#define SETTING_VIDEO_TONEMAP_PARAM       "video.tonemapparam"
#define SETTING_VIDEO_ORIENTATION         "video.orientation"

#define SETTING_VIDEO_VDPAU_NOISE         "vdpau.noise"
#define SETTING_VIDEO_VDPAU_SHARPNESS     "vdpau.sharpness"

#define SETTING_VIDEO_INTERLACEMETHOD     "video.interlacemethod"
#define SETTING_VIDEO_SCALINGMETHOD       "video.scalingmethod"

#define SETTING_VIDEO_STEREOSCOPICMODE    "video.stereoscopicmode"
#define SETTING_VIDEO_STEREOSCOPICINVERT  "video.stereoscopicinvert"
#define SETTING_VIDEO_HADES_SWAP_EYES     "video.hadesswapeyes"
#define SETTING_VIDEO_HADES_3D_DEPTH      "video.hades3ddepth"
#define SETTING_VIDEO_HADES_3D_BRIGHTER   "video.hades3dbrighter"

#define SETTING_VIDEO_MAKE_DEFAULT        "video.save"
#define SETTING_VIDEO_CALIBRATION         "video.calibration"
// Hades: saves the frame of the video alone (CScreenShot::TakeVideoFrame())
#define SETTING_VIDEO_HADES_SAVE_FRAME    "video.hadessaveframe"
// Hades: the signal sent to the display again (CWinSystemBase::ResendSignal(), as the action resendsignal)
#define SETTING_VIDEO_HADES_RESEND_SIGNAL "video.hadesresendsignal"
// Hades: opens the projector's own controls (CGUIDialogHadesProjector), where there is one
#define SETTING_VIDEO_HADES_PROJECTOR     "video.hadesprojector"
#define SETTING_VIDEO_STREAM              "video.stream"

#ifdef HAVE_DVBRIDGE
// Hades: the output of the Dolby Vision video that plays, for that video only (DVBRIDGE::OutputChoice)
#define SETTING_VIDEO_HADES_DV_OUTPUT     "video.hadesdvoutput"
// Hades: the picture profile of the video that plays (settings/HadesProfilesKodi.h)
#define SETTING_VIDEO_HADES_PICTURE_PROFILE "video.hadespictureprofile"
#define SETTING_VIDEO_HADES_FOLDER_PROFILE "video.hadesfolderprofile"
// Hades: two of the picture profiles, one and then the other over the video (dialogs/GUIDialogHadesCompare.h)
#define SETTING_VIDEO_HADES_COMPARE_PROFILES "video.hadescompareprofiles"
// Hades (3.0): the picture by hand (CGUIDialogHadesPicture)
#define SETTING_VIDEO_HADES_FILM "video.hadesfilm"
#define SETTING_VIDEO_HADES_DISPLAY "video.hadesdisplay"
#define SETTING_VIDEO_HADES_SCREEN "video.hadesscreen"
#endif

CGUIDialogVideoSettings::CGUIDialogVideoSettings()
    : CGUIDialogSettingsManualBase(WINDOW_DIALOG_VIDEO_OSD_SETTINGS, "DialogSettings.xml")
{ }

CGUIDialogVideoSettings::~CGUIDialogVideoSettings() = default;

void CGUIDialogVideoSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == NULL)
    return;

  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  const std::string &settingId = setting->GetId();
  if (settingId == SETTING_VIDEO_INTERLACEMETHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_InterlaceMethod = static_cast<EINTERLACEMETHOD>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_SCALINGMETHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_ScalingMethod = static_cast<ESCALINGMETHOD>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STREAM)
  {
    m_videoStream = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    // only change the video stream if a different one has been asked for
    if (appPlayer->GetVideoStream() != m_videoStream)
    {
      appPlayer->SetVideoStream(m_videoStream); // Set the video stream to the one selected
    }
  }
#ifdef HAVE_DVBRIDGE
  else if (settingId == SETTING_VIDEO_HADES_DV_OUTPUT)
  {
    const int value = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (value != m_dvOutput)
      ChooseDVOutput(value);
  }
  else if (settingId == SETTING_VIDEO_HADES_PICTURE_PROFILE)
  {
    const int value = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (value != m_pictureProfile)
      ChoosePictureProfile(value, KODI::SETTINGS::PROFILES::Scope::VIDEO);
  }
  else if (settingId == SETTING_VIDEO_HADES_FOLDER_PROFILE && m_folderProfile)
  {
    const int value = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (value != *m_folderProfile)
      ChoosePictureProfile(value, KODI::SETTINGS::PROFILES::Scope::FOLDER);
  }
#endif
  else if (settingId == SETTING_VIDEO_VIEW_MODE)
  {
    int value = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    const CVideoSettings vs = appPlayer->GetVideoSettings();

    appPlayer->SetRenderViewMode(value, vs.m_CustomZoomAmount, vs.m_CustomPixelRatio,
                                 vs.m_CustomVerticalShift, vs.m_CustomNonLinStretch);

    m_viewModeChanged = true;
    GetSettingsManager()->SetNumber(SETTING_VIDEO_ZOOM, static_cast<double>(vs.m_CustomZoomAmount));
    GetSettingsManager()->SetNumber(SETTING_VIDEO_PIXEL_RATIO,
                                    static_cast<double>(vs.m_CustomPixelRatio));
    GetSettingsManager()->SetNumber(SETTING_VIDEO_VERTICAL_SHIFT,
                                    static_cast<double>(vs.m_CustomVerticalShift));
    GetSettingsManager()->SetBool(SETTING_VIDEO_NONLIN_STRETCH, vs.m_CustomNonLinStretch);
    m_viewModeChanged = false;
  }
  else if (settingId == SETTING_VIDEO_ZOOM ||
           settingId == SETTING_VIDEO_VERTICAL_SHIFT ||
           settingId == SETTING_VIDEO_PIXEL_RATIO ||
           settingId == SETTING_VIDEO_NONLIN_STRETCH)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    if (settingId == SETTING_VIDEO_ZOOM)
      vs.m_CustomZoomAmount = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_VERTICAL_SHIFT)
      vs.m_CustomVerticalShift = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_PIXEL_RATIO)
      vs.m_CustomPixelRatio = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    else if (settingId == SETTING_VIDEO_NONLIN_STRETCH)
      vs.m_CustomNonLinStretch = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();

    // try changing the view mode to custom. If it already is set to custom
    // manually call the render manager
    if (GetSettingsManager()->GetInt(SETTING_VIDEO_VIEW_MODE) != ViewModeCustom)
      GetSettingsManager()->SetInt(SETTING_VIDEO_VIEW_MODE, ViewModeCustom);
    else
      appPlayer->SetRenderViewMode(vs.m_ViewMode, vs.m_CustomZoomAmount, vs.m_CustomPixelRatio,
                                   vs.m_CustomVerticalShift, vs.m_CustomNonLinStretch);
  }
  else if (settingId == SETTING_VIDEO_POSTPROCESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_PostProcess = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_BRIGHTNESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Brightness = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_CONTRAST)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Contrast = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_GAMMA)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Gamma = static_cast<float>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_VDPAU_NOISE)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_NoiseReduction = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_VDPAU_SHARPNESS)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Sharpness = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_TONEMAP_METHOD)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_ToneMapMethod = static_cast<ETONEMAPMETHOD>(
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_TONEMAP_PARAM)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_ToneMapParam = static_cast<float>(std::static_pointer_cast<const CSettingNumber>(setting)->GetValue());
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_ORIENTATION)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_Orientation = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STEREOSCOPICMODE)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_StereoMode = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  else if (settingId == SETTING_VIDEO_STEREOSCOPICINVERT)
  {
    CVideoSettings vs = appPlayer->GetVideoSettings();
    vs.m_StereoInvert = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();
    appPlayer->SetVideoSettings(vs);
  }
  // Hades: the eyes of everything that is drawn, until Kodi ends (not kept with the video)
  else if (settingId == SETTING_VIDEO_HADES_SWAP_EYES)
    CServiceBroker::GetGUI()->GetStereoscopicsManager().SwapEyes();
  // Hades: the depth of the whole 3D picture: the setting of Player > Videos, seen as it moves
  else if (settingId == SETTING_VIDEO_HADES_3D_DEPTH)
    m_stereoSettingChanged |= CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
        CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH,
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
  // Hades: ... and the light of what is shown in 3D
  else if (settingId == SETTING_VIDEO_HADES_3D_BRIGHTER)
    m_stereoSettingChanged |= CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
        CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER,
        std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
}

void CGUIDialogVideoSettings::OnDeinitWindow(int nextWindowID)
{
  CGUIDialogSettingsManualBase::OnDeinitWindow(nextWindowID);
  if (std::exchange(m_stereoSettingChanged, false))
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
}

void CGUIDialogVideoSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == NULL)
    return;

  CGUIDialogSettingsManualBase::OnSettingChanged(setting);

  const std::string &settingId = setting->GetId();
  if (settingId == SETTING_VIDEO_HADES_SAVE_FRAME)
    CScreenShot::TakeVideoFrame();
  else if (settingId == SETTING_VIDEO_HADES_RESEND_SIGNAL)
    CServiceBroker::GetWinSystem()->ResendSignal();
  else if (settingId == SETTING_VIDEO_HADES_PROJECTOR)
  {
    // (in its place, over the same video, once this one is closed)
    Close();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTIVATE_WINDOW, WINDOW_DIALOG_HADES_PROJECTOR, 0);
  }
#ifdef HAVE_DVBRIDGE
  else if (settingId == SETTING_VIDEO_HADES_SCREEN)
  {
    Close();
    CGUIDialogHadesPicture::ShowNext(CGUIDialogHadesPicture::What::SCREEN);
  }
  else if (settingId == SETTING_VIDEO_HADES_FILM || settingId == SETTING_VIDEO_HADES_DISPLAY)
  {
    Close();
    CGUIDialogHadesPicture::ShowNext(settingId == SETTING_VIDEO_HADES_FILM ? CGUIDialogHadesPicture::What::FILM
                                                                          : CGUIDialogHadesPicture::Display());
  }
  else if (settingId == SETTING_VIDEO_HADES_COMPARE_PROFILES)
  {
    // (the video alone, without the menus that this one was opened from)
    if (CGUIDialogHadesCompare::Ask())
      CServiceBroker::GetGUI()->GetWindowManager().CloseDialogs();
  }
#endif
  else if (settingId == SETTING_VIDEO_CALIBRATION)
  {
    const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

    auto settingsComponent = CServiceBroker::GetSettingsComponent();
    if (!settingsComponent)
      return;

    auto settings = settingsComponent->GetSettings();
    if (!settings)
      return;

    auto calibsetting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION);
    if (!calibsetting)
    {
      CLog::Log(LOGERROR, "Failed to load setting for: {}",
                CSettings::SETTING_VIDEOSCREEN_GUICALIBRATION);
      return;
    }

    // launch calibration window
    if (profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        g_passwordManager.CheckSettingLevelLock(calibsetting->GetLevel()))
      return;

    CServiceBroker::GetGUI()->GetWindowManager().ForceActivateWindow(WINDOW_SCREEN_CALIBRATION);
  }
  //! @todo implement
  else if (settingId == SETTING_VIDEO_MAKE_DEFAULT)
    Save();
}

bool CGUIDialogVideoSettings::Save()
{
  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
      !g_passwordManager.CheckSettingLevelLock(::SettingLevel::Expert))
    return true;

  // prompt user if they are sure
  if (CGUIDialogYesNo::ShowAndGetInput(CVariant(12376), CVariant(12377)))
  { // reset the settings
    CVideoDatabase db;
    if (!db.Open())
      return true;
    db.EraseAllVideoSettings();
    db.Close();

    const auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();

    CMediaSettings::GetInstance().GetDefaultVideoSettings() = appPlayer->GetVideoSettings();
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_SubtitleStream = -1;
    CMediaSettings::GetInstance().GetDefaultVideoSettings().m_AudioStream = -1;
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
  }

  return true;
}

void CGUIDialogVideoSettings::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();

  SetHeading(13395);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_OKAY_BUTTON);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_CUSTOM_BUTTON);
  SET_CONTROL_LABEL(CONTROL_SETTINGS_CANCEL_BUTTON, 15067);
}

void CGUIDialogVideoSettings::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();

  const std::shared_ptr<CSettingCategory> category = AddCategory("videosettings", -1);
  if (category == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }

  // get all necessary setting groups
  const std::shared_ptr<CSettingGroup> groupVideoStream = AddGroup(category);
  if (groupVideoStream == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupVideo = AddGroup(category);
  if (groupVideo == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupStereoscopic = AddGroup(category);
  if (groupStereoscopic == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }
  const std::shared_ptr<CSettingGroup> groupSaveAsDefault = AddGroup(category);
  if (groupSaveAsDefault == NULL)
  {
    CLog::Log(LOGERROR, "CGUIDialogVideoSettings: unable to setup settings");
    return;
  }

  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  const bool usePopup = skin && skin->HasSkinFile("DialogSlider.xml");

  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  const CVideoSettings videoSettings = appPlayer->GetVideoSettings();

  TranslatableIntegerSettingOptions entries;

  entries.clear();
  entries.emplace_back(16039, VS_INTERLACEMETHOD_NONE);
  entries.emplace_back(16019, VS_INTERLACEMETHOD_AUTO);
  entries.emplace_back(20131, VS_INTERLACEMETHOD_RENDER_BLEND);
  entries.emplace_back(20129, VS_INTERLACEMETHOD_RENDER_WEAVE);
  entries.emplace_back(16021, VS_INTERLACEMETHOD_RENDER_BOB);
  entries.emplace_back(16020, VS_INTERLACEMETHOD_DEINTERLACE);
  entries.emplace_back(16036, VS_INTERLACEMETHOD_DEINTERLACE_HALF);
  entries.emplace_back(16311, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL);
  entries.emplace_back(16310, VS_INTERLACEMETHOD_VDPAU_TEMPORAL);
  entries.emplace_back(16325, VS_INTERLACEMETHOD_VDPAU_BOB);
  entries.emplace_back(16318, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL_HALF);
  entries.emplace_back(16317, VS_INTERLACEMETHOD_VDPAU_TEMPORAL_HALF);
  entries.emplace_back(16327, VS_INTERLACEMETHOD_VAAPI_BOB);
  entries.emplace_back(16328, VS_INTERLACEMETHOD_VAAPI_MADI);
  entries.emplace_back(16329, VS_INTERLACEMETHOD_VAAPI_MACI);
  entries.emplace_back(16320, VS_INTERLACEMETHOD_DXVA_AUTO);

  /* remove unsupported methods */
  for (TranslatableIntegerSettingOptions::iterator it = entries.begin(); it != entries.end(); )
  {
    if (appPlayer->Supports(static_cast<EINTERLACEMETHOD>(it->value)))
      ++it;
    else
      it = entries.erase(it);
  }

  if (!entries.empty())
  {
    EINTERLACEMETHOD method = videoSettings.m_InterlaceMethod;
    if (!appPlayer->Supports(method))
    {
      method = appPlayer->GetDeinterlacingMethodDefault();
    }
    AddSpinner(groupVideo, SETTING_VIDEO_INTERLACEMETHOD, 16038, SettingLevel::Basic, static_cast<int>(method), entries);
  }

  entries.clear();
  entries.emplace_back(16301, VS_SCALINGMETHOD_NEAREST);
  entries.emplace_back(16302, VS_SCALINGMETHOD_LINEAR);
  entries.emplace_back(16303, VS_SCALINGMETHOD_CUBIC_B_SPLINE);
  entries.emplace_back(16314, VS_SCALINGMETHOD_CUBIC_MITCHELL);
  entries.emplace_back(16321, VS_SCALINGMETHOD_CUBIC_CATMULL);
  entries.emplace_back(16326, VS_SCALINGMETHOD_CUBIC_0_075);
  entries.emplace_back(16330, VS_SCALINGMETHOD_CUBIC_0_1);
  entries.emplace_back(16304, VS_SCALINGMETHOD_LANCZOS2);
  entries.emplace_back(16323, VS_SCALINGMETHOD_SPLINE36_FAST);
  entries.emplace_back(16315, VS_SCALINGMETHOD_LANCZOS3_FAST);
  entries.emplace_back(16322, VS_SCALINGMETHOD_SPLINE36);
  entries.emplace_back(16305, VS_SCALINGMETHOD_LANCZOS3);
  entries.emplace_back(16306, VS_SCALINGMETHOD_SINC8);
  entries.emplace_back(16307, VS_SCALINGMETHOD_BICUBIC_SOFTWARE);
  entries.emplace_back(16308, VS_SCALINGMETHOD_LANCZOS_SOFTWARE);
  entries.emplace_back(16309, VS_SCALINGMETHOD_SINC_SOFTWARE);
  entries.emplace_back(13120, VS_SCALINGMETHOD_VDPAU_HARDWARE);
  entries.emplace_back(16319, VS_SCALINGMETHOD_DXVA_HARDWARE);
  entries.emplace_back(16316, VS_SCALINGMETHOD_AUTO);

  /* remove unsupported methods */
  for(TranslatableIntegerSettingOptions::iterator it = entries.begin(); it != entries.end(); )
  {
    if (appPlayer->Supports(static_cast<ESCALINGMETHOD>(it->value)))
      ++it;
    else
      it = entries.erase(it);
  }

  AddSpinner(groupVideo, SETTING_VIDEO_SCALINGMETHOD, 16300, SettingLevel::Basic, static_cast<int>(videoSettings.m_ScalingMethod), entries);

  AddVideoStreams(groupVideoStream, SETTING_VIDEO_STREAM);
#ifdef HAVE_DVBRIDGE
  AddDVOutput(groupVideoStream);
  AddPictureProfile(groupVideoStream);
#endif
  if (PROJECTOR::ChosenBrand() != PROJECTOR::Brand::NONE)
    AddButton(groupVideoStream, SETTING_VIDEO_HADES_PROJECTOR, 66405, SettingLevel::Basic);

  if (appPlayer->Supports(RENDERFEATURE_STRETCH) || appPlayer->Supports(RENDERFEATURE_PIXEL_RATIO))
  {
    AddList(groupVideo, SETTING_VIDEO_VIEW_MODE, 629, SettingLevel::Basic, videoSettings.m_ViewMode, CViewModeSettings::ViewModesFiller, 629);
  }
  if (appPlayer->Supports(RENDERFEATURE_ZOOM))
    AddSlider(groupVideo, SETTING_VIDEO_ZOOM, 216, SettingLevel::Basic,
              videoSettings.m_CustomZoomAmount, "{:2.2f}", 0.5f, 0.01f, 2.0f, 216, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_VERTICAL_SHIFT))
    AddSlider(groupVideo, SETTING_VIDEO_VERTICAL_SHIFT, 225, SettingLevel::Basic,
              videoSettings.m_CustomVerticalShift, "{:2.2f}", -2.0f, 0.01f, 2.0f, 225, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_PIXEL_RATIO))
    AddSlider(groupVideo, SETTING_VIDEO_PIXEL_RATIO, 217, SettingLevel::Basic,
              videoSettings.m_CustomPixelRatio, "{:2.2f}", 0.5f, 0.01f, 2.0f, 217, usePopup);

  AddList(groupVideo, SETTING_VIDEO_ORIENTATION, 21843, SettingLevel::Basic, videoSettings.m_Orientation, CGUIDialogVideoSettings::VideoOrientationFiller, 21843);

  if (appPlayer->Supports(RENDERFEATURE_POSTPROCESS))
    AddToggle(groupVideo, SETTING_VIDEO_POSTPROCESS, 16400, SettingLevel::Basic, videoSettings.m_PostProcess);
  if (appPlayer->Supports(RENDERFEATURE_BRIGHTNESS))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_BRIGHTNESS, 464, SettingLevel::Basic, static_cast<int>(videoSettings.m_Brightness), 14047, 1, 464, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_CONTRAST))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_CONTRAST, 465, SettingLevel::Basic, static_cast<int>(videoSettings.m_Contrast), 14047, 1, 465, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_GAMMA))
    AddPercentageSlider(groupVideo, SETTING_VIDEO_GAMMA, 466, SettingLevel::Basic, static_cast<int>(videoSettings.m_Gamma), 14047, 1, 466, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_NOISE))
    AddSlider(groupVideo, SETTING_VIDEO_VDPAU_NOISE, 16312, SettingLevel::Basic,
              videoSettings.m_NoiseReduction, "{:2.2f}", 0.0f, 0.01f, 1.0f, 16312, usePopup);
  if (appPlayer->Supports(RENDERFEATURE_SHARPNESS))
#ifdef HAVE_DVBRIDGE
    // Hades: from none (0) up: this renderer does not blur (PictureExtras.h). Its help says what it is not for
    AddSlider(groupVideo, SETTING_VIDEO_VDPAU_SHARPNESS, 66524, SettingLevel::Basic,
              std::max(videoSettings.m_Sharpness, 0.0f), "{:2.2f}", 0.0f, 0.02f, 1.0f, 66524, usePopup,
              false, true, 66525);
#else
    AddSlider(groupVideo, SETTING_VIDEO_VDPAU_SHARPNESS, 16313, SettingLevel::Basic,
              videoSettings.m_Sharpness, "{:2.2f}", -1.0f, 0.02f, 1.0f, 16313, usePopup);
#endif
  if (appPlayer->Supports(RENDERFEATURE_NONLINSTRETCH))
    AddToggle(groupVideo, SETTING_VIDEO_NONLIN_STRETCH, 659, SettingLevel::Basic, videoSettings.m_CustomNonLinStretch,
              false, true, 66526);

  // tone mapping
  if (appPlayer->Supports(RENDERFEATURE_TONEMAP))
  {
    const bool visible = !CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled();
    entries.clear();
    entries.emplace_back(36554, VS_TONEMAPMETHOD_OFF);
    entries.emplace_back(36555, VS_TONEMAPMETHOD_REINHARD);
    entries.emplace_back(36557, VS_TONEMAPMETHOD_ACES);
    entries.emplace_back(36558, VS_TONEMAPMETHOD_HABLE);
    // (Hades: translated in Estuary, CGUIDialogSettingsBase::GetLocalizedString())
    entries.emplace_back(59827, VS_TONEMAPMETHOD_BT2390);
    entries.emplace_back(61460, VS_TONEMAPMETHOD_BT2390_LIBPLACEBO);

    AddSpinner(groupVideo, SETTING_VIDEO_TONEMAP_METHOD, 36553, SettingLevel::Basic,
               videoSettings.m_ToneMapMethod, entries, false, visible);
    AddSlider(groupVideo, SETTING_VIDEO_TONEMAP_PARAM, 36556, SettingLevel::Basic,
              videoSettings.m_ToneMapParam, "{:2.2f}", 0.1f, 0.1f, 5.0f, 36556, usePopup, false,
              visible);
  }

#ifdef HAVE_DVBRIDGE
  // Hades (3.0): the picture by hand, over the film
  AddButton(groupVideo, SETTING_VIDEO_HADES_FILM, 66817, SettingLevel::Basic);
  AddButton(groupVideo, SETTING_VIDEO_HADES_DISPLAY, 66818, SettingLevel::Basic);
  AddButton(groupVideo, SETTING_VIDEO_HADES_SCREEN, 66831, SettingLevel::Basic);
#endif

  // stereoscopic settings
  entries.clear();
  entries.emplace_back(16316, static_cast<int>(RenderStereoMode::OFF));
  entries.emplace_back(36503, static_cast<int>(RenderStereoMode::SPLIT_HORIZONTAL));
  entries.emplace_back(36504, static_cast<int>(RenderStereoMode::SPLIT_VERTICAL));
  AddSpinner(groupStereoscopic, SETTING_VIDEO_STEREOSCOPICMODE, 36535, SettingLevel::Basic, videoSettings.m_StereoMode, entries);
  // (Hades: its help says when it is this one, and when it is the one after it)
  AddToggle(groupStereoscopic, SETTING_VIDEO_STEREOSCOPICINVERT, 36536, SettingLevel::Basic, videoSettings.m_StereoInvert,
            false, true, 66960);
  // Hades: ... for the glasses, only while 3D is shown
  AddToggle(groupStereoscopic, SETTING_VIDEO_HADES_SWAP_EYES, 66958, SettingLevel::Basic,
            CServiceBroker::GetGUI()->GetStereoscopicsManager().EyesSwapped(), false,
            KODI::GUILIB::STEREO_OUTPUT::TwoEyes(
                CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode()),
            66959);
  AddSlider(groupStereoscopic, SETTING_VIDEO_HADES_3D_DEPTH, 66964, SettingLevel::Basic,
            CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH),
            "{}", -KODI::STEREODEPTH::PICTURE_DEPTH_LIMIT, 1, KODI::STEREODEPTH::PICTURE_DEPTH_LIMIT,
            66964, usePopup, false,
            KODI::GUILIB::STEREO_OUTPUT::TwoEyes(
                CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode()),
            66965);
#ifdef HAVE_DVBRIDGE
  {
    // Hades: more light in 3D: not where the display makes the picture, and what the picture profile of the video
    // gives it is changed in the profile (it is shown, and says so)
    const auto given = KODI::SETTINGS::PROFILES::Override(CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER,
                                                          DVBRIDGE::VideoNumber());
    const auto refused = DVBRIDGE::PictureByHandRefused();
    AddSlider(groupStereoscopic, SETTING_VIDEO_HADES_3D_BRIGHTER, 66990, SettingLevel::Basic,
              given.value_or(CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                  CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER)),
              "{} %", 0, 5, 100, 66990, usePopup, false,
              !given && !refused &&
                  KODI::GUILIB::STEREO_OUTPUT::TwoEyes(
                      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode()),
              given ? 66819 : refused ? static_cast<int>(*refused) : 66991);
  }
#endif

  // general settings
  AddButton(groupSaveAsDefault, SETTING_VIDEO_MAKE_DEFAULT, 12376, SettingLevel::Basic);
  AddButton(groupSaveAsDefault, SETTING_VIDEO_CALIBRATION, 214, SettingLevel::Basic);
  // Hades: the frame of the video, as Shift+Print Screen saves it (no menu, and so not this one, is in it)
  AddButton(groupSaveAsDefault, SETTING_VIDEO_HADES_SAVE_FRAME, 62866, SettingLevel::Basic);
  // Hades: the output off for a moment and on again, for a display that shows no picture or a wrong one
  AddButton(groupSaveAsDefault, SETTING_VIDEO_HADES_RESEND_SIGNAL, 64905, SettingLevel::Basic, "", false, true,
            64906);
}

void CGUIDialogVideoSettings::AddVideoStreams(const std::shared_ptr<CSettingGroup>& group,
                                              const std::string& settingId)
{
  if (group == NULL || settingId.empty())
    return;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  m_videoStream = appPlayer->GetVideoStream();
  if (m_videoStream < 0)
    m_videoStream = 0;

  AddList(group, settingId, 38031, SettingLevel::Basic, m_videoStream, VideoStreamsOptionFiller, 38031);
}

void CGUIDialogVideoSettings::VideoStreamsOptionFiller(
    const std::shared_ptr<const CSetting>& setting,
    std::vector<IntegerSettingOption>& list,
    int& current)
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();

  if (appPlayer != nullptr)
  {
    using namespace KODI::VIDEO;
    const std::vector<VideoStreamInfoExt> streams =
        CVideoStreamSelect::GetVideoStreams(appPlayer.get());
    const int streamCount = streams.size();

    // cycle through each video stream and add it to our list control
    for (int i = 0; i < streamCount; ++i)
    {
      const VideoStreamInfoExt& info = streams[i];

      std::string strItem;

      if (!info.name.empty())
      {
        if (!info.languageDesc.empty())
          strItem = StringUtils::Format("{} - {}", info.languageDesc, info.name);
        else
          strItem = info.name;
      }
      else if (!info.languageDesc.empty())
      {
        strItem = info.languageDesc;
      }

      if (info.codecName.empty())
        strItem += StringUtils::Format(" ({}x{}", info.width, info.height);
      else
        strItem += StringUtils::Format(" ({}, {}x{}", info.codecName, info.width, info.height);

      if (info.bitrate)
        strItem += StringUtils::Format(", {} bps)", info.bitrate);
      else
        strItem += ")";

      strItem += FormatFlags(info.flags);
      strItem += StringUtils::Format(" ({}/{})", i + 1, streamCount);
      list.emplace_back(strItem, info.streamId);
    }
  }
  else
  {
    CLog::LogF(LOGERROR, "No application player.");
  }

  if (list.empty())
  {
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(231), -1);
    current = -1;
  }
}

#ifdef HAVE_DVBRIDGE
namespace
{
// Hades: a Dolby Vision video plays whose video stream can be opened again; or an HDR10, HDR10+ or
// HLG one, where the display takes native Dolby Vision or the video can be sent as SDR
// (DVBRIDGE::ChoiceSourceNow(), OutputChoice::SDR: the output would send its HDR)
bool DVOutputCanBeChosen()
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!appPlayer || !appPlayer->IsPlayingVideo() || appPlayer->GetVideoStream() < 0)
    return false;
  VideoStreamInfo info;
  appPlayer->GetVideoStreamInfo(CURRENT_STREAM, info);
  if (info.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    return true;
  const DVBRIDGE::ChoiceSource source = DVBRIDGE::ChoiceSourceNow();
  return (source == DVBRIDGE::ChoiceSource::HDR10 || source == DVBRIDGE::ChoiceSource::HDR10PLUS ||
          source == DVBRIDGE::ChoiceSource::HLG) &&
         (DVBRIDGE::NativeOutputAvailable() ||
          DVBRIDGE::OutputChoiceAvailable(DVBRIDGE::OutputChoice::SDR));
}

// Hades: the name of the list: "Dolby Vision output (this video)" for a video that plays as Dolby
// Vision (its own, or made so), "HDR output (this video)" for any other HDR video, by the HDR type of
// its stream as the skin reads it (VideoPlayer.HdrType: the help of the button of the video OSD,
// Variables.xml, says the same)
bool DVOutputIsDolbyVision()
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!appPlayer)
    return false;
  VideoStreamInfo info;
  appPlayer->GetVideoStreamInfo(CURRENT_STREAM, info);
  return info.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
}

std::string DVOutputHeading()
{
  return DVOutputIsDolbyVision() ? CGUIUtils::GetHadesString(59820, 51762)
                                 : CGUIUtils::GetHadesString(61942, 53942);
}

int DVOutputLabel()
{
  return DVOutputIsDolbyVision() ? 59820 : 61942;
}
} // namespace

void CGUIDialogVideoSettings::AddDVOutput(const std::shared_ptr<CSettingGroup>& group)
{
  // Only for a Dolby Vision video whose video stream can be opened again
  if (!group || !DVOutputCanBeChosen())
    return;
  // (Hades: as the list shows it: DVBRIDGE::ListedOutputChoice())
  m_dvOutput = static_cast<int>(DVBRIDGE::ListedOutputChoice());
  const int label = DVOutputLabel();
  AddList(group, SETTING_VIDEO_HADES_DV_OUTPUT, label, SettingLevel::Basic, m_dvOutput,
          DVOutputFiller, label);
}

namespace
{
// Hades: the values of "Picture profile (this video)": the profiles by their place in the list, and
constexpr int PROFILE_AUTOMATIC = -1; // by the conditions of the profiles
constexpr int PROFILE_NONE = -2; // none
} // namespace

void CGUIDialogVideoSettings::AddPictureProfile(const std::shared_ptr<CSettingGroup>& group)
{
  // Only while a video plays, with the picture profiles used and some kept (Settings > System > Dolby
  // Vision, expert level)
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!group || !appPlayer || !appPlayer->IsPlayingVideo())
    return;
  m_pictureProfiles = KODI::SETTINGS::PROFILES::ChoicesInUse(
      m_pictureProfile, m_pictureProfileGeneration, m_folderProfile);
  if (m_pictureProfiles.empty())
    return;

  // Keep the labels and the values on the same snapshot while the dialog is open.
  IntegerSettingOptions list;
  const int automatic = m_folderProfile ? 60804 : 60801;
  list.emplace_back(CGUIUtils::GetHadesString(automatic, automatic), PROFILE_AUTOMATIC);
  // Number all entries together so a name like "2. Night" cannot imitate another row.
  const bool number = std::any_of(m_pictureProfiles.begin(), m_pictureProfiles.end(),
                                  [](const auto& item) { return !item.variant.empty(); });
  for (size_t i = 0; i < m_pictureProfiles.size(); ++i)
  {
    const auto& choice = m_pictureProfiles[i];
    const auto label = number ? std::to_string(i + 1) + ". " + choice.name : choice.name;
    list.emplace_back(label, static_cast<int>(i));
  }
  list.emplace_back(CGUIUtils::GetHadesString(60802, 60802), PROFILE_NONE);
  AddList(group, SETTING_VIDEO_HADES_PICTURE_PROFILE, 60800, SettingLevel::Basic, m_pictureProfile,
          list, 60800);
  if (m_folderProfile)
  {
    list.front().label = CGUIUtils::GetHadesString(60801, 60801);
    AddList(group, SETTING_VIDEO_HADES_FOLDER_PROFILE, 60803, SettingLevel::Basic, *m_folderProfile,
            list, 60803);
  }
  if (CGUIDialogHadesCompare::Offered())
    AddButton(group, SETTING_VIDEO_HADES_COMPARE_PROFILES, 65930, SettingLevel::Basic);
}

void CGUIDialogVideoSettings::ChoosePictureProfile(int value, KODI::SETTINGS::PROFILES::Scope scope)
{
  using KODI::SETTINGS::PROFILES::Chosen;
  std::optional<Chosen> chosen;
  if (value == PROFILE_NONE)
    chosen = Chosen{true, {}};
  else if (value >= 0 && static_cast<size_t>(value) < m_pictureProfiles.size())
    chosen = m_pictureProfiles[static_cast<size_t>(value)];
  else if (value != PROFILE_AUTOMATIC)
    return;
  if (!KODI::SETTINGS::PROFILES::ChooseForFile(chosen, m_pictureProfileGeneration, scope))
  {
    Close();
    return;
  }
  if (scope == KODI::SETTINGS::PROFILES::Scope::FOLDER)
    m_folderProfile = value;
  else
    m_pictureProfile = value;
  DVBRIDGE::PictureProfileChanged();
}

void CGUIDialogVideoSettings::DVOutputFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                             std::vector<IntegerSettingOption>& list,
                                             int& /*current*/)
{
  // (the setting is only there for such a video: AddDVOutput())
  list = DVOutputChoices();
}

std::vector<IntegerSettingOption> CGUIDialogVideoSettings::DVOutputChoices()
{
  using DVBRIDGE::OutputChoice;
  std::vector<IntegerSettingOption> list;
  if (!DVOutputCanBeChosen())
    return list;
  // (the strings of Hades are translated in Estuary: CGUIUtils::GetHadesString())
  // Hades: an HDR10, HDR10+ or HLG video: as the settings say, as Dolby Vision (measured from the
  // picture, made from its HDR10+ metadata, or converted from HLG) or as Kodi plays it, where the
  // display takes native Dolby Vision; and as SDR, where the output would send its HDR
  const DVBRIDGE::ChoiceSource source = DVBRIDGE::ChoiceSourceNow();
  if (source == DVBRIDGE::ChoiceSource::HDR10 || source == DVBRIDGE::ChoiceSource::HDR10PLUS ||
      source == DVBRIDGE::ChoiceSource::HLG)
  {
    list.emplace_back(CGUIUtils::GetHadesString(59822, 51764),
                      static_cast<int>(OutputChoice::AUTOMATIC));
    if (source == DVBRIDGE::ChoiceSource::HDR10 &&
        DVBRIDGE::OutputChoiceAvailable(OutputChoice::MEASURED))
      list.emplace_back(CGUIUtils::GetHadesString(59877, 52118),
                        static_cast<int>(OutputChoice::MEASURED));
    if (source == DVBRIDGE::ChoiceSource::HDR10PLUS &&
        DVBRIDGE::OutputChoiceAvailable(OutputChoice::DOLBY_VISION))
      list.emplace_back(CGUIUtils::GetHadesString(59828, 52240),
                        static_cast<int>(OutputChoice::DOLBY_VISION));
    if (source == DVBRIDGE::ChoiceSource::HLG &&
        DVBRIDGE::OutputChoiceAvailable(OutputChoice::DOLBY_VISION))
      list.emplace_back(CGUIUtils::GetHadesString(61941, 53941),
                        static_cast<int>(OutputChoice::DOLBY_VISION));
    if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::KODI))
      list.emplace_back(CGUIUtils::GetHadesString(59825, 51767),
                        static_cast<int>(OutputChoice::KODI));
    if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::SDR))
      list.emplace_back(CGUIUtils::GetHadesString(61940, 53940),
                        static_cast<int>(OutputChoice::SDR));
    return list;
  }
  // As the settings say: native output where the display takes it, which is then what it gives
  // (Hades: never for a 3D video, which native output does not carry: its label says so where the
  // display takes native output, so that the page does not name what does not go out)
  const bool native3D = DVBRIDGE::NativeOutputAvailable() && DVBRIDGE::StreamIs3D();
  list.emplace_back(native3D                            ? CGUIUtils::GetHadesString(62868, 54926)
                    : DVBRIDGE::NativeOutputAvailable() ? CGUIUtils::GetHadesString(59821, 51763)
                                                        : CGUIUtils::GetHadesString(59822, 51764),
                    static_cast<int>(OutputChoice::AUTOMATIC));
  // Hades: a video with both Dolby Vision and HDR10+ metadata of its own, on a display that takes both:
  // its own Dolby Vision, or its own HDR10+ (videoscreen.hadesdualhdr says which by default)
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::DOLBY_VISION))
    list.emplace_back(CGUIUtils::GetHadesString(60999, 52425),
                      static_cast<int>(OutputChoice::DOLBY_VISION));
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::HDR10PLUS))
    list.emplace_back(CGUIUtils::GetHadesString(60998, 52424),
                      static_cast<int>(OutputChoice::HDR10PLUS));
  // Hades: from 1.0 RC7 "Dolby Vision as HDR10" is plain HDR10 (REBUILT_HDR10), whatever "Send it
  // as HDR10+ where the display takes it" says, so that it can be compared with "Dolby Vision as
  // HDR10+" below. The choice of that name kept for a file before (HDR10, which follows that
  // setting) is not in the list: it is shown as the value that gives what it gives
  // (ListedOutputChoice()).
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::REBUILT_HDR10))
  {
    // ... and the mapping to the display, where it is set
    std::string label = CGUIUtils::GetHadesString(59823, 51765);
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0 &&
        settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK))
      label =
          StringUtils::Format(CGUIUtils::GetHadesString(59824, 51766),
                              settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK));
    list.emplace_back(label, static_cast<int>(OutputChoice::REBUILT_HDR10));
  }
  // Hades: ... and as HDR10+, with dynamic metadata measured from the rebuilt picture, whatever
  // that setting says: where the display takes HDR10+ and the picture is not mapped to it
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::REBUILT_HDR10PLUS))
    list.emplace_back(CGUIUtils::GetHadesString(59829, 52427),
                      static_cast<int>(OutputChoice::REBUILT_HDR10PLUS));
  // Hades: native, measured from the HDR10 base layer in place of the stream's own metadata (only
  // where the base layer is HDR10, and native output can be had)
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::MEASURED))
    list.emplace_back(CGUIUtils::GetHadesString(59877, 52118),
                      static_cast<int>(OutputChoice::MEASURED));
  // Not where the base layer is no picture by itself (profile 5): there it has the wrong colours
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::KODI))
    list.emplace_back(CGUIUtils::GetHadesString(59825, 51767),
                      static_cast<int>(OutputChoice::KODI));
  // Hades: as SDR, where the output would send its HDR (rebuilt and mapped where it can be, as on a
  // display without HDR)
  if (DVBRIDGE::OutputChoiceAvailable(OutputChoice::SDR))
    list.emplace_back(CGUIUtils::GetHadesString(61940, 53940), static_cast<int>(OutputChoice::SDR));
  return list;
}

std::string CGUIDialogVideoSettings::DVOutputChoiceName()
{
  const auto action = DVBRIDGE::SdrPanelAction(DVBRIDGE::VideoNumber());
  if (action != DVBRIDGE::SdrAction::NONE)
  {
    const int label = action == DVBRIDGE::SdrAction::TO_DV ? 64583 : 64584;
    return CGUIUtils::GetHadesString(label, label);
  }
  const auto list = DVOutputChoices();
  if (list.size() < 2)
    return {};
  const int current = static_cast<int>(DVBRIDGE::ListedOutputChoice());
  for (const auto& option : list)
  {
    if (option.value == current)
      return option.label;
  }
  return {};
}

std::string CGUIDialogVideoSettings::DVOutputName()
{
  return DVOutputHeading();
}

void CGUIDialogVideoSettings::SelectDVOutput()
{
  const auto video = DVBRIDGE::VideoNumber();
  const auto action = DVBRIDGE::SdrPanelAction(video);
  if (action != DVBRIDGE::SdrAction::NONE)
  {
    if (!DVBRIDGE::RequestSdrAction(video, action))
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "Dolby Vision",
                                             CGUIUtils::GetHadesString(64585, 64585));
    return;
  }
  // (Hades: asked for by the button of the player information, OK on its overview or Dolby Vision
  // tab, the video OSD or a key of a keymap: each step says in the log what it did, as nothing
  // shows on the screen where there is nothing to choose)
  const auto list = DVOutputChoices();
  if (list.size() < 2)
  {
    CLog::Log(LOGINFO,
              "DVBridge: change of output for this video asked for: there is no other "
              "output to choose for it now ({} in the list)",
              list.size());
    return;
  }
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT)
                     : nullptr;
  if (!dialog)
  {
    CLog::Log(LOGERROR, "DVBridge: change of output for this video asked for: the list dialog of "
                        "the skin is not there");
    return;
  }
  const int current = static_cast<int>(DVBRIDGE::ListedOutputChoice());
  dialog->Reset();
  dialog->SetHeading(CVariant{DVOutputHeading()});
  int selected = -1;
  for (size_t i = 0; i < list.size(); ++i)
  {
    dialog->Add(list[i].label);
    if (list[i].value == current)
      selected = static_cast<int>(i);
  }
  if (selected >= 0)
    dialog->SetSelected(selected);
  CLog::Log(LOGINFO, "DVBridge: change of output for this video: a list of {} outputs, now {}",
            list.size(), selected >= 0 ? list[selected].label : std::string("none of them"));
  dialog->Open();
  // Only what the user chose: a list closed another way (back, or by something else) changes
  // nothing, and neither does the output that was chosen already
  const int chosen = dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
  if (chosen < 0 || chosen >= static_cast<int>(list.size()) || list[chosen].value == current)
  {
    CLog::Log(LOGINFO, "DVBridge: change of output for this video: the list was closed without a "
                       "change");
    return;
  }
  ApplyDVOutput(list[chosen].value);
}

namespace
{
// Hades: the setting of the upscaler that decides the video that plays (UpscalerChoice.h: the one
// that the renderer reads for it), which of the four it is, and the value that the video has: that of its
// picture profile where that one sets it; false when no video plays or the settings are not there
bool UpscalerSettingNow(std::string& id, KODI::UPSCALER::From& from, int& value)
{
  namespace U = KODI::UPSCALER;
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!appPlayer || !appPlayer->IsPlayingVideo() || !settings ||
      !settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERHD) ||
      !settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERSD) ||
      !settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERANIME) ||
      !settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERFAST))
    return false;
  auto& cache = CServiceBroker::GetDataCacheCore();
  const int width = cache.GetVideoWidth();
  const int height = cache.GetVideoHeight();
  if (width <= 0 || height <= 0)
    return false;
  const U::Settings s = U::SettingsBy(
      [&](const char* of)
      {
        const auto profile = KODI::SETTINGS::PROFILES::Override(of, DVBRIDGE::VideoNumber());
        return profile ? *profile : settings->GetInt(of);
      });
  value = U::Choose(s, width, height, U::PlayingAnimation().load(std::memory_order_relaxed),
                    cache.GetVideoFps(), &from);
  switch (from)
  {
    case U::From::HD:
      id = CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERHD;
      break;
    case U::From::SD:
      id = CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERSD;
      break;
    case U::From::ANIME:
      id = CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERANIME;
      break;
    case U::From::FAST:
      id = CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERFAST;
      break;
  }
  return true;
}

// The values of a setting of the upscaler, in the order of Player > Videos ("same as the other
// two" for animation and for videos above 30 frames per second, ArtCNN and ACNet only for animation), and their
// names, the strings of those settings
std::vector<int> UpscalerValues(KODI::UPSCALER::From from)
{
  namespace U = KODI::UPSCALER;
  std::vector<int> values;
  if (from == U::From::ANIME || from == U::From::FAST)
    values.push_back(U::SAME_AS_OTHERS);
  for (const int value :
       {U::OFF, U::RAVU, U::FSRCNNX8, U::FSRCNNX16, U::AIUPSCALE, U::AIUPSCALE_LINEART})
    values.push_back(value);
  if (from == U::From::ANIME)
  {
    values.push_back(U::ARTCNN);
    values.push_back(U::ACNET);
  }
  return values;
}

std::string UpscalerValueName(int value)
{
  namespace U = KODI::UPSCALER;
  switch (value)
  {
    case U::SAME_AS_OTHERS:
      return CGUIUtils::GetHadesString(62070, 54070);
    case U::OFF:
      return CGUIUtils::GetHadesString(62066, 54066);
    case U::RAVU:
      return CGUIUtils::GetHadesString(62067, 54067);
    case U::FSRCNNX8:
      return CGUIUtils::GetHadesString(62068, 54068);
    case U::FSRCNNX16:
      return CGUIUtils::GetHadesString(62069, 54069);
    case U::AIUPSCALE:
      return CGUIUtils::GetHadesString(62082, 54082);
    case U::AIUPSCALE_LINEART:
      return CGUIUtils::GetHadesString(62083, 54083);
    case U::ARTCNN:
      return CGUIUtils::GetHadesString(60000, 60000);
    case U::ACNET:
      return CGUIUtils::GetHadesString(63964, 57884);
    default:
      return std::to_string(value);
  }
}

// the name of the kind of videos on the button, and in the heading of the list (that the
// setting is for all of them)
std::string UpscalerScope(KODI::UPSCALER::From from, bool heading)
{
  namespace U = KODI::UPSCALER;
  switch (from)
  {
    case U::From::HD:
      return heading ? CGUIUtils::GetHadesString(62079, 54079)
                     : CGUIUtils::GetHadesString(62076, 54076);
    case U::From::SD:
      return heading ? CGUIUtils::GetHadesString(62080, 54080)
                     : CGUIUtils::GetHadesString(62077, 54077);
    case U::From::ANIME:
      return heading ? CGUIUtils::GetHadesString(62081, 54081)
                     : CGUIUtils::GetHadesString(62078, 54078);
    case U::From::FAST:
      return heading ? CGUIUtils::GetHadesString(60006, 60006)
                     : CGUIUtils::GetHadesString(60005, 60005);
  }
  return {};
}
} // namespace

std::string CGUIDialogVideoSettings::UpscalerChoiceName()
{
  std::string id;
  KODI::UPSCALER::From from = KODI::UPSCALER::From::HD;
  int value = KODI::UPSCALER::OFF;
  if (!UpscalerSettingNow(id, from, value))
    return {};
  return UpscalerValueName(value);
}

std::string CGUIDialogVideoSettings::UpscalerScopeName()
{
  std::string id;
  KODI::UPSCALER::From from = KODI::UPSCALER::From::HD;
  int value = KODI::UPSCALER::OFF;
  if (!UpscalerSettingNow(id, from, value))
    return {};
  return UpscalerScope(from, false);
}

void CGUIDialogVideoSettings::SelectUpscaler()
{
  // (Hades: asked for by the button of the Video page of the player information, OK on its Video
  // tab, or a key of a keymap. The setting is that of Player > Videos for all the videos of the
  // kind of the one that plays: the list says so in its heading, and the choice is kept there,
  // as when it is made in the settings; it applies at once, as there)
  std::string id;
  KODI::UPSCALER::From from = KODI::UPSCALER::From::HD;
  int value = KODI::UPSCALER::OFF;
  if (!UpscalerSettingNow(id, from, value))
  {
    CLog::Log(LOGINFO, "Upscaler: a change was asked for, but no video plays, or the settings of "
                       "the upscalers are not there");
    return;
  }
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!dialog)
  {
    CLog::Log(LOGERROR,
              "Upscaler: a change was asked for: the list dialog of the skin is not there");
    return;
  }
  const std::vector<int> values = UpscalerValues(from);
  const int current = settings->GetInt(id);
  dialog->Reset();
  dialog->SetHeading(CVariant{UpscalerScope(from, true)});
  int selected = -1;
  for (size_t i = 0; i < values.size(); ++i)
  {
    dialog->Add(UpscalerValueName(values[i]));
    if (values[i] == current)
      selected = static_cast<int>(i);
  }
  if (selected >= 0)
    dialog->SetSelected(selected);
  CLog::Log(LOGINFO, "Upscaler: a change was asked for from the player information: {} ({}) is {}",
            id, KODI::UPSCALER::FromName(from), UpscalerValueName(current));
  dialog->Open();
  // only what the user chose: a list closed another way changes nothing
  const int chosen = dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
  if (chosen < 0 || chosen >= static_cast<int>(values.size()) || values[chosen] == current)
  {
    CLog::Log(LOGINFO, "Upscaler: the list was closed without a change");
    return;
  }
  settings->SetInt(id, values[chosen]);
  settings->Save();
  CLog::Log(LOGINFO,
            "Upscaler: {} set to {} from the player information, for every video of its "
            "kind (it applies at once)",
            id, UpscalerValueName(values[chosen]));
  // (the picture profile of this video sets it too: the choice is kept, and this video goes on as its profile says)
  const auto decision = KODI::SETTINGS::PROFILES::DecisionOf(DVBRIDGE::VideoNumber());
  if (decision && decision->profile >= 0 && KODI::SETTINGS::PROFILES::ValueFor(*decision, id))
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{UpscalerScope(from, true)},
        CVariant{StringUtils::Format(CGUIUtils::GetHadesString(60661, 52661), decision->name)});
}

void CGUIDialogVideoSettings::ChooseDVOutput(int value)
{
  if (!ApplyDVOutput(value))
  {
    GetSettingsManager()->SetInt(SETTING_VIDEO_HADES_DV_OUTPUT, m_dvOutput);
    return;
  }
  m_dvOutput = value;
}

bool CGUIDialogVideoSettings::ApplyDVOutput(int value)
{
  using DVBRIDGE::OutputChoice;
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  const OutputChoice choice =
      value == static_cast<int>(OutputChoice::HDR10)               ? OutputChoice::HDR10
      : value == static_cast<int>(OutputChoice::KODI)              ? OutputChoice::KODI
      : value == static_cast<int>(OutputChoice::MEASURED)          ? OutputChoice::MEASURED
      : value == static_cast<int>(OutputChoice::DOLBY_VISION)      ? OutputChoice::DOLBY_VISION
      : value == static_cast<int>(OutputChoice::HDR10PLUS)         ? OutputChoice::HDR10PLUS
      : value == static_cast<int>(OutputChoice::REBUILT_HDR10)     ? OutputChoice::REBUILT_HDR10
      : value == static_cast<int>(OutputChoice::REBUILT_HDR10PLUS) ? OutputChoice::REBUILT_HDR10PLUS
      : value == static_cast<int>(OutputChoice::SDR)               ? OutputChoice::SDR
                                                                   : OutputChoice::AUTOMATIC;
  const int stream = appPlayer ? appPlayer->GetVideoStream() : -1;
  // Fail closed: what cannot be had now (the display does not take HDR10, the conversion failed
  // in this video, a base layer that is no picture by itself as Kodi plays it, or no video stream
  // to open again; Hades: for HDR10+, a display that does not take it, or a picture mapped to it)
  // is not tried; the video goes on as it was, and the list shows that again
  if (!DVBRIDGE::OutputChoiceAvailable(choice) || stream < 0 ||
      static_cast<int>(choice) != value)
  {
    CLog::Log(LOGWARNING, "DVBridge: the output chosen for this video ({}) cannot be had now; it "
                          "goes on as it was",
              value);
    // (the heading is the name, which is not translated: the label of the setting does not fit
    // the 450 pixels of Estuary's notification)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "Dolby Vision",
                                          CGUIUtils::GetHadesString(59826, 51768));
    return false;
  }
  // The decisions are taken where a video stream opens (VideoPlayer, the decoder factory, the
  // decoder): it is opened again, at the time it is at, as when another video stream is chosen.
  // Its pictures say for which output they were decoded (VideoPicture::doviNoNative), so the
  // renderer changes the output once, with the first picture of the stream opened again.
  // (Hades: VideoPlayer opens the stream that plays again because the choice differs from the one
  // it was opened with, CVideoPlayer::DVChoiceChanged(); before 1.0 RC6 it did nothing for the
  // same stream. The choice is kept for the file, and used again when it plays next.)
  DVBRIDGE::SetOutputChoice(choice);
  DVBRIDGE::KeepOutputChoice();
  appPlayer->SetVideoStream(stream);
  return true;
}
#endif

void CGUIDialogVideoSettings::VideoOrientationFiller(
    const std::shared_ptr<const CSetting>& /*setting*/,
    std::vector<IntegerSettingOption>& list,
    int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(687), 0);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35229), 90);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35230), 180);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35231), 270);
}

std::string CGUIDialogVideoSettings::FormatFlags(StreamFlags flags)
{
  std::vector<std::string> localizedFlags;
  if (flags & StreamFlags::FLAG_DEFAULT)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39105));
  if (flags & StreamFlags::FLAG_FORCED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39106));
  if (flags & StreamFlags::FLAG_HEARING_IMPAIRED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39107));
  if (flags &  StreamFlags::FLAG_VISUAL_IMPAIRED)
    localizedFlags.emplace_back(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(39108));

  std::string formated = StringUtils::Join(localizedFlags, ", ");

  if (!formated.empty())
    formated = StringUtils::Format(" [{}]", formated);

  return formated;
}

#ifdef HAVE_DVBRIDGE
void CGUIDialogVideoSettings::RestorePictureDefaults()
{
  // Hades: the settings that the line of the overview page names (the window system publishes their
  // ids with it, hades.pic.ids: settings/PictureDefaults.h), exactly those. The question names them in
  // the words of the line, every one; only Yes puts them back, as a reset of each setting does in the
  // settings (and saves them); a question closed another way changes nothing.
  namespace PIC = KODI::SETTINGS::PICTURE;
  auto* gui = CServiceBroker::GetGUI();
  const CGUIWindow* home = gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!home || !settings)
    return;
  const std::vector<std::string> ids =
      StringUtils::Split(home->GetProperty("hades.pic.ids").asString(), ";");
  const auto word = [](uint32_t id, const std::string& english)
  {
    const std::string& text =
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString("skin.estuary",
                                                                                    id);
    return text.empty() ? english : text;
  };
  std::vector<PIC::Changed> changed;
  for (const std::string& id : ids)
  {
    const auto setting = id.empty() ? nullptr : settings->GetSetting(id);
    const std::optional<PIC::Value> value = setting ? PIC::ValueOf(*setting) : std::nullopt;
    if (!value || value->isDefault)
      continue;
    // (the words of the entry of this value, as the line has them)
    for (const PIC::Entry& e : PIC::Entries())
      if (id == e.setting && (e.value == PIC::ANY_VALUE || e.value == value->value))
      {
        changed.push_back({id, value->value, e.word, e.english});
        break;
      }
  }
  // (Hades: the picture profile of the video, where one applies, goes on setting what it sets, which the
  // button does not put back: settings/HadesProfilesKodi.h)
  const std::string profile = home->GetProperty("hades.pic.profile").asString();
  const std::string profileNote =
      profile.empty() ? std::string()
                      : StringUtils::Format(CGUIUtils::GetHadesString(60661, 52661), profile);
  if (changed.empty())
  {
    CLog::Log(LOGINFO,
              "Picture settings: a restore was asked for, and no setting named is away from "
              "its default now{}",
              profile.empty() ? "" : "; the picture profile of the video sets the rest");
    if (!profile.empty())
      KODI::MESSAGING::HELPERS::ShowOKDialogText(
          CVariant{CGUIUtils::GetHadesString(62420, 54446)}, CVariant{profileNote});
    return;
  }
  std::string list;
  for (const auto& [id, english] : PIC::Words(changed))
    list += "[CR]- " + word(id, english);
  std::string text = StringUtils::Format(CGUIUtils::GetHadesString(62421, 54447), list);
  if (!profileNote.empty())
    text += "[CR][CR]" + profileNote;
  CLog::Log(LOGINFO,
            "Picture settings: a restore of {} setting(s) was asked for from the player "
            "information",
            changed.size());
  if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{CGUIUtils::GetHadesString(62420, 54446)},
                                        CVariant{text}))
  {
    CLog::Log(LOGINFO, "Picture settings: the restore was not confirmed: nothing changed");
    return;
  }
  for (const PIC::Changed& c : changed)
  {
    const auto setting = settings->GetSetting(c.setting);
    if (!setting)
      continue;
    setting->Reset();
    CLog::Log(LOGINFO, "Picture settings: {} put back to its default ({})", c.setting, c.english);
  }
  settings->Save();
}
#endif
