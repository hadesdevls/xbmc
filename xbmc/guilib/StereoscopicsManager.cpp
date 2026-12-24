/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

/*!
 * @file StereoscopicsManager.cpp
 * @brief This class acts as container for stereoscopic related functions
 */

#include "StereoscopicsManager.h"

#include "GUIComponent.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "StereoOutputChoice.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoRenderers/StereoPictureDepth.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogSlider.h"
#include "guilib/GUISliderControl.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/ISliderCallback.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/RenderSystem.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/RegExp.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <cmath>
#include <stdlib.h>
#include <utility>

namespace
{
// Hades: a step that CStereoscopicsManager takes on the GUI thread once what asked for it is over
// (OnMessage()), as its param1
constexpr int GUI_MSG_HADES_STEREO = GUI_MSG_USER + 0x7a3;
//! side by side with each eye whole chosen in the list of the mode in use (OnSettingChanged())
constexpr int STEREO_STEP_WHOLE_EYES_CHOSEN = 1;
//! the display, or the setting of side by side on AR glasses, may have changed (FollowTwoPictures())
constexpr int STEREO_STEP_TWO_PICTURES = 2;
//! the mode of a 3D video is to be asked (AskStereoMode())
constexpr int STEREO_STEP_ASK = 3;
} // namespace

struct StereoModeMap
{
  const char* name;
  RenderStereoMode mode;
};

static const struct StereoModeMap VideoModeToGuiModeMap[] = {
    {"mono", RenderStereoMode::OFF},
    {"left_right", RenderStereoMode::SPLIT_VERTICAL},
    {"right_left", RenderStereoMode::SPLIT_VERTICAL},
    {"top_bottom", RenderStereoMode::SPLIT_HORIZONTAL},
    {"bottom_top", RenderStereoMode::SPLIT_HORIZONTAL},
    {"checkerboard_rl", RenderStereoMode::CHECKERBOARD},
    {"checkerboard_lr", RenderStereoMode::CHECKERBOARD},
    {"row_interleaved_rl", RenderStereoMode::INTERLACED},
    {"row_interleaved_lr", RenderStereoMode::INTERLACED},
    {"col_interleaved_rl", RenderStereoMode::OFF}, // unsupported
    {"col_interleaved_lr", RenderStereoMode::OFF}, // unsupported
    {"anaglyph_cyan_red", RenderStereoMode::ANAGLYPH_RED_CYAN},
    {"anaglyph_green_magenta", RenderStereoMode::ANAGLYPH_GREEN_MAGENTA},
    {"anaglyph_yellow_blue", RenderStereoMode::ANAGLYPH_YELLOW_BLUE},
    {"block_lr", RenderStereoMode::OFF}, // unsupported
    {"block_rl", RenderStereoMode::OFF}, // unsupported
    {}};

static const struct StereoModeMap StringToGuiModeMap[] = {
    {"off", RenderStereoMode::OFF},
    {"split_vertical", RenderStereoMode::SPLIT_VERTICAL},
    // Hades: side by side with each eye whole (StereoOutputChoice.h)
    {"split_vertical_full", RenderStereoMode::SPLIT_VERTICAL_FULL},
    {"side_by_side_full", RenderStereoMode::SPLIT_VERTICAL_FULL}, // alias
    {"side_by_side", RenderStereoMode::SPLIT_VERTICAL}, // alias
    {"sbs", RenderStereoMode::SPLIT_VERTICAL}, // alias
    {"split_horizontal", RenderStereoMode::SPLIT_HORIZONTAL},
    {"over_under", RenderStereoMode::SPLIT_HORIZONTAL}, // alias
    {"tab", RenderStereoMode::SPLIT_HORIZONTAL}, // alias
    {"row_interleaved", RenderStereoMode::INTERLACED},
    {"interlaced", RenderStereoMode::INTERLACED}, // alias
    {"checkerboard", RenderStereoMode::CHECKERBOARD},
    {"anaglyph_cyan_red", RenderStereoMode::ANAGLYPH_RED_CYAN},
    {"anaglyph_green_magenta", RenderStereoMode::ANAGLYPH_GREEN_MAGENTA},
    {"anaglyph_yellow_blue", RenderStereoMode::ANAGLYPH_YELLOW_BLUE},
    {"hardware_based", RenderStereoMode::HARDWAREBASED},
    {"monoscopic", RenderStereoMode::MONO},
    {}};

CStereoscopicsManager::CStereoscopicsManager()
  : m_settings(CServiceBroker::GetSettingsComponent()->GetSettings())
{
  m_stereoModeSetByUser = RenderStereoMode::UNDEFINED;
  m_lastStereoModeSetByUser = RenderStereoMode::UNDEFINED;

  //! @todo Move this to Initialize() to avoid potential problems in ctor
  m_settings->GetSettingsManager()->RegisterCallback(
      this, {CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE,
             CSettings::SETTING_VIDEOSCREEN_HADESTWOPICTURES});
}

CStereoscopicsManager::~CStereoscopicsManager(void)
{
  m_settings->GetSettingsManager()->UnregisterCallback(this);
}

void CStereoscopicsManager::Initialize()
{
  // turn off stereo mode on XBMC startup
  SetStereoMode(RenderStereoMode::OFF);
}

RenderStereoMode CStereoscopicsManager::GetStereoMode(void) const
{
  return static_cast<RenderStereoMode>(
      m_settings->GetInt(CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE));
}

