/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProjectorPanel.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace PROJECTOR
{

namespace
{
constexpr size_t At(Item item)
{
  return static_cast<size_t>(item);
}

//! whether what the projector said is something that the row can be: whoever answers at that address chooses it
bool Plausible(Brand brand, const Row& row, const std::string& said)
{
  switch (row.form)
  {
    case Form::NUMBER:
      return NumberOf(brand, said).value_or(-1) >= 0;
    case Form::LIST:
      // (the codes of all the documents: one or two letters or digits)
      return !said.empty() && said.size() <= 2 &&
             std::ranges::all_of(said, [](char c)
                                 { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); });
    case Form::LETTERS:
      return said.size() <= MOST_NAME;
  }
  return false;
}

const char* NameOf(Outcome outcome)
{
  switch (outcome)
  {
    case Outcome::DONE:
      return "done";
    case Outcome::WAITS:
      return "waits";
    case Outcome::NOT_THAT:
      return "it has no such thing";
    case Outcome::LOCKED:
      return "the lens is locked";
    case Outcome::OFF:
      return "it is off";
    case Outcome::CHANGING:
      return "it warms up or cools down";
    case Outcome::BUSY:
      return "too much at once";
    case Outcome::REFUSED:
      return "not taken";
    case Outcome::SILENT:
      return "no answer";
  }
  return "";
}

//! the diary says one line of what is done again and again: a slider that goes on, a lens that goes the same way
bool SameThing(const Ask& a, const Ask& b)
{
  return a.what == b.what && (a.what == Ask::What::SET ? a.item == b.item : a.number == b.number);
}

//! what moves by itself, or with the hours: written with the rest, and no reason to write
bool Moves(Item item)
{
  return item == Item::IRIS || item == Item::LASER || item == Item::HOURS;
}
} // namespace

// ---------------------------------------------------------------------------------------------- any thread

void CPanel::Watch(double now)
{
  std::lock_guard lock(m_lock);
  if (m_told.brand == Brand::NONE)
    return;
  if (!Watched(now))
  {
    // (somebody comes: how it all is now)
    m_powerAt = -1e9;
    m_allAt = -1e9;
    m_told.refused.clear();
  }
  m_watchedUntil = now + WATCH_SECONDS;
}

void CPanel::Unlock(bool unlocked, double now)
{
  std::lock_guard lock(m_lock);
  m_lensUntil = unlocked ? now + LENS_SECONDS : 0.0;
  ++m_told.revision;
}

std::string CPanel::ModeText(Brand brand, int code)
{
  char text[16];
  std::snprintf(text, sizeof(text), brand == Brand::JVC || brand == Brand::EPSON ? "%02X" : "%d", code);
  return text;
}

