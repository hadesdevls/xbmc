/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIWindowSettingsCategory.h"

#include "GUIPassword.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "SettingsWindowResize.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogNumeric.h"
#include "guilib/GUIUtils.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keymaps/keyboard/KeyIDs.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingSection.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "view/ViewStateSettings.h"
#include "windowing/VideoModeChange.h"
#include "windowing/WinSystem.h"

#include <array>
#include <charconv>
#include <string>

namespace
{
constexpr int SETTINGS_SYSTEM = WINDOW_SETTINGS_SYSTEM - WINDOW_SETTINGS_START;
constexpr int SETTINGS_SERVICE = WINDOW_SETTINGS_SERVICE - WINDOW_SETTINGS_START;
constexpr int SETTINGS_PVR = WINDOW_SETTINGS_MYPVR - WINDOW_SETTINGS_START;
constexpr int SETTINGS_PLAYER = WINDOW_SETTINGS_PLAYER - WINDOW_SETTINGS_START;
constexpr int SETTINGS_MEDIA = WINDOW_SETTINGS_MEDIA - WINDOW_SETTINGS_START;
constexpr int SETTINGS_INTERFACE = WINDOW_SETTINGS_INTERFACE - WINDOW_SETTINGS_START;
constexpr int SETTINGS_GAMES = WINDOW_SETTINGS_MYGAMES - WINDOW_SETTINGS_START;

// These integer settings display a list of formatted values. An ordinary
// text spinner interprets the digits as an index into that list.
bool BrightnessControl(const std::string& id)
{
  return id == CSettings::SETTING_VIDEOSCREEN_HADESDVLLPEAK ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESDVCM40PEAK ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESHDR10LIMIT ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESDVSDRWHITE ||
         id == CSettings::SETTING_VIDEOSCREEN_HADESGUIWHITE;
}

bool BrightnessValue(const std::string& text, int low, int high, int step, int& value)
{
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  return result.ec == std::errc{} && result.ptr == end && step > 0 && value >= low &&
         value <= high && (value - low) % step == 0;
}

constexpr int CONTROL_BTN_LEVELS = 20;

struct SettingGroup
{
  int id;
  std::string name;
};

// clang-format off
const std::array<SettingGroup, 7> s_settingGroupMap = {{
  { SETTINGS_SYSTEM,      "system" },
  { SETTINGS_SERVICE,     "services" },
  { SETTINGS_PVR,         "pvr" },
  { SETTINGS_PLAYER,      "player" },
  { SETTINGS_MEDIA,       "media" },
  { SETTINGS_INTERFACE,   "interface" },
  { SETTINGS_GAMES,       "games" },
}};
// clang-format on
} // unnamed namespace

CGUIWindowSettingsCategory::CGUIWindowSettingsCategory()
    : CGUIDialogSettingsManagerBase(WINDOW_SETTINGS_SYSTEM, "SettingsCategory.xml"),
      m_settings(CServiceBroker::GetSettingsComponent()->GetSettings())
{
  // set the correct ID range...
  m_idRange.clear();
  m_idRange.push_back(WINDOW_SETTINGS_SYSTEM);
  m_idRange.push_back(WINDOW_SETTINGS_SERVICE);
  m_idRange.push_back(WINDOW_SETTINGS_MYPVR);
  m_idRange.push_back(WINDOW_SETTINGS_PLAYER);
  m_idRange.push_back(WINDOW_SETTINGS_MEDIA);
  m_idRange.push_back(WINDOW_SETTINGS_INTERFACE);
  m_idRange.push_back(WINDOW_SETTINGS_MYGAMES);
}

CGUIWindowSettingsCategory::~CGUIWindowSettingsCategory() = default;