void CStereoscopicsManager::SetStereoModeByUser(const RenderStereoMode mode)
{
  // only update last user mode if desired mode is different from current
  if (mode != m_stereoModeSetByUser)
    m_lastStereoModeSetByUser = m_stereoModeSetByUser;

  m_stereoModeSetByUser = mode;
  // Hades: a 3D mode that the user chooses tries again what the driver refused (frame packing above
  // all, issue #33; STEREO_OUTPUT::ChoiceRetriesRefused()). Where the way of drawing changes with it,
  // the resolution is set again for it; where it does not, it is set again here.
  const RenderStereoMode before = GetStereoMode();
  const bool retried = KODI::GUILIB::STEREO_OUTPUT::ChoiceRetriesRefused(mode) &&
                       CServiceBroker::GetWinSystem()->RetryRefusedStereoOutput();
  SetStereoMode(mode);
  if (retried && GetStereoMode() == before)
    CServiceBroker::GetAppMessenger()->PostMsg(
        TMSG_SETVIDEORESOLUTION,
        static_cast<int>(CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution()), 1);
}

void CStereoscopicsManager::SetStereoMode(const RenderStereoMode mode)
{
  RenderStereoMode currentMode = GetStereoMode();
  RenderStereoMode applyMode = mode;

  // resolve automatic mode before applying
  if (mode == RenderStereoMode::AUTO)
    applyMode = GetStereoModeOfPlayingVideo();

  // Hades: side by side with each eye whole is drawn side by side, and goes out in a mode twice as
  // wide where the display has one (CWinSystem::SetStereoWholeEyes()); anything else asks for none
  const bool wholeEyes = mode == RenderStereoMode::SPLIT_VERTICAL_FULL;
  applyMode = KODI::GUILIB::STEREO_OUTPUT::DrawnFor(applyMode);
  const bool wholeEyesChanged = std::exchange(m_wholeEyesAsked, wholeEyes) != wholeEyes;
  m_wholeEyesShown = CServiceBroker::GetWinSystem()->SetStereoWholeEyes(wholeEyes);

  // Hades: on a display that shows two pictures side by side by itself (AR glasses in 3D), no 3D and
  // the automatic mode are drawn side by side, each eye whole in its half, so that the interface and
  // a 2D video are seen whole (STEREO_OUTPUT::OnTwoPictureDisplay()); said when it starts and ends
  const RenderStereoMode floored = KODI::GUILIB::STEREO_OUTPUT::OnTwoPictureDisplay(
      applyMode, TwoPicturesFollowed(), mode == RenderStereoMode::AUTO);
  const bool twoPictures = floored != applyMode;
  if (twoPictures)
    m_twoPicturesAsked = mode;
  if (m_twoPicturesInUse.exchange(twoPictures) != twoPictures)
    CLog::Log(LOGINFO, "StereoscopicsManager: {}",
              twoPictures ? "the display shows two pictures side by side (AR glasses in 3D): the "
                            "interface, 2D videos and the automatic mode are drawn side by side, "
                            "full width, so that each eye sees them whole (\"Side by side on AR "
                            "glasses\" is on)"
                          : "side by side for a display that shows two pictures is no longer in use");
  applyMode = floored;

  // Hades: a display takes frame packing, the layout that keeps every line of both eyes, only
  // with the eyes one above the other. Side by side of the automatic mode (the video's own) is
  // drawn one above the other where the window system says that this gives frame packing. The
  // picture is the same: each eye is cut from the video by the layout of the video, whatever the
  // layout it is drawn in. A layout that the user chose is drawn and sent as chosen: side by side
  // stays side by side, with its own HDMI signal (STEREO_OUTPUT::MayDrawForFramePacking()).
  const RenderStereoMode wanted = applyMode;
  applyMode = CServiceBroker::GetWinSystem()->GetStereoOutputArrangement(
      applyMode, mode == RenderStereoMode::AUTO);

  // Hades: the mode in use asked for again (a stream change, the same mode chosen) is named for what
  // asks for it now (LabelOfOutput(), STEREO_OUTPUT::EntryOfModeInUse())
  if (applyMode == currentMode)
  {
    m_drawnForFramePacking = KODI::GUILIB::STEREO_OUTPUT::DrawnForFramePacking(applyMode, wanted);
    m_automaticInUse = mode == RenderStereoMode::AUTO; // (STEREO_OUTPUT::EntryOfModeInUse())
  }

  if (applyMode != currentMode && applyMode >= RenderStereoMode::OFF)
  {
    if (CServiceBroker::GetRenderSystem()->SupportsStereo(applyMode))
    {
      // (before the setting: its change applies the mode, and says it, ApplyStereoMode())
      m_drawnForFramePacking = KODI::GUILIB::STEREO_OUTPUT::DrawnForFramePacking(applyMode, wanted);
      m_automaticInUse = mode == RenderStereoMode::AUTO;
      if (wanted == RenderStereoMode::SPLIT_VERTICAL && mode != RenderStereoMode::AUTO &&
          !twoPictures)
        CLog::Log(LOGINFO,
                  "StereoscopicsManager: side by side as chosen (not the automatic mode): it is "
                  "drawn and sent side by side, also where the display takes frame packing");
      // (Hades: a change of the setting from here: OnSettingChanged())
      m_settingFromHere = true;
      m_settings->SetInt(CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE,
                         static_cast<int>(applyMode));
      m_settingFromHere = false;
    }
  }
  // Hades: side by side drawn as before, asked to go out with each eye whole or no longer: the same
  // layout in another mode, for which the resolution is set once more (UpdateStereoOutput()), and
  // said
  else if (wholeEyesChanged && applyMode == currentMode &&
           applyMode == RenderStereoMode::SPLIT_VERTICAL)
  {
    // Hades: where the frame of the video's resolution is itself two whole pictures side by side
    // (STEREO_OUTPUT::WholeEyesFrame(): AR glasses in 3D, 3840x1200), side by side goes out with each
    // eye whole, asked for or not (CWinSystem::SetStereoWholeEyes()): the output stays as it is, and
    // nothing is set again
    const RESOLUTION_INFO frame = CDisplaySettings::GetInstance().GetResolutionInfo(
        CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution());
    if (KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(frame.iScreenWidth, frame.iScreenHeight))
      CLog::Log(LOGINFO,
                "StereoscopicsManager: side by side, full width {}: the frame of the display "
                "({}x{}) is two whole pictures side by side, so side by side goes out with each "
                "eye whole either way, and the output stays as it is",
                wholeEyes ? "asked" : "no longer asked", frame.iScreenWidth, frame.iScreenHeight);
    else
    {
      CLog::Log(LOGINFO, "StereoscopicsManager: side by side {}",
                wholeEyes ? (m_wholeEyesShown ? "with each eye whole, in a mode twice as wide"
                                              : "with each eye whole asked, but the display has no "
                                                "mode twice as wide at this refresh rate")
                          : "as half of the width each, no longer with each eye whole");
      CServiceBroker::GetAppMessenger()->PostMsg(
          TMSG_SETVIDEORESOLUTION,
          static_cast<int>(CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution()),
          1);
    }
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36501),
        LabelOfOutput(applyMode));
  }
}