Outcome CPanel::Put(Ask ask, double now)
{
  std::lock_guard lock(m_lock);
  const Brand brand = m_told.brand;
  if (brand == Brand::NONE)
    return Outcome::NOT_THAT;
  if (ask.what == Ask::What::POWER)
  {
    if (!CanSwitch(brand))
      return Outcome::NOT_THAT;
  }
  else if (m_told.power == Power::WARMING || m_told.power == Power::COOLING)
    return Outcome::CHANGING;
  else if (m_told.power == Power::STANDBY || m_told.power == Power::ERROR)
    return Outcome::OFF;
  switch (ask.what)
  {
    case Ask::What::SET:
    {
      if (ask.item == Item::MODE)
      {
        const std::vector<ModeName> modes = Modes(brand, m_told.is);
        const auto mode = std::ranges::find_if(modes, [&](const ModeName& m)
                                               { return ModeText(brand, m.code) == ask.value; });
        if (mode == modes.end())
          return Outcome::NOT_THAT;
        ask.number = mode->code;
        break;
      }
      const Row* row = RowOf(ask.item, m_told.is);
      if (!row || !Takes(*row, m_told.is, ask.value))
        return Outcome::NOT_THAT;
      break;
    }
    case Ask::What::MEMORY:
      if (ask.number < 1 || ask.number > MemoriesOf(brand, m_told.is))
        return Outcome::NOT_THAT;
      break;
    case Ask::What::LENS:
      if (brand != Brand::JVC || ask.number < 0 || ask.number >= static_cast<int>(LENS_COMMANDS.size()))
        return Outcome::NOT_THAT;
      if (now >= m_lensUntil)
        return Outcome::LOCKED;
      m_lensUntil = now + LENS_SECONDS;
      // (a button that is held asks for them faster than the lens moves)
      if (std::ranges::count_if(m_asked, [&ask](const Ask& a)
                                { return a.what == Ask::What::LENS && a.number == ask.number; }) >= MOST_STEPS)
        return Outcome::WAITS;
      break;
    case Ask::What::POWER:
      break;
  }
  if (m_asked.size() >= MOST_ASKED && !(ask.what == Ask::What::SET && AsksFor(ask.item)))
    return Outcome::BUSY;
  // (a finger that slides asks for many values: only the last one counts)
  if (ask.what == Ask::What::SET)
  {
    m_told.wanted[ask.item] = ask.value;
    ++m_told.revision;
    if (const auto same = std::ranges::find_if(m_asked, [&ask](const Ask& a)
                                               { return a.what == Ask::What::SET && a.item == ask.item; });
        same != m_asked.end())
    {
      *same = ask;
      return Outcome::WAITS;
    }
  }
  m_asked.push_back(ask);
  return Outcome::WAITS;
}

bool CPanel::AsksFor(Item item) const
{
  return std::ranges::any_of(m_asked, [item](const Ask& a) { return a.what == Ask::What::SET && a.item == item; });
}

std::string CPanel::Told::ValueOf(Item item) const
{
  if (const auto asked = wanted.find(item); asked != wanted.end())
    return asked->second;
  const Reading& has = items[At(item)];
  return has.known ? has.value : "";
}

CPanel::Told CPanel::Now(double now) const
{
  std::lock_guard lock(m_lock);
  Told told = m_told;
  told.lensSeconds = std::max(0.0, m_lensUntil - now);
  Item item{};
  told.reading = told.power == Power::UNKNOWN ? told.problem == Failure::NONE
                                              : told.power == Power::ON && (!m_asked.empty() || NextToRead(now, item));
  return told;
}

// ---------------------------------------------------------------------------------- the thread of the control

void CPanel::Reset(Brand brand)
{
  std::lock_guard lock(m_lock);
  const unsigned int revision = m_told.revision + 1;
  const unsigned int number = m_told.number;
  m_told = {};
  m_told.brand = brand;
  // (a JVC says which one it is: until then it has nothing)
  m_told.is = brand == Brand::JVC ? 0 : ModelOf(brand, "");
  m_told.revision = revision;
  m_told.number = number;
  m_asked.clear();
  m_lensUntil = 0.0;
  m_powerAt = m_signalAt = m_allAt = -1e9;
  m_stale.fill(false);
  m_silentUntil.fill(0.0);
  m_silences.fill(0);
  m_suspect = -1;
  WriteRun();
  m_written.fill("");
  m_writtenSilent.fill(false);
  m_writtenHow.clear();
  m_why.clear();
}

void CPanel::Learn(Power power, const std::string& model)
{
  std::lock_guard lock(m_lock);
  if (power != m_told.power || m_told.problem != Failure::NONE)
  {
    if (power == Power::ON)
      m_allAt = -1e9;
    m_told.power = power;
    m_told.problem = Failure::NONE;
    ++m_told.revision;
  }
  if (!model.empty() && model != m_told.model)
  {
    m_told.model = model;
    m_told.is = ModelOf(m_told.brand, model);
    ++m_told.revision;
  }
  // (that talk has its own words in the log)
  WriteHow();
}

void CPanel::Changed()
{
  std::lock_guard lock(m_lock);
  m_allAt = -1e9;
  ForgetRefused();
}

void CPanel::ForgetRefused()
{
  // (a picture mode that the model has not is not there with another one either)
  std::erase_if(m_told.refused, [](const auto& refused) { return refused.first != Item::MODE; });
}

