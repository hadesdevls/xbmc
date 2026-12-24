/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProjectorDialog.h"

#include "ProjectorControl.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogSelect.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SystemClock.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <chrono>
#include <functional>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace PROJECTOR
{

namespace
{
std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}
//! (the texts of the control itself are Estuary's too: ProjectorControl.cpp)
std::string ControlText(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id - 62700 + 54700);
}

std::string Number(int value)
{
  return std::to_string(value);
}

//! waits for something of the projector with a progress that can be cancelled; false: cancelled, or it took too long
bool WaitFor(const std::function<bool()>& done, std::chrono::milliseconds limit)
{
  auto* progress =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
  XbmcThreads::EndTime<> soon(400ms);
  XbmcThreads::EndTime<> end(limit);
  bool shown = false;
  bool is = false;
  while (!(is = done()) && !end.IsTimePast())
  {
    std::this_thread::sleep_for(50ms);
    if (!progress)
      continue;
    if (!shown && soon.IsTimePast())
    {
      progress->SetHeading(CVariant{Text(66405)});
      progress->SetText(CVariant{Text(66413)});
      progress->SetCanCancel(true);
      progress->ShowProgressBar(false);
      progress->Open();
      shown = true;
    }
    if (!shown)
      continue;
    progress->Progress();
    if (progress->IsCanceled())
      break;
  }
  if (shown)
    progress->Close();
  return is;
}

//! \return the one chosen; -1: none
//! \param value it is the value that it has now, which is marked; or else only the row where it begins
int Choose(const std::string& heading, const std::vector<std::string>& list, int selected, bool value)
{
  auto* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return -1;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  for (const std::string& one : list)
    dialog->Add(one);
  if (selected >= 0 && value)
    dialog->SetSelected(selected);
  else
    dialog->SetFocusedRow(selected);
  dialog->Open();
  return dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
}

//! asks it of the projector and waits for what becomes of it; what went wrong is said
void Do(const Ask& ask)
{
  const unsigned int before = LookAtIt().told.number;
  Outcome outcome = Request(ask);
  if (outcome == Outcome::WAITS)
  {
    Look look;
    if (!WaitFor(
            [&look, before]
            {
              look = LookAtIt();
              return look.told.number != before;
            },
            70s))
      return;
    outcome = look.told.outcome;
  }
  if (outcome != Outcome::DONE)
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{Text(66405)}, CVariant{OutcomeText(outcome)});
}

//! the values that an item can be set to, and what each is called
struct Choices
{
  std::vector<std::string> codes;
  std::vector<std::string> names;
};
Choices ChoicesOf(Item item, const CPanel::Told& told)
{
  Choices choices;
  if (item == Item::MODE)
  {
    for (const ModeName& mode : CPanel::Modes(told.brand, told.is))
    {
      choices.codes.push_back(CPanel::ModeText(told.brand, mode.code));
      choices.names.emplace_back(mode.name);
    }
    return choices;
  }
  const Row* row = RowOf(item, told.is);
  if (!row)
    return choices;
  if (row->form == Form::NUMBER)
    for (int value = row->least; value <= row->most; ++value)
    {
      choices.codes.push_back(NumberText(value));
      choices.names.push_back(Number(value));
    }
  for (const Value* value : ValuesOf(*row, told.is))
    if (!value->said)
    {
      choices.codes.emplace_back(value->code);
      choices.names.push_back(ValueText(*value));
    }
  return choices;
}
int IndexOf(const std::vector<std::string>& codes, const std::string& code)
{
  for (size_t i = 0; i < codes.size(); ++i)
    if (codes[i] == code)
      return static_cast<int>(i);
  return -1;
}