bool CStereoscopicsManager::TwoPicturesFollowed() const
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->ShowsTwoPictures() &&
         m_settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESTWOPICTURES);
}

void CStereoscopicsManager::FollowTwoPictures()
{
  const bool twoPictures = TwoPicturesFollowed();
  // (only from no 3D: a 3D mode in use is left as it is until it ends)
  if (twoPictures && !m_twoPicturesInUse && GetStereoMode() == RenderStereoMode::OFF)
  {
    CLog::Log(LOGINFO, "StereoscopicsManager: the display now shows two pictures side by side (AR "
                       "glasses switched to 3D): the interface goes side by side, full width");
    SetStereoMode(RenderStereoMode::OFF);
  }
  else if (!twoPictures && m_twoPicturesInUse)
  {
    const RenderStereoMode asked = m_twoPicturesAsked;
    CLog::Log(LOGINFO,
              "StereoscopicsManager: the display no longer shows two pictures side by side, or "
              "\"Side by side on AR glasses\" is off: back to {}",
              asked == RenderStereoMode::AUTO ? "the automatic mode" : "2D");
    SetStereoMode(asked);
  }
}

RenderStereoMode CStereoscopicsManager::GetNextSupportedStereoMode(
    const RenderStereoMode currentMode, int step) const
{
  RenderStereoMode mode = currentMode;

  do
  {
    mode = static_cast<RenderStereoMode>((static_cast<int>(mode) + step) %
                                         static_cast<int>(RenderStereoMode::COUNT));

    if (CServiceBroker::GetRenderSystem()->SupportsStereo(mode))
      break;
  } while (mode != currentMode);

  return mode;
}

std::string CStereoscopicsManager::DetectStereoModeByString(const std::string &needle) const
{
  std::string stereoMode;
  const std::string& searchString(needle);
  CRegExp re(true);

  if (!re.RegComp(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_3d.c_str()))
  {
    CLog::Log(
        LOGERROR, "{}: Invalid RegExp for matching 3d content:'{}'", __FUNCTION__,
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_3d);
    return stereoMode;
  }

  if (re.RegFind(searchString) == -1)
    return stereoMode;    // no match found for 3d content, assume mono mode

  if (!re.RegComp(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_sbs.c_str()))
  {
    CLog::Log(
        LOGERROR, "{}: Invalid RegExp for matching 3d SBS content:'{}'", __FUNCTION__,
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_sbs);
    return stereoMode;
  }

  if (re.RegFind(searchString) > -1)
  {
    stereoMode = "left_right";
    return stereoMode;
  }

  if (!re.RegComp(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_tab.c_str()))
  {
    CLog::Log(
        LOGERROR, "{}: Invalid RegExp for matching 3d TAB content:'{}'", __FUNCTION__,
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_stereoscopicregex_tab);
    return stereoMode;
  }

  if (re.RegFind(searchString) > -1)
    stereoMode = "top_bottom";

  return stereoMode;
}