bool CPanel::Wants(double now) const
{
  std::lock_guard lock(m_lock);
  if (m_told.brand == Brand::NONE)
    return false;
  if (!m_asked.empty())
    return true;
  if (!Watched(now))
    return false;
  if (now - m_powerAt >= POWER_SECONDS)
    return true;
  Item item{};
  return m_told.power == Power::ON &&
         ((m_told.brand == Brand::JVC && m_told.model.empty()) || NextToRead(now, item));
}

int CPanel::WaitMs(double now) const
{
  std::lock_guard lock(m_lock);
  if (!m_asked.empty())
    return 20;
  return Watched(now) ? 100 : -1;
}

void CPanel::Unreachable(const Result& result, double now)
{
  const Failure failure = result.failure;
  std::lock_guard lock(m_lock);
  m_why = result.detail;
  while (!m_asked.empty())
  {
    // (first out of those that wait: Say() leaves the value of one that waits in sight)
    const Ask ask = std::move(m_asked.front());
    m_asked.pop_front();
    Say(ask, Outcome::SILENT, now);
  }
  // (what it was asked last is not what it is silent about: it is gone)
  if (m_suspect >= 0)
    m_stale[static_cast<size_t>(m_suspect)] = true;
  m_suspect = -1;
  if (m_told.problem != failure || m_told.power != Power::UNKNOWN)
    ++m_told.revision;
  m_told.problem = failure;
  m_told.power = Power::UNKNOWN;
  m_powerAt = now;
}

void CPanel::Say(const Ask& ask, Outcome outcome, double now)
{
  m_told.last = ask;
  m_told.outcome = outcome;
  ++m_told.number;
  ++m_told.revision;
  m_told.lately.push_back({m_told.number, ask, outcome});
  if (m_told.lately.size() > MOST_LATELY)
    m_told.lately.pop_front();
  // (another value may have been asked for meanwhile)
  if (ask.what == Ask::What::SET && !AsksFor(ask.item))
    m_told.wanted.erase(ask.item);
  if (m_run && m_run->outcome == outcome && SameThing(m_run->ask, ask))
    m_run = Run{ask, outcome, m_run->times + 1, now};
  else
  {
    WriteRun();
    m_run = Run{ask, outcome, 1, now};
  }
}

// ---- the diary (locked)

void CPanel::WriteRun()
{
  if (!m_run)
    return;
  const auto& [ask, outcome, times, at] = *m_run;
  std::string what;
  switch (ask.what)
  {
    case Ask::What::SET:
      what = std::string(IdOf(ask.item)) + "=" + ask.value;
      // (what it says then is no news, where it is this)
      if (outcome == Outcome::DONE)
        m_written[At(ask.item)] = ask.value;
      break;
    case Ask::What::MEMORY:
      what = "lens memory " + std::to_string(ask.number);
      break;
    case Ask::What::LENS:
      what = std::string("lens ") + LENS_IDS[static_cast<size_t>(ask.number)];
      break;
    case Ask::What::POWER:
      what = ask.number ? "turned on" : "turned off";
      break;
  }
  if (times > 1)
    what += ask.what == Ask::What::SET ? ", the last of " + std::to_string(times) : ", " + std::to_string(times) + " times";
  m_lines.push_back("by hand: " + what + ": " + NameOf(outcome));
  m_run.reset();
}

std::string CPanel::WriteHow()
{
  std::string how;
  if (m_told.problem != Failure::NONE)
    how = std::string("it does not answer: ") + FailureName(m_told.problem) + (m_why.empty() ? "" : ": " + m_why);
  // (a JVC says which one it is right after how it is: one line of both)
  else if (m_told.power != Power::UNKNOWN && (m_told.power != Power::ON || m_told.brand != Brand::JVC || !m_told.model.empty()))
    how = std::string("it is ") + PowerName(m_told.power) + (m_told.model.empty() ? "" : ", " + m_told.model);
  if (how == m_writtenHow)
    return "";
  if (!how.empty())
    m_writtenHow = how;
  return how;
}

