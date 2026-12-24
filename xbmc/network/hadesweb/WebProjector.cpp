/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "network/ProjectorControl.h"
#include "network/ProjectorDialog.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Variant.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <charconv>
#include <cmath>
#include <string>
#include <utility>

namespace HADESWEB::PARTS
{
namespace
{
using namespace PROJECTOR;

const char* PowerId(Power power)
{
  switch (power)
  {
    case Power::ON:
      return "on";
    case Power::STANDBY:
      return "standby";
    case Power::WARMING:
      return "warming";
    case Power::COOLING:
      return "cooling";
    case Power::ERROR:
      return "error";
    case Power::UNKNOWN:
      break;
  }
  return "";
}

const char* PartId(Part part)
{
  switch (part)
  {
    case Part::LIGHT:
      return "light";
    case Part::PICTURE:
      return "picture";
    case Part::LENS:
      return "lens";
    case Part::AID:
      return "aid";
    case Part::MORE:
      break;
  }
  return "more";
}

CVariant Pair(CVariant first, CVariant second)
{
  CVariant pair(CVariant::VariantTypeArray);
  pair.push_back(std::move(first));
  pair.push_back(std::move(second));
  return pair;
}

//! What an item of that model can be set to: [code, name], and a third where the projector did not take it
CVariant Values(Item item, const CPanel::Told& told)
{
  CVariant values(CVariant::VariantTypeArray);
  const auto add = [&](const std::string& code, const std::string& name)
  {
    CVariant value = Pair(code, name);
    if (told.refused.contains({item, code}))
      value.push_back(1);
    values.push_back(std::move(value));
  };
  if (item == Item::MODE)
    for (const ModeName& mode : CPanel::Modes(told.brand, told.is))
      add(CPanel::ModeText(told.brand, mode.code), mode.name);
  else if (const Row* row = RowOf(item, told.is))
    for (const Value* value : ValuesOf(*row, told.is))
      if (!value->said)
        add(value->code, ValueText(*value));
  return values;
}

//! What there is of an item: its name, where it goes, what it can be, or between which numbers
CVariant ItemTold(Item item, const CPanel::Told& told)
{
  CVariant one(CVariant::VariantTypeObject);
  one["id"] = IdOf(item);
  one["n"] = ItemText(item);
  one["at"] = PartId(PartOf(item));
  const Row* row = item == Item::MODE ? nullptr : RowOf(item, told.is);
  if (row && row->form == Form::NUMBER)
  {
    one["least"] = row->least;
    one["most"] = row->most;
  }
  else
    one["values"] = Values(item, told);
  // (off and on, and nothing else: which is which)
  if (row && IsSwitch(*row))
    one["sw"] = Pair(row->values[0].code, row->values[1].code);
  return one;
}

//! ... and how it is now
CVariant Items(const CPanel::Told& told)
{
  CVariant items(CVariant::VariantTypeArray);
  for (size_t i = 0; i < SETTABLE; ++i)
  {
    const auto item = static_cast<Item>(i);
    const CPanel::Reading& reading = told.items[i];
    const bool blind = item == Item::MODE && !CPanel::CanRead(told.brand, told.is, item);
    if (!reading.known && !blind)
      continue;
    CVariant one = ItemTold(item, told);
    if (reading.known)
    {
      one["t"] = ValueText(item, told.is, told.brand, reading.value);
      if (one.isMember("least"))
        one["v"] = NumberOf(told.brand, reading.value).value_or(0);
      else
        one["v"] = reading.value;
    }
    items.push_back(std::move(one));
  }
  return items;
}

//! What goes with each kind of film: its picture mode, a setting of Kodi, and what else of the projector
CVariant Kinds(const CPanel::Told& told)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const KindExtras kinds = ReadKinds(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS));
  CVariant out(CVariant::VariantTypeArray);
  for (const auto& [kind, id] : KIND_IDS)
  {
    CVariant one(CVariant::VariantTypeObject), extras(CVariant::VariantTypeObject);
    one["id"] = id;
    one["n"] = KindText(kind);
    one["mode"] = SettingTold(std::string("videoscreen.hadesprojectormode") + id);
    for (const auto& [item, value] : kinds[static_cast<size_t>(kind)])
    {
      CVariant extra = Pair(value, ValueText(item, told.is, told.brand, value));
      if (const Row* row = RowOf(item, told.is); row && row->form == Form::NUMBER)
        extra[0] = NumberOf(told.brand, value).value_or(0);
      extras[IdOf(item)] = std::move(extra);
    }
    one["extras"] = std::move(extras);
    out.push_back(std::move(one));
  }
  return out;
}