RenderStereoMode CStereoscopicsManager::GetStereoModeByUserChoice() const
{
  RenderStereoMode mode = GetStereoMode();

  // if no stereo mode is set already, suggest mode of current video by preselecting it
  if (mode == RenderStereoMode::OFF)
    mode = GetStereoModeOfPlayingVideo();

  // Hades: over/under drawn for frame packing is the automatic mode's: "Same as movie" is the entry
  // preselected, named with the output, and kept when the list is closed without a choice (issue #33)
  const RenderStereoMode entryInUse =
      KODI::GUILIB::STEREO_OUTPUT::EntryOfModeInUse(mode, m_drawnForFramePacking, m_automaticInUse);

  CGUIDialogSelect* pDlgSelect = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  pDlgSelect->Reset();

  // "Select stereoscopic 3D mode"
  pDlgSelect->SetHeading(
      CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36528)});

  // prepare selectable stereo modes
  std::vector<RenderStereoMode> selectableModes;
  for (int i = static_cast<int>(RenderStereoMode::OFF);
       i < static_cast<int>(RenderStereoMode::COUNT); ++i)
  {
    RenderStereoMode selectableMode = static_cast<RenderStereoMode>(i);
    if (CServiceBroker::GetRenderSystem()->SupportsStereo(selectableMode))
    {
      selectableModes.push_back(selectableMode);
      const std::string label = GetLabelForStereoMode(static_cast<RenderStereoMode>(i));
      pDlgSelect->Add(label);
      // (Hades: side by side with each eye whole, where it was asked for, is the one selected)
      if (entryInUse == selectableMode &&
          !(selectableMode == RenderStereoMode::SPLIT_VERTICAL && m_wholeEyesAsked))
        pDlgSelect->SetSelected(label);
    }

    // Hades: side by side with each eye whole after side by side, where the window system has it
    if (i == static_cast<int>(RenderStereoMode::SPLIT_VERTICAL) &&
        CServiceBroker::GetWinSystem()->OffersStereoWholeEyes() &&
        CServiceBroker::GetRenderSystem()->SupportsStereo(RenderStereoMode::SPLIT_VERTICAL))
    {
      selectableModes.push_back(RenderStereoMode::SPLIT_VERTICAL_FULL);
      const std::string label = GetLabelForStereoMode(RenderStereoMode::SPLIT_VERTICAL_FULL);
      pDlgSelect->Add(label);
      if (entryInUse == RenderStereoMode::SPLIT_VERTICAL && m_wholeEyesAsked)
        pDlgSelect->SetSelected(label);
    }

    // inject AUTO pseudo mode after OFF
    if (i == static_cast<int>(RenderStereoMode::OFF))
    {
      selectableModes.push_back(RenderStereoMode::AUTO);
      std::string label = GetLabelForStereoMode(RenderStereoMode::AUTO);
      if (entryInUse == RenderStereoMode::AUTO)
      {
        // (Hades: ... and where the driver refused frame packing, that it did, and that this entry
        // tries it again: CWinSystem::RetryRefusedStereoOutput())
        label += " (" + LabelOfAutomatic(GetStereoModeOfPlayingVideo(), true, mode) +
                 (CServiceBroker::GetWinSystem()->StereoFramePackingRefused()
                      ? "; " + CGUIUtils::GetHadesString(62991, 54991)
                      : std::string()) +
                 ")";
        pDlgSelect->SetSelected(pDlgSelect->Add(label));
      }
      else
      {
        // (Hades: and for a side-by-side video, that it may go out as frame packing, issue #33)
        const RenderStereoMode movie = GetStereoModeOfPlayingVideo();
        if (KODI::GUILIB::STEREO_OUTPUT::NameOfAutomatic(movie, false, false) ==
            KODI::GUILIB::STEREO_OUTPUT::AutomaticName::MOVIE_FRAME_PACKING_IF_TAKEN)
          label += " (" + LabelOfAutomatic(movie, false, mode) + ")";
        pDlgSelect->Add(label);
      }
    }
  }

  pDlgSelect->Open();

  int iItem = pDlgSelect->GetSelectedItem();
  if (iItem > -1 && pDlgSelect->IsConfirmed())
    mode = selectableModes[iItem];
  else
    mode = entryInUse == RenderStereoMode::AUTO ? RenderStereoMode::AUTO : GetStereoMode();

  return mode;
}

RenderStereoMode CStereoscopicsManager::GetStereoModeOfPlayingVideo(void) const
{
  return MovieStereoMode(GetVideoStereoMode());
}

RenderStereoMode CStereoscopicsManager::MovieStereoMode(const std::string& playerMode)
{
  RenderStereoMode mode = RenderStereoMode::OFF;

  if (!playerMode.empty())
  {
    auto convertedMode = ConvertVideoToGuiStereoMode(playerMode);
    if (convertedMode != RenderStereoMode::UNDEFINED)
      mode = convertedMode;
  }

  CLog::Log(LOGDEBUG, "StereoscopicsManager: autodetected stereo mode for movie mode {} is: {}",
            playerMode, ConvertGuiStereoModeToString(mode));
  return mode;
}

std::string CStereoscopicsManager::GetLabelForStereoMode(const RenderStereoMode mode) const
{
  int msgId;
  switch(mode) {
    case RenderStereoMode::AUTO:
      msgId = 36532;
      break;
    case RenderStereoMode::ANAGLYPH_YELLOW_BLUE:
      msgId = 36510;
      break;
    case RenderStereoMode::INTERLACED:
      // Hades: for a passive 3D TV, where Hades interleaves the lines itself
      // (CRenderSystemBase::DrawsInterlacedAsTopAndBottom())
      if (CServiceBroker::GetRenderSystem() &&
          CServiceBroker::GetRenderSystem()->DrawsInterlacedAsTopAndBottom())
        return CGUIUtils::GetHadesString(63531, 55531);
      msgId = 36507;
      break;
    case RenderStereoMode::SPLIT_VERTICAL_FULL:
      // Hades: side by side with each eye whole (StereoOutputChoice.h)
      return CGUIUtils::GetHadesString(63530, 55530);
    case RenderStereoMode::CHECKERBOARD:
      msgId = 36511;
      break;
    case RenderStereoMode::HARDWAREBASED:
      msgId = 36508;
      break;
    case RenderStereoMode::MONO:
      msgId = 36509;
      break;
    default:
      msgId = 36502 + static_cast<int>(mode);
  }

  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(msgId);
}

RenderStereoMode CStereoscopicsManager::GetPreferredPlaybackMode(void) const
{
  return static_cast<RenderStereoMode>(
      m_settings->GetInt(CSettings::SETTING_VIDEOSCREEN_PREFEREDSTEREOSCOPICMODE));
}

RenderStereoMode CStereoscopicsManager::ConvertVideoToGuiStereoMode(const std::string& mode)
{
  size_t i = 0;
  while (VideoModeToGuiModeMap[i].name)
  {
    if (mode == VideoModeToGuiModeMap[i].name)
      return VideoModeToGuiModeMap[i].mode;
    ++i;
  }
  return RenderStereoMode::UNDEFINED;
}

RenderStereoMode CStereoscopicsManager::ConvertStringToGuiStereoMode(const std::string& mode)
{
  size_t i = 0;
  while (StringToGuiModeMap[i].name)
  {
    if (mode == StringToGuiModeMap[i].name)
      return StringToGuiModeMap[i].mode;
    ++i;
  }
  return ConvertVideoToGuiStereoMode(mode);
}

const char* CStereoscopicsManager::ConvertGuiStereoModeToString(const RenderStereoMode mode)
{
  size_t i = 0;
  while (StringToGuiModeMap[i].name)
  {
    if (StringToGuiModeMap[i].mode == mode)
      return StringToGuiModeMap[i].name;
    ++i;
  }
  return "";
}

std::string CStereoscopicsManager::NormalizeStereoMode(const std::string& mode)
{
  if (!mode.empty() && mode != "mono")
  {
    auto guiMode = ConvertStringToGuiStereoMode(mode);

    if (guiMode != RenderStereoMode::UNDEFINED)
      return ConvertGuiStereoModeToString((RenderStereoMode)guiMode);
    else
      return mode;
  }

  return "mono";
}