std::string CPanel::WriteItems()
{
  const auto differs = [this](size_t i)
  {
    const Reading& reading = m_told.items[i];
    const std::string& before = m_written[i];
    if ((reading.known ? reading.value : "") == before)
      return false;
    // (a rate is measured: 59.94 Hz are 59.93 a moment later)
    const auto was = NumberOf(m_told.brand, before);
    const auto is = NumberOf(m_told.brand, reading.value);
    return static_cast<Item>(i) != Item::RATE || !was || !is || std::abs(*was - *is) > 1;
  };
  bool news = false;
  for (size_t i = 0; i < ITEMS; ++i)
    news = news || (differs(i) && (!Moves(static_cast<Item>(i)) || m_written[i].empty()));
  if (!news)
    return "";
  std::string text;
  for (size_t i = 0; i < ITEMS; ++i)
    if (differs(i))
    {
      const Reading& reading = m_told.items[i];
      const bool letters = i >= At(Item::VERSION);
      m_written[i] = reading.known ? reading.value : "";
      text += std::string(" ") + ITEM_IDS[i] + "=" +
              (!reading.known ? "-" : letters ? "\"" + reading.value + "\"" : reading.value);
    }
  return "it says" + text;
}

std::vector<std::string> CPanel::Diary(double now, bool all)
{
  std::lock_guard lock(m_lock);
  if (!m_run && m_lines.empty() && m_writtenRevision == m_told.revision)
    return {};
  all = all || !Watched(now);
  if (m_run && (all || now - m_run->at >= RUN_SECONDS))
    WriteRun();
  // (what was changed goes before what came of it)
  if (!m_run)
  {
    if (const std::string how = WriteHow(); !how.empty())
      m_lines.push_back(how);
    Item item{};
    const bool on = m_told.power == Power::ON;
    const bool asked = all || (m_asked.empty() && !NextToRead(now, item));
    if (!on || asked)
      m_writtenRevision = m_told.revision;
    if (on && asked)
    {
      if (const std::string items = WriteItems(); !items.empty())
        m_lines.push_back(items);
      std::string silent;
      for (size_t i = 0; i < ITEMS; ++i)
        if (m_silentUntil[i] > now + AGAIN_SECONDS && !m_writtenSilent[i])
        {
          m_writtenSilent[i] = true;
          silent += std::string(" ") + ITEM_IDS[i];
        }
      if (!silent.empty())
        m_lines.push_back("it says nothing of" + silent);
    }
  }
  return std::exchange(m_lines, {});
}

void CPanel::Stale(Item first, Item last)
{
  for (size_t i = At(first); i <= At(last); ++i)
    m_stale[i] = true;
}

bool CPanel::CanRead(Brand brand, uint16_t model, Item item)
{
  // (the picture mode of an Epson: "CMODE?", as "CMODE" sets it. [E] p. 16)
  return RowOf(item, model) != nullptr || (item == Item::MODE && brand == Brand::EPSON);
}

bool CPanel::NextToRead(double now, Item& item) const
{
  if (!m_told.is)
    return false;
  // (what can be set first, then what it says; the names of the memories last)
  for (size_t i = 0; i < ITEMS; ++i)
  {
    item = static_cast<Item>(i);
    if (now < m_silentUntil[i] || !CanRead(m_told.brand, m_told.is, item))
      continue;
    const bool ofSignal = item >= Item::SOURCE && item <= Item::MAX_FALL;
    if (m_stale[i] || (now - m_allAt >= ALL_SECONDS) || (ofSignal && now - m_signalAt >= SIGNAL_SECONDS))
      return true;
  }
  return false;
}

std::vector<ModeName> CPanel::Modes(Brand brand, uint16_t model)
{
  std::vector<ModeName> modes;
  if (brand == Brand::JVC && model && model != MODEL::JVC_OTHER)
  {
    const Row* row = RowOf(Item::MODE, model);
    for (const Value* value : row ? ValuesOf(*row, model) : std::vector<const Value*>())
    {
      int code = 0;
      std::from_chars(value->code, value->code + 2, code, 16);
      modes.push_back({code, value->name});
    }
    return modes;
  }
  return ModesOf(brand);
}

