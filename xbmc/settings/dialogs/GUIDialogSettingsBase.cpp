/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogSettingsBase.h"

#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIColorButtonControl.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/GUIEditControl.h"
#include "guilib/GUIImage.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIRadioButtonControl.h"
#include "guilib/GUISettingsSliderControl.h"
#include "guilib/GUISpinControlEx.h"
#include "guilib/GUIToggleButtonControl.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingControl.h"
#include "settings/lib/SettingSection.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <memory>
#include <set>
#include <string>
#include <vector>
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#endif

#if defined(TARGET_WINDOWS) // disable 4355: 'this' used in base member initializer list
#pragma warning(push)
#pragma warning(disable : 4355)
#endif // defined(TARGET_WINDOWS)

namespace
{
constexpr int CATEGORY_GROUP_ID = 3;
constexpr int SETTINGS_GROUP_ID = 5;

constexpr int CONTROL_DEFAULT_BUTTON = 7;
constexpr int CONTROL_DEFAULT_RADIOBUTTON = 8;
constexpr int CONTROL_DEFAULT_SPIN = 9;
constexpr int CONTROL_DEFAULT_CATEGORY_BUTTON = 10;
constexpr int CONTROL_DEFAULT_SEPARATOR = 11;
constexpr int CONTROL_DEFAULT_EDIT = 12;
constexpr int CONTROL_DEFAULT_SLIDER = 13;
constexpr int CONTROL_DEFAULT_SETTING_LABEL = 14;
constexpr int CONTROL_DEFAULT_COLORBUTTON = 15;

// Hades: GUI_MSG_UPDATE_ITEM with no control and the id of a setting as its string: that setting
// changed on another thread (param1: its value, or one of its properties)
constexpr int SETTING_VALUE_CHANGED_ELSEWHERE = 0;
constexpr int SETTING_PROPERTY_CHANGED_ELSEWHERE = 1;
} //unnamed namespace

CGUIDialogSettingsBase::CGUIDialogSettingsBase(int windowId, const std::string& xmlFile)
  : CGUIDialog(windowId, xmlFile), m_delayedTimer(this)
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogSettingsBase::~CGUIDialogSettingsBase()
{
  FreeControls();
  DeleteControls();
}

bool CGUIDialogSettingsBase::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
    case GUI_MSG_WINDOW_INIT:
    {
      m_delayedSetting.reset();
      if (message.GetParam1() != WINDOW_INVALID)
      { // coming to this window first time (ie not returning back from some other window)
        // so we reset our section and control states
        m_iCategory = 0;
        ResetControlStates();
      }

      if (AllowResettingSettings())
      {
        m_resetSetting = std::make_shared<CSettingAction>(SETTINGS_RESET_SETTING_ID);
        m_resetSetting->SetLabel(10041);
        m_resetSetting->SetHelp(10045);
        m_resetSetting->SetControl(CreateControl("button"));
      }

      m_dummyCategory = std::make_shared<CSettingCategory>(SETTINGS_EMPTY_CATEGORY_ID);
      m_dummyCategory->SetLabel(10046);
      m_dummyCategory->SetHelp(10047);
      break;
    }

    case GUI_MSG_WINDOW_DEINIT:
    {
      // cancel any delayed changes
      if (m_delayedSetting)
      {
        m_delayedTimer.Stop();
        CGUIMessage msg(GUI_MSG_UPDATE_ITEM, GetID(), m_delayedSetting->GetID());
        OnMessage(msg);
      }

      CGUIDialog::OnMessage(message);
      FreeControls();
      return true;
    }

    case GUI_MSG_FOCUSED:
    {
      CGUIDialog::OnMessage(message);
      m_focusedControlID = GetFocusedControlID();

      // cancel any delayed changes
      if (m_delayedSetting && m_delayedSetting->GetID() != m_focusedControlID)
      {
        m_delayedTimer.Stop();
        // param1 = 1 for "reset the control if it's invalid"
        CGUIMessage msg(GUI_MSG_UPDATE_ITEM, GetID(), m_delayedSetting->GetID(), 1);
        CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg, GetID());
      }
      // update the value of the previous setting (in case it was invalid)
      else if (m_iSetting >= CONTROL_SETTINGS_START_CONTROL &&
               m_iSetting <
                   static_cast<int>(CONTROL_SETTINGS_START_CONTROL + m_settingControls.size()))
      {
        BaseSettingControlPtr control = GetSettingControl(m_iSetting);
        if (control && control->GetSetting() && !control->IsValid())
        {
          // param1 = 1 for "reset the control if it's invalid"
          // param2 = 1 for "only update the current value"
          CGUIMessage msg(GUI_MSG_UPDATE_ITEM, GetID(), m_iSetting, 1, 1);
          CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg, GetID());
        }
      }

      CVariant description;

      // check if we have changed the category and need to create new setting controls
      if (m_focusedControlID >= CONTROL_SETTINGS_START_BUTTONS &&
          m_focusedControlID <
              static_cast<int>(CONTROL_SETTINGS_START_BUTTONS + m_categories.size()))
      {
        int categoryIndex = m_focusedControlID - CONTROL_SETTINGS_START_BUTTONS;
        SettingCategoryPtr category = m_categories.at(categoryIndex);
        if (categoryIndex != m_iCategory)
        {
          if (!category->CanAccess())
          {
            // unable to go to this category - focus the previous one
            SET_CONTROL_FOCUS(CONTROL_SETTINGS_START_BUTTONS + m_iCategory, 0);
            return false;
          }

          m_iCategory = categoryIndex;
          CreateSettings();
        }

        description = category->GetHelp();
      }
      else if (m_focusedControlID >= CONTROL_SETTINGS_START_CONTROL &&
               m_focusedControlID <
                   static_cast<int>(CONTROL_SETTINGS_START_CONTROL + m_settingControls.size()))
      {
        m_iSetting = m_focusedControlID;
        std::shared_ptr<CSetting> setting = GetSettingControl(m_focusedControlID)->GetSetting();
        if (setting)
          description = HadesHelp(setting);
      }

      // set the description of the currently focused category/setting
      if (description.isInteger() || (description.isString() && !description.empty()))
        SetDescription(description);

      return true;
    }

    case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
      if (iControl == CONTROL_SETTINGS_OKAY_BUTTON)
      {
        if (OnOkay())
        {
          Close();
          return true;
        }

        return false;
      }

      if (iControl == CONTROL_SETTINGS_CANCEL_BUTTON)
      {
        OnCancel();
        Close();
        return true;
      }

      BaseSettingControlPtr control = GetSettingControl(iControl);
      if (control)
        OnClick(control);

      break;
    }

    case GUI_MSG_UPDATE_ITEM:
    {
      if (message.GetControlId() == 0 && !message.GetStringParam().empty())
      {
        if (message.GetParam1() == SETTING_PROPERTY_CHANGED_ELSEWHERE)
          UpdateSettingControl(message.GetStringParam());
        else
          UpdateControlsOfSetting(message.GetStringParam());
        return true;
      }

      if (m_delayedSetting && m_delayedSetting->GetID() == message.GetControlId())
      {
        // first get the delayed setting and reset its member variable
        // to avoid handling the delayed setting twice in case the OnClick()
        // performed later causes the window to be deinitialized (e.g. when
        // changing the language)
        BaseSettingControlPtr delayedSetting = m_delayedSetting;
        m_delayedSetting.reset();

        // if updating the setting fails and param1 has been specifically set
        // we need to call OnSettingChanged() to restore a valid value in the
        // setting control
        if (!delayedSetting->OnClick() && message.GetParam1() != 0)
          OnSettingChanged(delayedSetting->GetSetting());
        return true;
      }

      if (message.GetControlId() >= CONTROL_SETTINGS_START_CONTROL &&
          message.GetControlId() <
              static_cast<int>(CONTROL_SETTINGS_START_CONTROL + m_settingControls.size()))
      {
        BaseSettingControlPtr settingControl = GetSettingControl(message.GetControlId());
        if (settingControl && settingControl->GetSetting())
        {
          settingControl->UpdateFromSetting(message.GetParam2() != 0);
          return true;
        }
      }
      break;
    }

    case GUI_MSG_UPDATE:
    {
      if (IsActive() && HasID(message.GetSenderId()))
      {
        int focusedControl = GetFocusedControlID();
        CreateSettings();
        SET_CONTROL_FOCUS(focusedControl, 0);
      }
      break;
    }

    default:
      break;
  }

  return CGUIDialog::OnMessage(message);
}