//! what goes with a kind of film, beside its picture mode
void ShowKind(Signal kind)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  constexpr auto SETTING = CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS;
  for (int selected = 0;;)
  {
    const CPanel::Told told = LookAtIt().told;
    const Extras extras = ReadKinds(settings->GetString(SETTING))[static_cast<size_t>(kind)];
    std::vector<Item> items;
    std::vector<std::string> list;
    for (size_t i = 0; i < SETTABLE; ++i)
    {
      const auto item = static_cast<Item>(i);
      if (!OfAFilm(item) || !RowOf(item, told.is))
        continue;
      std::string value = Text(66408);
      for (const auto& [which, code] : extras)
        if (which == item)
          value = ValueText(item, told.is, told.brand, code);
      items.push_back(item);
      list.push_back(ItemText(item) + ": " + value);
    }
    if (items.empty())
      return;
    selected = Choose(KindText(kind), list, selected, false);
    if (selected < 0 || selected >= static_cast<int>(items.size()))
      return;
    const Item item = items[static_cast<size_t>(selected)];
    const Choices choices = ChoicesOf(item, told);
    std::vector<std::string> names{Text(66408)};
    names.insert(names.end(), choices.names.begin(), choices.names.end());
    int now = 0;
    for (const auto& [which, code] : extras)
      if (which == item)
        now = IndexOf(choices.codes, code) + 1;
    const int chosen = Choose(ItemText(item), names, now, true);
    if (chosen < 0 || chosen > static_cast<int>(choices.codes.size()))
      continue;
    settings->SetString(SETTING, KindsWith(settings->GetString(SETTING), kind, item,
                                           chosen ? choices.codes[static_cast<size_t>(chosen - 1)] : ""));
    settings->Save();
  }
}

void ShowKinds()
{
  for (int selected = 0;;)
  {
    std::vector<std::string> list;
    for (const auto& [kind, id] : KIND_IDS)
      list.push_back(KindText(kind));
    selected = Choose(Text(66407), list, selected, false);
    if (selected < 0 || selected >= static_cast<int>(KIND_IDS.size()))
      return;
    ShowKind(KIND_IDS[static_cast<size_t>(selected)].first);
  }
}
} // namespace

std::string ItemText(Item item)
{
  if (static_cast<size_t>(item) < SETTABLE)
    return Text(66358 + static_cast<uint32_t>(item));
  if (item == Item::HOURS)
    return Text(66384);
  if (item == Item::IRIS)
    return Text(66385);
  return IdOf(item);
}

std::string ValueText(const Value& value)
{
  switch (value.term)
  {
    case Term::NONE:
      return value.name;
    case Term::OFF:
      return ControlText(62703);
    case Term::ON:
      return Text(66386);
    case Term::LOW:
    case Term::MID:
    case Term::HIGH:
    case Term::NORMAL:
    case Term::AUTO:
    case Term::BALANCED:
    case Term::STANDARD:
    case Term::FIXED:
    case Term::BY_FRAME:
    case Term::BY_SCENE:
      return Text(66387 + static_cast<uint32_t>(value.term) - static_cast<uint32_t>(Term::LOW));
  }
  return value.name;
}

std::string ValueText(Item item, uint16_t model, Brand brand, std::string_view value)
{
  if (item == Item::MODE)
  {
    for (const ModeName& mode : CPanel::Modes(brand, model))
      if (CPanel::ModeText(brand, mode.code) == value)
        return mode.name;
    return std::string(value);
  }
  const Row* row = RowOf(item, model);
  if (!row)
    return std::string(value);
  if (row->form == Form::NUMBER)
  {
    const auto number = NumberOf(brand, value);
    if (!number)
      return std::string(value);
    std::string text = item == Item::HOURS ? Text(66416) : "{0}";
    StringUtils::Replace(text, "{0}", Number(*number));
    return text;
  }
  const Value* named = ValueOf(*row, model, value);
  return named ? ValueText(*named) : std::string(value);
}