CAction CStereoscopicsManager::ConvertActionCommandToAction(const std::string &command, const std::string &parameter)
{
  std::string cmd = command;
  std::string para = parameter;
  StringUtils::ToLower(cmd);
  StringUtils::ToLower(para);
  if (cmd == "setstereomode")
  {
    int actionId = -1;
    if (para == "next")
      actionId = ACTION_STEREOMODE_NEXT;
    else if (para == "previous")
      actionId = ACTION_STEREOMODE_PREVIOUS;
    else if (para == "toggle")
      actionId = ACTION_STEREOMODE_TOGGLE;
    else if (para == "select")
      actionId = ACTION_STEREOMODE_SELECT;
    else if (para == "tomono")
      actionId = ACTION_STEREOMODE_TOMONO;

    // already have a valid actionID return it
    if (actionId > -1)
      return CAction(actionId);

    // still no valid action ID, check if parameter is a supported stereomode
    if (ConvertStringToGuiStereoMode(para) != RenderStereoMode::UNDEFINED)
      return CAction(ACTION_STEREOMODE_SET, para);
  }
  return CAction(ACTION_NONE);
}

void CStereoscopicsManager::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == NULL)
    return;

  const std::string &settingId = setting->GetId();

  // Hades: side by side on AR glasses turned on or off: followed on the GUI thread
  if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESTWOPICTURES)
  {
    if (CGUIComponent* gui = CServiceBroker::GetGUI())
      gui->GetWindowManager().SendThreadMessage(
          CGUIMessage(GUI_MSG_HADES_STEREO, 0, 0, STEREO_STEP_TWO_PICTURES));
    return;
  }

  if (settingId == CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE)
  {
    // Hades: side by side with each eye whole chosen in the list of the mode in use, or by JSON-RPC
    // (CDisplaySettings::SettingOptionsStereoscopicModesFiller()): the choice of the user that it is
    // in the list of 3D modes (SetStereoModeByUser()), made on the GUI thread once this change is
    // over. SetStereoMode() sets the setting to the layout it draws, side by side; no mode is applied
    // for the pseudo mode, which no renderer knows.
    if (!m_settingFromHere && GetStereoMode() == RenderStereoMode::SPLIT_VERTICAL_FULL)
    {
      CLog::Log(LOGDEBUG, "StereoscopicsManager: side by side with each eye whole chosen in the "
                          "setting of the mode in use");
      if (CGUIComponent* gui = CServiceBroker::GetGUI())
        gui->GetWindowManager().SendThreadMessage(
            CGUIMessage(GUI_MSG_HADES_STEREO, 0, 0, STEREO_STEP_WHOLE_EYES_CHOSEN));
      return;
    }
    // Hades: a mode set elsewhere than SetStereoMode() (the list of the current mode, JSON-RPC) asks
    // for no output of side by side with each eye whole
    if (!m_settingFromHere && m_wholeEyesAsked)
    {
      m_wholeEyesAsked = false;
      m_wholeEyesShown = CServiceBroker::GetWinSystem()->SetStereoWholeEyes(false);
    }
    // Hades: ... and is drawn as it is set, not as side by side for a display that shows
    // two pictures (OnTwoPictureDisplay()): that is no longer in use, so the mode asked
    // before it is not set over this one when such a display goes (FollowTwoPictures()).
    // No 3D set so on such a display is drawn side by side, as it is from anywhere else:
    // the display is followed again on the GUI thread once this change is over.
    if (!m_settingFromHere)
    {
      if (m_twoPicturesInUse.exchange(false))
        CLog::Log(LOGINFO,
                  "StereoscopicsManager: side by side for a display that shows two pictures is "
                  "no longer in use: the 3D mode was set in its setting");
      if (TwoPicturesFollowed())
      {
        if (CGUIComponent* gui = CServiceBroker::GetGUI())
          gui->GetWindowManager().SendThreadMessage(
              CGUIMessage(GUI_MSG_HADES_STEREO, 0, 0, STEREO_STEP_TWO_PICTURES));
      }
    }
    // Hades: over/under drawn for frame packing is named so, by every reader, for as long as the mode
    // that SetStereoMode() set is in use; a change of the setting from anywhere else is the mode it
    // is
    m_drawnForFramePacking =
        KODI::GUILIB::STEREO_OUTPUT::KeptForFramePacking(m_drawnForFramePacking, m_settingFromHere);
    // (Hades: ... and so is the mode that the automatic mode set)
    if (!m_settingFromHere)
      m_automaticInUse = false;
    RenderStereoMode mode = GetStereoMode();
    CLog::Log(LOGDEBUG, "StereoscopicsManager: stereo mode setting changed to {}",
              ConvertGuiStereoModeToString(mode));
    ApplyStereoMode(mode);
  }
}

bool CStereoscopicsManager::OnMessage(CGUIMessage &message)
{
  switch (message.GetMessage())
  {
  case GUI_MSG_PLAYBACK_STOPPED:
  case GUI_MSG_PLAYLISTPLAYER_STOPPED:
    OnPlaybackStopped();
    // Hades: the question about a video that is over is taken away (AskStereoMode())
    if (m_asking)
    {
      m_askedOfOver = true;
      if (CGUIComponent* gui = CServiceBroker::GetGUI())
        if (CGUIDialogSelect* dialog =
                gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT))
          dialog->Close(true);
    }
    break;
  // Hades: a step left to the GUI thread (GUI_MSG_HADES_STEREO)
  case GUI_MSG_HADES_STEREO:
    if (message.GetParam1() == STEREO_STEP_WHOLE_EYES_CHOSEN)
      SetStereoModeByUser(RenderStereoMode::SPLIT_VERTICAL_FULL);
    else if (message.GetParam1() == STEREO_STEP_TWO_PICTURES)
      FollowTwoPictures();
    else if (message.GetParam1() == STEREO_STEP_ASK)
      AskStereoMode();
    return true;
  // Hades: the resolutions were made again or another one set (a display plugged in, AR glasses
  // switched to or from 3D): followed on the GUI thread, as this comes under the lock of the
  // graphics context
  case GUI_MSG_NOTIFY_ALL:
    if (message.GetParam1() == GUI_MSG_WINDOW_RESIZE)
    {
      if (CGUIComponent* gui = CServiceBroker::GetGUI())
        gui->GetWindowManager().SendThreadMessage(
            CGUIMessage(GUI_MSG_HADES_STEREO, 0, 0, STEREO_STEP_TWO_PICTURES));
    }
    break;
  }

  return false;
}

