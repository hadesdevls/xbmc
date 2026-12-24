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
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <vector>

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
} // namespace

std::string ItemText(Item item)
{
  // (written the same in every language)
  if (item == Item::STEREO)
    return "3D";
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
  if (const Look look = LookAtIt(); look.brand == Brand::NONE || !look.allowed)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{Text(66405)}, CVariant{ControlText(62761)});
    return;
  }
  CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_DIALOG_HADES_PROJECTOR);
}

} // namespace PROJECTOR
