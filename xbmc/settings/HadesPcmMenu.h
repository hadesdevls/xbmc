/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesPcmEditor.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Utils/AEPcmStore.h"
#include "cores/AudioEngine/Utils/AEPeqControl.h"
#include "cores/AudioEngine/Utils/AERoomDesign.h"
#include "cores/AudioEngine/Utils/AESpeakers.h"
#include "dialogs/GUIDialogBusy.h"
#include "jobs/JobManager.h"
#include "utils/StringUtils.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ActiveAE
{
class CActiveAE;
}

// What the parts of the menu of decoded sound share (HadesEqualizer.h).
namespace AE::SOUND::MENU
{
[[nodiscard]] std::string Label(uint32_t id);
template<class... Values>
[[nodiscard]] std::string Label(uint32_t id, const Values&... values)
{
  return StringUtils::Format(Label(id), values...);
}
// "Front left", for people.
[[nodiscard]] std::string SpeakerName(AEChannel speaker);
// "Room correction   On".
[[nodiscard]] std::string WithState(const std::string& name, bool on);

void Say(const std::string& title, const std::string& text);
[[nodiscard]] bool Ask(const std::string& title, const std::string& text);

struct Row
{
  std::string label;
  std::string second{}; // The line under it.
};
// The row that was chosen, or none. The list opens on a row, and nothing is marked: these
// are things to do. In Pick() one of them is what is in use, and has the mark.
[[nodiscard]] int Select(const std::string& title, const std::vector<Row>& rows, int focus = 0);
[[nodiscard]] int Pick(const std::string& title, const std::vector<std::string>& names, int inUse);
// A file of this PC or of a drive on it, or none. It starts at the last one of this user, to
// try another of the same folder.
[[nodiscard]] std::string PickFile(const std::string& title, const std::string& mask);

// Whose menu it is. Another one after each sign out, also of the same user. None: nobody's.
using Session = std::shared_ptr<const std::string>;
[[nodiscard]] Session SessionNow();
[[nodiscard]] ActiveAE::CActiveAE* Engine();

// The speakers that the user has, by the settings, and any other that the output is using.
[[nodiscard]] std::vector<AEChannel> SpeakersOf(const std::optional<Output>& output);

// Which one of the engine.
template<class Kind>
[[nodiscard]] Control<Kind>& Of(ActiveAE::CActiveAE& engine);
template<>
PEQ::Control& Of<PEQ::Equalizer>(ActiveAE::CActiveAE& engine);
template<>
ROOM::Control& Of<ROOM::Correction>(ActiveAE::CActiveAE& engine);
template<>
SPEAKERS::Control& Of<SPEAKERS::Trimmed>(ActiveAE::CActiveAE& engine);
// The one of the user who opened that menu. Nothing: this one has gone.
template<class Kind>
[[nodiscard]] Control<Kind>* Of(const Session& session)
{
  auto* engine = session && session == SessionNow() ? Engine() : nullptr;
  return engine ? &Of<Kind>(*engine) : nullptr;
}

// Of the profile that is loaded now: the general one, or the one of an output.
template<class Kind>
[[nodiscard]] std::string FileOf(const std::string& whose);
template<>
std::string FileOf<PEQ::Equalizer>(const std::string& whose);
template<>
std::string FileOf<ROOM::Correction>(const std::string& whose);
template<>
std::string FileOf<SPEAKERS::Trimmed>(const std::string& whose);

#if defined(TARGET_LINUX)
// The dialogs wait for their save and the page of a phone does not: both are here.
template<class Kind>
SaveNewest<Kind>& Saves()
{
  static SaveNewest<Kind> saves;
  return saves;
}
#endif

void TellNotSaved(const std::string& file);

// The disk can take a while to confirm.
template<class Kind>
[[nodiscard]] bool Save(const typename Control<Kind>::Change& change)
{
  const auto file = FileOf<Kind>(change.whose);
  auto done = std::make_shared<bool>(false);
#if defined(TARGET_LINUX)
  Saves<Kind>().Want(file, change.choice);
  CGUIDialogBusy::WaitDetached([file, done](const std::atomic<bool>&)
                               { *done = Saves<Kind>().Write(file); }, 100, false);
#endif
  if (!*done)
    TellNotSaved(file);
  return *done;
}

// After what was chosen is heard, and nobody waits. The job saves what is wanted when it runs.
// True if there was something to change.
template<class Kind>
bool SaveSoon(const std::optional<typename Control<Kind>::Change>& change)
{
  if (!change)
    return false;
#if defined(TARGET_LINUX)
  const auto file = FileOf<Kind>(change->whose);
  Saves<Kind>().Want(file, change->choice);
  CServiceBroker::GetJobManager()->Submit(
      [file]
      {
        if (!Saves<Kind>().Write(file))
          TellNotSaved(file);
      },
      CJob::PRIORITY_NORMAL);
#endif
  return true;
}

// For whoever changes it elsewhere than on the TV: of the user that is signed in.
[[nodiscard]] Session UserNow();
template<class Kind>
[[nodiscard]] std::optional<typename Control<Kind>::State> StateNow()
{
  const auto* control = Of<Kind>(UserNow());
  return control ? std::optional(control->Get()) : std::nullopt;
}

// Those that only an output has. It is the one with this name: if the sound goes to another
// one by now, nothing changes, and false.
template<class Kind>
[[nodiscard]] std::optional<typename Control<Kind>::Change> SetHere(
    const std::string& name,
    typename Control<Kind>::Choice choice,
    bool further = false,
    typename Control<Kind>::Later* later = nullptr)
{
  auto* control = Of<Kind>(UserNow());
  if (!control)
    return {};
  const auto state = control->Get();
  if (state.place.key.empty() || state.place.name != name)
    return {};
  return control->Set(state.session, state.place.key, std::move(choice), further, later);
}
template<class Kind>
[[nodiscard]] std::optional<typename Control<Kind>::Change> UndoHere(
    const std::string& name, typename Control<Kind>::Later* later = nullptr)
{
  auto* control = Of<Kind>(UserNow());
  if (!control)
    return {};
  const auto state = control->Get();
  return state.place.name == name ? control->Undo(state.session, state.place.key, later)
                                  : std::nullopt;
}
// What takes long to get ready, on another thread.
template<class Kind>
void OfferSoon(typename Control<Kind>::Later later)
{
  if (later)
    CServiceBroker::GetJobManager()->Submit(
        [session = UserNow(), later = std::move(later)]
        {
          if (auto* control = Of<Kind>(session))
            control->Offer(later);
        },
        CJob::PRIORITY_NORMAL);
}

// Each one stays open until the user goes back.
void EqualizerMenu(const Session& session);
void RoomMenu(const Session& session);
void SpeakersMenu(const Session& session);
} // namespace AE::SOUND::MENU
