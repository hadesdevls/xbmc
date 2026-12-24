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
          description = setting->GetHelp();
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

    if (controlSetting == setting)
    {
      UpdateSettingControl(control, false);
      continue;
    }

    const auto& deps = controlSetting->GetDependencies();
    for (const auto& dep : deps)
    {
      if (dep.GetSettings().contains(setting->GetId()))
      {
        UpdateSettingControl(control, true);
        break;
      }
    }
  }
}

void CGUIDialogSettingsBase::OnSettingPropertyChanged(
    const std::shared_ptr<const CSetting>& setting, const char* propertyName)
{
  if (!setting || !propertyName)
    return;

  UpdateSettingControl(setting->GetId());
}

std::string CGUIDialogSettingsBase::GetLocalizedString(uint32_t labelId) const
{
  // The settings of Hades have English core strings, translated in Estuary
  // (CGUIUtils::GetHadesString)
  if (labelId == 39997)
    return CGUIUtils::GetHadesString(39997, 31690);
  if (labelId == 39998)
    return CGUIUtils::GetHadesString(39998, 31691);
  if (labelId == 39993)
    return CGUIUtils::GetHadesString(39993, 31694);
  if (labelId == 39994)
    return CGUIUtils::GetHadesString(39994, 31695);
  if (labelId >= 39989 && labelId <= 39992)
    return CGUIUtils::GetHadesString(labelId, 31696 + (labelId - 39989));
  if (labelId == 39987 || labelId == 39988)
    return CGUIUtils::GetHadesString(labelId, 31701 + (labelId - 39987));
  if (labelId == 39890 || labelId == 39891)
    return CGUIUtils::GetHadesString(labelId, 31960 + (labelId - 39890));
  // the dialogue normalisation in passthrough (System > Audio): label, help
  if (labelId == 39760 || labelId == 39761)
    return CGUIUtils::GetHadesString(labelId, 32360 + (labelId - 39760));
  // the dynamic range compression of Dolby Digital (System > Audio): label, help
  if (labelId == 39762 || labelId == 39763)
    return CGUIUtils::GetHadesString(labelId, 32362 + (labelId - 39762));
  // the downmix (System > Audio): the centre level, the track's centre level, three levels of the LFE
  if (labelId >= 39764 && labelId <= 39770)
    return CGUIUtils::GetHadesString(labelId, 32366 + (labelId - 39764));
  if (labelId >= 39880 && labelId <= 39883)
    return CGUIUtils::GetHadesString(labelId, 32110 + (labelId - 39880));
  if (labelId == 39962 || labelId == 39963)
    return CGUIUtils::GetHadesString(labelId, 31747 + (labelId - 39962));
  // the transport of native Dolby Vision (System > Display, "Dolby Vision engine"): label, help, values
  if (labelId >= 39894 && labelId <= 39897)
    return CGUIUtils::GetHadesString(labelId, 32000 + (labelId - 39894));
  if (labelId == 39898)
    return CGUIUtils::GetHadesString(39898, 32006);
  if (labelId == 39960 || labelId == 39961)
    return CGUIUtils::GetHadesString(labelId, 31721 + (labelId - 39960));
  if (labelId == 39978 || labelId == 39979)
    return CGUIUtils::GetHadesString(labelId, 31711 + (39979 - labelId));
  // the engine of native Dolby Vision output (System > Display): the group, labels, help, values
  if (labelId >= 39964 && labelId <= 39977)
    return CGUIUtils::GetHadesString(labelId, 31900 + (labelId - 39964));
  if (labelId == 39950)
    return CGUIUtils::GetHadesString(39950, 31914);
  // the finer gamut mapping table (System > Display, "Dolby Vision engine"): label, help
  if (labelId == 39230 || labelId == 39231)
    return CGUIUtils::GetHadesString(labelId, 31755 + (labelId - 39230));
  // BD-Live (Player > Discs, Blu-ray): label, help
  if (labelId == 39886 || labelId == 39887)
    return CGUIUtils::GetHadesString(labelId, 32299 + (labelId - 39886));
  // "Simulate a 3D display" (Player > Discs, Blu-ray): label, help
  if (labelId == 39892 || labelId == 39893)
    return CGUIUtils::GetHadesString(labelId, 32340 + (labelId - 39892));
  // the image based subtitles (Player > Subtitles): the group, labels, help
  if (labelId >= 39220 && labelId <= 39226)
    return CGUIUtils::GetHadesString(labelId, 32290 + (labelId - 39220));
  // the saturation of image based subtitles (Player > Subtitles): label, help
  if (labelId == 39232 || labelId == 39233)
    return CGUIUtils::GetHadesString(labelId, 32301 + (labelId - 39232));
  // what image based subtitles are made for (Player > Subtitles): label, help, values
  if (labelId >= 39234 && labelId <= 39238)
    return CGUIUtils::GetHadesString(labelId, 32303 + (labelId - 39234));
  // the content mapping v4.0, and Low-Latency where the TV takes Standard with its target set by hand
  // (System > Display): labels, help, values
  if (labelId >= 40960 && labelId <= 40973)
    return CGUIUtils::GetHadesString(labelId, 32250 + (labelId - 40960));
  if (labelId == 40978)
    return CGUIUtils::GetHadesString(40978, 32274);
  // the notice of the playback mode (label, help, heading of the notice) and the headings of the
  // groups of the Dolby Vision settings (System > Display)
  if (labelId >= 41101 && labelId <= 41106)
    return CGUIUtils::GetHadesString(labelId, 32502 + (labelId - 41101));
  // the kernel options of the boot menus (System > Display): labels and help (the messages:
  // BootOptions.cpp)
  if (labelId >= 41090 && labelId <= 41093)
    return CGUIUtils::GetHadesString(labelId, 32970 + (labelId - 41090));
  // the sound behind a DisplayPort to HDMI converter, a kernel option of the boot menus (System >
  // Audio): label and help
  if (labelId >= 42160 && labelId <= 42161)
    return CGUIUtils::GetHadesString(labelId, 32978 + (labelId - 42160));
  // HDR10 and HDR10+ adapted to the display (System > Display): label, help
  if (labelId == 40984 || labelId == 40985)
    return CGUIUtils::GetHadesString(labelId, 32280 + (labelId - 40984));
  // the luminance told to the display by the HDR10 InfoFrame, limited (System > Display): labels, help
  if (labelId >= 40974 && labelId <= 40977)
    return CGUIUtils::GetHadesString(labelId, 32264 + (labelId - 40974));
  // the black of the display for Dolby Vision Low-Latency (System > Display): label, help
  if (labelId >= 40980 && labelId <= 40983)
    return CGUIUtils::GetHadesString(labelId, 32276 + (labelId - 40980));
  // the black that the display's Dolby Vision block gives for Low-Latency (System > Display): label,
  // help
  if (labelId == 41980 || labelId == 41981)
    return CGUIUtils::GetHadesString(labelId, 41174 + (labelId - 41980));
  // the video scaling method (the video settings of the player): Kodi's own label, and where it
  // does not apply: the Dolby Vision bridge scales the picture itself, with its own filters
#ifdef HAVE_DVBRIDGE
  if (labelId == 16300)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16300) + " " +
           CGUIUtils::GetHadesString(41140, 32620);