bool CGUIWindowSettingsCategory::OnMessage(CGUIMessage &message)
{
  switch (message.GetMessage())
  {
    case GUI_MSG_WINDOW_INIT:
    {
      m_iSection = message.GetParam2() - CGUIDialogSettingsManagerBase::GetID();
      CGUIDialogSettingsManagerBase::OnMessage(message);
      m_returningFromSkinLoad = false;

      if (!message.GetStringParam(0).empty())
        FocusElement(message.GetStringParam(0));

      return true;
    }

    case GUI_MSG_FOCUSED:
    {
      if (!m_returningFromSkinLoad)
        CGUIDialogSettingsManagerBase::OnMessage(message);
      return true;
    }

    case GUI_MSG_LOAD_SKIN:
    {
      if (IsActive())
        m_returningFromSkinLoad = true;
      break;
    }

    case GUI_MSG_NOTIFY_ALL:
    {
      if (message.GetParam1() == GUI_MSG_WINDOW_RESIZE)
      {
        const RESOLUTION videoResolution =
            CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution();
        // Hades: a mode that the player set for its video (its frame rate, Dolby Vision), or one
        // while a video plays, is not the resolution of the interface: saved here it became the
        // one that the player goes back to when the video stops (the settings window open over a
        // video whose mode changes, the next one of a list: a case CroqueMr found). A resolution
        // the user chose is saved by its own setting (CDisplaySettings::OnSettingChanged()). The
        // player sets the mode of a video it opens before it has a video, and waits for it:
        // saving it asked the user to keep it inside the change, which held the player, for good
        // when its busy dialog came above the question. Anything else, also while music plays, is
        // saved as Kodi does (CSettingsWindowResize, KODI::WINDOWING::CVideoModeChange).
        const bool active = IsActive();
        const bool differs =
            active && CDisplaySettings::GetInstance().GetCurrentResolution() != videoResolution;
        const bool playerSetsMode = differs && KODI::WINDOWING::CVideoModeChange::Now();
        const auto appPlayer =
            differs ? CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()
                    : nullptr;
        const bool videoPlays = appPlayer && appPlayer->IsPlayingVideo();
        switch (CSettingsWindowResize::Of(active, differs, playerSetsMode, videoPlays))
        {
          case CSettingsWindowResize::Step::NOTHING:
            break;
          case CSettingsWindowResize::Step::KEEP_PLAYER_MODE:
            CLog::Log(LOGINFO,
                      "Settings: the display went to {}, the mode that the player set for its "
                      "video; the resolution of the interface stays {}, and nobody is asked to "
                      "keep that mode",
                      CDisplaySettings::GetInstance().GetResolutionInfo(videoResolution).strMode,
                      CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
                          CSettings::SETTING_VIDEOSCREEN_SCREENMODE));
            CreateSettings();
            break;
          case CSettingsWindowResize::Step::KEEP_VIDEO_PLAYS:
            CLog::Log(LOGINFO,
                      "Settings: the display went to {} while a video plays; a mode during "
                      "playback is not taken for the resolution of the interface, which stays {}",
                      CDisplaySettings::GetInstance().GetResolutionInfo(videoResolution).strMode,
                      CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
                          CSettings::SETTING_VIDEOSCREEN_SCREENMODE));
            CreateSettings();
            break;
          case CSettingsWindowResize::Step::SAVE:
            CDisplaySettings::GetInstance().SetCurrentResolution(videoResolution, true);
            CreateSettings();
            break;
        }
      }
      break;
    }

    case GUI_MSG_PLAYBACK_STARTED:
    case GUI_MSG_PLAYBACK_ENDED:
    case GUI_MSG_PLAYBACK_STOPPED:
    {
      if (IsActive())
      {
        UpdateSettings();
      }
      break;
    }

    default:
      break;
  }

  return CGUIDialogSettingsManagerBase::OnMessage(message);
}