Result CPanel::Read(CSession& session, Item item, double now)
{
  Brand brand;
  uint16_t model;
  {
    std::lock_guard lock(m_lock);
    brand = m_told.brand;
    model = m_told.is;
  }
  const Row* row = RowOf(item, model);
  constexpr Row EPSON_MODE{Item::MODE, "CMODE", MODEL::EPSON, Form::LIST, {}};
  if (!row)
    row = &EPSON_MODE;
  std::string said;
  Result result = session.GetItem(*row, said, ANSWER_MS);
  std::lock_guard lock(m_lock);
  Reading& reading = m_told.items[At(item)];
  const Reading before = reading;
  m_stale[At(item)] = false;
  if (result.Ok() && !Plausible(brand, *row, said))
    result = {Failure::PROTOCOL, Printable(said)};
  if (result.Ok())
  {
    reading = {row->form == Form::LETTERS ? NameSaid(said, MOST_NAME) : said, true};
    m_silences[At(item)] = 0;
    m_told.refused.erase({item, said});
  }
  else if (result.failure == Failure::REJECTED || result.failure == Failure::PROTOCOL)
  {
    // (it answered: it is there, and has no such thing)
    reading = {};
    m_silentUntil[At(item)] = now + SILENCE_SECONDS;
    ++m_told.revision;
    result = {};
  }
  else if (result.failure == Failure::NO_ANSWER)
    // (silent about it, or gone: whether it answers to the next talk tells)
    m_suspect = static_cast<int>(item);
  if (reading.value != before.value || reading.known != before.known)
    ++m_told.revision;
  return result;
}

Outcome CPanel::Do(CSession& session, const Ask& ask, double now, Turned& turned)
{
  Power power;
  uint16_t model;
  {
    std::lock_guard lock(m_lock);
    power = m_told.power;
    model = m_told.is;
  }
  if (ask.what == Ask::What::POWER)
  {
    const bool on = ask.number != 0;
    if (power == Power::WARMING || power == Power::COOLING)
      return Outcome::CHANGING;
    if ((power == Power::ON) == on)
      return Outcome::DONE;
    const Result result = session.SetPower(on);
    {
      std::lock_guard lock(m_lock);
      m_powerAt = now - POWER_SECONDS + 1.0;
    }
    if (result.Ok())
      turned.power = on ? 1 : 0;
    return result.Ok() ? Outcome::DONE : result.failure == Failure::REJECTED ? Outcome::REFUSED : Outcome::SILENT;
  }
  if (power == Power::WARMING || power == Power::COOLING)
    return Outcome::CHANGING;
  if (power != Power::ON)
    return Outcome::OFF;
  Result result;
  switch (ask.what)
  {
    case Ask::What::SET:
      if (ask.item == Item::MODE)
        result = session.SetPictureMode(ask.number);
      else if (const Row* row = RowOf(ask.item, model))
        result = session.SetItem(*row, ask.value);
      break;
    case Ask::What::MEMORY:
      result = session.SetLensMemory(ask.number);
      break;
    case Ask::What::LENS:
      result = session.MoveLens(static_cast<LensMove>(ask.number));
      break;
    case Ask::What::POWER:
      break;
  }
  // (what comes after a silence may be the answer to this: another talk)
  if (result.failure == Failure::NO_ANSWER || result.failure == Failure::PROTOCOL)
    session.Close();
  std::lock_guard lock(m_lock);
  if (ask.what == Ask::What::SET)
  {
    Reading& reading = m_told.items[At(ask.item)];
    if (result.Ok())
    {
      // (it has it now; and it is read back, where it can be, as the projector may have taken another)
      reading = {ask.value, true};
      if (CanRead(m_told.brand, model, ask.item))
        m_stale[At(ask.item)] = true;
      m_told.refused.erase({ask.item, ask.value});
      if (ask.item == Item::MODE || ask.item == Item::CONTENT)
      {
        // (a picture mode has values of its own for the rest)
        Stale(Item::LIGHT, Item::LATENCY);
        ForgetRefused();
      }
      if (ask.item == Item::LIGHT || ask.item == Item::LASER)
        Stale(Item::LIGHT, Item::DYNAMIC);
    }
    else if (ask.item != Item::LASER &&
             (result.failure == Failure::NO_ANSWER || result.failure == Failure::REJECTED))
    {
      // (and read again: one that took it, and said so too late, has it)
      m_told.refused.insert({ask.item, ask.value});
      m_stale[At(ask.item)] = true;
    }
  }
  else if (ask.what == Ask::What::MEMORY && result.Ok())
    Stale(Item::MASK, Item::PATTERN);
  switch (result.failure)
  {
    case Failure::NONE:
      return Outcome::DONE;
    case Failure::NOT_AVAILABLE:
      return Outcome::NOT_THAT;
    case Failure::NO_ANSWER:
      // (a JVC says nothing to what it does not take)
      return m_told.brand == Brand::JVC ? Outcome::REFUSED : Outcome::SILENT;
    case Failure::REJECTED:
      return Outcome::REFUSED;
    default:
      return Outcome::SILENT;
  }
}