std::string KindText(Signal kind)
{
  switch (kind)
  {
    case Signal::SDR:
      return "SDR";
    case Signal::HDR10:
      return "HDR10, HDR10+";
    case Signal::HLG:
      return "HLG";
    case Signal::DOLBY_VISION:
      return "Dolby Vision";
    case Signal::THREE_D:
      return "3D";
    case Signal::MENUS:
      return Text(66397);
    case Signal::SDR_BT2020:
      return "SDR, BT.2020";
    case Signal::SDR_P3:
      return "SDR, P3";
    case Signal::NONE:
      break;
  }
  return "";
}

std::string OutcomeText(Outcome outcome)
{
  switch (outcome)
  {
    case Outcome::DONE:
    case Outcome::WAITS:
      return "";
    case Outcome::NOT_THAT:
    case Outcome::LOCKED:
    case Outcome::OFF:
    case Outcome::CHANGING:
    case Outcome::BUSY:
    case Outcome::REFUSED:
    case Outcome::SILENT:
      return Text(66398 + static_cast<uint32_t>(outcome) - static_cast<uint32_t>(Outcome::NOT_THAT));
  }
  return "";
}

std::string StateText(const CPanel::Told& told)
{
  switch (told.problem)
  {
    case Failure::NONE:
      break;
    case Failure::PASSWORD_REFUSED:
      return CGUIUtils::GetHadesString(0, 54787);
    case Failure::PASSWORD_NEEDED:
      return CGUIUtils::GetHadesString(0, 54788);
    case Failure::BUSY:
      return CGUIUtils::GetHadesString(0, 54791);
    default:
      return CGUIUtils::GetHadesString(0, 54786);
  }
  switch (told.power)
  {
    case Power::ON:
      return ControlText(62763);
    case Power::STANDBY:
      return ControlText(62764);
    case Power::WARMING:
      return ControlText(62765);
    case Power::COOLING:
      return ControlText(62766);
    case Power::ERROR:
      return ControlText(62767);
    case Power::UNKNOWN:
      break;
  }
  return ControlText(62768);
}

std::string MemoryText(const CPanel::Told& told, int memory)
{
  if (told.brand == Brand::JVC && memory >= 1 && memory <= 10)
  {
    const auto& name = told.items[static_cast<size_t>(Item::NAME_1) + static_cast<size_t>(memory - 1)];
    if (name.known && !name.value.empty())
      return Number(memory) + ". " + name.value;
  }
  return Number(memory);
}

Received ReceivedOf(const CPanel::Told& told)
{
  Received received;
  const auto number = [&told](Item item)
  {
    const auto& reading = told.items[static_cast<size_t>(item)];
    return reading.known ? NumberOf(told.brand, reading.value).value_or(0) : 0;
  };
  const auto named = [&told](Item item) -> std::string
  {
    const auto& reading = told.items[static_cast<size_t>(item)];
    const Row* row = reading.known ? RowOf(item, told.is) : nullptr;
    const Value* value = row ? ValueOf(*row, told.is, reading.value) : nullptr;
    return value ? value->name : "";
  };
  if (told.power != Power::ON)
    return received;
  received.why = named(Item::SOURCE);
  if (!received.why.empty())
    return received;
  received.width = number(Item::WIDTH);
  received.height = number(Item::HEIGHT);
  received.rate = number(Item::RATE);
  received.depth = named(Item::DEPTH);
  received.space = named(Item::SPACE);
  received.colorimetry = named(Item::COLORIMETRY);
  received.hdr = named(Item::HDR);
  received.link = named(Item::LINK);
  return received;
}

std::string ReceivedText(const Received& received)
{
  if (!received.why.empty())
    return received.why;
  std::vector<std::string> parts;
  if (received.width > 0 && received.height > 0)
    parts.push_back(StringUtils::Format("{} x {}", received.width, received.height));
  if (received.rate > 0)
    parts.push_back(StringUtils::Format("{}.{:02} Hz", received.rate / 100, received.rate % 100));
  for (const std::string& part : {received.space, received.depth.empty() ? "" : received.depth + " bit",
                                  received.colorimetry, received.hdr, received.link})
    if (!part.empty())
      parts.push_back(part);
  return StringUtils::Join(parts, ", ");
}

