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
#include "cores/AudioEngine/Utils/AEPeqStore.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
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
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

Control* Equalizer()
{
  auto* engine = dynamic_cast<ActiveAE::CActiveAE*>(CServiceBroker::GetActiveAE());
  return engine ? &engine->Equalizer() : nullptr;
}

// Of the profile that is loaded now: the general one, or the one of an output.
std::string File(const std::string& whose)
{
  const auto file = CSpecialProtocol::TranslatePath("special://profile/hades-pcm-equalizer.txt");
#if defined(TARGET_LINUX)
  return OwnFile(file, whose);
#else
  return file;
#endif
}

#if defined(TARGET_LINUX)
// The dialog waits for its save and the page of a phone does not: both are here.
CSaveNewest g_saves;
#endif

struct Dialog
{
  std::shared_ptr<const std::string> session;

  Control* Engine() const { return session == Session() ? Equalizer() : nullptr; }

  std::optional<Action> Choose(const std::vector<Action>& actions, const Control::State& state) const
  {
    std::vector<std::string> items;
    for (const auto action : actions)
    {
      switch (action)
      {
        case Action::IMPORT:
          items.emplace_back(Label(65840));
          break;
        case Action::VIEW:
          items.emplace_back(Label(65841));
          break;
        case Action::ENABLE:
          items.emplace_back(Label(65845));
          break;
        case Action::DISABLE:
          items.emplace_back(Label(65842));
          break;
        case Action::UNDO:
          items.emplace_back(Label(65843));
          break;
        case Action::SEPARATE:
          items.emplace_back(StringUtils::Format(Label(66652), state.place.name));
          break;
        case Action::GENERAL:
          items.emplace_back(Label(66653));
          break;
      }
    }
    // Which one it is. Where no output has its own, there is only one.
    const auto title = state.own      ? StringUtils::Format(Label(66650), state.place.name)
                       : state.others ? Label(66651)
                                      : Label(65838);
    const int index =
        Select(StringUtils::Format("{}   {}", title, Label(state.choice.on ? 16041 : 351)), items);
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

  std::optional<ImportResult> Load(const std::string& path) const
  {
    auto result = std::make_shared<ImportResult>(InputError::UNREADABLE);
#if defined(TARGET_LINUX)
    if (!CGUIDialogBusy::WaitDetached([path, result](const std::atomic<bool>& stop)
                                      { *result = LoadLocal(path, stop); },
                                      100, true))
      return {};
#endif
    return std::move(*result);
  }

  void Report(const ImportResult& result) const
  {
    if (const auto* failure = std::get_if<Failure>(&result))
      Message(StringUtils::Format(Label(65847), failure->line));
    else if (std::get<InputError>(result) != InputError::CANCELLED)
      Message(Label(65846));
  }

  bool Give(const Control::State& state) const
  {
    return HELPERS::ShowYesNoDialogText(
               CVariant{Label(66653)},
               CVariant{StringUtils::Format(Label(66654), state.place.name)}) ==
           HELPERS::DialogResponse::CHOICE_YES;
  }

  void Neutral() const { Message(Label(65817)); }
  void NotSaved() const { Message(Label(65819)); }

  // The disk can take a while to confirm.
  bool Save(const Control::Change& change) const
  {
    const auto file = File(change.whose);
    auto done = std::make_shared<bool>(false);
#if defined(TARGET_LINUX)
    g_saves.Want(file, change.choice);
    CGUIDialogBusy::WaitDetached([path = file, done](const std::atomic<bool>&)
                                 { *done = g_saves.Write(path); },
                                 100, false);
#endif
    if (!*done)
      CLog::Log(LOGWARNING, "PCM equalizer: cannot save {}", file);
    return *done;
  }

  bool Review(const Filters& filters, const Control::State& state, bool apply) const
  {
    std::vector<AEChannel> speakers;
    if (state.output)
      speakers = state.output->speakers;
    else
    {
      const CAEChannelInfo layout(AE_CH_LAYOUT_7_1);
      for (unsigned int i = 0; i < layout.Count(); ++i)
        speakers.push_back(layout[i]);
    }
    std::vector<const Channel*> channels;
    for (const auto speaker : speakers)
      channels.push_back(&filters.profile.For(speaker, speakers));
    const size_t present = speakers.size();
    // The file can also name speakers that this output does not have.
    for (const auto& channel : filters.profile.channels)
      if (channel.named && std::find(channels.begin(), channels.end(), &channel) == channels.end())
      {
        speakers.push_back(channel.speaker);
        channels.push_back(&channel);
      }

    std::vector<std::string> rows;
    for (size_t i = 0; i < speakers.size(); ++i)
    {
      const auto& channel = *channels[i];
      rows.push_back(StringUtils::Format(
          "{}   {:+g} dB   {} / {}", CAEChannelInfo::GetChName(speakers[i]), channel.preDb,
          std::count_if(channel.effects.begin(), channel.effects.end(),
                        [](const Band& band) { return band.on; }),
          channel.effects.size()));
      if (i >= present)
        rows.back() += "   " + Label(10005);
    }
    if (apply)
      rows.push_back(Label(65844));
    int selected = 0;
    while (Engine())
    {
      selected = Select(Label(1000), rows, selected);
      if (selected < 0 || !Engine())
        return false;
      if (static_cast<size_t>(selected) == speakers.size())
      {
        const auto text = filters.loweredDb > 0
                              ? StringUtils::Format(Label(65848),
                                                    StringUtils::Format("{:.1f}", filters.loweredDb))
                              : Label(65839);
        return HELPERS::ShowYesNoDialogText(CVariant{Label(65844)}, CVariant{text}) ==
               HELPERS::DialogResponse::CHOICE_YES;
      }
      std::vector<std::string> bands;
      for (const auto& band : channels[selected]->effects)
        bands.emplace_back(StringUtils::Format(
            "{}   {}{:g} Hz   {:+g} dB   Q {:g}", Label(band.on ? 16041 : 351),
            band.shape == Shape::PEAK ? "" : band.shape == Shape::LOW_SHELF ? "LSC " : "HSC ",
            band.frequency, band.db, band.q));
      if (bands.empty())
        bands.push_back(Label(231));
      Select(rows[selected], bands);
    }
    return false;
  }
};
} // namespace

