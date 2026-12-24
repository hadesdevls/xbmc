/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesRoom.h"

#include "HadesPcmMenu.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "filesystem/SpecialProtocol.h"
#include "storage/MediaManager.h"

#include <algorithm>
#include <cmath>

namespace AE::ROOM
{
namespace
{
using namespace SOUND::MENU;
using SOUND::EDITOR::Action;

using Loaded = std::variant<Problem, Room>;

std::string KiloHertz(unsigned int rate)
{
  return StringUtils::Format("{:g}", rate / 1000.);
}

// What an output would do with it. It takes a while: not for the GUI thread.
struct Look
{
  bool known{false};
  bool refused{false};
  double delayMs{0};
};
Look LookAt(const Room& room, const SOUND::Output& output)
{
  if (!Listen(room, output.speakers, output.sampleRate))
    return {};
  const auto processor = Correction::Make(&room, output);
  return {true, processor->Refused(), 1000. * processor->Needs() / output.sampleRate};
}

std::string Explain(const Problem& problem)
{
  switch (problem.code)
  {
    case Code::UNREADABLE:
    case Code::TOO_LARGE:
      return Label(66576);
    case Code::TOO_LONG:
      return Label(66577, MAX_SECONDS);
    case Code::WAVE:
      return Label(66578);
    case Code::DAMAGED:
      return Label(66579);
    case Code::SILENT:
      return Label(66580);
    case Code::SPEAKERS:
      return Label(66581);
    case Code::LINE:
      return Label(66582, problem.line);
    case Code::MISSING:
      return Label(66583, problem.name, problem.line);
    default:
      return {};
  }
}

struct Dialog
{
  using Kind = Correction;
  // It is of the speakers in one room. Headphones are not in it.
  static constexpr bool GENERAL = false;

  Session session;
  std::optional<Action> last{};
  Look look{};

  Control* Engine() const { return Of<Kind>(session); }

  static std::string Name(const Control::State& state)
  {
    return StringUtils::Format("{} ({})", Label(66560), state.place.name);
  }

  // What plays now, or what a film would.
  static SOUND::Output OutputOf(const Control::State& state)
  {
    return state.output.value_or(SOUND::Output{48000, SpeakersOf({})});
  }

  std::optional<Action> Choose(const std::vector<Action>& actions, const Control::State& state)
  {
    std::vector<Row> rows;
    for (const auto action : actions)
    {
      switch (action)
      {
        case Action::LOAD:
          rows.push_back({Label(66562), Label(66563)});
          break;
        case Action::VIEW:
          rows.push_back({Label(66566), state.choice.filters->name});
          break;
        case Action::ENABLE:
          rows.push_back({Label(66564)});
          break;
        case Action::DISABLE:
          rows.push_back({Label(66565)});
          break;
        case Action::UNDO:
          rows.push_back({Label(65843)});
          break;
        case Action::REMOVE:
          rows.push_back({Label(66567)});
          break;
        default:
          break;
      }
    }
    rows.push_back({Label(66568)});
    int row = SOUND::EDITOR::RowOf(actions, last);
    while (Engine())
    {
      row = Select(WithState(Name(state), state.choice.on), rows, row);
      if (row < 0)
        break;
      if (static_cast<size_t>(row) < actions.size())
        return last = actions[row];
      Say(Label(66568), Label(66569));
    }
    return {};
  }

  static std::string Pick(Action, const Control::State& state)
  {
    std::vector<CMediaSource> drives;
    CServiceBroker::GetMediaManager().GetLocalDrives(drives);
    CServiceBroker::GetMediaManager().GetRemovableDrives(drives);
    std::string path;
    if (!CGUIDialogFileBrowser::ShowAndGetFile(drives, ".wav|.cfg|.txt", Name(state), path))
      return {};
    return CSpecialProtocol::TranslatePath(path);
  }

  std::optional<Loaded> Load(const std::string& path, const Control::State& state)
  {
    auto result = std::make_shared<std::pair<Loaded, Look>>(Problem{Code::UNREADABLE}, Look{});
#if defined(TARGET_LINUX)
    if (!CGUIDialogBusy::WaitDetached(
            [path, result, output = OutputOf(state)](const std::atomic<bool>& stop)
            {
              result->first = LoadRoom(path, stop);
              if (const auto* room = std::get_if<Room>(&result->first))
                result->second = LookAt(*room, output);
            },
            100, true))
      return {};
#endif
    look = result->second;
    if (std::holds_alternative<Room>(result->first) && !look.known)
    {
      Say(Name(state), Label(66584));
      return {};
    }
    return std::move(result->first);
  }