void CStereoscopicsManager::SwapEyes()
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  uint32_t told = 66963; // nothing is shown in 3D now
  if (KODI::GUILIB::STEREO_OUTPUT::TwoEyes(gfx.GetStereoMode()))
  {
    const bool swapped = !gfx.EyesSwapped();
    gfx.SetEyesSwapped(swapped);
    // (all of the next frames: also what the buffers hold of the ones before, and a video that is paused)
    if (CGUIComponent* gui = CServiceBroker::GetGUI())
      gui->GetWindowManager().MarkDirty();
    CLog::Log(LOGINFO, "StereoscopicsManager: {}",
              swapped ? "the eyes are swapped, until they are swapped again or Kodi ends: each view goes "
                        "to the place of the other eye"
                      : "the eyes are no longer swapped");
    told = swapped ? 66961 : 66962;
  }
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(36501),
                                        strings.Get(told));
}

namespace
{
//! Hades: the slider of the depth of the whole 3D picture: what it shows is what is seen
class CPictureDepthSlider : public ISliderCallback
{
public:
  void OnSliderChange(void* data, CGUISliderControl* slider) override
  {
    const int value = static_cast<int>(std::lround(slider->GetFloatValue()));
    slider->SetTextValue(StringUtils::Format("{}", value));
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH) != value)
      settings->SetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH, value);
  }
};
} // namespace

void CStereoscopicsManager::AskPictureDepth()
{
  auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  if (!KODI::GUILIB::STEREO_OUTPUT::TwoEyes(
          CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode()))
  {
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(36501),
                                          strings.Get(66966));
    return;
  }
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int before = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH);
  constexpr float LIMIT = static_cast<float>(KODI::STEREODEPTH::PICTURE_DEPTH_LIMIT);
  CPictureDepthSlider callback;
  CGUIDialogSlider::ShowAndGetInput(strings.Get(66964), static_cast<float>(before), -LIMIT, 1.0f,
                                    LIMIT, &callback);
  const int now = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH);
  if (now == before)
    return;
  settings->Save();
  CLog::Log(LOGINFO,
            "StereoscopicsManager: the depth of the whole 3D picture is {} thousandths of its width now "
            "(it was {}): more is nearer",
            now, before);
}

bool CStereoscopicsManager::StartsIn3D() const
{
  return KODI::GUILIB::STEREO_OUTPUT::StartsIn3D(
      GetStereoMode(), m_settings->GetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE),
      GetPreferredPlaybackMode(), m_settings->GetBool(CSettings::SETTING_VIDEOPLAYER_QUITSTEREOMODEONSTOP));
}

bool CStereoscopicsManager::EyesSwapped() const
{
  return CServiceBroker::GetWinSystem()->GetGfxContext().EyesSwapped();
}

bool CStereoscopicsManager::OnAction(const CAction &action)
{
  RenderStereoMode mode = GetStereoMode();

  // Hades: a step is a choice of the user, drawn as chosen (SetStereoMode()): from over/under
  // drawn for frame packing, the next step is side by side, sent side by side
  const auto stepFrom = [this, mode](int step) { return GetNextSupportedStereoMode(mode, step); };

  if (action.GetID() == ACTION_STEREOMODE_NEXT)
  {
    SetStereoModeByUser(stepFrom(1));
    return true;
  }
  else if (action.GetID() == ACTION_STEREOMODE_PREVIOUS)
  {
    SetStereoModeByUser(stepFrom(static_cast<int>(RenderStereoMode::COUNT) - 1));
    return true;
  }
  else if (action.GetID() == ACTION_STEREOMODE_TOGGLE)
  {
    if (mode == RenderStereoMode::OFF)
    {
      RenderStereoMode targetMode = GetPreferredPlaybackMode();

      // if user selected a specific mode before, make sure to
      // switch back into that mode on toggle.
      if (m_stereoModeSetByUser != RenderStereoMode::UNDEFINED)
      {
        // if user mode is set to OFF, he manually turned it off before. In this case use the last user applied mode
        if (m_stereoModeSetByUser != RenderStereoMode::OFF)
          targetMode = m_stereoModeSetByUser;
        else if (m_lastStereoModeSetByUser != RenderStereoMode::UNDEFINED &&
                 m_lastStereoModeSetByUser != RenderStereoMode::OFF)
          targetMode = m_lastStereoModeSetByUser;
      }

      SetStereoModeByUser(targetMode);
    }
    else
    {
      SetStereoModeByUser(RenderStereoMode::OFF);
    }
    return true;
  }
  else if (action.GetID() == ACTION_STEREOMODE_SELECT)
  {
    SetStereoModeByUser(GetStereoModeByUserChoice());
    return true;
  }
  else if (action.GetID() == ACTION_STEREOMODE_TOMONO)
  {
    if (mode == RenderStereoMode::MONO)
    {
      RenderStereoMode targetMode = GetPreferredPlaybackMode();

      // if we have an old userdefined stereomode, use that one as toggle target
      if (m_stereoModeSetByUser != RenderStereoMode::UNDEFINED)
      {
        // if user mode is set to OFF, he manually turned it off before. In this case use the last user applied mode
        if (m_stereoModeSetByUser != RenderStereoMode::OFF && m_stereoModeSetByUser != mode)
          targetMode = m_stereoModeSetByUser;
        else if (m_lastStereoModeSetByUser != RenderStereoMode::UNDEFINED &&
                 m_lastStereoModeSetByUser != RenderStereoMode::OFF &&
                 m_lastStereoModeSetByUser != mode)
          targetMode = m_lastStereoModeSetByUser;
      }

      SetStereoModeByUser(targetMode);
    }
    else
    {
      SetStereoModeByUser(RenderStereoMode::MONO);
    }
    return true;
  }
  else if (action.GetID() == ACTION_STEREO_SWAP_EYES) // (Hades)
  {
    SwapEyes();
    return true;
  }
  else if (action.GetID() == ACTION_STEREO_PICTURE_DEPTH) // (Hades)
  {
    AskPictureDepth();
    return true;
  }
  else if (action.GetID() == ACTION_STEREOMODE_SET)
  {
    auto stereoMode = ConvertStringToGuiStereoMode(action.GetName());
    if (stereoMode != RenderStereoMode::UNDEFINED)
      SetStereoModeByUser(stereoMode);
    return true;
  }

  return false;
}

