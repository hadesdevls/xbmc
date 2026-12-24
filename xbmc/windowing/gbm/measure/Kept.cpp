/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Kept.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{
constexpr std::string_view LUT_ON = "videoscreen.hadeslut3d";
constexpr std::string_view LUT_GAMUT = "videoscreen.hadeslut3dsdrgamut";
constexpr std::string_view COLOURS = "videoscreen.hadesdisplaycolours";

std::string_view LutOf(bool hdr)
{
  return hdr ? "videoscreen.hadeslut3dhdr" : "videoscreen.hadeslut3dsdr";
}

std::string_view GreysOf(bool hdr)
{
  return hdr ? "videoscreen.hadesgreyhdr" : "videoscreen.hadesgreysdr";
}

std::string Number(double value, int places)
{
  std::array<char, 40> text{};
  const auto end = std::to_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed, places);
  return {text.data(), end.ptr};
}

//! The nearest step of a setting that has them, within what it takes
double Step(double value, double least, double most, double step)
{
  return std::clamp(least + std::round((value - least) / step) * step, least, most);
}

bool IsPlain(std::string_view text)
{
  return std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
}

//! (a number is the same however it is written: 2.4 and 2.400000)
bool Same(std::string_view a, std::string_view b)
{
  if (a == b)
    return true;
  double x = 0.0, y = 0.0;
  const auto one = std::from_chars(a.data(), a.data() + a.size(), x), other = std::from_chars(b.data(), b.data() + b.size(), y);
  return one.ec == std::errc{} && one.ptr == a.data() + a.size() && other.ec == std::errc{} &&
         other.ptr == b.data() + b.size() && std::abs(x - y) < 1e-6;
}

const Value* Find(const Values& values, std::string_view id)
{
  const auto one = std::ranges::find(values, id, &Value::id);
  return one == values.end() ? nullptr : &*one;
}
} // namespace

const std::vector<std::string_view>& SettingsFor(bool hdr)
{
  static const std::vector<std::string_view> sdr{LUT_ON,
                                                 LutOf(false),
                                                 LutOf(true),
                                                 LUT_GAMUT,
                                                 GreysOf(false),
                                                 "videoscreen.hadesfinesdr",
                                                 "videoscreen.hadesdvsdrtarget",
                                                 "videoscreen.hadesdvsdrwhite",
                                                 "videoscreen.hadesdvsdrgamma",
                                                 COLOURS};
  static const std::vector<std::string_view> high{LUT_ON,
                                                  LutOf(true),
                                                  LutOf(false),
                                                  GreysOf(true),
                                                  "videoscreen.hadesfinehdr",
                                                  "videoscreen.hadeshdr10adapt",
                                                  "videoscreen.hadesdvhdr10map",
                                                  "videoscreen.hadesdvhdr10peak",
                                                  "videoscreen.hadesdvhdr10black",
                                                  COLOURS};
  return hdr ? high : sdr;
}

Keeping KeepingOf(const Result& result, const Wanted& wanted, bool adapts, bool hasHdr)
{
  Keeping keeping;
  keeping.hdr = wanted.transfer == Transfer::PQ;
  keeping.facts = result.facts;
  keeping.white = result.white;
  keeping.transfer = wanted.transfer;
  keeping.corrected = result.Better();
  keeping.adapts = adapts;
  // (a meter that cannot say which colours they are is no reason to change what there is)
  keeping.colours = !wanted.ownWhite && (keeping.hdr || !hasHdr);
  return keeping;
}

Values SettingsOf(const Keeping& k)
{
  Values out;
  const auto put = [&out](std::string_view id, std::string value) { out.push_back({std::string(id), std::move(value)}); };
  // (it was measured with none of what was there: neither the user's LUT, nor their greys, nor their fine adjustment)
  if (k.corrected)
  {
    put(LutOf(k.hdr), k.cube);
    put(GreysOf(k.hdr), k.greys);
    put(k.hdr ? "videoscreen.hadesfinehdr" : "videoscreen.hadesfinesdr", "");
    if (!k.cube.empty())
    {
      // (one that the user has turned off does not come back with the switch)
      if (k.asleep)
        put(LutOf(!k.hdr), "");
      put(LUT_ON, "true");
      if (!k.hdr)
        put(LUT_GAMUT, "0"); // (BT.709: what the clip of the measurement is)
    }
  }
  // (a black that is not seen over what the readings dance is none)
  const double black = k.facts.black[1] > 3.0 * k.facts.noise.floor ? k.facts.black[1] : 0.0;
  if (k.hdr)
  {
    if (k.adapts)
    {
      put("videoscreen.hadeshdr10adapt", "1");
      put("videoscreen.hadesdvhdr10map", "1");
    }
    // (never more than what it gives)
    put("videoscreen.hadesdvhdr10peak", Number(std::clamp(std::floor(k.white / 10.0) * 10.0, 40.0, 4000.0), 0));
    put("videoscreen.hadesdvhdr10black", Number(Step(black, 0.0, 0.5, 0.0005), 4));
  }
  else
  {
    put("videoscreen.hadesdvsdrtarget", "3"); // (custom: the two that follow)
    put("videoscreen.hadesdvsdrwhite", Number(std::clamp(std::round(k.white), 20.0, 1500.0), 0));
    const double gamma = k.corrected ? (k.transfer == Transfer::GAMMA_22 ? 2.2 : 2.4) : k.facts.gamma;
    if (gamma > 0.0)
      put("videoscreen.hadesdvsdrgamma", Number(Step(gamma, 1.8, 2.8, 0.2), 1));
  }
  if (k.colours)
  {
    std::string text;
    for (const Xy& one : {k.facts.red, k.facts.green, k.facts.blue, k.facts.whiteAt})
      text += (text.empty() ? "" : " ") + Number(one.x, 4) + ' ' + Number(one.y, 4);
    put(COLOURS, text);
  }
  return out;
}

