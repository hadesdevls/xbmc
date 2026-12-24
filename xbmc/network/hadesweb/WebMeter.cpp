/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "utils/Variant.h"

#if defined(HAVE_GBM) && defined(HAS_GLES) && defined(HAVE_DVBRIDGE)
#include "ServiceBroker.h"
#include "jobs/JobManager.h"
#include "utils/log.h"
#include "windowing/gbm/measure/Codes.h"
#include "windowing/gbm/measure/Session.h"

#include <charconv>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: the guide that calibrates the display with a colour meter (windowing/gbm/measure/Session.h), in the page
 *
 * There is one guide, for the TV and for the page: a phone is told what the TV says at each step and what can be chosen
 * there, and what is pressed here is what would be pressed there. Only a choice that is on that screen now is taken. While
 * it is closed, the page has its first screen, and nothing is opened on the TV until somebody begins.
 */
namespace HADESWEB::PARTS
{
namespace
{
namespace MEASURE = KODI::WINDOWING::GBM::MEASURE;
using MEASURE::CSession;

CVariant ListOf(const std::vector<std::string>& names)
{
  CVariant out(CVariant::VariantTypeArray);
  for (const std::string& name : names)
    out.push_back(name);
  return out;
}

CVariant Told(const MEASURE::Sheet& sheet, const MEASURE::State& state)
{
  CVariant out(CVariant::VariantTypeObject);
  out["n"] = sheet.screen;
  out["title"] = sheet.title;
  out["text"] = sheet.text;
  out["note"] = sheet.note;
  if (sheet.part >= 0)
    out["part"] = sheet.part;
  CVariant numbers(CVariant::VariantTypeArray);
  for (const MEASURE::Reached& one : sheet.numbers)
    numbers.push_back(ListOf({one.name, one.before, one.after}));
  out["numbers"] = std::move(numbers);
  CVariant choices(CVariant::VariantTypeArray);
  for (const MEASURE::Choice& one : sheet.choices)
  {
    CVariant choice(CVariant::VariantTypeObject);
    choice["d"] = MEASURE::NameOf(one.does);
    if (!one.does.text.empty())
      choice["f"] = one.does.text;
    choice["n"] = one.label;
    if (!one.note.empty())
      choice["h"] = one.note;
    if (!one.value.empty())
      choice["v"] = one.value;
    choice["can"] = one.can;
    choice["is"] = one.is;
    choices.push_back(std::move(choice));
  }
  out["choices"] = std::move(choices);
  out["first"] = static_cast<int>(sheet.first);
  // (what a phone can give there, which the remote control cannot)
  if (state.step == MEASURE::Step::KIND)
    out["wants"] = "correction";
  else if (state.step == MEASURE::Step::CODES || (state.step == MEASURE::Step::TROUBLE && state.trouble.starts_with("codes-")))
    out["wants"] = "codes";
  if (!state.report.empty() && state.report != "-" &&
      (state.step == MEASURE::Step::RESULT || state.step == MEASURE::Step::KEPT || state.step == MEASURE::Step::TROUBLE))
    out["report"] = state.report;
  return out;
}

//! What the page has of it while the guide is closed, and the files
void All(const CAnswer& answer)
{
  const auto& session = CSession::Get();
  CVariant out(CVariant::VariantTypeObject);
  out["sheet"] = Told(session.Offer(), {});
  out["corrections"] = ListOf(CSession::Corrections());
  out["reports"] = ListOf(CSession::Reports());
  CVariant codes(CVariant::VariantTypeObject);
  codes["from"] = MEASURE::CODES::ADDRESS;
  codes["size"] = static_cast<int64_t>(MEASURE::CODES::BYTES);
  out["codes"] = std::move(codes);
  answer(out);
}

void Do(const Order& order, const CAnswer& answer)
{
  const size_t dot = order.name.find('.');
  unsigned int screen = 0;
  const char* end = order.name.data() + std::min(dot, order.name.size());
  if (const auto read = std::from_chars(order.name.data(), end, screen); dot == std::string::npos || read.ec != std::errc() || read.ptr != end)
    return answer(Result::NOT_THAT);
  auto& session = CSession::Get();
  const bool open = session.IsOpen();
  const MEASURE::Sheet sheet = open ? CSession::InWords(session.Now()) : session.Offer();
  // (the TV went on, or another phone did: what was pressed is of what is no longer there)
  if (sheet.screen != screen)
    return answer(Result::NOTHING);
  const auto pressed = MEASURE::PressedOn(sheet, std::string_view(order.name).substr(dot + 1), order.text);
  if (!pressed)
    return answer(Result::NOT_THAT);
  if (!open)
    CLog::Log(LOGINFO, "Colour meter: the guide is asked for from a phone");
  answer(open ? (session.Do(*pressed, screen) ? Result::DONE : Result::NOTHING)
              : (session.Begin(*pressed) ? Result::DONE : Result::NOTHING));
}

//! ... in a job: the codes are taken out of a file of 7 MB, and what is kept is on the disk before it is said
void Give(const Order& order, const CAnswer& answer)
{
  const bool codes = order.name == "codes";
  if (!codes && order.name != "correction")
    return answer(Result::NOT_THAT);
  if (order.Text().empty())
    return answer(Result::NOTHING);
  CServiceBroker::GetJobManager()->Submit(
      [answer, codes, order]
      {
        std::string name = order.text;
        const std::string why = codes ? CSession::Get().GiveCodes(order.Text()) : CSession::Get().GiveCorrection(name, order.Text());
        CVariant out(CVariant::VariantTypeObject);
        out["ok"] = why.empty();
        if (!why.empty())
          out["why"] = why;
        else if (!codes)
          out["f"] = name;
        answer(out);
      },
      CJob::PRIORITY_NORMAL);
}
} // namespace

void Meter(const Order& order, const CAnswer& answer)
{
  if (!CSession::Can())
    return answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::METER:
      return All(answer);
    case Op::METER_DO:
      return Do(order, answer);
    case Op::METER_GIVE:
      return Give(order, answer);
    case Op::METER_OUT:
      return answer(CSession::Get().Remove(order.text) ? Result::DONE : Result::NOTHING);
    case Op::METER_REPORT:
      if (std::string text = CSession::Report(order.text); !text.empty())
        return answer.Data(std::move(text));
      return answer(Result::NOTHING);
    default:
      return answer(Result::NOT_THAT);
  }
}

void TellMeter(const Tell& tell)
{
  if (!CSession::Can())
    return;
  const auto& session = CSession::Get();
  CVariant out(CVariant::VariantTypeObject);
  out["n"] = session.Changes();
  out["plugged"] = ListOf(session.Plugged());
  // (its first screen is not there yet, or its last one is over: it is closed for who looks at it)
  if (const MEASURE::State state = session.Now(); state.step != MEASURE::Step::CLOSED)
    out["sheet"] = Told(CSession::InWords(state), state);
  tell("meter", Level::PICTURE, out);
}

} // namespace HADESWEB::PARTS

#else

namespace HADESWEB::PARTS
{
// (a Kodi that has no window system of its own, or was built without the bridge, corrects nothing)
void Meter(const Order& order, const CAnswer& answer)
{
  answer(Result::NOTHING);
}
void TellMeter(const Tell& tell)
{
}
} // namespace HADESWEB::PARTS

#endif
