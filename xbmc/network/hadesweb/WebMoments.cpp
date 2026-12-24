/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#include "Moments.h"
#include "Parts.h"
#include "Phones.h"
#include "ServiceBroker.h"
#include "SettingsList.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "jobs/JobManager.h"
#include "threads/Timer.h"
#include "utils/JSONVariantParser.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace HADESWEB::PARTS
{
namespace
{
constexpr size_t MOST = 12;
constexpr size_t MOST_VALUES = 40;
constexpr size_t MOST_FILE = 256 * 1024;
constexpr int MOST_NUMBER = 1000000000;

struct Moment
{
  int id{0};
  std::string name;
  std::string at; //!< "22:30", or empty: only by hand
  std::vector<std::pair<std::string, std::string>> values;
  std::optional<std::string> profile; //!< for the video that plays then; empty: as the rules say
};
std::vector<Moment> g_moments;
std::unique_ptr<CTimer> g_tick;
int64_t g_looked = 0; //!< when the hours were last looked at, in seconds since 1970
int g_last = 0; //!< the one that was put last
int g_number = 0; //!< the last number that was given, whether that one is still there or not
int g_changes = 0;

//! One of a user of Kodi: that of the profile that is loaded
std::string File()
{
  return CSpecialProtocol::TranslatePath("special://profile/hades-moments.json");
}

CVariant AsJson(const Moment& moment)
{
  CVariant out(CVariant::VariantTypeObject), values(CVariant::VariantTypeArray);
  out["id"] = moment.id;
  out["name"] = moment.name;
  if (!moment.at.empty())
    out["at"] = moment.at;
  if (moment.profile)
    out["profile"] = *moment.profile;
  for (const auto& [id, value] : moment.values)
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(id);
    one.push_back(value);
    values.push_back(std::move(one));
  }
  out["values"] = std::move(values);
  return out;
}

//! \return none: it is not one. Whether each value can be put is asked when it is put: settings come and go
std::optional<Moment> FromJson(const CVariant& in)
{
  Moment moment;
  if (!in.isObject() || !in["name"].isString() || !in["values"].isArray() || in["values"].size() > MOST_VALUES)
    return std::nullopt;
  moment.id = static_cast<int>(in["id"].asInteger());
  moment.name = CleanName(in["name"].asString());
  moment.at = in["at"].asString();
  if (in["profile"].isString() && IsLine(in["profile"].asString()))
    moment.profile = in["profile"].asString();
  if (moment.name.empty() || (!moment.at.empty() && !MinuteOf(moment.at)))
    return std::nullopt;
  for (auto one = in["values"].begin_array(); one != in["values"].end_array(); ++one)
  {
    if (!one->isArray() || one->size() != 2 || !(*one)[0].isString() || !(*one)[1].isString() ||
        !IsName((*one)[0].asString()) || !IsLine((*one)[1].asString()))
      return std::nullopt;
    moment.values.emplace_back((*one)[0].asString(), (*one)[1].asString());
  }
  if (moment.values.empty() && !moment.profile)
    return std::nullopt;
  return moment;
}

void Read()
{
  g_moments.clear();
  g_number = 0;
  ++g_changes;
  std::ifstream file(File(), std::ios::binary);
  if (!file)
    return;
  const std::string text(std::istreambuf_iterator<char>(file), {});
  CVariant all;
  if (text.size() > MOST_FILE || !CJSONVariantParser::Parse(text, all) || !all["moments"].isArray())
  {
    CLog::Log(LOGWARNING, "Hades in the browser: {} is not one of moments, and is not used", File());
    return;
  }
  for (auto one = all["moments"].begin_array(); one != all["moments"].end_array() && g_moments.size() < MOST; ++one)
    if (auto moment = FromJson(*one); moment && moment->id > 0 && moment->id < MOST_NUMBER &&
                                      std::ranges::find(g_moments, moment->id, &Moment::id) == g_moments.end())
      g_moments.push_back(std::move(*moment));
  if (const int64_t number = all["number"].asInteger(); number > 0 && number < MOST_NUMBER)
    g_number = static_cast<int>(number);
}

void Save()
{
  ++g_changes;
  CVariant all(CVariant::VariantTypeObject), moments(CVariant::VariantTypeArray);
  for (const Moment& moment : g_moments)
    moments.push_back(AsJson(moment));
  all["moments"] = std::move(moments);
  all["number"] = g_number;
  // Two changes in a row are two jobs, that could be carried out at once or in the other order: one writes at a time,
  // and only the last
  static std::atomic<uint64_t> last{0};
  CServiceBroker::GetJobManager()->Submit(
      [name = File(), text = Json(all), turn = ++last]
      {
        static std::mutex writing;
        const std::lock_guard lock(writing);
        if (turn != last)
          return;
        // (whole or not at all)
        const std::string next = name + ".new";
        const int fd = open(next.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
        const bool good = fd >= 0 && write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
        if (fd >= 0)
          close(fd);
        if (!good || rename(next.c_str(), name.c_str()) != 0)
          CLog::Log(LOGWARNING, "Hades in the browser: {} could not be saved", name);
      },
      CJob::PRIORITY_NORMAL);
}

//! \param alone at its hour, with nobody asking: nothing that could leave the screen black (Op::MOMENT_SAVE does not
//! let it be saved so), and a notice of what changed
Result Put(const Moment& moment, bool alone)
{
  std::vector<std::pair<std::string, std::string>> values;
  for (const auto& value : moment.values)
  {
    // (one that is not offered now, or that is off with this graphics card, does not keep the others from it)
    const Result can = CheckSettings({value});
    if (can == Result::QUESTION)
      return can;
    if (can == Result::DONE && !(alone && (MayGoBlack(value.first) || TriedAtTheTv(value.first))))
      values.push_back(value);
  }
  g_last = moment.id;
  ++g_changes;
  if (moment.profile)
    ChooseProfile(*moment.profile);
  if (alone)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(66300), StringUtils::Format(Text(66354), moment.name));
  if (!values.empty())
    PutSettings(values, true);
  return Result::DONE;
}

void LookAtTheClock()
{
  if (!g_tick)
    return;
  const int64_t now = std::time(nullptr);
  std::vector<std::optional<int>> minutes;
  for (const Moment& moment : g_moments)
    minutes.push_back(MinuteOf(moment.at));
  // (a clock that was set back, or was not set yet: from now on)
  const int64_t since = g_looked && g_looked <= now ? g_looked : now;
  g_looked = now;
  if (now < CLOCK_IS_SET)
    return;
  if (const auto due = DueNow(minutes, since, now))
  {
    const Moment moment = g_moments[*due];
    Put(moment, true);
  }
}

//! Once every half a minute, and only while there is one with an hour
void KeepTime()
{
  const bool any = std::ranges::any_of(g_moments, [](const Moment& m) { return !m.at.empty(); });
  if (any == (g_tick != nullptr))
    return;
  g_tick.reset();
  if (!any)
    return;
  g_looked = std::time(nullptr);
  g_tick = std::make_unique<CTimer>([] { OnApplication(LookAtTheClock); });
  g_tick->Start(30s, true);
}

Result Keep(const Order& order)
{
  CVariant in;
  if (!CJSONVariantParser::Parse(std::string(order.Text()), in))
    return Result::NOT_THAT;
  auto moment = FromJson(in);
  if (!moment)
    return Result::NOT_THAT;
  for (const auto& value : moment->values)
    if (CheckSettings({value}) == Result::NOT_THAT || (!moment->at.empty() && (MayGoBlack(value.first) || TriedAtTheTv(value.first))))
      return Result::NOT_THAT;
  if (order.name == "new")
  {
    if (g_moments.size() >= MOST)
      return Result::BUSY;
    std::vector<int> numbers;
    for (const Moment& one : g_moments)
      numbers.push_back(one.id);
    moment->id = g_number = NewNumber(numbers, g_number);
    g_moments.push_back(std::move(*moment));
  }
  else
  {
    const auto at = std::ranges::find_if(g_moments, [&order](const Moment& m) { return std::to_string(m.id) == order.name; });
    if (at == g_moments.end())
      return Result::NOTHING;
    moment->id = at->id;
    *at = std::move(*moment);
  }
  Save();
  KeepTime();
  return Result::DONE;
}
} // namespace