void ShowProjectorControls()
{
  Look look;
  // (all that a JVC has takes some seconds to ask the first time: what is known by then is shown)
  const bool known = WaitFor(
      [&look]
      {
        look = LookAtIt();
        return look.brand == Brand::NONE || !look.allowed || look.told.problem != Failure::NONE || !look.told.reading;
      },
      20s);
  if (!known && look.told.power == Power::UNKNOWN)
    return;
  if (look.brand == Brand::NONE || !look.allowed || look.told.problem != Failure::NONE)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{Text(66405)}, CVariant{look.allowed ? StateText(look.told) : ControlText(62761)});
    return;
  }
  for (int selected = 0;;)
  {
    look = LookAtIt();
    const CPanel::Told& told = look.told;
    std::vector<std::string> list;
    std::vector<std::function<void()>> run;
    const bool on = told.power == Power::ON;
    list.push_back(StringUtils::Format("{}: {}", BrandName(told.brand), StateText(told)));
    run.emplace_back(
        [&told, on]
        {
          if (!CanSwitch(told.brand) || (!on && told.power != Power::STANDBY))
            return;
          if (on && KODI::MESSAGING::HELPERS::ShowYesNoDialogText(CVariant{Text(66411)}, CVariant{Text(66412)}) !=
                        KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
            return;
          if (!on && KODI::MESSAGING::HELPERS::ShowYesNoDialogText(CVariant{Text(66405)}, CVariant{Text(66410)}) !=
                         KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
            return;
          Do({Ask::What::POWER, Item::MODE, "", on ? 0 : 1});
        });
    if (on)
    {
      for (size_t i = 0; i < SETTABLE; ++i)
      {
        const auto item = static_cast<Item>(i);
        const auto& reading = told.items[i];
        // (what it did not answer to is not shown; what cannot be read back is, without a value)
        const bool blind = item == Item::MODE && !CPanel::CanRead(told.brand, told.is, item);
        if (!reading.known && !blind)
          continue;
        list.push_back(reading.known ? ItemText(item) + ": " + ValueText(item, told.is, told.brand, reading.value)
                                     : ItemText(item));
        run.emplace_back(
            [&told, item, value = reading.value]
            {
              const Choices choices = ChoicesOf(item, told);
              const int chosen = Choose(ItemText(item), choices.names, IndexOf(choices.codes, value), true);
              if (chosen >= 0 && chosen < static_cast<int>(choices.codes.size()))
                Do({Ask::What::SET, item, choices.codes[static_cast<size_t>(chosen)], 0});
            });
      }
      list.push_back(Text(66409));
      run.emplace_back(
          [&told]
          {
            std::vector<std::string> memories;
            for (int memory = 1; memory <= MemoriesOf(told.brand, told.is); ++memory)
              memories.push_back(MemoryText(told, memory));
            if (const int chosen = Choose(Text(66409), memories, -1, false); chosen >= 0)
              Do({Ask::What::MEMORY, Item::MODE, "", chosen + 1});
          });
    }
    if (RowOf(Item::LIGHT, told.is))
    {
      list.push_back(Text(66407));
      run.emplace_back([] { ShowKinds(); });
    }
    if (on)
    {
      if (const auto& hours = told.items[static_cast<size_t>(Item::HOURS)]; hours.known)
      {
        list.push_back(ItemText(Item::HOURS) + ": " + ValueText(Item::HOURS, told.is, told.brand, hours.value));
        run.emplace_back([] {});
      }
      if (const std::string received = ReceivedText(ReceivedOf(told)); !received.empty())
      {
        list.push_back(Text(66414) + ": " + received);
        run.emplace_back([] {});
      }
    }
    selected = Choose(Text(66405), list, selected, false);
    if (selected < 0 || selected >= static_cast<int>(run.size()))
      return;
    run[static_cast<size_t>(selected)]();
  }
}

} // namespace PROJECTOR