bool CGUIWindowSettingsCategory::OnAction(const CAction &action)
{
  const int id = action.GetID();
  const bool digit = id >= REMOTE_0 && id <= REMOTE_9;
  if (digit || (id == KEY_UNICODE && action.GetUnicode() >= '0' && action.GetUnicode() <= '9'))
  {
    const auto control = GetSettingControl(GetFocusedControlID());
    const auto setting = control ? control->GetSetting() : nullptr;
    if (setting && setting->GetType() == SettingType::Integer && BrightnessControl(setting->GetId()))
    {
      if (!control->IsEnabled() || !control->GetControl() || !control->GetControl()->CanFocus())
        return true;

      const auto number = std::static_pointer_cast<CSettingInt>(setting);
      const int previous = number->GetValue();
      const auto label = GetLocalizedString(number->GetLabel());
      std::string text(1, digit ? '0' + id - REMOTE_0 : action.GetUnicode());
      // Keep the partial entry out of the settings and the video pipeline.
      // A dialog can outlive the control that opened it.
      if (!CGUIDialogNumeric::ShowAndGetNumber(text, label) || !IsActive() ||
          GetSettingControl(GetFocusedControlID()) != control || !control->IsEnabled() ||
          number->GetValue() != previous)
        return true;

      const int low = number->GetMinimum();
      const int high = number->GetMaximum();
      const int step = number->GetStep();
      int value = 0;
      if (!BrightnessValue(text, low, high, step, value))
        KODI::MESSAGING::HELPERS::ShowOKDialogText(
            CVariant{label}, CVariant{StringUtils::Format(CGUIUtils::GetHadesString(64582, 64582),
                                                        low, high, step)});
      else if (value != previous)
        number->SetValue(value);
      return true;
    }
  }

  switch (action.GetID())
  {
    case ACTION_SETTINGS_LEVEL_CHANGE:
    {
      //Test if we can access the new level
      if (!g_passwordManager.CheckSettingLevelLock(CViewStateSettings::GetInstance().GetNextSettingLevel(), true))
        return false;

      CViewStateSettings::GetInstance().CycleSettingLevel();
      CServiceBroker::GetSettingsComponent()->GetSettings()->Save();

      // try to keep the current position
      std::string oldCategory;
      if (m_iCategory >= 0 && m_iCategory < (int)m_categories.size())
        oldCategory = m_categories[m_iCategory]->GetId();

      SET_CONTROL_LABEL(CONTROL_BTN_LEVELS, 10036 + (int)CViewStateSettings::GetInstance().GetSettingLevel());
      // only re-create the categories, the settings will be created later
      SetupControls(false);

      m_iCategory = 0;
      // try to find the category that was previously selected
      if (!oldCategory.empty())
      {
        for (int i = 0; i < (int)m_categories.size(); i++)
        {
          if (m_categories[i]->GetId() == oldCategory)
          {
            m_iCategory = i;
            break;
          }
        }
      }

      CreateSettings();
      return true;
    }

    default:
      break;
  }

  return CGUIDialogSettingsManagerBase::OnAction(action);
}

bool CGUIWindowSettingsCategory::OnBack(int actionID)
{
  Save();
  return CGUIDialogSettingsManagerBase::OnBack(actionID);
}

void CGUIWindowSettingsCategory::OnWindowLoaded()
{
  SET_CONTROL_LABEL(CONTROL_BTN_LEVELS, 10036 + (int)CViewStateSettings::GetInstance().GetSettingLevel());
  CGUIDialogSettingsManagerBase::OnWindowLoaded();
}

bool CGUIWindowSettingsCategory::ShowCategory(const CSettingCategory& category,
                                              SettingLevel level) const
{
  // Hades: a category none of whose settings is shown here (they are for a display that this one
  // is not, at a level below Expert) is left out of the list, rather than shown empty
  for (const auto& group : category.GetGroups(level))
  {
    for (const auto& setting : group->GetSettings(level))
    {
      if (setting->IsVisible())
        return true;
    }
  }
  return false;
}

int CGUIWindowSettingsCategory::GetSettingLevel() const
{
  return (int)CViewStateSettings::GetInstance().GetSettingLevel();
}

SettingSectionPtr CGUIWindowSettingsCategory::GetSection()
{
  for (const SettingGroup& settingGroup : s_settingGroupMap)
  {
    if (settingGroup.id == m_iSection)
      return m_settings->GetSection(settingGroup.name);
  }

  return NULL;
}

bool CGUIWindowSettingsCategory::Save()
{
  m_settings->Save();

  return true;
}

CSettingsManager* CGUIWindowSettingsCategory::GetSettingsManager() const
{
  return m_settings->GetSettingsManager();
}

void CGUIWindowSettingsCategory::FocusElement(const std::string& elementId)
{
  for (size_t i = 0; i < m_categories.size(); ++i)
  {
    if (m_categories[i]->GetId() == elementId)
    {
      SET_CONTROL_FOCUS(CONTROL_SETTINGS_START_BUTTONS + i, 0);
      return;
    }
    for (const auto& group: m_categories[i]->GetGroups())
    {
      for (const auto& setting : group->GetSettings())
      {
        if (setting->GetId() == elementId)
        {
          SET_CONTROL_FOCUS(CONTROL_SETTINGS_START_BUTTONS + i, 0);

          auto control = GetSettingControl(elementId);
          if (control)
            SET_CONTROL_FOCUS(control->GetID(), 0);
          else
            CLog::Log(LOGERROR,
                      "CGUIWindowSettingsCategory: failed to get control for setting '{}'.",
                      elementId);
          return;
        }
      }
    }
  }
  CLog::Log(LOGERROR,
            "CGUIWindowSettingsCategory: failed to set focus. unknown category/setting id '{}'.",
            elementId);
}