void CStereoscopicsManager::ApplyStereoMode(const RenderStereoMode mode, bool notify)
{
  RenderStereoMode currentMode = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
  CLog::Log(LOGDEBUG,
            "StereoscopicsManager::ApplyStereoMode: trying to apply stereo mode. Current: {} | "
            "Target: {}",
            ConvertGuiStereoModeToString(currentMode), ConvertGuiStereoModeToString(mode));
  if (currentMode != mode)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoMode(mode);
    CLog::Log(LOGDEBUG, "StereoscopicsManager: stereo mode changed to {}",
              ConvertGuiStereoModeToString(mode));
    TellShownIn3D();
    {
      const auto& components = CServiceBroker::GetAppComponents();
      const auto appPlayer = components.GetComponent<CApplicationPlayer>();
      if (appPlayer && !appPlayer->IsPlaying())
      {
        // Hades: what the list says of the resolution in use, which is what a resolution is
        // chosen by. (While that resolution has a 3D output, GetResInfo() without a
        // resolution tells of the frame of that output.)
        const RESOLUTION_INFO curInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(
            CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution());
        const bool is3D = (mode != RenderStereoMode::OFF && mode != RenderStereoMode::MONO);
        RESOLUTION res = CResolutionUtils::ChooseBestResolution(
            curInfo.fRefreshRate, curInfo.iScreenWidth, curInfo.iScreenHeight, is3D);
        CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(res, true);
      }
    }

    // Hades: over/under drawn for frame packing is said as frame packing, and side by side with each
    // eye whole as such, what goes to the display (LabelOfOutput())
    if (notify)
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36501),
          LabelOfOutput(mode));
  }
}

std::string CStereoscopicsManager::GetLabelOfModeInUse() const
{
  return LabelOfOutput(GetStereoMode());
}

std::string CStereoscopicsManager::LabelOfOutput(RenderStereoMode mode) const
{
  // (STEREO_OUTPUT::DrawnForFramePacking())
  if (mode == RenderStereoMode::SPLIT_HORIZONTAL && m_drawnForFramePacking)
    return CGUIUtils::GetHadesString(62990, 54990);
  // (CWinSystem::SetStereoWholeEyes(): asked, and possible for the resolution of the video)
  if (mode == RenderStereoMode::SPLIT_VERTICAL && m_wholeEyesShown)
    return GetLabelForStereoMode(RenderStereoMode::SPLIT_VERTICAL_FULL);
  return GetLabelForStereoMode(mode);
}

std::string CStereoscopicsManager::LabelOfAutomatic(RenderStereoMode movie,
                                                    bool inUse,
                                                    RenderStereoMode mode) const
{
  using KODI::GUILIB::STEREO_OUTPUT::AutomaticName;
  switch (KODI::GUILIB::STEREO_OUTPUT::NameOfAutomatic(movie, inUse, m_drawnForFramePacking))
  {
    case AutomaticName::SENT_AS_FRAME_PACKING:
      return CGUIUtils::GetHadesString(63846, 55846);
    case AutomaticName::OUTPUT:
      return LabelOfOutput(mode);
    case AutomaticName::MOVIE_FRAME_PACKING_IF_TAKEN:
      return GetLabelForStereoMode(movie) + "; " + CGUIUtils::GetHadesString(63847, 55847);
    case AutomaticName::MOVIE:
    default:
      return GetLabelForStereoMode(movie);
  }
}

std::string CStereoscopicsManager::GetVideoStereoMode() const
{
  std::string playerMode;

  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsPlaying())
    playerMode = CServiceBroker::GetDataCacheCore().GetVideoStereoMode();

  return playerMode;
}

