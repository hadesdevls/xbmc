/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesPanelActions.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "settings/lib/Setting.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/dialogs/GUIDialogVideoSettings.h"
#include "view/ViewStateSettings.h"

#include <memory>
#include <vector>

namespace REMEDY = KODI::UTILS::REMEDY;

namespace
{
std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

CGUIWindow* Home()
{
  auto* gui = CServiceBroker::GetGUI();
  return gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
}

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

//! The setting, where it can be changed now and the level of settings that is chosen shows it
std::shared_ptr<CSetting> Usable(const std::string& id)
{
  const auto settings = Settings();
  const auto setting = settings ? settings->GetSetting(id) : nullptr;
  if (!setting || !setting->IsVisible() || !setting->IsEnabled() ||
      setting->GetLevel() > CViewStateSettings::GetInstance().GetSettingLevel())
    return nullptr;
  return setting;
}

//! The words of a setting, as the settings show them: those of Hades are translated in Estuary
std::string SettingText(uint32_t id)
{
  return CGUIDialogSettingsBase::SettingText(id);
}

std::string ValueText(const CSetting& setting)
{
  if (setting.GetType() == SettingType::Boolean)
    return Text(static_cast<const CSettingBool&>(setting).GetValue() ? 16041 : 351);
  if (setting.GetType() == SettingType::Integer)
  {
    const auto& number = static_cast<const CSettingInt&>(setting);
    for (const auto& option : number.GetTranslatableOptions())
      if (option.value == number.GetValue())
        return SettingText(option.label);
  }
  return {};
}

//! The place in the list of the choice that was made; -1: none, or closed another way
int Choose(const std::string& heading, const std::vector<std::string>& words, int current)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!dialog)
    return -1;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  for (const std::string& word : words)
    dialog->Add(word);
  if (current >= 0)
    dialog->SetSelected(current);
  dialog->Open();
  const int chosen = dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
  return chosen < static_cast<int>(words.size()) ? chosen : -1;
}

//! \return it was changed
bool Change(const std::shared_ptr<CSetting>& setting)
{
  const std::string name = SettingText(setting->GetLabel());
  if (setting->GetType() == SettingType::Boolean)
  {
    const auto toggle = std::static_pointer_cast<CSettingBool>(setting);
    const bool on = toggle->GetValue();
    const std::string text = SettingText(setting->GetHelp()) + "[CR][CR]" + ValueText(*setting);
    return CGUIDialogYesNo::ShowAndGetInput(CVariant{name}, CVariant{text}, CVariant{""},
                                            CVariant{""}, CVariant{Text(222)},
                                            CVariant{Text(on ? 24021 : 24022)}) &&
           toggle->SetValue(!on);
  }
  if (setting->GetType() != SettingType::Integer)
    return false;
  const auto number = std::static_pointer_cast<CSettingInt>(setting);
  const auto& options = number->GetTranslatableOptions();
  std::vector<std::string> words;
  int current = -1;
  for (const auto& option : options)
  {
    if (option.value == number->GetValue())
      current = static_cast<int>(words.size());
    words.push_back(SettingText(option.label));
  }
  const int chosen = Choose(name, words, current);
  return chosen >= 0 && chosen != current && number->SetValue(options[chosen].value);
}

} // namespace

CHadesPanelActions::Labels CHadesPanelActions::LabelsOf(const REMEDY::Remedy& remedy)
{
  switch (remedy.kind)
  {
    case REMEDY::Kind::SETTING:
      if (const auto setting = Usable(remedy.setting))
        return {SettingText(setting->GetLabel()), ValueText(*setting)};
      return {};
    case REMEDY::Kind::OUTPUT:
      return {CGUIDialogVideoSettings::DVOutputName(), {}};
    case REMEDY::Kind::UPSCALER:
      return {CGUIDialogVideoSettings::UpscalerScopeName(),
              CGUIDialogVideoSettings::UpscalerChoiceName()};
    case REMEDY::Kind::NONE:
      break;
  }
  return {};
}

void CHadesPanelActions::Remedy()
{
  const CGUIWindow* home = Home();
  if (!home)
    return;
  const std::string kind = home->GetProperty("hades.fix.kind").asString();
  if (kind == "output")
    CGUIDialogVideoSettings::SelectDVOutput();
  else if (kind == "upscaler")
    CGUIDialogVideoSettings::SelectUpscaler();
  if (kind != "setting")
    return;
  const auto setting = Usable(home->GetProperty("hades.fix.setting").asString());
  // (a profile whose settings are locked asks for its code, as the settings do)
  if (!setting || !g_passwordManager.CheckSettingLevelLock(setting->GetLevel(), true))
    return;
  if (!Change(setting))
  {
    CLog::Log(LOGINFO, "Player information: {} was looked at and stays as it is", setting->GetId());
    return;
  }
  Settings()->Save();
  CLog::Log(LOGINFO, "Player information: {} set to {}", setting->GetId(), setting->ToString());
  if (setting->GetId() !=
      CSettings::SETTING_VIDEOSCREEN_HADESHDRGMP) // (it says itself when it applies)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                          SettingText(setting->GetLabel()), Text(66142));
}