void CRecords::Parse(std::string_view text)
{
  m_records.clear();
  if (text.size() > MOST_BYTES)
    return;
  Record one;
  bool open = false, bad = false;
  while (!text.empty())
  {
    const size_t end = text.find('\n');
    // (a last line without its end is one that was being written)
    if (end == std::string_view::npos)
      break;
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1);
    const size_t space = line.find(' ');
    const std::string_view word = line.substr(0, space);
    const std::string_view rest = space == std::string_view::npos ? std::string_view{} : line.substr(space + 1);
    if (word == "calibration")
    {
      one = {};
      one.hdr = rest == "hdr";
      open = true;
      bad = !one.hdr && rest != "sdr";
      continue;
    }
    if (!open)
      continue;
    if (!IsPlain(line))
      bad = true;
    if (word == "display")
      one.display = rest;
    else if (word == "when")
      one.when = rest;
    else if (word == "meter")
      one.meter = rest;
    else if (word == "kind")
      one.kind = rest;
    else if (word == "before" || word == "after")
    {
      const size_t at = rest.find(' ');
      const std::string_view id = rest.substr(0, at);
      // (never a setting that is not one of a calibration)
      if (at == std::string_view::npos || std::ranges::find(SettingsFor(one.hdr), id) == SettingsFor(one.hdr).end())
        bad = true;
      else
        (word == "before" ? one.before : one.after).push_back({std::string(id), std::string(rest.substr(at + 1))});
    }
    else if (word == "written" || word == "done")
    {
      // (as many as it says: what is whole)
      size_t many = 0;
      const auto got = std::from_chars(rest.data(), rest.data() + rest.size(), many);
      if (!bad && got.ec == std::errc{} && got.ptr == rest.data() + rest.size() && many == one.before.size() &&
          many == one.after.size() && many && !one.display.empty())
      {
        one.done = word == "done";
        Add(one);
      }
      open = false;
    }
    else
      bad = true;
  }
}

std::string CRecords::Text() const
{
  std::string out;
  const auto put = [&out](std::string_view word, std::string_view rest)
  {
    out.append(word) += ' ';
    out.append(rest) += '\n';
  };
  for (const Record& one : m_records)
  {
    put("calibration", one.hdr ? "hdr" : "sdr");
    put("display", one.display);
    put("when", one.when);
    put("meter", one.meter);
    put("kind", one.kind);
    for (const Value& value : one.before)
      put("before", value.id + ' ' + value.value);
    for (const Value& value : one.after)
      put("after", value.id + ' ' + value.value);
    put(one.done ? "done" : "written", std::to_string(one.before.size()));
  }
  return out;
}

void CRecords::Add(Record record)
{
  m_records.push_back(std::move(record));
  if (m_records.size() > MOST)
    m_records.erase(m_records.begin());
}

const Record* CRecords::Last(std::string_view display, bool hdr) const
{
  for (auto one = m_records.rbegin(); one != m_records.rend(); ++one)
    if (one->hdr == hdr && one->display == display)
      return &*one;
  return nullptr;
}

const Record* CRecords::Unfinished(std::string_view display) const
{
  for (auto one = m_records.rbegin(); one != m_records.rend(); ++one)
    if (!one->done && one->display == display)
      return &*one;
  return nullptr;
}

void CRecords::Finish(std::string_view display, bool hdr)
{
  if (const Record* last = Last(display, hdr))
    m_records[static_cast<size_t>(last - m_records.data())].done = true;
}