#endif
  // HLG sent as Dolby Vision (System > Display): label, help; and its values
  if (labelId >= 41150 && labelId <= 41151)
    return CGUIUtils::GetHadesString(labelId, 32630 + (labelId - 41150));
  if (labelId >= 41152 && labelId <= 41154)
    return CGUIUtils::GetHadesString(labelId, 32633 + (labelId - 41152));
  // the display that HDR mapped to SDR is made for (System > Display): label, help, values, and the white
  // and the gamma of a custom one: labels, help
  if (labelId >= 41130 && labelId <= 41139)
    return CGUIUtils::GetHadesString(labelId, 32610 + (labelId - 41130));
  // the black of the display for the pictures mapped to it as HDR10 (System > Display): label, help
  if (labelId == 41141 || labelId == 41142)
    return CGUIUtils::GetHadesString(labelId, 32621 + (labelId - 41141));
  // HDR videos played as SDR on a display that takes HDR (System > Display): label, help, values
  if (labelId >= 41110 && labelId <= 41114)
    return CGUIUtils::GetHadesString(labelId, 32590 + (labelId - 41110));
  // the peak of the content mapping v4.0 set by hand (System > Display): labels, help
  if (labelId >= 41120 && labelId <= 41123)
    return CGUIUtils::GetHadesString(labelId, 32600 + (labelId - 41120));
  // the help of the Monitor setting (System > Display), in place of Kodi's #40803
  if (labelId == 39853)
    return CGUIUtils::GetHadesString(39853, 31724);