//! What the projector says that it receives, and what Hades sends, to compare the two
CVariant Receives(const CPanel::Told& told)
{
  const Received received = ReceivedOf(told);
  CVariant in(CVariant::VariantTypeObject);
  const auto add = [&in](const char* name, const std::string& value)
  {
    if (!value.empty())
      in[name] = value;
  };
  if (received.width && received.height)
  {
    in["w"] = received.width;
    in["h"] = received.height;
  }
  if (received.rate)
    in["r"] = received.rate;
  add("depth", received.depth);
  add("space", received.space);
  add("colorimetry", received.colorimetry);
  add("hdr", received.hdr);
  add("link", received.link);
  add("why", received.why);
  return in;
}
CVariant Sends()
{
  CVariant out(CVariant::VariantTypeObject);
  auto* window = CServiceBroker::GetWinSystem();
  auto* gui = CServiceBroker::GetGUI();
  if (!window || !gui)
    return out;
  const RESOLUTION_INFO mode = window->GetGfxContext().GetResInfo();
  out["w"] = mode.iScreenWidth;
  out["h"] = mode.iScreenHeight;
  out["r"] = static_cast<int>(std::lround(mode.fRefreshRate * 100.0f));
  // (while a video plays: what the player information says of it)
  if (const CGUIWindow* home = gui->GetWindowManager().GetWindow(WINDOW_HOME))
    for (const auto& [name, key] : {std::pair{"signal", "hades.out.signal"}, std::pair{"depth", "hades.out.depth"},
                                    std::pair{"space", "hades.out.pixelformat"}})
      if (const std::string value = home->GetProperty(key).asString(); !value.empty())
        out[name] = value;
  return out;
}

CVariant Whole(const PROJECTOR::Look& look)
{
  const CPanel::Told& told = look.told;
  CVariant out(CVariant::VariantTypeObject);
  out["rev"] = static_cast<int>(told.revision & 0x3FFFFFFF);
  out["brand"] = BrandName(look.brand);
  out["allowed"] = look.allowed;
  out["model"] = told.model == "?" ? "" : told.model;
  out["state"] = StateText(told);
  out["power"] = PowerId(told.power);
  out["problem"] = told.problem != Failure::NONE;
  out["switch"] = CanSwitch(look.brand);
  out["mine"] = look.mine;
  out["reading"] = told.reading;
  out["lens"] = look.brand == Brand::JVC ? static_cast<int>(std::ceil(told.lensSeconds)) : -1;
  out["items"] = told.power == Power::ON ? Items(told) : CVariant(CVariant::VariantTypeArray);
  CVariant memories(CVariant::VariantTypeArray);
  for (int memory = 1; memory <= MemoriesOf(told.brand, told.is); ++memory)
    memories.push_back(MemoryText(told, memory));
  out["memories"] = std::move(memories);
  for (const auto& [name, item] : {std::pair{"hours", Item::HOURS}, std::pair{"iris", Item::IRIS}})
    if (const CPanel::Reading& reading = told.items[static_cast<size_t>(item)]; reading.known)
      out[name] = NumberOf(told.brand, reading.value).value_or(0);
  out["in"] = Receives(told);
  out["out"] = Sends();
  // (what may go with a kind of film, also while it is off: it is of the model)
  CVariant may(CVariant::VariantTypeArray);
  for (size_t i = 0; i < SETTABLE; ++i)
    if (const auto item = static_cast<Item>(i); OfAFilm(item) && RowOf(item, told.is))
      may.push_back(ItemTold(item, told));
  out["may"] = std::move(may);
  out["kinds"] = Kinds(told);
  if (told.number)
  {
    CVariant last(CVariant::VariantTypeObject);
    last["n"] = static_cast<int>(told.number & 0x3FFFFFFF);
    last["ok"] = told.outcome == Outcome::DONE;
    last["text"] = OutcomeText(told.outcome);
    last["item"] = told.last.what == Ask::What::SET ? IdOf(told.last.item) : "";
    out["last"] = std::move(last);
  }
  return out;
}