Values CRecords::Back(std::string_view display, bool hdr, const std::function<std::string(std::string_view)>& now)
{
  Values out;
  const Record* last = Last(display, hdr);
  if (!last)
    return out;
  const auto at = static_cast<size_t>(last - m_records.data());
  m_records[at].done = false;
  const Record record = m_records[at];
  Record* switches = nullptr; // (the first one after it that wrote the switch of the 3D LUTs)
  bool on = false, own = false;
  for (const Value& value : record.before)
  {
    const Value* after = Find(record.after, value.id);
    Value* later = nullptr;
    for (size_t i = at + 1; i < m_records.size() && !later; ++i)
      if (m_records[i].display == display)
        if (const auto one = std::ranges::find(m_records[i].before, value.id, &Value::id); one != m_records[i].before.end())
        {
          later = &*one;
          if (value.id == LUT_ON)
            switches = &m_records[i];
        }
    if (later)
    {
      if (after && Same(later->value, after->value))
        later->value = value.value;
      on = on || value.id == LUT_ON;
      continue;
    }
    // (what is of both kinds of picture, and is another since then: the user put it)
    const std::string is = now(value.id);
    if ((value.id == COLOURS || value.id == LutOf(!hdr)) && !Same(is, value.value) && (!after || !Same(is, after->value)))
      continue;
    if (value.id == LUT_ON && value.value != "true")
    {
      const Value* other = Find(record.before, LutOf(!hdr));
      if (const std::string lut = now(LutOf(!hdr)); !lut.empty() && (!other || lut != other->value))
      {
        on = true;
        continue;
      }
    }
    own = own || value.id == LutOf(hdr);
    out.push_back(value);
  }
  // (a 3D LUT that was there, turned off, while the other kind of picture has one that needs the switch: it stays asleep,
  // and comes back with the other)
  const Value* was = Find(record.before, LUT_ON);
  if (on && own && was && was->value != "true")
    for (Value& value : out)
      if (value.id == LutOf(hdr) && !value.value.empty())
      {
        if (switches && !Find(switches->before, value.id))
        {
          switches->before.push_back(value);
          switches->after.push_back({value.id, ""});
        }
        value.value.clear();
      }
  return out;
}

void CRecords::Drop(std::string_view display, bool hdr)
{
  if (const Record* last = Last(display, hdr))
    m_records.erase(m_records.begin() + (last - m_records.data()));
}

bool IsInUse(const Record& record, const std::function<std::string(std::string_view)>& now)
{
  return record.done &&
         std::ranges::any_of(record.after,
                             [&](const Value& value)
                             {
                               const Value* before = Find(record.before, value.id);
                               return value.id != LUT_ON && value.id != COLOURS && value.id != LutOf(!record.hdr) && before &&
                                      !Same(before->value, value.value) && Same(now(value.id), value.value);
                             });
}

namespace
{
//! The settings of before; then, that they are no longer to be put back. false: some could not be
bool PutBack(IShelf& shelf, CRecords& records, std::string_view display, bool hdr)
{
  const Values before = records.Back(display, hdr, [&shelf](std::string_view id) { return shelf.Get(id); });
  // (it is written that it is on its way: cut in the middle, the next start finishes it)
  if (!shelf.Write(records.Text()))
    return false;
  bool good = true;
  for (const Value& value : before)
    good = shelf.Set(value.id, value.value) && good;
  if (!shelf.Save() || !good)
    return false;
  const Record gone = *records.Last(display, hdr);
  records.Drop(display, hdr);
  if (!shelf.Write(records.Text()))
    return false;
  // (its corrections, where no other calibration knows of them)
  for (const Value& value : gone.after)
  {
    if (value.value.empty() || (value.id != LutOf(hdr) && value.id != GreysOf(hdr)))
      continue;
    const auto has = [&value](const Values& values)
    { return std::ranges::any_of(values, [&value](const Value& one) { return one.value == value.value; }); };
    if (!has(gone.before) && std::ranges::none_of(records.All(), [&has](const Record& one)
                                                  { return has(one.before) || has(one.after); }))
      shelf.Remove(value.value);
  }
  return true;
}
} // namespace

bool Keep(IShelf& shelf, Record record, Keeping keeping)
{
  keeping.asleep = shelf.Get(LUT_ON) != "true" && !shelf.Get(LutOf(!keeping.hdr)).empty();
  record.hdr = keeping.hdr;
  const Values after = SettingsOf(keeping);
  CRecords records;
  records.Parse(shelf.Read());
  record.before.clear();
  record.after = after;
  record.done = false;
  for (const Value& value : after)
    record.before.push_back({value.id, shelf.Get(value.id)});
  const std::string display = record.display;
  const bool hdr = record.hdr;
  records.Add(std::move(record));
  if (!shelf.Write(records.Text()))
    return false;
  bool good = true;
  for (const Value& value : after)
    good = good && shelf.Set(value.id, value.value);
  if (good && shelf.Save())
  {
    records.Finish(display, hdr);
    if (shelf.Write(records.Text()))
      return true;
  }
  PutBack(shelf, records, display, hdr);
  return false;
}

bool GoBack(IShelf& shelf, std::string_view display, bool hdr)
{
  CRecords records;
  records.Parse(shelf.Read());
  return records.Last(display, hdr) && PutBack(shelf, records, display, hdr);
}

bool Recover(IShelf& shelf, std::string_view display)
{
  CRecords records;
  records.Parse(shelf.Read());
  const Record* one = records.Unfinished(display);
  return one && PutBack(shelf, records, display, one->hdr);
}

} // namespace KODI::WINDOWING::GBM::MEASURE
