/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "Phones.h"
#include "ServiceBroker.h"
#include "SoundCurve.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "cores/AudioEngine/Utils/AERoomFile.h"
#include "jobs/JobManager.h"
#include "settings/HadesRoom.h"
#include "threads/Timer.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace std::chrono_literals;

/*!
 * \file
 * \brief Hades: the correction of the room on the page (settings/HadesRoom.h has the same on the TV): its files come from
 *        the phone, what they do is seen before it is heard, and what plays goes on meanwhile.
 *
 * The files are kept in memory, never on a disk, and only until they are used: what is played is what was read of them. A
 * name is one that a text of them says, and nothing is ever opened by it.
 */
namespace HADESWEB::PARTS
{
namespace
{
using namespace AE::ROOM;
using CorrectionRoom = AE::ROOM::Room;

static_assert(MOST_ROOM == MAX_BYTES, "what the page says before it sends a file");
constexpr size_t MOST_BROUGHT = 128 * 1024 * 1024; //!< bytes of all the files of one correction
constexpr size_t MOST_FILES = 64;
constexpr size_t MOST_NAME = 255; //!< bytes, as on a disk
constexpr auto KEPT = 5min; //!< the files that nobody used

struct Brought
{
  std::string name;
  std::shared_ptr<const Bytes> bytes;
};

//! What a phone brought to look at: one phone at a time, the last one that began
struct Tray
{
  PhoneId from{};
  std::vector<Brought> files;
  std::shared_ptr<std::atomic<bool>> stop; //!< of the job that reads them
  std::optional<CVariant> said; //!< what came of it
  std::shared_ptr<const CorrectionRoom> room; //!< ... and the correction, if it is one
};
Tray g_tray;
std::unique_ptr<CTimer> g_forget;
int g_changes{0};

//! What the page was told of the one in use, and on which output
struct
{
  std::shared_ptr<const CorrectionRoom> room;
  AE::SOUND::Output output;
  CVariant what;
} g_told;
std::optional<std::tuple<std::shared_ptr<const CorrectionRoom>, AE::SOUND::Output>> g_inUse;

//! What was read of the files does not count any more
void Unread()
{
  if (g_tray.stop)
    *g_tray.stop = true;
  g_tray.stop.reset();
  g_tray.said.reset();
  g_tray.room.reset();
}

void Empty()
{
  Unread();
  g_tray = {};
}

//! In a while, unless something is done with it before
void ForgetLater()
{
  if (!g_forget)
    g_forget = std::make_unique<CTimer>([] { OnApplication(Empty); });
  if (!g_forget->Restart())
    g_forget->Start(KEPT);
}

// ---------------------------------------------------------------------------------- what one does

//! A text or a name of a disk that was not written in UTF-8 has the letters of western Europe, one byte each. (one that
//! is sent as it is takes with it all that goes to the page together)
std::string AsUtf8(const std::string& name)
{
  if (IsUtf8(name))
    return name;
  std::string out;
  for (const char c : name)
  {
    const auto byte = static_cast<uint8_t>(c);
    if (byte < 0x80)
      out += c;
    else
      (out += static_cast<char>(0xC0 | byte >> 6)) += static_cast<char>(0x80 | (byte & 0x3F));
  }
  return out;
}

//! What it does to each speaker of an output, for the page to draw. It takes a while: not for the application thread
CVariant Told(const CorrectionRoom& room, const AE::SOUND::Output& output)
{
  CVariant out(CVariant::VariantTypeObject), rates(CVariant::VariantTypeArray), speakers(CVariant::VariantTypeArray);
  const Look look = LookAt(room, output);
  const auto heard = Listen(room, output.speakers, output.sampleRate);
  out["name"] = AsUtf8(room.name);
  out["lowered"] = room.loweredDb;
  out["rate"] = output.sampleRate;
  out["fits"] = look.known;
  out["refused"] = look.refused;
  out["delay"] = look.delayMs;
  for (const auto& version : room.versions)
    rates.push_back(version.sampleRate);
  out["rates"] = std::move(rates);
  if (heard)
    out["used"] = heard->version->sampleRate;
  std::array<double, CURVE_POINTS> hertz;
  for (int k = 0; k < CURVE_POINTS; ++k)
    hertz[k] = CurveHertz(k);
  // (those that have the same filter are told once, by all their names)
  struct Kind
  {
    size_t points{0};
    std::vector<std::string> from; //!< where it hears the sound of others: whose
    std::vector<double> curve;
    std::string names;
    bool IsAs(const Kind& o) const { return points == o.points && from == o.from && curve == o.curve; }
  };
  std::vector<Kind> kinds;
  for (size_t i = 0; i < output.speakers.size(); ++i)
  {
    const std::string name = CAEChannelInfo::GetChName(output.speakers[i]);
    Kind one;
    if (heard && !heard->speakers[i].empty())
    {
      for (const auto* route : heard->speakers[i])
      {
        one.points = std::max(one.points, heard->version->filters[route->filter].size());
        if (route->from != AE_CH_NULL)
          one.from.push_back(CAEChannelInfo::GetChName(route->from));
      }
      if (one.from == std::vector{name})
        one.from.clear();
      // (with what everything is lowered: it is what is heard, and nothing goes over 0)
      for (const double db : Response(*heard, i, hertz))
        one.curve.push_back(std::round((db - room.loweredDb) * 100.0) / 100.0);
    }
    if (const auto same = std::ranges::find_if(kinds, [&one](const Kind& o) { return o.IsAs(one); }); same != kinds.end())
      same->names += " " + name;
    else
    {
      one.names = name;
      kinds.push_back(std::move(one));
    }
  }
  for (const auto& kind : kinds)
  {
    CVariant one(CVariant::VariantTypeObject);
    one["n"] = kind.names;
    if (!kind.curve.empty())
    {
      one["points"] = static_cast<uint64_t>(kind.points);
      if (!kind.from.empty())
        one["from"] = kind.from;
      CVariant curve(CVariant::VariantTypeArray);
      for (const double db : kind.curve)
        curve.push_back(db);
      one["curve"] = std::move(curve);
    }
    speakers.push_back(std::move(one));
  }
  out["speakers"] = std::move(speakers);
  return out;
}

//! The one in use, and what it does. It is worked out once for each output that it plays on
void InUse(const CAnswer& answer)
{
  const auto state = StateNow();
  if (!state || !state->choice.filters)
    return answer(CVariant(CVariant::VariantTypeObject));
  const auto now = OutputOf(*state);
  if (g_told.room == state->choice.filters && g_told.output == now)
    return answer(g_told.what);
  CServiceBroker::GetJobManager()->Submit(
      [answer, now, filters = state->choice.filters]
      {
        CVariant out(CVariant::VariantTypeObject);
        out["now"] = Told(*filters, now);
        OnApplication(
            [answer, now, filters, out]
            {
              answer(out);
              // (another one may be in use by now)
              if (g_inUse == std::make_tuple(filters, now))
                g_told = {filters, now, out};
            });
      },
      CJob::PRIORITY_NORMAL);
}

// ---------------------------------------------------------------------------------- the files of a phone

//! The one with that name. Files of Windows are named in capitals or not, as it comes
std::variant<Problem, std::string> Find(const std::vector<Brought>& files, const std::string& named)
{
  const std::string name = AsUtf8(named);
  auto found = std::ranges::find(files, name, &Brought::name);
  if (found == files.end())
    found = std::ranges::find_if(files, [&name](const Brought& one) { return StringUtils::EqualsNoCase(one.name, name); });
  if (found == files.end())
    return Problem{Code::UNREADABLE};
  return std::string(found->bytes->begin(), found->bytes->end());
}

/*!
 * A file for a correction, that is only kept: "first" leaves what was brought before. The text is its name, with which
 * another one of them can call it.
 */
Result Bring(const Order& order)
{
  const std::string_view name = std::string_view(order.text).substr(order.text.find_last_of("/\\") + 1);
  if ((order.name != "first" && order.name != "next") || name.empty() || name.size() > MOST_NAME || order.File().empty())
    return Result::NOT_THAT;
  if (order.name == "first" || g_tray.from != order.from)
    Empty();
  else
    Unread();
  g_tray.from = order.from;
  std::erase_if(g_tray.files, [&name](const Brought& one) { return one.name == name; });
  size_t size = order.File().size();
  for (const auto& one : g_tray.files)
    size += one.bytes->size();
  if (g_tray.files.size() >= MOST_FILES || size > MOST_BROUGHT)
    return Result::BUSY;
  g_tray.files.push_back({std::string(name), order.file});
  ForgetLater();
  return Result::DONE;
}

/*!
 * What the file with that name does, with those that it needs. The longest ones take some seconds to read, so that it is
 * told to whoever asks later, with no name. What is wrong is told with where it is, for the page to say it: a file that is
 * missing can come next, and the others are still here.
 */
void Read(const Order& order, const CAnswer& answer)
{
  if (g_tray.from != order.from)
    return answer(Result::NOTHING);
  if (order.text.empty())
    return g_tray.said ? answer(*g_tray.said) : answer(g_tray.stop ? Result::BUSY : Result::NOTHING);
  const auto state = StateNow();
  if (!state || g_tray.files.empty())
    return answer(Result::NOTHING);
  Unread();
  const auto stop = g_tray.stop = std::make_shared<std::atomic<bool>>(false);
  ForgetLater();
  CServiceBroker::GetJobManager()->Submit(
      [stop, files = g_tray.files, name = order.text, output = OutputOf(*state)]
      {
        auto read = LoadRoom(name, [&files](const std::string& one) { return Find(files, one); }, *stop);
        CVariant out(CVariant::VariantTypeObject);
        std::shared_ptr<const CorrectionRoom> room;
        if (const auto* problem = std::get_if<Problem>(&read))
        {
          static constexpr std::array NAMES{"stopped", "missing", "large", "wave", "damaged", "silent", "long", "speakers", "line", "missing"};
          static_assert(NAMES.size() == static_cast<size_t>(Code::MISSING) + 1);
          out["why"] = NAMES[std::min(static_cast<size_t>(problem->code), NAMES.size() - 1)];
          out["line"] = static_cast<int>(problem->line);
          // (it is what a text says: anything can be there)
          if (const std::string named = AsUtf8(problem->name); !named.empty() && named.size() <= MOST_NAME && IsLine(named))
            out["name"] = named;
        }
        else
        {
          auto& good = std::get<CorrectionRoom>(read);
          // (the TV shows it too)
          good.name = CleanName(good.name, 80);
          if (good.name.empty())
            good.name = "Room";
          room = std::make_shared<const CorrectionRoom>(std::move(good));
          out["now"] = Told(*room, output);
        }
        OnApplication(
            [stop, room, out]
            {
              if (*stop || g_tray.stop != stop)
                return;
              g_tray.said = out;
              g_tray.room = room;
              // (what was read of the files is all that is needed of them)
              if (room)
                g_tray.files.clear();
              ForgetLater();
            });
      },
      CJob::PRIORITY_NORMAL);
  answer(Result::DONE);
}

//! The text is the output that the page showed: for another one, nothing
bool Do(const Order& order, const std::optional<Control::State>& state)
{
  if (order.name == "undo")
    return Undo(order.text);
  if (order.name == "out")
    return Choose(order.text, {});
  if (order.name == "use")
  {
    if (!g_tray.room || g_tray.from != order.from || !Choose(order.text, {g_tray.room, true}))
      return false;
    CLog::Log(LOGINFO, "Hades in the browser: a room correction came from a phone: {}", g_tray.room->name);
    Empty();
    return true;
  }
  return state && state->choice.filters && Choose(order.text, {state->choice.filters, order.name == "on"});
}
} // namespace

void Room(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::ROOM:
      return InUse(answer);
    case Op::ROOM_FILE:
      return answer(Bring(order));
    case Op::ROOM_LOOK:
      return Read(order, answer);
    default: // Op::ROOM_DO
      if (order.name != "use" && order.name != "on" && order.name != "off" && order.name != "undo" && order.name != "out")
        return answer(Result::NOT_THAT);
      return answer(Do(order, StateNow()) ? Result::DONE : Result::NOTHING);
  }
}

void TellRoom(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject);
  const auto state = StateNow();
  // (the page asks again what it does when it is another one, or another output)
  if (auto now = state ? std::optional(std::make_tuple(state->choice.filters, OutputOf(*state))) : std::nullopt; g_inUse != now)
  {
    g_inUse = std::move(now);
    g_told = {};
    ++g_changes;
  }
  out["v"] = g_changes;
  out["can"] = state && !state->place.key.empty();
  out["place"] = state ? state->place.name : "";
  out["on"] = state && state->choice.on;
  out["undo"] = state && state->previous.has_value();
  if (state && state->choice.filters)
    out["name"] = AsUtf8(state->choice.filters->name);
  tell("room", Level::PICTURE, out);
}

void StopRoom()
{
  if (g_forget)
    g_forget->Stop(true);
  g_forget.reset();
  Empty();
  g_inUse.reset();
  g_told = {};
}

} // namespace HADESWEB::PARTS