  static void Report(const Loaded& result)
  {
    if (const auto text = Explain(std::get<Problem>(result)); !text.empty())
      Say(Label(66560), text);
  }

  static bool Changes(const Room&) { return true; }
  static void Neutral() {}
  static void NotSaved() { Say(Label(66560), Label(65819)); }
  static bool Save(const Control::Change& change) { return SOUND::MENU::Save<Correction>(change); }

  // What each speaker plays, and what it costs.
  static std::vector<Row> Describe(const Room& room, const SOUND::Output& output, const Look& look)
  {
    std::vector<Row> rows;
    const auto heard = Listen(room, output.speakers, output.sampleRate);
    for (size_t i = 0; i < output.speakers.size(); ++i)
    {
      Row row{SpeakerName(output.speakers[i]), Label(heard ? 66573 : 66584)};
      if (heard && !heard->speakers[i].empty())
      {
        const auto& routes = heard->speakers[i];
        size_t points = 0;
        std::vector<std::string> from;
        for (const auto* route : routes)
        {
          points = std::max(points, heard->version->filters[route->filter].size());
          if (route->from != AE_CH_NULL)
            from.push_back(SpeakerName(route->from));
        }
        row.second = Label(66572, points, KiloHertz(heard->version->sampleRate));
        if (from.size() > 1 || (from.size() == 1 && routes[0]->from != routes[0]->to))
          row.second += "   " + Label(66589, StringUtils::Join(from, ", "));
      }
      rows.push_back(std::move(row));
    }
    std::vector<std::string> rates;
    for (const auto& version : room.versions)
      rates.push_back(KiloHertz(version.sampleRate) + " kHz");
    rows.push_back({Label(66575, StringUtils::Join(rates, ", ")), Label(66588)});
    if (look.known && !look.refused)
      rows.push_back({Label(66574, std::lround(look.delayMs)), Label(66587)});
    return rows;
  }

  bool Review(const Room& room, const Control::State& state, bool offer)
  {
    const auto output = OutputOf(state);
    const auto lowered = room.loweredDb > 0
                             ? Label(66571, StringUtils::Format("{:.1f}", room.loweredDb))
                             : std::string();
    if (!offer)
    {
      auto result = std::make_shared<Look>();
      if (!CGUIDialogBusy::WaitDetached([room, result, output](const std::atomic<bool>&)
                                        { *result = LookAt(room, output); }, 100, true))
        return false;
      look = *result;
    }
    if (look.refused)
      Say(Name(state), Label(66585, KiloHertz(output.sampleRate)));
    auto rows = Describe(room, output, look);
    if (offer)
      rows.insert(rows.begin(), {Label(66570), lowered});
    else if (!lowered.empty())
      rows.push_back({lowered});
    int at = 0;
    while (Engine())
    {
      at = Select(offer ? room.name : WithState(Name(state), state.choice.on), rows, at);
      if (at < 0 || !Engine())
        return false;
      if (offer && at == 0)
        return true;
    }
    return false;
  }
};
} // namespace

std::optional<Control::State> StateNow()
{
  return SOUND::MENU::StateNow<Correction>();
}

bool Choose(const std::string& name, Choice choice)
{
  return SaveSoon<Correction>(SetHere<Correction>(name, std::move(choice)));
}

bool Undo(const std::string& name)
{
  return SaveSoon<Correction>(UndoHere<Correction>(name));
}
} // namespace AE::ROOM

namespace AE::SOUND::MENU
{
void RoomMenu(const Session& session)
{
  ROOM::Dialog dialog{session};
  const auto* control = dialog.Engine();
  if (!control)
    return;
  const auto place = control->Get().place;
  if (place.key.empty())
  {
    Say(Label(66560), Label(10005));
    return;
  }
#if defined(TARGET_LINUX)
  if (!control->Get().choice.filters &&
      LoadChoice<ROOM::Correction>(FileOf<ROOM::Correction>(place.key)).damaged)
    Say(Label(66560), Label(65818));
#endif
  EDITOR::Edit(dialog);
}
} // namespace AE::SOUND::MENU
