/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesEqualizer.h"

#include "HadesPcmEditor.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEPcmMix.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "storage/MediaManager.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <atomic>
#include <exception>
#include <memory>
#include <string>

namespace AE::PEQ
{
namespace
{
using namespace KODI::MESSAGING;
using EDITOR::Action;

std::string Label(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

void Message(const std::string& text)
{
  HELPERS::ShowOKDialogText(CVariant{Label(65838)}, CVariant{text});
}

std::shared_ptr<const std::string> Session()
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || gui->GetWindowManager().IsSwitchingProfile() ||
      gui->GetWindowManager().GetActiveWindow() == WINDOW_LOGIN_SCREEN)
    return {};
  return CSpecialProtocol::ProfileDirectory();
}

int Select(const std::string& title, const std::vector<std::string>& items, int focus = 0)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* list =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!list)
    return -1;
  list->Reset();
  list->SetHeading(CVariant{title});
  for (const auto& item : items)
    list->Add(item);
  list->SetSelected(focus);
  list->Open();
  const int index = list->GetSelectedItem();
  return list->IsConfirmed() && index >= 0 && static_cast<size_t>(index) < items.size() ? index : -1;
}

struct Dialog
{
  ActiveAE::CActiveAE* engine;
  std::shared_ptr<const std::string> session;
  std::shared_ptr<CProfileManager> profiles;

  bool SameOwner() const { return engine == CServiceBroker::GetActiveAE(); }

  ActiveAE::CPcmControl* Current(const Output& output) const
  {
    auto settings = CServiceBroker::GetSettingsComponent();
    if (session != Session() || !settings || profiles != settings->GetProfileManager() ||
        profiles->GetReadyProfileId() != output.account || !SameOwner())
      return nullptr;
    auto& control = engine->PcmControl();
    return control.IsCurrent(output) ? &control : nullptr;
  }

  void Changed() const
  {
    if (session == Session())
      Message(Label(65849));
  }

  std::optional<Action> Choose(const std::vector<Action>& actions,
                               const Output& output,
                               bool enabled) const
  {
    std::vector<std::string> items;
    for (const auto action : actions)
    {
      switch (action)
      {
        case Action::IMPORT:
          items.emplace_back(Label(65840));
          break;
        case Action::INSPECT:
          items.emplace_back(Label(65841));
          break;
        case Action::DISABLE:
          items.emplace_back(Label(65842));
          break;
        case Action::UNDO:
          items.emplace_back(Label(65843));
          break;
      }
    }
    const int index = Select(StringUtils::Format("{}   {} Hz   {}", Label(65838), output.sampleRate,
                                                Label(enabled ? 16041 : 351)),
                             items);
    return index < 0 ? std::nullopt : std::optional{actions[index]};
  }

  std::string Pick() const
  {
    std::vector<CMediaSource> drives;
    CServiceBroker::GetMediaManager().GetLocalDrives(drives);
    CServiceBroker::GetMediaManager().GetRemovableDrives(drives);
    std::string path;
    if (!CGUIDialogFileBrowser::ShowAndGetFile(drives, ".txt", Label(65840), path))
      return {};
    return CSpecialProtocol::TranslatePath(path);
  }

  std::optional<Import::Result> Load(Selection::Ticket ticket, const std::string& path) const
  {
    auto result = std::make_shared<Import::Result>(InputError::UNREADABLE);
#if defined(TARGET_LINUX)
    if (!CGUIDialogBusy::WaitDetached(
            [ticket, path, result](const std::atomic<bool>& stop)
            {
              if (!stop.load())
              {
                try
                {
                  *result = LoadLocal(*ticket, path);
                }
                catch (const std::exception&)
                {
                  *result = InputError::UNREADABLE;
                }
              }
            },
            100, true))
      return {};
#endif
    return std::move(*result);
  }

  void Report(const Import::Result& result) const
  {
    if (const auto* error = std::get_if<InputError>(&result); error && *error == InputError::CANCELLED)
      return;
    if (const auto* failure = std::get_if<Failure>(&result); failure && failure->line)
      return Message(StringUtils::Format(Label(65847), failure->line));
    Message(Label(65846));
  }

  void Neutral() const { Message(Label(65817)); }

  bool Review(const Output& output, const Preview& preview, bool apply) const
  {
    std::vector<std::string> rows;
    for (const auto& channel : preview.profile.channels)
    {
      const auto count = std::count_if(channel.effects.begin(), channel.effects.end(),
                                       [](const Band& band) { return band.on; });
      rows.push_back(StringUtils::Format("{}   {:+g} dB   {} / {}",
                                         CAEChannelInfo::GetChName(channel.speaker), channel.preDb,
                                         count, channel.effects.size()));
    }
    if (apply)
      rows.push_back(Label(65844));
    int selected = 0;
    while (Current(output))
    {
      selected = Select(StringUtils::Format("{}   {} Hz", Label(1000), output.sampleRate), rows,
                        selected);
      if (selected < 0)
        return false;
      if (!Current(output))
      {
        Changed();
        return false;
      }
      if (static_cast<size_t>(selected) == preview.profile.channels.size())
      {
        const auto text = preview.loweredDb > 0
                              ? StringUtils::Format(Label(65848),
                                                    StringUtils::Format("{:.1f}", preview.loweredDb))
                              : Label(65839);
        return apply && HELPERS::ShowYesNoDialogText(CVariant{Label(65844)}, CVariant{text}) ==
                            HELPERS::DialogResponse::CHOICE_YES;
      }
      const auto& channel = preview.profile.channels[selected];
      std::vector<std::string> bands;
      for (const auto& band : channel.effects)
        bands.emplace_back(StringUtils::Format(
            "{}   {}{:g} Hz   {:+g} dB   Q {:g}", Label(band.on ? 16041 : 351),
            band.shape == Shape::PEAK ? "" : band.shape == Shape::LOW_SHELF ? "LSC " : "HSC ",
            band.frequency, band.db, band.q));
      if (bands.empty())
        bands.push_back(Label(231));
      Select(rows[selected], bands);
    }
    Changed();
    return false;
  }
};
} // namespace

CEqualizerSettings& CEqualizerSettings::GetInstance()
{
  static CEqualizerSettings callbacks;
  return callbacks;
}

void CEqualizerSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && setting->GetId() == SETTING)
    ShowEqualizer();
}

void ShowEqualizer()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger || !messenger->IsProcessThread())
    return;
  // A modal selection pumps messages and can receive another action.
  static bool editing = false;
  if (editing)
    return;
  struct Scope
  {
    Scope() { editing = true; }
    ~Scope() { editing = false; }
  } scope;

  const auto settings = CServiceBroker::GetSettingsComponent();
  const auto profiles = settings ? settings->GetProfileManager() : nullptr;
  const auto session = Session();
  const int account = profiles ? profiles->GetReadyProfileId() : -1;
  if (!session || account < 0)
    return;

  auto* engine = dynamic_cast<ActiveAE::CActiveAE*>(CServiceBroker::GetActiveAE());
  if (engine)
  {
    if (const auto output = engine->PcmControl().Bind(account))
    {
      Dialog dialog{engine, session, profiles};
      return EDITOR::Edit(dialog, *output);
    }
  }
  Message(Label(65845));
}
} // namespace AE::PEQ