bool CGUIDialogSettingsBase::OnAction(const CAction& action)
{
  switch (action.GetID())
  {
    case ACTION_SETTINGS_RESET:
    {
      OnResetSettings();
      return true;
    }

    case ACTION_DELETE_ITEM:
    {
      if (m_iSetting >= CONTROL_SETTINGS_START_CONTROL &&
          m_iSetting < static_cast<int>(CONTROL_SETTINGS_START_CONTROL + m_settingControls.size()))
      {
        const BaseSettingControlPtr settingControl = GetSettingControl(m_iSetting);
        if (settingControl)
        {
          std::shared_ptr<CSetting> setting = settingControl->GetSetting();
          if (setting)
          {
            setting->Reset();
            return true;
          }
        }
      }
      break;
    }

    default:
      break;
  }

  return CGUIDialog::OnAction(action);
}

bool CGUIDialogSettingsBase::OnBack(int actionID)
{
  m_lastControlID = 0; // don't save the control as we go to a different window each time

  // if the setting dialog is not a window but a dialog we need to close differently
  if (!IsDialog())
    return CGUIWindow::OnBack(actionID);

  return CGUIDialog::OnBack(actionID);
}

void CGUIDialogSettingsBase::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  // update alpha status of current button
  CGUIControl* control = GetFirstFocusableControl(CONTROL_SETTINGS_START_BUTTONS + m_iCategory);
  if (control)
  {
    if (m_fadedControlID &&
        (m_fadedControlID != control->GetID() || m_fadedControlID == m_focusedControlID))
    {
      if (control->GetControlType() == CGUIControl::GUICONTROL_BUTTON)
        static_cast<CGUIButtonControl*>(control)->SetAlpha(0xFF);
      else
        static_cast<CGUIButtonControl*>(control)->SetSelected(false);
      m_fadedControlID = 0;
    }

    if (!control->HasFocus())
    {
      m_fadedControlID = control->GetID();
      if (control->GetControlType() == CGUIControl::GUICONTROL_BUTTON)
        static_cast<CGUIButtonControl*>(control)->SetAlpha(0x80);
      else if (control->GetControlType() == CGUIControl::GUICONTROL_TOGGLEBUTTON)
        static_cast<CGUIButtonControl*>(control)->SetSelected(true);
      else
        m_fadedControlID = 0;

      if (m_fadedControlID)
        control->SetFocus(true);
    }
  }
  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogSettingsBase::OnInitWindow()
{
  m_confirmed = false;
  SetupView();
  CGUIDialog::OnInitWindow();
}

void CGUIDialogSettingsBase::SetupControls(bool createSettings /* = true */)
{
  // cleanup first, if necessary
  FreeControls();

  // get all controls
  m_pOriginalSpin = dynamic_cast<CGUISpinControlEx*>(GetControl(CONTROL_DEFAULT_SPIN));
  m_pOriginalSlider = dynamic_cast<CGUISettingsSliderControl*>(GetControl(CONTROL_DEFAULT_SLIDER));
  m_pOriginalRadioButton =
      dynamic_cast<CGUIRadioButtonControl*>(GetControl(CONTROL_DEFAULT_RADIOBUTTON));
  m_pOriginalCategoryButton =
      dynamic_cast<CGUIButtonControl*>(GetControl(CONTROL_DEFAULT_CATEGORY_BUTTON));
  m_pOriginalButton = dynamic_cast<CGUIButtonControl*>(GetControl(CONTROL_DEFAULT_BUTTON));
  m_pOriginalImage = dynamic_cast<CGUIImage*>(GetControl(CONTROL_DEFAULT_SEPARATOR));
  m_pOriginalEdit = dynamic_cast<CGUIEditControl*>(GetControl(CONTROL_DEFAULT_EDIT));
  m_pOriginalGroupTitle =
      dynamic_cast<CGUILabelControl*>(GetControl(CONTROL_DEFAULT_SETTING_LABEL));
  m_pOriginalColorButton =
      dynamic_cast<CGUIColorButtonControl*>(GetControl(CONTROL_DEFAULT_COLORBUTTON));

  // if there's no edit control but there's a button control use that instead
  if (!m_pOriginalEdit && m_pOriginalButton)
  {
    m_pOriginalEdit = new CGUIEditControl(*m_pOriginalButton);
    m_newOriginalEdit = true;
  }

  // hide all default controls by default
  if (m_pOriginalSpin)
    m_pOriginalSpin->SetVisible(false);
  if (m_pOriginalSlider)
    m_pOriginalSlider->SetVisible(false);
  if (m_pOriginalRadioButton)
    m_pOriginalRadioButton->SetVisible(false);
  if (m_pOriginalButton)
    m_pOriginalButton->SetVisible(false);
  if (m_pOriginalCategoryButton)
    m_pOriginalCategoryButton->SetVisible(false);
  if (m_pOriginalEdit)
    m_pOriginalEdit->SetVisible(false);
  if (m_pOriginalImage)
    m_pOriginalImage->SetVisible(false);
  if (m_pOriginalGroupTitle)
    m_pOriginalGroupTitle->SetVisible(false);
  if (m_pOriginalColorButton)
    m_pOriginalColorButton->SetVisible(false);

  // get the section
  SettingSectionPtr section = GetSection();
  if (!section)
    return;

  // update the screen string
  if (section->GetLabel() >= 0)
    SetHeading(section->GetLabel());

  // get the categories we need
  m_categories = section->GetCategories((SettingLevel)GetSettingLevel());
  std::erase_if(m_categories, [this](const std::shared_ptr<CSettingCategory>& category)
                { return !ShowCategory(*category, static_cast<SettingLevel>(GetSettingLevel())); });
  if (m_categories.empty())
    m_categories.push_back(m_dummyCategory);

  if (m_pOriginalCategoryButton)
  {
    // setup our control groups...
    auto* group = dynamic_cast<CGUIControlGroupList*>(GetControl(CATEGORY_GROUP_ID));
    if (!group)
      return;

    // go through the categories and create the necessary buttons
    int buttonIdOffset = 0;
    for (SettingCategoryList::const_iterator category = m_categories.begin();
         category != m_categories.end(); ++category)
    {
      CGUIButtonControl* pButton = nullptr;
      if (m_pOriginalCategoryButton->GetControlType() == CGUIControl::GUICONTROL_TOGGLEBUTTON)
        pButton = new CGUIToggleButtonControl(
            *static_cast<CGUIToggleButtonControl*>(m_pOriginalCategoryButton));
      else if (m_pOriginalCategoryButton->GetControlType() == CGUIControl::GUICONTROL_COLORBUTTON)
        pButton = new CGUIColorButtonControl(
            *static_cast<CGUIColorButtonControl*>(m_pOriginalCategoryButton));
      else
        pButton = new CGUIButtonControl(*m_pOriginalCategoryButton);
      pButton->SetLabel(GetSettingsLabel(*category));
      pButton->SetID(CONTROL_SETTINGS_START_BUTTONS + buttonIdOffset);
      pButton->SetVisible(true);
      pButton->AllocResources();

      group->AddControl(pButton);
      buttonIdOffset++;
    }
  }

  if (createSettings)
    CreateSettings();

  // set focus correctly depending on whether there are categories visible or not
  if (!m_pOriginalCategoryButton &&
      (m_defaultControl <= 0 || m_defaultControl == CATEGORY_GROUP_ID))
    m_defaultControl = SETTINGS_GROUP_ID;
  else if (m_pOriginalCategoryButton && m_defaultControl <= 0)
    m_defaultControl = CATEGORY_GROUP_ID;
}

