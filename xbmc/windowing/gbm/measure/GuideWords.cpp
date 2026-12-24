/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GuideWords.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{
constexpr unsigned int NO = 106;
constexpr unsigned int YES = 107;
constexpr unsigned int PAUSED = 112;
constexpr unsigned int SAVE = 190;
constexpr unsigned int NEXT = 209;
constexpr unsigned int CANCEL = 222;
constexpr unsigned int START = 335;
constexpr unsigned int BLACK = 353;
constexpr unsigned int GAMMA = 466;
constexpr unsigned int ADVANCED = 10038;
//! How far off the colours of a display may be that is told to be right (as Error, on average)
constexpr double RIGHT = 3.0;
constexpr unsigned int RESUME = 13404;
constexpr unsigned int CLOSE = 15067;
constexpr unsigned int ON = 16041;
constexpr unsigned int OFF = 351;
constexpr unsigned int HDR = 39191;
constexpr unsigned int SDR = 59237;
constexpr unsigned int PREVIOUS = 63206;
constexpr unsigned int AGAIN = 66015;

std::string NumberWith(char mark, double value, int places)
{
  std::array<char, 40> text{};
  const auto end = std::to_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed, places);
  std::replace(text.data(), end.ptr, '.', mark);
  return {text.data(), end.ptr};
}

std::string Minutes(double minutes)
{
  return std::to_string(std::max(1, static_cast<int>(std::ceil(minutes))));
}

std::string Put(std::string text, const std::string& value)
{
  constexpr std::string_view place = "{0:s}";
  if (const size_t at = text.find(place); at != std::string::npos)
    text.replace(at, place.size(), value);
  return text;
}

//! The names that shops give to a kind of display, which are in its brackets: a row has no room for them, its note has
std::string InBrackets(const std::string& name)
{
  const size_t from = name.find(" (");
  if (from == std::string::npos || !name.ends_with(')'))
    return {};
  std::string note = name.substr(from + 2, name.size() - from - 3);
  if (!note.empty() && note.front() >= 'a' && note.front() <= 'z')
    note.front() = static_cast<char>(note.front() - 'a' + 'A');
  return note;
}

//! What stopped it, and what to do
unsigned int WhatOf(const std::string& word)
{
  struct One
  {
    std::string_view word;
    unsigned int text;
  };
  static constexpr std::array ALL{
      One{"same", 67181},     One{"dances", 67182},    One{"room", 67183},        One{"moved", 67184},
      One{"odd", 67185},      One{"screen", 67186},    One{"clip", 67186},        One{"way", 67087},
      One{"locked", 67188},   One{"light", 67189},     One{"position", 67190},    One{"bright", 67191},
      One{"file", 67192},     One{"unsupported", 67192}, One{"write", 67193},     One{"full", 67193},
      One{"codes-write", 67193}, One{"codes-net", 67194}, One{"codes-bad", 67195}, One{"another", 67158},
  };
  const auto one = std::ranges::find(ALL, word, &One::word);
  return one == ALL.end() ? 67187 : one->text; // (all the others: the meter does not answer)
}

unsigned int WhyNot(const std::string& word)
{
  return word == "as-hdr" ? 67085 : word == "none" ? 67086 : 67087;
}

//! These read what is dark for up to 19 seconds, and that is how the check begins
bool IsSlow(const std::string& meter)
{
  return meter == "Spyder3" || meter == "Spyder4" || meter == "Spyder5";
}
} // namespace

std::string Models()
{
  return "i1Display Pro, i1Display Pro Plus, ColorMunki Display, Calibrite Display (Pro HL, Plus "
         "HL, SL), "
         "Spyder 3, 4, 5, X, X2, 2024, ColorHug, ColorHug2";
}