CPanel::Turned CPanel::Turn(CSession& session,
                            bool first,
                            const std::function<double()>& clock,
                            const std::function<bool()>& enough)
{
  Turned turned;
  while (session.IsOpen())
  {
    double now = clock();
    bool askPower;
    bool askModel;
    {
      std::lock_guard lock(m_lock);
      askPower = first || now - m_powerAt >= POWER_SECONDS || (!m_asked.empty() && m_told.power == Power::UNKNOWN);
      askModel = m_told.brand == Brand::JVC && m_told.model.empty();
    }
    if (askPower)
    {
      first = false;
      Power power = Power::UNKNOWN;
      const Result result = session.GetPower(power);
      if (!result.Ok())
      {
        session.Close();
        turned.result = result;
        return turned;
      }
      std::lock_guard lock(m_lock);
      m_powerAt = clock();
      if (m_suspect >= 0)
      {
        // (it is there: it was silent about that. Once may be because somebody has its menu open, and it answers when
        // they are done: it is asked again a little later)
        const auto which = static_cast<size_t>(m_suspect);
        m_suspect = -1;
        const bool again = ++m_silences[which] < 2;
        m_stale[which] = again;
        m_silentUntil[which] = m_powerAt + (again ? AGAIN_SECONDS : SILENCE_SECONDS);
        if (!again)
        {
          ++m_told.revision;
          m_told.items[which] = {};
          m_silences[which] = 0;
        }
      }
      if (power != m_told.power || m_told.problem != Failure::NONE)
      {
        ++m_told.revision;
        // (it has just been turned on: all of it is asked)
        if (power == Power::ON)
          m_allAt = -1e9;
      }
      m_told.power = power;
      m_told.problem = Failure::NONE;
    }
    if (askModel)
    {
      std::string model;
      const Result result = session.GetModel(model);
      if (!result.Ok())
      {
        // (one that does not say which it is: what all of them have)
        if (result.failure != Failure::NO_ANSWER && result.failure != Failure::PROTOCOL)
        {
          session.Close();
          turned.result = result;
          return turned;
        }
        session.Close();
        model = "?";
      }
      std::lock_guard lock(m_lock);
      m_told.model = model.empty() ? "?" : model;
      m_told.is = ModelOf(m_told.brand, m_told.model);
      ++m_told.revision;
      continue;
    }

    Ask ask;
    bool asked = false;
    Item item{};
    bool read = false;
    {
      std::lock_guard lock(m_lock);
      if (!m_asked.empty())
      {
        ask = m_asked.front();
        m_asked.pop_front();
        asked = true;
      }
      else if (m_told.power == Power::ON && Watched(now))
      {
        if (now - m_allAt >= ALL_SECONDS)
        {
          Stale(Item::MODE, Item::NAME_10);
          m_allAt = m_signalAt = now;
        }
        else if (now - m_signalAt >= SIGNAL_SECONDS)
        {
          Stale(Item::SOURCE, Item::MAX_FALL);
          m_signalAt = now;
        }
        read = NextToRead(now, item);
      }
    }
    if (asked)
    {
      const Outcome outcome = Do(session, ask, now, turned);
      std::lock_guard lock(m_lock);
      Say(ask, outcome, clock());
    }
    else if (read)
    {
      const Result result = Read(session, item, now);
      if (!result.Ok() && result.failure != Failure::NO_ANSWER)
      {
        session.Close();
        turned.result = result;
        return turned;
      }
    }
    else
      return turned;
    if (enough())
      return turned;
  }
  return turned;
}