namespace
{
//! After what was chosen is heard: the disk can take a while. The job saves what is wanted when it runs.
void SaveSoon(const Control::Change& change)
{
#if defined(TARGET_LINUX)
  const auto file = File(change.whose);
  g_saves.Want(file, change.choice);
  CServiceBroker::GetJobManager()->Submit(
      [file]
      {
        if (!g_saves.Write(file))
          CLog::Log(LOGWARNING, "PCM equalizer: cannot save {}", file);
      },
      CJob::PRIORITY_NORMAL);
#endif
}

//! What an order changed: true if there was something to change
bool Kept(const std::optional<Control::Change>& change)
{
  if (change)
    SaveSoon(*change);
  return change.has_value();
}

Control* Usable()
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const auto profiles = settings ? settings->GetProfileManager() : nullptr;
  return Session() && profiles && profiles->GetReadyProfileId() >= 0 ? Equalizer() : nullptr;
}
} // namespace

std::optional<Control::State> StateNow()
{
  const auto* control = Usable();
  return control ? std::optional(control->Get()) : std::nullopt;
}

bool Choose(Choice choice)
{
  auto* control = Usable();
  return control && Kept(control->Set(control->Get().session, std::move(choice)));
}

bool ChooseOwn(const std::string& name, std::optional<Choice> choice)
{
  auto* control = Usable();
  if (!control)
    return false;
  const auto state = control->Get();
  if (state.place.key.empty() || state.place.name != name || state.own)
    return false;
  if (!choice)
    choice = state.choice;
  return choice->filters && Kept(control->Set(state.session, state.place.key, std::move(*choice)));
}

bool ChooseGeneral(const std::string& name)
{
  auto* control = Usable();
  if (!control)
    return false;
  const auto state = control->Get();
  return state.own && state.place.name == name && Kept(control->Set(state.session, state.place.key, {}));
}

bool Undo()
{
  auto* control = Usable();
  return control && Kept(control->Undo(control->Get().session));
}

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
  Dialog dialog{Session()};
  if (!dialog.session || !profiles || profiles->GetReadyProfileId() < 0)
    return;
#if defined(TARGET_LINUX)
  if (const auto* control = dialog.Engine())
  {
    const auto state = control->Get();
    if (!state.own && !state.place.key.empty() && LoadChoice(File(state.place.key)).damaged)
      HELPERS::ShowOKDialogText(CVariant{StringUtils::Format(Label(66650), state.place.name)},
                                CVariant{Label(65818)});
    if (!state.choice.filters && LoadChoice(File({})).damaged)
      Message(Label(65818));
  }
#endif
  EDITOR::Edit(dialog);
}

void EnterProfile()
{
#if defined(TARGET_LINUX)
  auto* control = Equalizer();
  if (!control)
    return;
  const auto session = control->Get().session;
  // (what this user chose a moment before signing out may still be on its way)
  if (!g_saves.Write())
    CLog::Log(LOGWARNING, "PCM equalizer: the last change cannot be saved");
  const auto file = File({});
  auto saved = LoadChoice(file);
  std::vector<std::string> damaged;
  auto own = LoadOwn(file, damaged);
  if (saved.damaged)
    damaged.push_back(file);
  for (const auto& path : damaged)
    CLog::Log(LOGWARNING, "PCM equalizer: {} is damaged and is not used", path);
  const auto outputs = own.size();
  if ((saved.choice.filters || outputs) &&
      control->Restore(session, std::move(saved.choice), std::move(own)))
  {
    const auto state = control->Get();
    CLog::Log(LOGINFO, "PCM equalizer: {}{}", state.choice.on ? "on" : "off",
              outputs == 0 ? std::string()
                           : StringUtils::Format(", {} for this output. Outputs with their own: {}",
                                                 state.own ? "its own" : "the general one", outputs));
  }
#endif
}

void LeaveProfile()
{
  if (auto* control = Equalizer())
    control->Leave();
}
} // namespace AE::PEQ