Sheet SheetOf(const State& s, const Words& w, char mark)
{
  Sheet out;
  out.screen = s.screen;
  const auto figure = [mark](double value, int places) { return NumberWith(mark, value, places); };
  // (as many places as say something of a light)
  const auto light = [&figure](double value) { return figure(value, value < 0.1 ? 3 : value < 10.0 ? 2 : value < 100.0 ? 1 : 0); };
  const auto add = [&out](Press what, const std::string& label, int number = 0, std::string note = {}) -> Choice&
  { return out.choices.emplace_back(Choice{{what, number, {}}, label, std::move(note)}); };
  const bool report = s.report.empty() || s.report == "-"; // (it is not saved yet)
  const std::string minutes = s.left >= 0.0 ? Put(w(67153), Minutes(s.left / 60.0)) : w(67154);
  switch (s.step)
  {
    case Step::WELCOME:
      out.title = w(67040);
      out.note = w(67045);
      if (s.plugged.empty())
        out.text = Put(w(67044), Models());
      else
      {
        // (a Spyder4 or a Spyder5 has other filters: tools/regress/hades-meter/lights_check.py measures it)
        const bool less = s.plugged.front() == "Spyder4" || s.plugged.front() == "Spyder5",
                   alike = s.plugged.front() == "Spyder3";
        out.text = Put(w(67043), s.plugged.front()) +
                   (less    ? "\n" + w(67199)
                    : alike ? "\n" + w(67284)
                            : "") +
                   "\n\n" + w(67042);
        add(Press::NEXT, w(START));
      }
      for (const int which : {0, 1})
        if (s.undo[static_cast<size_t>(which)].there)
          add(Press::UNDO, Put(w(67046), w(which ? HDR : SDR)), which, s.undo[static_cast<size_t>(which)].when);
      add(Press::BACK, w(CLOSE));
      if (s.codes)
        add(Press::FORGET, w(67197), 0, w(67198));
      break;
    case Step::FILM:
      out.title = w(67040);
      out.text = w(67047);
      add(Press::NEXT, w(YES));
      add(Press::BACK, w(NO));
      out.first = 1;
      break;
    case Step::CODES:
      out.title = w(67048);
      out.text = w(67049);
      out.note = w(67050);
      add(Press::NEXT, w(YES));
      add(Press::BACK, w(NO));
      break;
    case Step::FETCHING:
      out.title = w(67048);
      out.text = w(67051);
      add(Press::BACK, w(CANCEL));
      break;
    case Step::BUSY:
      out.title = w(67040);
      out.text = w(67052);
      break;
    case Step::COVER:
      out.title = w(67053);
      out.text = w(67054);
      add(Press::NEXT, w(NEXT));
      add(Press::BACK, w(PREVIOUS));
      break;
    case Step::AIM:
      out.look = Sheet::Look::SIDE;
      out.title = w(67055);
      out.text = w(67056);
      if (s.from == Step::UNPLUGGED)
        add(Press::NEXT, w(RESUME));
      else
      {
        out.note = s.light < 0.0 ? w(67059)
                                 : Put(w(67057), light(s.light)) + "\n" +
                                       w(!s.steady         ? 67059
                                         : IsSlow(s.meter) ? 67289
                                                           : 67058);
        add(Press::NEXT, w(67060));
      }
      add(Press::BACK, w(s.from == Step::UNPLUGGED ? 67155 : PREVIOUS));
      break;
    case Step::CHECKING:
    case Step::MEASURING:
      out.look = Sheet::Look::NOTHING;
      out.title = w(67040);
      out.text = w(67061);
      out.note = s.left >= 0.0 ? minutes : "";
      out.part = s.of > 0 && (s.step == Step::MEASURING) && s.stage != Stage::CHECK ? 100 * s.done / s.of : -1;
      add(Press::BACK, w(67152));
      break;
    case Step::AIMED:
      out.title = w(67062);
      // (three times how much one is from another: nearly all of them are nearer)
      out.text = Put(w(67063), figure(std::max(300.0 * s.facts.noise.share, 0.1), 1));
      out.note = s.facts.black[1] > std::max(0.05, 6.0 * s.facts.noise.floor) ? Put(w(67065), light(s.facts.black[1])) : w(67064);
      add(Press::NEXT, w(NEXT));
      add(Press::AGAIN, w(AGAIN));
      break;
    case Step::KIND:
    {
      out.title = w(s.alike ? 67281 : 67066);
      out.text = w(s.alike ? 67282 : 67067);
      if (s.alike)
        out.note = w(67283);
      for (size_t i = 0; !s.alike && i < CMeterLink::KINDS.size(); ++i)
      {
        const std::string name = w(67068 + static_cast<unsigned int>(i));
        add(Press::PICK, name.substr(0, name.find(" (")), static_cast<int>(i), InBrackets(name)).is = s.kind == CMeterLink::KINDS[i];
      }
      add(Press::PICK, w(s.alike ? NEXT : 67079), static_cast<int>(CMeterLink::KINDS.size()),
          s.alike ? "" : w(67080))
          .is = s.kind == "any";
      for (const std::string& name : s.files)
      {
        Choice& one = add(Press::FILE, name, 0, w(67081));
        one.does.text = name;
        one.is = s.kind == "file" && s.file == name;
      }
      add(Press::BACK, w(PREVIOUS));
      if (const auto is = std::ranges::find(out.choices, true, &Choice::is); is != out.choices.end())
        out.first = static_cast<size_t>(is - out.choices.begin());
      break;
    }
    case Step::SIGNAL:
    {
      out.title = w(67082);
      Choice& sdr = add(Press::PICK, w(SDR), 0, w(s.display.sdr.empty() ? 67083 : WhyNot(s.display.sdr)));
      sdr.can = s.display.sdr.empty();
      Choice& hdr = add(Press::PICK, w(HDR), 1, w(s.display.hdr.empty() ? 67084 : WhyNot(s.display.hdr)));
      hdr.can = s.display.hdr.empty();
      add(Press::BACK, w(PREVIOUS));
      out.first = out.choices[0].can ? 0 : out.choices[1].can ? 1 : 2;
      break;
    }
    case Step::MODE:
      out.title = w(67088);
      out.text = w(67089);
      add(Press::NEXT, w(NEXT));
      add(Press::BACK, w(PREVIOUS));
      break;
    case Step::AMOUNT:
    {
      out.title = w(67090);
      static constexpr std::array NAMES{67092U, 67094U, 67096U};
      static constexpr std::array OWN{67285U, 67286U};
      for (unsigned int i = 0; i < (s.Own() ? 2 : 3); ++i)
        add(Press::PICK, w(NAMES[i]), static_cast<int>(i),
            w(s.Own() ? OWN[i] : NAMES[i] + 1) + ' ' + Put(w(67091), Minutes(s.minutes[i])));
      out.first = static_cast<size_t>(s.amount);
      if (!s.advanced)
        add(Press::ADVANCED, w(ADVANCED));
      else
      {
        const auto next = [](int now, std::initializer_list<int> all)
        {
          const auto at = std::ranges::find(all, now);
          return at == all.end() || at + 1 == all.end() ? *all.begin() : *(at + 1);
        };
        out.first = out.choices.size();
        if (!s.Own())
          add(Press::COLOURS, w(67098), next(s.colours, {60, 120, 240})).value =
              std::to_string(s.colours);
        add(Press::WINDOW, w(67099), next(s.window, {5, 10, 18})).value = std::to_string(s.window) + " %";
        if (!s.hdr)
          add(Press::GAMMA, w(GAMMA), next(s.gamma, {0, 1, 2})).value = s.gamma == 0 ? "BT.1886" : s.gamma == 1 ? "2.2" : "2.4";
      }
      add(Press::BACK, w(PREVIOUS));
      break;
    }
    case Step::READY:
      out.title = w(67150);
      out.text = w(67151);
      out.note = Put(w(67091), Minutes(s.minutes[static_cast<size_t>(s.amount)]));
      add(Press::NEXT, w(START));
      add(Press::BACK, w(PREVIOUS));
      break;
    case Step::PAUSED:
      out.title = w(PAUSED);
      out.text = minutes;
      out.part = s.stage != Stage::CHECK && s.of > 0 ? 100 * s.done / s.of : -1;
      add(Press::NEXT, w(RESUME));
      add(Press::BACK, w(67155));
      break;
    case Step::UNPLUGGED:
      out.title = w(67156);
      out.text = w(s.trouble == "another" ? 67158 : 67157);
      add(Press::BACK, w(67155));
      break;
    case Step::RESULT:
    {
      const bool looked = s.amount == Amount::LOOK, better = s.result.Better(), own = s.Own();
      // (one that no correction made better is not right for that; and nor is one whose colours nobody can say)
      out.title = w(better ? 67159 : looked || own || s.result.before.mean > RIGHT ? 67162 : 67160);
      out.text = looked || better ? own ? w(67287) : "" : w(67161);
      const auto far = [&](unsigned int name, const Error& before, const Error& after)
      { out.numbers.push_back({w(name), figure(before.mean, 1), better ? figure(after.mean, 1) : ""}); };
      if (!own)
        far(67163, s.result.before, s.result.after);
      if (!looked || own)
        far(67164, s.result.greysBefore, s.result.greysAfter);
      out.numbers.push_back({w(67166), light(s.facts.white) + " cd/m²", better ? light(s.result.white) + " cd/m²" : ""});
      out.numbers.push_back({w(BLACK), light(s.facts.black[1]) + " cd/m²", ""});
      if (s.facts.gamma > 0.0)
        out.numbers.push_back({w(GAMMA), figure(s.facts.gamma, 2), ""});
      out.note = s.report.empty() ? w(67165) : s.report == "-" ? w(67193) : Put(w(67170), s.report);
      if (better)
        add(Press::COMPARE, w(67167));
      if (looked && s.hdr)
        add(Press::ADAPT, w(67171), 0, w(67172)).value = w(s.adapt ? ON : OFF);
      add(Press::KEEP, w(SAVE));
      out.first = out.choices.size() - 1;
      add(Press::BACK, w(67168));
      if (report)
        add(Press::REPORT, w(67169));
      break;
    }
    case Step::COMPARE:
      out.look = Sheet::Look::BELOW;
      out.text = w(67173);
      add(Press::NEXT, w(67174));
      add(Press::BACK, w(PREVIOUS));
      break;
    case Step::KEPT:
      out.title = w(67175);
      out.text = w(s.result.Better() ? 67176 : 67177);
      out.note = s.report.empty() ? "" : s.report == "-" ? w(67193) : Put(w(67170), s.report);
      add(Press::BACK, w(CLOSE));
      add(Press::NEXT, w(67082));
      if (s.undoAfter)
        add(Press::UNDO, w(67168), s.hdr);
      if (report)
        add(Press::REPORT, w(67169));
      break;
    case Step::UNDONE:
      out.title = w(67178);
      out.text = w(67179);
      add(Press::NEXT, w(NEXT));
      break;
    case Step::TROUBLE:
      out.title = w(67180);
      out.text = w(s.alike && s.trouble == "file" ? 67288 : WhatOf(s.trouble));
      add(Press::AGAIN, w(AGAIN));
      add(Press::BACK, w(PREVIOUS));
      if (s.readings && report)
        add(Press::REPORT, w(67169));
      out.note = s.report.empty() ? "" : s.report == "-" ? w(67193) : Put(w(67170), s.report);
      break;
    case Step::CLOSED:
      out.look = Sheet::Look::NOTHING;
      break;
  }
  return out;
}

std::string NameOf(const Pressed& pressed)
{
  static constexpr std::array NAMES{"next",   "back", "close",   "pick",   "file",     "again", "compare", "keep",
                                    "report", "undo", "colours", "window", "advanced", "gamma", "adapt",   "forget"};
  static_assert(NAMES.size() == static_cast<size_t>(Press::FORGET) + 1);
  return std::string(NAMES[static_cast<size_t>(pressed.what)]) + '.' + std::to_string(pressed.number);
}

std::optional<Pressed> PressedOn(const Sheet& sheet, std::string_view name, std::string_view text)
{
  const auto one = std::ranges::find_if(sheet.choices, [&](const Choice& c)
                                        { return c.can && NameOf(c.does) == name && c.does.text == text; });
  return one == sheet.choices.end() ? std::nullopt : std::optional(one->does);
}

} // namespace KODI::WINDOWING::GBM::MEASURE