// -------------------------------------------------------------------------------- what goes with a kind of film

Signal KindNamed(std::string_view id)
{
  for (const auto& [kind, name] : KIND_IDS)
    if (id == name)
      return kind;
  return Signal::NONE;
}

const char* IdOfKind(Signal kind)
{
  for (const auto& [k, name] : KIND_IDS)
    if (k == kind)
      return name;
  return "";
}

KindExtras ReadKinds(std::string_view text)
{
  KindExtras kinds;
  if (text.size() > MOST_KINDS_TEXT)
    return kinds;
  while (!text.empty())
  {
    const size_t end = std::min(text.find(' '), text.size());
    const std::string_view one = text.substr(0, end);
    text.remove_prefix(std::min(end + 1, text.size()));
    const size_t dot = one.find('.');
    const size_t is = one.find('=');
    if (dot == std::string_view::npos || is == std::string_view::npos || is < dot)
      continue;
    const Signal kind = KindNamed(one.substr(0, dot));
    const std::optional<Item> item = ItemOf(one.substr(dot + 1, is - dot - 1));
    const std::string value(one.substr(is + 1));
    if (kind == Signal::NONE || !item || !OfAFilm(*item) || value.empty() || value.size() > 4 ||
        std::ranges::any_of(value, [](char c) { return !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')); }))
      continue;
    Extras& extras = kinds[static_cast<size_t>(kind)];
    if (std::ranges::none_of(extras, [&item](const auto& extra) { return extra.first == *item; }))
      extras.emplace_back(*item, value);
  }
  // (in the order of the items, whatever that of the text: the light before the rest)
  for (Extras& extras : kinds)
    std::ranges::stable_sort(extras, {}, [](const auto& extra) { return extra.first; });
  return kinds;
}

std::string KindsText(const KindExtras& kinds)
{
  std::string text;
  for (const auto& [kind, name] : KIND_IDS)
    for (const auto& [item, value] : kinds[static_cast<size_t>(kind)])
      text += (text.empty() ? "" : " ") + std::string(name) + "." + IdOf(item) + "=" + value;
  return text;
}

std::string KindsWith(std::string_view text, Signal kind, Item item, const std::string& value)
{
  KindExtras kinds = ReadKinds(text);
  if (kind != Signal::NONE)
  {
    Extras& extras = kinds[static_cast<size_t>(kind)];
    std::erase_if(extras, [item](const auto& extra) { return extra.first == item; });
    if (!value.empty())
      extras.emplace_back(item, value);
  }
  return KindsText(ReadKinds(KindsText(kinds)));
}

// ------------------------------------------------------------------------------------- the hours of its light

HoursNotice HoursToSay(int hours, int limit, HoursSaid& said)
{
  if (hours < 0)
    return HoursNotice::NONE;
  const int step = hours / HOURS_EVERY * (HOURS_EVERY / 100);
  const bool counted = said.hundreds >= 0;
  HoursNotice notice = counted && step > said.hundreds ? HoursNotice::EVERY : HoursNotice::NONE;
  if (step < said.hundreds)
    // (a new lamp)
    said.stage = 0;
  said.hundreds = step;
  if (limit != said.limit)
  {
    said.limit = limit;
    said.stage = 0;
  }
  if (limit > 0)
  {
    const int stage = hours >= limit ? 2 : hours >= limit - HOURS_NEAR ? 1 : 0;
    if (stage > said.stage)
      notice = stage == 2 ? HoursNotice::REACHED : HoursNotice::NEAR;
    said.stage = std::max(said.stage, stage);
  }
  return notice;
}

} // namespace PROJECTOR