void CGUIDialogSettingsBase::FreeControls()
{
  // clear the category group
  auto* control = dynamic_cast<CGUIControlGroupList*>(GetControl(CATEGORY_GROUP_ID));
  if (control)
  {
    control->FreeResources();
    control->ClearAll();
  }
  m_categories.clear();

  // If we created our own edit control instead of borrowing it then clean it up
  if (m_newOriginalEdit)
  {
    delete m_pOriginalEdit;
    m_pOriginalEdit = nullptr;
    m_newOriginalEdit = false;
  }

  FreeSettingsControls();
}

void CGUIDialogSettingsBase::DeleteControls()
{
  m_resetSetting.reset();
  m_dummyCategory.reset();
}

void CGUIDialogSettingsBase::FreeSettingsControls()
{
  // clear the settings group
  auto* control = dynamic_cast<CGUIControlGroupList*>(GetControl(SETTINGS_GROUP_ID));
  if (control)
  {
    control->FreeResources();
    control->ClearAll();
  }

  for (const auto& ctrl : m_settingControls)
    ctrl->Clear();

  m_settingControls.clear();
}

void CGUIDialogSettingsBase::OnTimeout()
{
  UpdateSettingControl(m_delayedSetting, true);
}

void CGUIDialogSettingsBase::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting || setting->GetType() == SettingType::Unknown ||
      setting->GetType() == SettingType::Action)
    return;

  // Hades: the setting controls belong to the GUI thread, which makes and frees them when the dialog
  // opens, closes or changes its category. A setting can change on another thread (JSON-RPC, from
  // any application or add-on): the controls are then looked at on the GUI thread.
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    PostSettingChange(setting->GetId(), false);
    return;
  }

  UpdateControlsOfSetting(setting->GetId());
}

void CGUIDialogSettingsBase::UpdateControlsOfSetting(const std::string& settingId)
{
  // Update the changed control and any controls whose visibility or value
  // depends on the setting that just changed (e.g. addon settings using
  // <dependency type="visible" setting="...">). Skip m_delayedSetting to
  // avoid a redundant update.
  for (const auto& control : m_settingControls)
  {
    if (!control || control == m_delayedSetting)
      continue;

    const auto& controlSetting = control->GetSetting();
    if (!controlSetting)
      continue;

    if (controlSetting->GetId() == settingId)
    {
      UpdateSettingControl(control, false);
      continue;
    }

    const auto& deps = controlSetting->GetDependencies();
    for (const auto& dep : deps)
    {
      if (dep.GetSettings().contains(settingId))
      {
        UpdateSettingControl(control, true);
        break;
      }
    }
  }

  // Hades: and the help of the setting that has the focus, which says whether it is at its default
  const BaseSettingControlPtr focused = GetSettingControl(m_iSetting);
  if (focused && focused->GetSetting() && focused->GetSetting()->GetId() == settingId &&
      GetFocusedControlID() == m_iSetting)
    SetDescription(HadesHelp(focused->GetSetting()));
}

CVariant CGUIDialogSettingsBase::HadesHelp(const std::shared_ptr<CSetting>& setting) const
{
  // (only the settings that Hades adds, whose ids all have ".hades"; a setting at its default says nothing more, as
  // before)
  if (setting->GetId().find(".hades") == std::string::npos || setting->IsDefault())
    return CVariant{setting->GetHelp()};
  const std::string value = HadesDefaultText(setting);
  if (value.empty())
    return CVariant{setting->GetHelp()};
  std::string line = CGUIUtils::GetHadesString(64563, 64563);
  StringUtils::Replace(line, "%s", value);
  // (first, and in bold: the box of the help shows its first lines and scrolls to the others only after some
  // seconds, and the help of most settings of Hades is longer than that box)
  const std::string said = "[B]" + line + "[/B]";
  const std::string help = setting->GetHelp() >= 0 ? GetLocalizedString(setting->GetHelp()) : "";
  return CVariant{help.empty() ? said : said + "[CR]" + help};
}

std::string CGUIDialogSettingsBase::HadesDefaultText(const std::shared_ptr<CSetting>& setting) const
{
  const std::shared_ptr<const ISettingControl> control = setting->GetControl();
  const std::string controlType = control ? control->GetType() : "";
  switch (setting->GetType())
  {
    case SettingType::Boolean:
      // (Kodi's "On" and "Off")
      return GetLocalizedString(std::static_pointer_cast<const CSettingBool>(setting)->GetDefault() ? 16041
                                                                                                    : 16039);

    case SettingType::Integer:
    {
      const auto integer = std::static_pointer_cast<const CSettingInt>(setting);
      const int value = integer->GetDefault();
      if (controlType == "slider")
        return CGUIControlSliderSetting::GetText(setting, CVariant{value}, CVariant{integer->GetMinimum()},
                                                 CVariant{integer->GetStep()},
                                                 CVariant{integer->GetMaximum()}, this);
      switch (integer->GetOptionsType())
      {
        case SettingOptionsType::StaticTranslatable:
          for (const auto& option : integer->GetTranslatableOptions())
            if (option.value == value)
              return GetLocalizedString(option.label);
          return "";
        case SettingOptionsType::Static:
          for (const auto& option : integer->GetOptions())
            if (option.value == value)
              return option.label;
          return "";
        case SettingOptionsType::Dynamic:
          // (as the control was filled: filling them again may change the value of the setting)
          for (const auto& option : integer->GetDynamicOptions())
            if (option.value == value)
              return option.label;
          return "";
        default:
          break;
      }
      // a spinner of numbers, as GetIntegerOptions() of the setting controls words each of them
      const auto range = std::dynamic_pointer_cast<const CSettingControlFormattedRange>(control);
      if (range && value == integer->GetMinimum() && range->GetMinimumLabel() > -1)
        return GetLocalizedString(range->GetMinimumLabel());
      if (range && range->GetFormatLabel() > -1)
        return StringUtils::Format(GetLocalizedString(range->GetFormatLabel()), value);
      if (range && !range->GetFormatString().empty())
        return StringUtils::Format(range->GetFormatString(), value);
      return std::to_string(value);
    }

    case SettingType::Number:
    {
      const auto number = std::static_pointer_cast<const CSettingNumber>(setting);
      if (controlType == "slider")
        return CGUIControlSliderSetting::GetText(setting, CVariant{number->GetDefault()},
                                                 CVariant{number->GetMinimum()}, CVariant{number->GetStep()},
                                                 CVariant{number->GetMaximum()}, this);
      return StringUtils::Format("{:g}", number->GetDefault());
    }

    case SettingType::String:
    {
      const auto string = std::static_pointer_cast<const CSettingString>(setting);
      const std::string& value = string->GetDefault();
      switch (string->GetOptionsType())
      {
        case SettingOptionsType::StaticTranslatable:
          for (const auto& option : string->GetTranslatableOptions())
            if (option.second == value)
              return GetLocalizedString(option.first);
          return "";
        case SettingOptionsType::Static:
          for (const auto& option : string->GetOptions())
            if (option.value == value)
              return option.label;
          return "";
        case SettingOptionsType::Dynamic:
          for (const auto& option : string->GetDynamicOptions())
            if (option.value == value)
              return option.label;
          return "";
        default:
          // (an empty text says nothing)
          return value;
      }
    }

    default:
      return "";
  }
}

void CGUIDialogSettingsBase::PostSettingChange(const std::string& settingId, bool property) const
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (!gui)
    return;

  CGUIMessage message(GUI_MSG_UPDATE_ITEM, GetID(), 0,
                      property ? SETTING_PROPERTY_CHANGED_ELSEWHERE
                               : SETTING_VALUE_CHANGED_ELSEWHERE);
  message.SetStringParam(settingId);
  gui->GetWindowManager().SendThreadMessage(message, GetID());
}

void CGUIDialogSettingsBase::OnSettingPropertyChanged(
    const std::shared_ptr<const CSetting>& setting, const char* propertyName)
{
  if (!setting || !propertyName)
    return;

  // (see OnSettingChanged())
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    PostSettingChange(setting->GetId(), true);
    return;
  }

  UpdateSettingControl(setting->GetId());
}