//! What a page asks for by a number, or by a text that is one
int NumberIn(const std::string& text)
{
  int number = -1;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  return error == std::errc() && end == text.data() + text.size() ? number : -1;
}

//! A value as it goes over the wire: a number that has a range is a number for a page
std::string Coded(Item item, uint16_t model, Brand brand, const std::string& text)
{
  const Row* row = item == Item::MODE ? nullptr : RowOf(item, model);
  if (!row || row->form != Form::NUMBER || text.empty())
    return text;
  const int number = NumberIn(text);
  return number < 0 ? "" : NumberText(brand, number);
}

void Put(const Ask& ask, const CAnswer& answer)
{
  const Outcome outcome = Request(ask);
  CVariant out(CVariant::VariantTypeObject);
  out["waits"] = outcome == Outcome::WAITS;
  out["text"] = OutcomeText(outcome);
  answer(out);
}
} // namespace

void Projector(const Order& order, const CAnswer& answer)
{
  if (ChosenBrand() == Brand::NONE)
    return answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::PROJECTOR:
    {
      const PROJECTOR::Look look = LookAtIt();
      return answer(Whole(look));
    }
    case Op::PROJECTOR_SET:
    {
      const std::optional<Item> item = ItemOf(order.name);
      if (!item)
        return answer(Result::NOT_THAT);
      const CPanel::Told told = LookAtIt().told;
      return Put({Ask::What::SET, *item, Coded(*item, told.is, told.brand, order.text), 0}, answer);
    }
    case Op::PROJECTOR_DO:
    {
      LookAtIt();
      if (order.name == "memory")
        return Put({Ask::What::MEMORY, Item::MODE, "", NumberIn(order.text)}, answer);
      if (order.name == "power" && (order.text == "0" || order.text == "1"))
        return Put({Ask::What::POWER, Item::MODE, "", NumberIn(order.text)}, answer);
      if (order.name == "unlock" && (order.text == "0" || order.text == "1"))
      {
        UnlockLens(order.text == "1");
        return answer(Result::DONE);
      }
      if (order.name == "lens")
        if (const auto move = LensMoveOf(order.text))
          return Put({Ask::What::LENS, Item::MODE, "", static_cast<int>(*move)}, answer);
      return answer(Result::NOT_THAT);
    }
    case Op::PROJECTOR_KIND:
    {
      // ("hdr10.light", and the value; none: Hades leaves it as it is)
      const size_t dot = order.name.find('.');
      const std::string_view name = order.name;
      const Signal kind = KindNamed(name.substr(0, dot));
      const std::optional<Item> item =
          dot == std::string::npos ? std::nullopt : ItemOf(name.substr(dot + 1));
      const CPanel::Told told = LookAtIt().told;
      const Row* row = item && OfAFilm(*item) ? RowOf(*item, told.is) : nullptr;
      const std::string value = item ? Coded(*item, told.is, told.brand, order.text) : "";
      if (kind == Signal::NONE || !row || (order.text.empty() ? false : !Takes(*row, told.is, value)))
        return answer(Result::NOT_THAT);
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      constexpr auto SETTING = CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS;
      settings->SetString(SETTING, KindsWith(settings->GetString(SETTING), kind, *item, value));
      settings->Save();
      return answer(Result::DONE);
    }
    default:
      return answer(Result::NOT_THAT);
  }
}

void TellProjector(const Tell& tell)
{
  // (only which one is chosen: nothing is asked of it until a page looks at it)
  const Brand brand = ChosenBrand();
  CVariant out(CVariant::VariantTypeObject);
  if (brand != Brand::NONE)
    out["brand"] = BrandName(brand);
  tell("projector", Level::PICTURE, out);
}

} // namespace HADESWEB::PARTS