#ifdef HAVE_DVBRIDGE
  // Kodi's help of its decoders, with what they mean for Dolby Vision here after it (Kodi's own
  // text, in the language of its own translations, first)
  if (labelId == 36156)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36156) + " " +
           CGUIUtils::GetHadesString(39951, 31915);
  if (labelId == 36172 && !DVBRIDGE::PrimeHardwareDecoders())
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36172) + " " +
           CGUIUtils::GetHadesString(39952, 31916);
#endif
  // Dolby Vision without its trims, HDR10+ as Dolby Vision, HDR10 as Dolby Vision measured, Dolby
  // Vision as HDR10+: labels, help
  if (labelId >= 40920 && labelId <= 40927)
    return CGUIUtils::GetHadesString(labelId, 32094 + (labelId - 40920));
  // Hades: the trim pass where Hades maps Dolby Vision to the display itself: label, help
  if (labelId == 41461 || labelId == 41462)
    return CGUIUtils::GetHadesString(labelId, 33461 + (labelId - 41461));
  // Hades: the variety of a language that goes first (castellano or latino...): label, help,
  // options
  if (labelId >= 42040 && labelId <= 42050)
    return CGUIUtils::GetHadesString(labelId, 34040 + (labelId - 42040));
  // Hades: Kodi's own player information in place of the pages of Hades: label, help
  if (labelId == 42200 || labelId == 42201)
    return CGUIUtils::GetHadesString(labelId, 34200 + (labelId - 42200));
  // Hades: HDMI VRR left to the driver or left off in Kodi's mode sets (System > Display): label, help
  if (labelId == 42140 || labelId == 42141)
    return CGUIUtils::GetHadesString(labelId, 34140 + (labelId - 42140));
  // Hades: a video at its own rate with VRR (System > Display): label, help
  if (labelId == 42142 || labelId == 42143)
    return CGUIUtils::GetHadesString(labelId, 34142 + (labelId - 42142));
  // Hades: the tone curve of the GUI in HDR (System > Display): label, help, options
  if (labelId >= 42190 && labelId <= 42194)
    return CGUIUtils::GetHadesString(labelId, 34190 + (labelId - 42190));
  // Hades: the graphics card kept at full speed while HD audio plays through: label, help
  if (labelId == 41850 || labelId == 41851)
    return CGUIUtils::GetHadesString(labelId, 32950 + (labelId - 41850));
  // Hades: the display of the audio output kept lit for its sound: label, help
  if (labelId == 41852 || labelId == 41853)
    return CGUIUtils::GetHadesString(labelId, 32952 + (labelId - 41852));
  // Hades: Dolby Vision for the menus: label, help
  if (labelId == 40990 || labelId == 40991)
    return CGUIUtils::GetHadesString(labelId, 32190 + (labelId - 40990));
  // Hades: with Dolby Vision and HDR10+ in one video: label, help, values
  if (labelId >= 40994 && labelId <= 40997)
    return CGUIUtils::GetHadesString(labelId, 32420 + (labelId - 40994));
  // Hades: Dolby Vision Low-Latency
  if (labelId == 39870 || labelId == 39871)
    return CGUIUtils::GetHadesString(labelId, 31920 + (labelId - 39870));
  // Hades: Dolby Vision with the older signalling (HDMI 1.4b)
  if (labelId == 39878 || labelId == 39879)
    return CGUIUtils::GetHadesString(labelId, 31923 + (labelId - 39878));
  // HDR where RGB would be 8 bits: label, help, values
  if (labelId >= 39848 && labelId <= 39851)
    return CGUIUtils::GetHadesString(labelId, 31980 + (labelId - 39848));
  // Hades: HDR over the tunnel as YCbCr 4:2:2 at 12 bits: label, help
  if (labelId >= 41400 && labelId <= 41419)
    return CGUIUtils::GetHadesString(labelId, 33000 + (labelId - 41400));
  // Hades: the colour format and the bits of the link: labels, helps, values
  if (labelId >= 41310 && labelId <= 41322)
    return CGUIUtils::GetHadesString(labelId, 32910 + (labelId - 41310));
  // Hades: Dolby Vision through the converter of the board: label, help, values
  if (labelId >= 41300 && labelId <= 41304)
    return CGUIUtils::GetHadesString(labelId, 32900 + (labelId - 41300));
  // the depth of HDR on the link (NVIDIA): label, help, values
  if (labelId >= 39873 && labelId <= 39876)
    return CGUIUtils::GetHadesString(labelId, 32114 + (labelId - 39873));
  // HDR at more than 8 bits where the card sends RGB at 8 (NVIDIA), and RGB at 12 bits first:
  // labels, help
  if (labelId >= 41011 && labelId <= 41014)
    return CGUIUtils::GetHadesString(labelId, 32510 + (labelId - 41011));
  // native output, and Dolby Vision as HDR10 mapped to the display: labels, help, values
  if (labelId >= 39830 && labelId <= 39847)
    return CGUIUtils::GetHadesString(labelId, 31770 + (labelId - 39830));
  // the tone mapping method of a reference display (the video settings of the player)
  if (labelId == 39827)
    return CGUIUtils::GetHadesString(39827, 31714);
  // ... and the same mapping with libplacebo's knee (a method of the player, and a value of
  // videoscreen.hadesdvhdr10curve)
  if (labelId == 41460)
    return CGUIUtils::GetHadesString(41460, 33460);
  // the question which edition of a Matroska file to play (Player > Videos): label, help
  if (labelId == 39805 || labelId == 39806)
    return CGUIUtils::GetHadesString(labelId, 32286 + (labelId - 39805));
  // the picture in step with its sound (Player > Videos): label, help
  if (labelId == 41030 || labelId == 41031)
    return CGUIUtils::GetHadesString(labelId, 32530 + (labelId - 41030));
  // films rebuilt from interlaced video (Player > Videos, Processing): label, help
  if (labelId == 41190 || labelId == 41191)
    return CGUIUtils::GetHadesString(labelId, 33190 + (labelId - 41190));
  // whole-number multiples of the frame rate in the whitelist (System > Display): label, help
  if (labelId == 39815 || labelId == 39816)
    return CGUIUtils::GetHadesString(labelId, 32245 + (labelId - 39815));
  // the output of the Dolby Vision video that plays (the video settings of the player)
  if (labelId >= 39820 && labelId <= 39826)
    return CGUIUtils::GetHadesString(labelId, 31762 + (labelId - 39820));
  // Hades: the upscalers (Player > Videos) and HDR10 mapped by its own scene (System > Display):
  // labels, help, values (Estuary: the core id less 8000)
  if (labelId >= 42060 && labelId <= 42075)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
  // SDR videos of BT.2020 sent as they are (System > Display): label, help
  if (labelId == 42120 || labelId == 42121)
    return CGUIUtils::GetHadesString(labelId, 34120 + (labelId - 42120));
  // the zoom to the active area of a Dolby Vision video (Player > Videos): label, help (Estuary:
  // the core id less 8000)
  if (labelId == 42260 || labelId == 42261)
    return CGUIUtils::GetHadesString(labelId, labelId - 8000);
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