std::string CGUIDialogSettingsBase::GetLocalizedString(uint32_t labelId) const
{
  return SettingText(labelId);
}

std::string CGUIDialogSettingsBase::SettingText(uint32_t labelId)
{
  // The settings of Hades have English core strings, translated in Estuary
  // (CGUIUtils::GetHadesString)
  if (labelId == 59997)
    return CGUIUtils::GetHadesString(59997, 51690);
  // the test patterns (System > Display, or Picture calibration)
  if (labelId >= 63800 && labelId <= 63802)
    return CGUIUtils::GetHadesString(labelId, 55800 + (labelId - 63800));
  // the black adjustment of Dolby Vision (System > Display)
  if (labelId >= 63832 && labelId <= 63833)
    return CGUIUtils::GetHadesString(labelId, 55830 + (labelId - 63830));
  // the categories Dolby Vision, HDR, Projector and Picture calibration (System): labels, help
  if ((labelId >= 63700 && labelId <= 63707) || (labelId >= 63710 && labelId <= 63712))
    return CGUIUtils::GetHadesString(labelId, 55700 + (labelId - 63700));
  // the help of the screenshot folder (System > Logging), with the frame of the video; the button that
  // saves that frame (the video settings of the player)
  if (labelId == 62866 || labelId == 62867)
    return CGUIUtils::GetHadesString(labelId, 54866 + (labelId - 62866));
  // the note of a CEC adapter on another output than Kodi's picture (peripheral settings)
  if (labelId == 62340)
    return CGUIUtils::GetHadesString(62340, 54340);
  if (labelId == 59998)
    return CGUIUtils::GetHadesString(59998, 51691);
  if (labelId == 59993)
    return CGUIUtils::GetHadesString(59993, 51694);
  if (labelId == 59994)
    return CGUIUtils::GetHadesString(59994, 51695);
  if (labelId >= 59989 && labelId <= 59992)
    return CGUIUtils::GetHadesString(labelId, 51696 + (labelId - 59989));
  if (labelId == 59987 || labelId == 59988)
    return CGUIUtils::GetHadesString(labelId, 51701 + (labelId - 59987));
  if (labelId == 59890 || labelId == 59891)
    return CGUIUtils::GetHadesString(labelId, 51960 + (labelId - 59890));
  // the colour range of Kodi's b4fd1ce (System > Display): label, values, help
  if (labelId >= 36922 && labelId <= 36925)
    return CGUIUtils::GetHadesString(labelId, 54922 + (labelId - 36922));
  // the trim pass where Dolby Vision is mapped to an HDR display (System > Dolby Vision) and the curve of
  // Dolby Vision mapped to SDR (System > HDR): labels, help (Estuary has them under the same ids)
  if (labelId >= 60350 && labelId <= 60359)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // the dialogue normalisation in passthrough (System > Audio): label, help
  if (labelId == 59760 || labelId == 59761)
    return CGUIUtils::GetHadesString(labelId, 52360 + (labelId - 59760));
  // the dynamic range compression of Dolby Digital (System > Audio): label, help
  if (labelId == 59762 || labelId == 59763)
    return CGUIUtils::GetHadesString(labelId, 52362 + (labelId - 59762));
  // the downmix (System > Audio): the centre level, the track's centre level, three levels of the LFE
  if (labelId >= 59764 && labelId <= 59770)
    return CGUIUtils::GetHadesString(labelId, 52366 + (labelId - 59764));
  if (labelId >= 59880 && labelId <= 59883)
    return CGUIUtils::GetHadesString(labelId, 52110 + (labelId - 59880));
  if (labelId == 59962 || labelId == 59963)
    return CGUIUtils::GetHadesString(labelId, 51747 + (labelId - 59962));
  // the transport of native Dolby Vision (System > Display, "Dolby Vision engine"): label, help, values
  if (labelId >= 59894 && labelId <= 59897)
    return CGUIUtils::GetHadesString(labelId, 52000 + (labelId - 59894));
  if (labelId == 59898)
    return CGUIUtils::GetHadesString(59898, 52006);
  // the form of the metadata of native Dolby Vision (System > Display, "Dolby Vision engine"):
  // labels, help, values
  if (labelId >= 62350 && labelId <= 62363)
    return CGUIUtils::GetHadesString(labelId, 54370 + (labelId - 62350));
  if (labelId == 59960 || labelId == 59961)
    return CGUIUtils::GetHadesString(labelId, 51721 + (labelId - 59960));
  // the graphics card's decoder for the base view of MV-HEVC (Player > Videos): label, help, value
  if (labelId >= 62874 && labelId <= 62876)
    return CGUIUtils::GetHadesString(labelId, 54955 + (labelId - 62874));
  // the value "Where the display has no HDR10+" of "Play HDR10+ videos as Dolby Vision" (1.2.3)
  if (labelId == 62877)
    return CGUIUtils::GetHadesString(62877, 54968);
  if (labelId == 59978 || labelId == 59979)
    return CGUIUtils::GetHadesString(labelId, 51711 + (59979 - labelId));
  // ... its value "Automatic, keep 2160p"
  if (labelId == 62873)
    return CGUIUtils::GetHadesString(62873, 54952);
  // the help of the preferred 3D mode (System > Display), with the outputs of 1.3
  if (labelId == 63532)
    return CGUIUtils::GetHadesString(63532, 55532);
  // side by side on AR glasses (System > Display): label, help
  if (labelId == 63533 || labelId == 63534)
    return CGUIUtils::GetHadesString(labelId, 55534 + (labelId - 63533));
  // the engine of native Dolby Vision output (System > Display): the group, labels, help, values
  if (labelId >= 59964 && labelId <= 59977)
    return CGUIUtils::GetHadesString(labelId, 51900 + (labelId - 59964));
  if (labelId == 59950)
    return CGUIUtils::GetHadesString(59950, 51914);
  // the finer gamut mapping table (System > Display, "Dolby Vision engine"): label, help
  if (labelId == 59230 || labelId == 59231)
    return CGUIUtils::GetHadesString(labelId, 51755 + (labelId - 59230));
  // BD-Live (Player > Discs, Blu-ray): label, help
  if (labelId == 59886 || labelId == 59887)
    return CGUIUtils::GetHadesString(labelId, 52299 + (labelId - 59886));
  // what discs with BD-Live keep, deleted (Player > Discs, Blu-ray): label, help
  if (labelId == 65700 || labelId == 65701)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // Hades (2.0): the picture profile chosen by hand for a video (the video settings of the player): its
  // label and values (Estuary: the same id)
  if (labelId >= 60800 && labelId <= 60869)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // "Simulate a 3D display" (Player > Discs, Blu-ray): label, help
  if (labelId == 59892 || labelId == 59893)
    return CGUIUtils::GetHadesString(labelId, 52340 + (labelId - 59892));
  // the image based subtitles (Player > Subtitles): the group, labels, help
  if (labelId >= 59220 && labelId <= 59226)
    return CGUIUtils::GetHadesString(labelId, 52290 + (labelId - 59220));
  // the saturation of image based subtitles (Player > Subtitles): label, help
  if (labelId == 59232 || labelId == 59233)
    return CGUIUtils::GetHadesString(labelId, 52301 + (labelId - 59232));
  // what image based subtitles are made for (Player > Subtitles): label, help, values
  if (labelId >= 59234 && labelId <= 59238)
    return CGUIUtils::GetHadesString(labelId, 52303 + (labelId - 59234));
  // the content mapping v4.0, and Low-Latency where the TV takes Standard with its target set by hand
  // (System > Display): labels, help, values
  if (labelId >= 60960 && labelId <= 60973)
    return CGUIUtils::GetHadesString(labelId, 52250 + (labelId - 60960));
  if (labelId == 60978)
    return CGUIUtils::GetHadesString(60978, 52274);
  // the notice of the playback mode (Player > Videos: label, help, heading of the notice) and the
  // headings of the groups of the Dolby Vision settings (System > Display)
  if (labelId >= 61101 && labelId <= 61106)
    return CGUIUtils::GetHadesString(labelId, 52502 + (labelId - 61101));
  // the kernel options of the boot menus (System > Display): labels and help (the messages:
  // BootOptions.cpp)
  if (labelId >= 61090 && labelId <= 61093)
    return CGUIUtils::GetHadesString(labelId, 52970 + (labelId - 61090));
  // the sound behind a DisplayPort to HDMI converter, a kernel option of the boot menus (System >
  // Audio): label and help
  if (labelId >= 62160 && labelId <= 62161)
    return CGUIUtils::GetHadesString(labelId, 52978 + (labelId - 62160));
  // HDR10 and HDR10+ adapted to the display (System > Display): label, help
  if (labelId == 60984 || labelId == 60985)
    return CGUIUtils::GetHadesString(labelId, 52280 + (labelId - 60984));
  // the luminance told to the display by the HDR10 InfoFrame, limited (System > Display): labels, help
  if (labelId >= 60974 && labelId <= 60977)
    return CGUIUtils::GetHadesString(labelId, 52264 + (labelId - 60974));
  // the black of the display for Dolby Vision Low-Latency (System > Display): label, help
  if (labelId >= 60980 && labelId <= 60983)
    return CGUIUtils::GetHadesString(labelId, 52276 + (labelId - 60980));
  // the black that the display's Dolby Vision block gives for Low-Latency (System > Display): label,
  // help
  if (labelId == 61980 || labelId == 61981)
    return CGUIUtils::GetHadesString(labelId, 61174 + (labelId - 61980));
  // the video scaling method (the video settings of the player): Kodi's own label, and where it
  // does not apply: the Dolby Vision bridge scales the picture itself, with its own filters
#ifdef HAVE_DVBRIDGE
  if (labelId == 16300)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16300) + " " +
           CGUIUtils::GetHadesString(61140, 52620);
