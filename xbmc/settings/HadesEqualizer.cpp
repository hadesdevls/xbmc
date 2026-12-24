/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesEqualizer.h"

#include "HadesPcmMenu.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Utils/AEPeqStore.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "filesystem/SpecialProtocol.h"
#include "storage/MediaManager.h"

#include <algorithm>
#include <iterator>

namespace AE::PEQ
{
namespace
{
using namespace SOUND::MENU;
using SOUND::EDITOR::Action;

struct Dialog
{
  using Kind = Equalizer;
  static constexpr bool GENERAL = true;

  Session session;
  std::optional<Action> last{};

  Control* Engine() const { return Of<Kind>(session); }

  // Which one it is. Where no output has its own, there is only one.
  static std::string Title(const Control::State& state)
  {
    return WithState(state.own      ? Label(66650, state.place.name)
                     : state.others ? Label(66651)
                                    : Label(65838),
                     state.choice.on);
  }

  std::optional<Action> Choose(const std::vector<Action>& actions, const Control::State& state)
  {
    std::vector<Row> rows;
    for (const auto action : actions)
    {
      switch (action)
      {
        case Action::LOAD:
          rows.push_back({Label(65840)});
          break;
        case Action::VIEW:
          rows.push_back({Label(65841)});
          break;
        case Action::ENABLE:
          rows.push_back({Label(65845)});
          break;
        case Action::DISABLE:
          rows.push_back({Label(65842)});
          break;
        case Action::UNDO:
          rows.push_back({Label(65843)});
          break;
        case Action::SEPARATE:
          rows.push_back({Label(66652, state.place.name)});
          break;
        case Action::GENERAL:
          rows.push_back({Label(66653)});
          break;
        default:
          break;
      }
    }
    const int row = Select(Title(state), rows, SOUND::EDITOR::RowOf(actions, last));
    if (row < 0)
      return {};
    return last = actions[row];
  }

  static std::string Pick(Action action, const Control::State& state)
  {
    std::vector<CMediaSource> drives;
    CServiceBroker::GetMediaManager().GetLocalDrives(drives);
    CServiceBroker::GetMediaManager().GetRemovableDrives(drives);
    // (which output they are for, where that can be asked)
    const auto title =
        action == Action::SEPARATE || state.own ? Label(66656, state.place.name) : Label(65840);
    std::string path;
    if (!CGUIDialogFileBrowser::ShowAndGetFile(drives, ".txt", title, path))
      return {};
    return CSpecialProtocol::TranslatePath(path);
  }

  static std::optional<ImportResult> Load(const std::string& path, const Control::State&)
  {
    auto result = std::make_shared<ImportResult>(InputError::UNREADABLE);
#if defined(TARGET_LINUX)
    if (!CGUIDialogBusy::WaitDetached([path, result](const std::atomic<bool>& stop)
                                      { *result = LoadLocal(path, stop); }, 100, true))
      return {};
#endif
    return std::move(*result);
  }

  static void Report(const ImportResult& result)
  {
    if (const auto* failure = std::get_if<Failure>(&result))
      Say(Label(65838), Label(65847, failure->line));
    else if (std::get<InputError>(result) != InputError::CANCELLED)
      Say(Label(65838), Label(65846));
  }

  static bool Give(const Control::State& state)
  {
    return Ask(Label(66653), Label(66654, state.place.name));
  }

  static bool Changes(const Filters& filters) { return ChangesSound(filters.profile); }
  static void Neutral() { Say(Label(65838), Label(65817)); }
  static void NotSaved() { Say(Label(65838), Label(65819)); }
  static bool Save(const Control::Change& change) { return SOUND::MENU::Save<Equalizer>(change); }

  bool Review(const Filters& filters, const Control::State& state, bool offer) const
  {
    auto speakers = SpeakersOf(state.output);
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

    std::vector<Row> rows;
    if (offer)
      rows.push_back(
          {Label(66655), filters.loweredDb > 0
                             ? Label(65848, StringUtils::Format("{:.1f}", filters.loweredDb))
                             : std::string()});
    const size_t first = rows.size();
    for (size_t i = 0; i < speakers.size(); ++i)
    {
      const auto& bands = channels[i]->effects;
      const auto playing =
          std::count_if(bands.begin(), bands.end(), [](const Band& band) { return band.on; });
      auto name = SpeakerName(speakers[i]);
      if (i >= present)
        name += "   " + Label(10005);
      rows.push_back({std::move(name),
                      Label(66657, playing, StringUtils::Format("{:+g}", channels[i]->preDb))});
    }
    int at = 0;
    while (Engine())
    {
      at = Select(offer ? Label(1000) : Title(state), rows, at);
      if (at < 0 || !Engine())
        return false;
      if (static_cast<size_t>(at) < first)
        return true;
      std::vector<Row> bands;
      for (const auto& band : channels[at - first]->effects)
        bands.push_back(
            {StringUtils::Format("{}   {}{:g} Hz   {:+g} dB   Q {:g}", Label(band.on ? 16041 : 351),
                                 band.shape == Shape::PEAK        ? ""
                                 : band.shape == Shape::LOW_SHELF ? "LSC "
                                                                  : "HSC ",
                                 band.frequency, band.db, band.q)});
      if (bands.empty())
        bands.push_back({Label(231)});
      (void)Select(rows[at].label, bands);
    }
    return false;
  }
};
} // namespace

std::optional<Control::State> StateNow()
{
  return SOUND::MENU::StateNow<Equalizer>();
}

bool Choose(Choice choice)
{
  auto* control = Of<Equalizer>(UserNow());
  return control && SaveSoon<Equalizer>(control->Set(control->Get().session, std::move(choice)));
}

bool ChooseOwn(const std::string& name, std::optional<Choice> choice)
{
  const auto state = StateNow();
  if (!state || state->own)
    return false;
  if (!choice)
    choice = state->choice;
  return choice->filters && SaveSoon<Equalizer>(SetHere<Equalizer>(name, std::move(*choice)));
}

bool ChooseGeneral(const std::string& name)
{
  const auto state = StateNow();
  return state && state->own && SaveSoon<Equalizer>(SetHere<Equalizer>(name, {}));
}

bool Undo()
{
  auto* control = Of<Equalizer>(UserNow());
  return control && SaveSoon<Equalizer>(control->Undo(control->Get().session));
}
} // namespace AE::PEQ

namespace AE::SOUND::MENU
{
void EqualizerMenu(const Session& session)
{
  PEQ::Dialog dialog{session};
#if defined(TARGET_LINUX)
  if (const auto* control = dialog.Engine())
  {
    const auto state = control->Get();
    if (!state.own && !state.place.key.empty() &&
        PEQ::LoadChoice(FileOf<PEQ::Equalizer>(state.place.key)).damaged)
      Say(Label(66650, state.place.name), Label(65818));
    if (!state.choice.filters && PEQ::LoadChoice(FileOf<PEQ::Equalizer>({})).damaged)
      Say(Label(65838), Label(65818));
  }
#endif
  EDITOR::Edit(dialog);
}
} // namespace AE::SOUND::MENU