void CStereoscopicsManager::OnStreamChange()
{
  STEREOSCOPIC_PLAYBACK_MODE playbackMode = static_cast<STEREOSCOPIC_PLAYBACK_MODE>(m_settings->GetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE));
  RenderStereoMode mode = GetStereoMode();

  // early return if playback mode should be ignored and we're in no stereoscopic mode right now
  if (playbackMode == STEREOSCOPIC_PLAYBACK_MODE_IGNORE && mode == RenderStereoMode::OFF)
    return;

  const std::string playerMode = GetVideoStereoMode();
  if (playerMode.empty() || playerMode == "mono")
  {
    // exit stereo mode if started item is not stereoscopic
    // and if user prefers to stop 3D playback when movie is finished
    if (mode != RenderStereoMode::OFF &&
        m_settings->GetBool(CSettings::SETTING_VIDEOPLAYER_QUITSTEREOMODEONSTOP))
      SetStereoMode(RenderStereoMode::OFF);
    return;
  }

  // if we're not in stereomode yet, restore previously selected stereo mode in case it was user selected
  if (m_stereoModeSetByUser != RenderStereoMode::UNDEFINED)
  {
    SetStereoMode(m_stereoModeSetByUser);
    return;
  }

  RenderStereoMode preferred = GetPreferredPlaybackMode();
  RenderStereoMode playing = MovieStereoMode(playerMode);

  if (mode != RenderStereoMode::OFF)
  {
    // don't change mode if user selected to not exit stereomode on playback stop
    // users selecting this option usually have to manually switch their TV into 3D mode
    // and would be annoyed by having to switch TV modes when next movies comes up
    // @todo probably add a new setting for just this behavior
    if (m_settings->GetBool(CSettings::SETTING_VIDEOPLAYER_QUITSTEREOMODEONSTOP) == false)
      return;

    // only change to new stereo mode if not yet in preferred stereo mode
    if (mode == preferred || (preferred == RenderStereoMode::AUTO && mode == playing))
      return;
  }

  switch (playbackMode)
  {
  case STEREOSCOPIC_PLAYBACK_MODE_ASK: // Ask
    // Hades: on the GUI thread. This runs on the thread of the player's events, which the end of the
    // player waits for: with the question open in it, Stop waited for its answer for ever.
    if (CGUIComponent* gui = CServiceBroker::GetGUI())
      gui->GetWindowManager().SendThreadMessage(
          CGUIMessage(GUI_MSG_HADES_STEREO, 0, 0, STEREO_STEP_ASK));
    break;
  case STEREOSCOPIC_PLAYBACK_MODE_PREFERRED: // Stereoscopic
    SetStereoMode(preferred);
    break;
  case 2: // Mono
    SetStereoMode(RenderStereoMode::MONO);
    break;
  default:
    break;
  }
}

void CStereoscopicsManager::TellShownIn3D() const
{
  // (not of a video that ends: 3D ends with it)
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (appPlayer && appPlayer->IsPlayingVideo())
    KODI::SETTINGS::PROFILES::SetShownIn3D(KODI::GUILIB::STEREO_OUTPUT::TwoEyes(GetStereoMode()));
}

void CStereoscopicsManager::AskStereoMode()
{
  if (m_asking)
  {
    m_askAgain = true;
    return;
  }
  const std::string playerMode = GetVideoStereoMode();
  if (playerMode.empty() || playerMode == "mono")
    return;
  RenderStereoMode mode = GetStereoMode();
  const RenderStereoMode preferred = GetPreferredPlaybackMode();
  const RenderStereoMode playing = MovieStereoMode(playerMode);

  // The player also sends AV changes for audio and subtitles. After Back, another
  // notification for the same layout must not pause the movie and reopen the dialog.
  // Consume the change before opening so a new layout during the dialog stays pending.
  if (!CServiceBroker::GetDataCacheCore().ConsumeVideoStereoModeChange(playerMode))
    return;

  m_asking = true;
  m_askedOfOver = false;
  CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_PAUSE);

  CGUIDialogSelect* pDlgSelect = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  pDlgSelect->Reset();
  pDlgSelect->SetHeading(
      CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36527)});

  int idx_playing   = -1;

  // add choices
  // (Hades: the automatic mode, preferred or offered, says what goes out for a side-by-side video:
  // STEREO_OUTPUT::NameOfAutomatic(), issue #33)
  std::string preferredLabel = GetLabelForStereoMode(preferred);
  if (preferred == RenderStereoMode::AUTO &&
      KODI::GUILIB::STEREO_OUTPUT::NameOfAutomatic(playing, false, false) ==
          KODI::GUILIB::STEREO_OUTPUT::AutomaticName::MOVIE_FRAME_PACKING_IF_TAKEN)
    preferredLabel += "; " + CGUIUtils::GetHadesString(63847, 55847);
  int idx_preferred = pDlgSelect->Add(
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36524) // preferred
      + " (" + preferredLabel + ")");

  int idx_mono = pDlgSelect->Add(GetLabelForStereoMode(RenderStereoMode::MONO)); // mono / 2d

  if (playing != RenderStereoMode::OFF && playing != preferred &&
      preferred != RenderStereoMode::AUTO &&
      CServiceBroker::GetRenderSystem()->SupportsStereo(playing)) // same as movie
    idx_playing = pDlgSelect->Add(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36532) + " (" +
        LabelOfAutomatic(playing, false, mode) + ")");

  int idx_select =
      pDlgSelect->Add(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
          36531)); // other / select

  pDlgSelect->Open();

  if (pDlgSelect->IsConfirmed())
  {
    int iItem = pDlgSelect->GetSelectedItem();
    if      (iItem == idx_preferred) mode = preferred;
    else if (iItem == idx_mono)
      mode = RenderStereoMode::MONO;
    else if (iItem == idx_playing)
      mode = RenderStereoMode::AUTO;
    else if (iItem == idx_select)    mode = GetStereoModeByUserChoice();

    // (an answer about a video that is over is none for the next one)
    if (!m_askedOfOver)
      SetStereoModeByUser(mode);
  }

  m_asking = false;
  CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_UNPAUSE);

  // (another layout came meanwhile)
  if (std::exchange(m_askAgain, false))
    AskStereoMode();
}

void CStereoscopicsManager::OnPlaybackStopped(void)
{
  RenderStereoMode mode = GetStereoMode();

  if (m_settings->GetBool(CSettings::SETTING_VIDEOPLAYER_QUITSTEREOMODEONSTOP) &&
      mode != RenderStereoMode::OFF)
    SetStereoMode(RenderStereoMode::OFF);

  // reset user modes on playback end to start over new on next playback and not end up in a probably unwanted mode
  if (m_stereoModeSetByUser != RenderStereoMode::OFF)
    m_lastStereoModeSetByUser = m_stereoModeSetByUser;

  m_stereoModeSetByUser = RenderStereoMode::UNDEFINED;
}