#endif
  // HLG sent as Dolby Vision (System > Display): label, help; and its values
  if (labelId >= 61150 && labelId <= 61151)
    return CGUIUtils::GetHadesString(labelId, 52630 + (labelId - 61150));
  if (labelId >= 61152 && labelId <= 61154)
    return CGUIUtils::GetHadesString(labelId, 52633 + (labelId - 61152));
  // the display that HDR mapped to SDR is made for (System > Display): label, help, values, and the white
  // and the gamma of a custom one: labels, help
  if (labelId >= 61130 && labelId <= 61139)
    return CGUIUtils::GetHadesString(labelId, 52610 + (labelId - 61130));
  // the black of the display for the pictures mapped to it as HDR10 (System > Display): label, help
  if (labelId == 61141 || labelId == 61142)
    return CGUIUtils::GetHadesString(labelId, 52621 + (labelId - 61141));
  // HDR videos played as SDR on a display that takes HDR (System > Display): label, help, values
  if (labelId >= 61110 && labelId <= 61114)
    return CGUIUtils::GetHadesString(labelId, 52590 + (labelId - 61110));
  // the peak of the content mapping v4.0 set by hand (System > Display): labels, help
  if (labelId >= 61120 && labelId <= 61123)
    return CGUIUtils::GetHadesString(labelId, 52600 + (labelId - 61120));
  // the help of the Monitor setting (System > Display), in place of Kodi's #40803
  if (labelId == 59853)
    return CGUIUtils::GetHadesString(59853, 51724);
#ifdef HAVE_DVBRIDGE
  // Kodi's help of its decoders, with what they mean for Dolby Vision here after it (Kodi's own
  // text, in the language of its own translations, first)
  if (labelId == 36156)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36156) + " " +
           CGUIUtils::GetHadesString(59951, 51915);
  if (labelId == 36172 && !DVBRIDGE::PrimeHardwareDecoders())
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36172) + " " +
           CGUIUtils::GetHadesString(59952, 51916);