void Moments(const Order& order, const CAnswer& answer)
{
  const auto which = std::ranges::find(g_moments, order.number, &Moment::id);
  switch (order.op)
  {
    case Op::MOMENTS:
    {
      CVariant out(CVariant::VariantTypeArray);
      for (const Moment& moment : g_moments)
      {
        CVariant one = AsJson(moment);
        // (as the page shows them: what each setting is called, and its value now)
        CVariant told(CVariant::VariantTypeArray);
        for (const auto& [id, value] : moment.values)
          told.push_back(SettingTold(id));
        one["told"] = std::move(told);
        out.push_back(std::move(one));
      }
      return answer(out);
    }
    case Op::MOMENT:
    {
      if (which == g_moments.end())
        return answer(Result::NOTHING);
      const Moment moment = *which;
      // (answered before: a value that may leave the screen black asks, and does not return until it is answered)
      if (std::ranges::any_of(moment.values, [](const auto& value) { return CheckSettings({value}) == Result::QUESTION; }))
        return answer(Result::QUESTION);
      answer(Result::DONE);
      Put(moment, false);
      return;
    }
    case Op::MOMENT_SAVE:
      return answer(Keep(order));
    case Op::MOMENT_OUT:
      if (which == g_moments.end())
        return answer(Result::NOTHING);
      g_moments.erase(which);
      Save();
      KeepTime();
      return answer(Result::DONE);
    default:
      return;
  }
}

void TellMoments(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject), all(CVariant::VariantTypeArray);
  out["v"] = g_changes;
  out["last"] = g_last;
  for (const Moment& moment : g_moments)
  {
    CVariant one(CVariant::VariantTypeObject);
    one["id"] = moment.id;
    one["name"] = moment.name;
    if (!moment.at.empty())
      one["at"] = moment.at;
    all.push_back(std::move(one));
  }
  out["all"] = std::move(all);
  tell("moments", Level::PICTURE, out);
}

void StartMoments()
{
  Read();
  KeepTime();
}

void StopMoments()
{
  g_tick.reset();
  g_moments.clear();
  g_last = 0;
}

} // namespace HADESWEB::PARTS