#endif
  // Dolby Vision without its trims, HDR10+ as Dolby Vision, HDR10 as Dolby Vision measured, Dolby
  // Vision as HDR10+: labels, help
  if (labelId >= 60920 && labelId <= 60927)
    return CGUIUtils::GetHadesString(labelId, 52094 + (labelId - 60920));
  // Hades: the trim pass where Hades maps Dolby Vision to the display itself: label, help
  if (labelId == 61461 || labelId == 61462)
    return CGUIUtils::GetHadesString(labelId, 53461 + (labelId - 61461));
  // Hades: the variety of a language that goes first (castellano or latino...): label, help,
  // options
  if (labelId >= 62040 && labelId <= 62050)
    return CGUIUtils::GetHadesString(labelId, 54040 + (labelId - 62040));
  // Hades: Kodi's own player information in place of the pages of Hades (Player > Videos): label, help
  if (labelId == 62200 || labelId == 62201)
    return CGUIUtils::GetHadesString(labelId, 54200 + (labelId - 62200));
  // Hades: HDMI VRR left to the driver or left off in Kodi's mode sets (System > Display): label, help
  // the content type of the AVI InfoFrame (System > Display): label, help, values
  if (labelId >= 62540 && labelId <= 62543)
    return CGUIUtils::GetHadesString(labelId, 54540 + (labelId - 62540));
  if (labelId == 62140 || labelId == 62141)
    return CGUIUtils::GetHadesString(labelId, 54140 + (labelId - 62140));
  // Hades: a video at its own rate with VRR (System > Display): label, help, and the value "where
  // the display has no mode at the video's rate" (the others are Kodi's: Off, Always)
  if (labelId >= 62142 && labelId <= 62144)
    return CGUIUtils::GetHadesString(labelId, 54142 + (labelId - 62142));
  // Hades: "Adjust display resolution" (Player > Videos): label, help
  if (labelId == 62145 || labelId == 62146)
    return CGUIUtils::GetHadesString(labelId, 54145 + (labelId - 62145));
  if (labelId == 62147 || labelId == 62148)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the tone curve of the GUI in HDR (System > Display): label, help, options
  if (labelId >= 62190 && labelId <= 62194)
    return CGUIUtils::GetHadesString(labelId, 54190 + (labelId - 62190));
  // Hades: the graphics card kept at full speed while HD audio plays through: label, help
  if (labelId == 61850 || labelId == 61851)
    return CGUIUtils::GetHadesString(labelId, 52950 + (labelId - 61850));
  // Hades: the display of the audio output kept lit for its sound: label, help
  if (labelId == 61852 || labelId == 61853)
    return CGUIUtils::GetHadesString(labelId, 52952 + (labelId - 61852));
  // Hades: Dolby Vision for the menus: label, help
  if (labelId == 60990)
    return CGUIUtils::GetHadesString(60990, 52190);
  if (labelId == 60991)
  {
    // Expert mode also shows the option at resolutions the menu transport cannot use.
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    return "[B]" + strings.Get(65803) + "[/B][CR]" + strings.Get(13000) + " > " +
           strings.Get(14220) + " > " + strings.Get(169) + "[CR]" +
           CGUIUtils::GetHadesString(60991, 52191);
  }
  // Hades: SDR videos in Dolby Vision with the menus (Expert), brighter than mastered in standard Dolby Vision
  // (Expert) and SDR videos expanded to HDR with the menus (Expert): label, help (the same numbers in Estuary)
  if (labelId == 60430 || labelId == 60431 || labelId == 60433 || labelId == 60434 || labelId == 60437 ||
      labelId == 60438)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // Hades: with Dolby Vision and HDR10+ in one video: label, help, values
  if (labelId >= 60994 && labelId <= 60997)
    return CGUIUtils::GetHadesString(labelId, 52420 + (labelId - 60994));
  // Hades: Dolby Vision Low-Latency
  if (labelId == 59870 || labelId == 59871)
    return CGUIUtils::GetHadesString(labelId, 51920 + (labelId - 59870));
  // Hades: Dolby Vision with the older signalling (HDMI 1.4b)
  if (labelId == 59878 || labelId == 59879)
    return CGUIUtils::GetHadesString(labelId, 51923 + (labelId - 59878));
  // HDR where RGB would be 8 bits: label, help, values
  if (labelId >= 59848 && labelId <= 59851)
    return CGUIUtils::GetHadesString(labelId, 51980 + (labelId - 59848));
  // ... and its value that takes it through a DisplayPort to HDMI converter too
  if (labelId == 63925)
    return CGUIUtils::GetHadesString(63925, 57866);
  // Hades: HDR over the tunnel as YCbCr 4:2:2 at 12 bits: label, help
  if (labelId >= 61400 && labelId <= 61419)
    return CGUIUtils::GetHadesString(labelId, 53000 + (labelId - 61400));
  // Hades: the colour format and the bits of the link: labels, helps, values
  if (labelId >= 61310 && labelId <= 61322)
    return CGUIUtils::GetHadesString(labelId, 52910 + (labelId - 61310));
  // Hades: the colour range in HDR (label, help, values), and the signal sent to the display again (label, help)
  if (labelId >= 64900 && labelId <= 64906)
    return CGUIUtils::GetHadesString(labelId, 56900 + (labelId - 64900));
  // Hades: the test of Dolby Vision through a display converter: label, help
  if (labelId >= 60700 && labelId <= 60701)
    return CGUIUtils::GetHadesString(labelId, 57700 + (labelId - 60700));
  // Hades: Dolby Vision through the converter of the board: label, help, values
  if (labelId >= 61300 && labelId <= 61304)
    return CGUIUtils::GetHadesString(labelId, 52900 + (labelId - 61300));
  // the depth of HDR on the link (NVIDIA): label, help, values
  if (labelId >= 59873 && labelId <= 59876)
    return CGUIUtils::GetHadesString(labelId, 52114 + (labelId - 59873));
  // HDR at more than 8 bits where the card sends RGB at 8 (NVIDIA), and RGB at 12 bits first:
  // labels, help
  if (labelId >= 61011 && labelId <= 61014)
    return CGUIUtils::GetHadesString(labelId, 52510 + (labelId - 61011));
  // "underscanned" in the AVI InfoFrame of every picture (NVIDIA): label, help
  if (labelId == 63920 || labelId == 63921)
    return CGUIUtils::GetHadesString(labelId, 57861 + (labelId - 63920));
  // HDR10 for the menus: label, help
  if (labelId == 63922 || labelId == 63923)
    return CGUIUtils::GetHadesString(labelId, 57863 + (labelId - 63922));
  // native output, and Dolby Vision as HDR10 mapped to the display: labels, help, values
  if (labelId >= 59830 && labelId <= 59847)
    return CGUIUtils::GetHadesString(labelId, 51770 + (labelId - 59830));
  // the tone mapping method of a reference display (the video settings of the player)
  if (labelId == 59827)
    return CGUIUtils::GetHadesString(59827, 51714);
  // ... and the same mapping with libplacebo's knee (a method of the player, and a value of
  // videoscreen.hadesdvhdr10curve)
  if (labelId == 61460)
    return CGUIUtils::GetHadesString(61460, 53460);
  // the question which edition of a Matroska file to play (Player > Videos): label, help
  if (labelId == 59805 || labelId == 59806)
    return CGUIUtils::GetHadesString(labelId, 52286 + (labelId - 59805));
  // the settings of films from add-ons kept by what they are (Player > Videos): label, help
  if (labelId == 62650 || labelId == 62651)
    return CGUIUtils::GetHadesString(labelId, 54650 + (labelId - 62650));
  // the picture in step with its sound (Player > Videos): label, help
  if (labelId == 61030 || labelId == 61031)
    return CGUIUtils::GetHadesString(labelId, 52530 + (labelId - 61030));
  // films rebuilt from interlaced video (Player > Videos, Processing): label, help
  if (labelId == 61190 || labelId == 61191)
    return CGUIUtils::GetHadesString(labelId, 53190 + (labelId - 61190));
  // whole-number multiples of the frame rate in the whitelist (System > Display): label, help
  if (labelId == 59815 || labelId == 59816)
    return CGUIUtils::GetHadesString(labelId, 52245 + (labelId - 59815));
  // the output of the Dolby Vision video that plays (the video settings of the player)
  if (labelId >= 59820 && labelId <= 59826)
    return CGUIUtils::GetHadesString(labelId, 51762 + (labelId - 59820));
  // Hades: the upscalers (Player > Videos) and HDR10 mapped by its own scene (System > Display):
  // labels, help, values (Estuary: the core id less 8000)
  if (labelId >= 62060 && labelId <= 62075)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // ... and the values AiUpscale (film) and AiUpscale (animation) of the upscalers
  if (labelId == 62082 || labelId == 62083)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // ... and (2.0) the value ArtCNN of the upscaler for animation, the upscaler for videos above 30 frames per
  // second and the folder of animation: labels, help (the same numbers in Estuary)
  if (labelId >= 60000 && labelId <= 60004)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // ... and (2.0) HDR in 4:2:2 at 12 bits in every mode, HDR as RGB at 12 bits (System > HDR):
  // labels, help (the same numbers in Estuary)
  if (labelId >= 60490 && labelId <= 60493)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // ... and (2.0) the video analyser (Player > Videos): label (the same number in Estuary)
  if (labelId == 60750)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // SDR videos of BT.2020 sent as they are (System > Display): label, help
  if (labelId == 62120 || labelId == 62121)
    return CGUIUtils::GetHadesString(labelId, 54120 + (labelId - 62120));
  // Hades: the gamut of the SDR output of HDR mapped to SDR (System > Display): label, help (Estuary: the core id
  // less 8000)
  // (2.0) the groups of System > HDR (SDR output, menus and subtitles in HDR, HDR10 and HDR10+ for your display), the
  // gamut of the SDR output of an SDR video, subtitles in films with black bars and their margin (Player >
  // Subtitles), and what the help of a setting of Hades says of its default (HadesHelp()): the same numbers in Estuary
  if (labelId == 64564 || labelId == 64565)
    return CGUIUtils::GetHadesString(labelId, labelId);
  if (labelId >= 64551 && labelId <= 64563)
    return CGUIUtils::GetHadesString(labelId, labelId);
  // Hades (2.0): keeping subtitles where the user moves them (Player > Subtitles): label, help (Estuary: 57900 and up)
  if (labelId == 64000 || labelId == 64001)
    return CGUIUtils::GetHadesString(labelId, 57900 + (labelId - 64000));
  if (labelId == 62470 || labelId == 62471)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: how a 3D video goes out (System > Display > Stereoscopic 3D): label, help and values (Estuary: the core id
  // less 8000)
  if (labelId >= 62600 && labelId <= 62604)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the 3D LUT of a display (System > Display): the heading of its group, the labels, helps and values of its
  // settings, and the words of the player information (Estuary: the core id less 8000)
  if (labelId >= 62800 && labelId <= 62819)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // the zoom to the active area of a Dolby Vision video (Player > Videos): label, help (Estuary:
  // the core id less 8000)
  if (labelId == 62260 || labelId == 62261)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // passthrough placed at its start, and multichannel PCM whatever the display declares (System >
  // Audio, expert): label, help (Estuary: the core id less 8000)
  if (labelId >= 63460 && labelId <= 63463)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the depth of subtitles and menus over a 3D video (Player > Subtitles): label, help, the
  // value Fixed (Estuary: the core id less 8000)
  if (labelId >= 62390 && labelId <= 62392)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the headings of the groups "Other videos as Dolby Vision" (System > Display) and "Player
  // information" (Player > Videos), and Hades' help of Kodi's "Adjust display HDR mode" (System >
  // Display), which says what Off does here (Estuary: the core id less 8000)
  if (labelId >= 62500 && labelId <= 62502)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the control of a projector over the network (System > Display): the heading of its group,
  // labels, help, values and messages (network/ProjectorControl.h; Estuary: the core id less 8000)
  if (labelId >= 62700 && labelId <= 62779)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the speech sync of subtitles (Player > Subtitles, and the subtitle settings of the
  // player): labels, help and its words (Estuary: the core id less 8000)
  if (labelId >= 63600 && labelId <= 63612)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: the brightness graph of the film (Display > Dolby Vision): label and help (Estuary: the core
  // id less 8000)
  if (labelId >= 63720 && labelId <= 63721)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades: Dolby Vision mapped to the display by the player (System > Dolby Vision, System > Display): labels, help
  // and values (Estuary: the core id and 100)
  if (labelId >= 64100 && labelId <= 64199)
    return CGUIUtils::GetHadesString(labelId, labelId + 100);
  // Hades: HDR10 mapped by Hades, its expert settings (the brightness trades, highlight detail, tiny specks left out
  // of its scenes, looking further ahead): labels, help and values (Estuary: the core id less 8000)
  if (labelId >= 64850 && labelId <= 64866)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades (2.0): the lip sync with the sound on another output (System > Audio, expert), and "Try
  // 48 Hz on this display" (System > Display, expert): labels and help (Estuary: 57820 and on)
  if (labelId >= 63200 && labelId <= 63219)
    return CGUIUtils::GetHadesString(labelId, labelId - 63200 + 57820);
  // Hades (2.0): the settings of the sound (System > Audio): labels, help (Estuary: the core id less
  // 8000)
  if (labelId >= 65000 && labelId <= 65199)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades (2.0): the picture profiles (System > Dolby Vision): heading, labels, help and the words of
  // their editor (Estuary: the core id less 8000)
  if ((labelId >= 60570 && labelId <= 60589) || (labelId >= 60636 && labelId <= 60699))
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // Hades (2.0): fast name lookups for add-ons and the minimal user agent (System > Internet access)
  // and deep colour through a passive DisplayPort adaptor (System > Display): label and help
  // (Estuary: the core id less 5350)
  if (labelId >= 63150 && labelId <= 63155)
    return CGUIUtils::GetHadesString(labelId, labelId - 5350);
  // Hades (2.0): where brighter than mastered starts and how much of its rise it gives (System > Dolby Vision): labels
  // and help; and the value ACNet of the upscaler for animation (Player > Videos) (Estuary: the core id less 6080)
  if (labelId >= 63960 && labelId <= 63979)
    return CGUIUtils::GetHadesString(labelId, labelId - 6080);
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(labelId);
}

void CGUIDialogSettingsBase::SetupView()
{
  SetupControls();
}

SettingsContainer CGUIDialogSettingsBase::CreateSettings()
{
  FreeSettingsControls();

  SettingsContainer settingMap;

  if (m_categories.empty())
    return settingMap;

  if (m_iCategory < 0 || m_iCategory >= static_cast<int>(m_categories.size()))
    m_iCategory = 0;

  auto* group = dynamic_cast<CGUIControlGroupList*>(GetControl(SETTINGS_GROUP_ID));
  if (!group)
    return settingMap;

  SettingCategoryPtr category = m_categories.at(m_iCategory);
  if (!category)
    return settingMap;

  // set the description of the current category
  SetDescription(category->GetHelp());

  const SettingGroupList& groups = category->GetGroups((SettingLevel)GetSettingLevel());
  int iControlID = CONTROL_SETTINGS_START_CONTROL;
  bool first = true;
  for (const auto& grp : groups)
  {
    if (!group)
      continue;

    const SettingList& settings = grp->GetSettings((SettingLevel)GetSettingLevel());
    if (settings.empty())
      continue;

    const auto title = std::dynamic_pointer_cast<const CSettingControlTitle>(grp->GetControl());
    bool hideSeparator = title ? title->IsSeparatorHidden() : false;
    bool separatorBelowGroupLabel = title ? title->IsSeparatorBelowLabel() : false;
    int groupLabel = grp->GetLabel();

    // hide the separator for the first settings grouplist if it
    // is the very first item in the list (also above the label)
    if (first)
    {
      first = false;
      if (groupLabel <= 0)
        hideSeparator = true;
    }
    else if (!separatorBelowGroupLabel && !hideSeparator)
      AddSeparator(group->GetWidth(), iControlID);

    if (groupLabel > 0)
      AddGroupLabel(grp, group->GetWidth(), iControlID);

    if (separatorBelowGroupLabel && !hideSeparator)
      AddSeparator(group->GetWidth(), iControlID);

    for (const auto& setting : settings)
    {
      settingMap.insert(setting->GetId());
      AddSetting(setting, group->GetWidth(), iControlID);
    }
  }

  if (AllowResettingSettings() && !settingMap.empty())
  {
    // add "Reset" control
    AddSeparator(group->GetWidth(), iControlID);
    AddSetting(m_resetSetting, group->GetWidth(), iControlID);
  }

  // update our settings (turns controls on/off as appropriate)
  UpdateSettings();

  group->SetInvalid();

  return settingMap;
}

std::string CGUIDialogSettingsBase::GetSettingsLabel(const std::shared_ptr<ISetting>& pSetting)
{
  return GetLocalizedString(pSetting->GetLabel());
}

void CGUIDialogSettingsBase::UpdateSettings()
{
  for (const auto& settingControl : m_settingControls)
  {
    const std::shared_ptr<const CSetting> pSetting = settingControl->GetSetting();
    const CGUIControl* pControl = settingControl->GetControl();
    if (!pSetting || !pControl)
      continue;

    settingControl->UpdateFromSetting();
  }
}

CGUIControl* CGUIDialogSettingsBase::AddSetting(const std::shared_ptr<CSetting>& pSetting,
                                                float width,
                                                int& iControlID)
{
  if (!pSetting)
    return nullptr;

  BaseSettingControlPtr pSettingControl;
  CGUIControl* pControl = nullptr;

  // determine the label and any possible indentation in case of sub settings
  std::string label = GetSettingsLabel(pSetting);
  int parentLevels = 0;
  std::shared_ptr<CSetting> parentSetting = GetSetting(pSetting->GetParent());
  while (parentSetting)
  {
    parentLevels++;
    parentSetting = GetSetting(parentSetting->GetParent());
  }

  if (parentLevels > 0)
  {
    // add additional 2 spaces indentation for anything past one level
    std::string indentation;
    for (int index = 1; index < parentLevels; index++)
      indentation.append("  ");
    label = StringUtils::Format(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(168), indentation, label);
  }

  // create the proper controls
  if (!pSetting->GetControl())
    return nullptr;

  std::string controlType = pSetting->GetControl()->GetType();
  if (controlType == "toggle")
  {
    if (m_pOriginalRadioButton)
      pControl = m_pOriginalRadioButton->Clone();
    if (!pControl)
      return nullptr;

    static_cast<CGUIRadioButtonControl*>(pControl)->SetLabel(label);
    pSettingControl = std::make_shared<CGUIControlRadioButtonSetting>(
        static_cast<CGUIRadioButtonControl*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "spinner")
  {
    if (m_pOriginalSpin)
      pControl = new CGUISpinControlEx(*m_pOriginalSpin);
    if (!pControl)
      return nullptr;

    static_cast<CGUISpinControlEx*>(pControl)->SetText(label);
    pSettingControl = std::make_shared<CGUIControlSpinExSetting>(
        static_cast<CGUISpinControlEx*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "edit")
  {
    if (m_pOriginalEdit)
      pControl = new CGUIEditControl(*m_pOriginalEdit);
    if (!pControl)
      return nullptr;

    static_cast<CGUIEditControl*>(pControl)->SetLabel(label);
    pSettingControl = std::make_shared<CGUIControlEditSetting>(
        static_cast<CGUIEditControl*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "list")
  {
    if (m_pOriginalButton)
      pControl = new CGUIButtonControl(*m_pOriginalButton);
    if (!pControl)
      return nullptr;

    static_cast<CGUIButtonControl*>(pControl)->SetLabel(label);
    pSettingControl = std::make_shared<CGUIControlListSetting>(
        static_cast<CGUIButtonControl*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "button" || controlType == "slider")
  {
    if (controlType == "button" ||
        std::static_pointer_cast<const CSettingControlSlider>(pSetting->GetControl())->UsePopup())
    {
      if (m_pOriginalButton)
        pControl = new CGUIButtonControl(*m_pOriginalButton);
      if (!pControl)
        return nullptr;

      static_cast<CGUIButtonControl*>(pControl)->SetLabel(label);
      pSettingControl = std::make_shared<CGUIControlButtonSetting>(
          static_cast<CGUIButtonControl*>(pControl), iControlID, pSetting, this);
    }
    else
    {
      if (m_pOriginalSlider)
        pControl = m_pOriginalSlider->Clone();
      if (!pControl)
        return nullptr;

      static_cast<CGUISettingsSliderControl*>(pControl)->SetText(label);
      pSettingControl = std::make_shared<CGUIControlSliderSetting>(
          static_cast<CGUISettingsSliderControl*>(pControl), iControlID, pSetting, this);
    }
  }
  else if (controlType == "range")
  {
    if (m_pOriginalSlider)
      pControl = m_pOriginalSlider->Clone();
    if (!pControl)
      return nullptr;

    static_cast<CGUISettingsSliderControl*>(pControl)->SetText(label);
    pSettingControl = std::make_shared<CGUIControlRangeSetting>(
        static_cast<CGUISettingsSliderControl*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "label")
  {
    if (m_pOriginalButton)
      pControl = new CGUIButtonControl(*m_pOriginalButton);
    if (!pControl)
      return nullptr;

    static_cast<CGUIButtonControl*>(pControl)->SetLabel(label);
    pSettingControl = std::make_shared<CGUIControlLabelSetting>(
        static_cast<CGUIButtonControl*>(pControl), iControlID, pSetting, this);
  }
  else if (controlType == "colorbutton")
  {
    if (m_pOriginalColorButton)
      pControl = m_pOriginalColorButton->Clone();
    if (!pControl)
      return nullptr;

    static_cast<CGUIColorButtonControl*>(pControl)->SetLabel(label);
    pSettingControl = std::make_shared<CGUIControlColorButtonSetting>(
        static_cast<CGUIColorButtonControl*>(pControl), iControlID, pSetting, this);
  }
  else
    return nullptr;

  if (pSetting->GetControl()->GetDelayed())
    pSettingControl->SetDelayed();

  return AddSettingControl(pControl, pSettingControl, width, iControlID);
}

CGUIControl* CGUIDialogSettingsBase::AddSeparator(float width, int& iControlID)
{
  if (!m_pOriginalImage)
    return nullptr;

  CGUIControl* pControl = new CGUIImage(*m_pOriginalImage);
  if (!pControl)
    return nullptr;

  return AddSettingControl(pControl,
                           BaseSettingControlPtr(new CGUIControlSeparatorSetting(
                               static_cast<CGUIImage*>(pControl), iControlID, this)),
                           width, iControlID);
}

CGUIControl* CGUIDialogSettingsBase::AddGroupLabel(const std::shared_ptr<CSettingGroup>& group,
                                                   float width,
                                                   int& iControlID)
{
  if (!m_pOriginalGroupTitle)
    return nullptr;

  CGUIControl* pControl = new CGUILabelControl(*m_pOriginalGroupTitle);
  if (!pControl)
    return nullptr;

  static_cast<CGUILabelControl*>(pControl)->SetLabel(GetSettingsLabel(group));

  return AddSettingControl(pControl,
                           std::make_shared<CGUIControlGroupTitleSetting>(
                               static_cast<CGUILabelControl*>(pControl), iControlID, this),
                           width, iControlID);
}

CGUIControl* CGUIDialogSettingsBase::AddSettingControl(CGUIControl* pControl,
                                                       BaseSettingControlPtr pSettingControl,
                                                       float width,
                                                       int& iControlID)
{
  if (!pControl)
  {
    pSettingControl.reset();
    return nullptr;
  }

  pControl->SetID(iControlID);
  iControlID++;
  pControl->SetVisible(true);
  pControl->SetWidth(width);

  auto* group = dynamic_cast<CGUIControlGroupList*>(GetControl(SETTINGS_GROUP_ID));
  if (group)
  {
    pControl->AllocResources();
    group->AddControl(pControl);
  }
  m_settingControls.push_back(pSettingControl);

  return pControl;
}

void CGUIDialogSettingsBase::SetHeading(const CVariant& label)
{
  SetControlLabel(CONTROL_SETTINGS_LABEL, label);
}

void CGUIDialogSettingsBase::SetDescription(const CVariant& label)
{
  SetControlLabel(CONTROL_SETTINGS_DESCRIPTION, label);
}

void CGUIDialogSettingsBase::OnResetSettings()
{
  if (CGUIDialogYesNo::ShowAndGetInput(CVariant{10041}, CVariant{10042}))
  {
    for (const auto& settingControl : m_settingControls)
    {
      const std::shared_ptr<CSetting> setting = settingControl->GetSetting();
      if (setting)
        setting->Reset();
    }
  }
}

void CGUIDialogSettingsBase::OnClick(const BaseSettingControlPtr& pSettingControl)
{
  if (AllowResettingSettings() &&
      pSettingControl->GetSetting()->GetId() == SETTINGS_RESET_SETTING_ID)
  {
    OnAction(CAction(ACTION_SETTINGS_RESET));
    return;
  }

  // we need to first set the delayed setting and then execute OnClick()
  // because OnClick() triggers OnSettingChanged() and there we need to
  // know if the changed setting is delayed or not
  if (pSettingControl->IsDelayed())
  {
    m_delayedSetting = pSettingControl;
    // for some controls we need to update its displayed data/text before
    // OnClick() is called after the delay timer has expired because
    // otherwise the displayed value of the control does not match with
    // the user's interaction
    pSettingControl->UpdateFromControl();

    // either start or restart the delay timer which will result in a call to
    // the control's OnClick() method to update the setting's value
    if (m_delayedTimer.IsRunning())
      m_delayedTimer.Restart();
    else
      m_delayedTimer.Start(GetDelayMs());

    return;
  }

  // if changing the setting fails
  // we need to restore the proper state
  if (!pSettingControl->OnClick())
    pSettingControl->UpdateFromSetting();
}

void CGUIDialogSettingsBase::UpdateSettingControl(const std::string& settingId,
                                                  bool updateDisplayOnly /* = false */) const
{
  if (settingId.empty())
    return;

  return UpdateSettingControl(GetSettingControl(settingId), updateDisplayOnly);
}

void CGUIDialogSettingsBase::UpdateSettingControl(const BaseSettingControlPtr& pSettingControl,
                                                  bool updateDisplayOnly /* = false */) const
{
  if (!pSettingControl)
    return;

  // we send a thread message so that it's processed the following frame (some settings won't
  // like being changed during Render())
  // param2 = 1 for "only update the current value"
  CGUIMessage message(GUI_MSG_UPDATE_ITEM, GetID(), pSettingControl->GetID(), 0,
                      updateDisplayOnly ? 1 : 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(message, GetID());
}

void CGUIDialogSettingsBase::SetControlLabel(int controlId, const CVariant& label)
{
  if (!GetControl(controlId))
    return;

  if (label.isString())
    SET_CONTROL_LABEL(controlId, label.asString());
  else if (label.isInteger() && label.asInteger() >= 0)
  {
    int labelId = static_cast<uint32_t>(label.asInteger());
    std::string localizedString = GetLocalizedString(labelId);
    if (!localizedString.empty())
      SET_CONTROL_LABEL(controlId, localizedString);
    else
      SET_CONTROL_LABEL(controlId, labelId);
  }
  else
    SET_CONTROL_LABEL(controlId, "");
}

BaseSettingControlPtr CGUIDialogSettingsBase::GetSettingControl(std::string_view strSetting) const
{
  for (const auto& settingControl : m_settingControls)
  {
    const std::shared_ptr<const CSetting> setting = settingControl->GetSetting();
    if (setting && setting->GetId() == strSetting)
      return settingControl;
  }

  return BaseSettingControlPtr();
}

BaseSettingControlPtr CGUIDialogSettingsBase::GetSettingControl(int controlId)
{
  if (controlId < CONTROL_SETTINGS_START_CONTROL ||
      controlId >= static_cast<int>(CONTROL_SETTINGS_START_CONTROL + m_settingControls.size()))
    return BaseSettingControlPtr();

  return m_settingControls[controlId - CONTROL_SETTINGS_START_CONTROL];
}
