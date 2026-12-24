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
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "jobs/JobManager.h"
#include "settings/HadesSpeakers.h"
#include "utils/Variant.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades: the speakers on the page: a sound in each one, and how loud it is, how far and what it does with the bass
 *        (settings/HadesSpeakers.h has the same on the TV).
 */
namespace HADESWEB::PARTS
{
namespace
{
using namespace AE::SPEAKERS;

constexpr std::array<std::string_view, 4> GROUPS{"front", "centre", "side", "back"}; // as they are in enum class Group
constexpr int64_t SOUNDS_MS = 2500; //!< after each time that it is asked for

bool Playing()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlaying();
}

// ---------------------------------------------------------------------------------- a sound in each one

/*!
 * The sound of the test. Asked for again before it ends, it goes on, or passes to another speaker without a cut: whoever
 * moves a level hears it all the time.
 */
class CVoice
{
public:
  struct Wanted
  {
    std::vector<AEChannel> speakers;
    bool louder{true};
    AEChannel speaker{AE_CH_NULL};
    int64_t until{0};
  };

  void Play(Wanted&& wanted)
  {
    const std::lock_guard lock(m_mutex);
    m_wanted = std::move(wanted);
    ++m_asked;
    if (std::exchange(m_runs, true))
      return;
    CServiceBroker::GetJobManager()->Submit([this] { Run(); }, CJob::PRIORITY_DEDICATED);
  }
  void Hush()
  {
    const std::lock_guard lock(m_mutex);
    m_wanted.until = 0;
  }
  //! Which one sounds
  std::optional<AEChannel> Sounds()
  {
    const std::lock_guard lock(m_mutex);
    return Clock() < m_wanted.until ? std::optional(m_wanted.speaker) : std::nullopt;
  }

private:
  void Run()
  {
    while (true)
    {
      Wanted now;
      int asked;
      {
        const std::lock_guard lock(m_mutex);
        now = m_wanted;
        asked = m_asked;
      }
      PlayTest(now.speakers, now.louder,
               [this, &now]() -> std::optional<AEChannel>
               {
                 // (a film that starts has the output for itself)
                 if (Playing())
                   Hush();
                 const std::lock_guard lock(m_mutex);
                 const bool same = m_wanted.speakers == now.speakers && m_wanted.louder == now.louder;
                 return same && Clock() < m_wanted.until ? std::optional(m_wanted.speaker) : std::nullopt;
               });
      const std::lock_guard lock(m_mutex);
      // (asked for while this one was ending, or for other speakers)
      if (m_asked == asked || Clock() >= m_wanted.until)
      {
        m_wanted.until = 0;
        m_runs = false;
        return;
      }
    }
  }

  std::mutex m_mutex;
  Wanted m_wanted;
  int m_asked{0};
  bool m_runs{false};
};

CVoice& Voice()
{
  static CVoice voice;
  return voice;
}

SpeakerSet SetOf(const std::optional<Control::State>& state)
{
  return state && state->choice.filters ? *state->choice.filters : SpeakerSet{};
}

//! False: something else has the output
bool Sound(AEChannel speaker, const SpeakerSet& set)
{
  if (Playing())
    return false;
  Voice().Play({Present(), set.louder, speaker, Clock() + SOUNDS_MS});
  return true;
}

// ---------------------------------------------------------------------------------- how they are

//! "fl", as an order names it
std::string Named(AEChannel speaker)
{
  std::string name(NameOf(speaker));
  std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
  return name;
}

template<class T>
bool Read(std::string_view word, T& value)
{
  const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
  return error == std::errc() && end == word.data() + word.size();
}

//! The one that a phone put last: a further step of the same change is only of that one
struct
{
  PhoneId from{};
  std::string name; //!< empty: none
  std::shared_ptr<const SpeakerSet> set; //!< what it left. None: as they are when nobody has said anything
} g_last;

/*!
 * One value: "fl.db", "fl.metres", "front.cut" or "louder". The text is the value, whether it is one more step of the
 * same change (1: a finger that has not let go) and the output that the page showed: for another one, nothing.
 */
Result Put(const Order& order)
{
  std::string_view rest = order.text;
  const auto word = [&rest]
  {
    const std::string_view one = rest.substr(0, rest.find(' '));
    rest.remove_prefix(std::min(one.size() + 1, rest.size()));
    return one;
  };
  double value = 0;
  int further = 0;
  if (!Read(word(), value) || !std::isfinite(value) || !Read(word(), further) || (further != 0 && further != 1))
    return Result::NOT_THAT;

  const auto state = StateNow();
  const std::vector<AEChannel> present = Present();
  SpeakerSet set = SetOf(state);
  std::optional<AEChannel> heard;
  const size_t dot = std::min(order.name.find('.'), order.name.size());
  const std::string_view whose = std::string_view(order.name).substr(0, dot), what = std::string_view(order.name).substr(dot);
  if (order.name == "louder")
  {
    if (value != 0 && value != 1)
      return Result::NOT_THAT;
    set.louder = value == 1;
  }
  else if (what == ".cut")
  {
    const auto group = std::ranges::find(GROUPS, whose);
    if (group == GROUPS.end() || (value != 0 && !(value >= MIN_CUT && value <= MAX_CUT)) || value != std::floor(value))
      return Result::NOT_THAT;
    // (their bass would go nowhere)
    if (value != 0 && std::ranges::find(present, AE_CH_LFE) == present.end())
      return Result::NOTHING;
    set.cuts[group - GROUPS.begin()] = static_cast<unsigned int>(value);
  }
  else
  {
    const auto speaker = std::ranges::find(present, whose, Named);
    if (speaker == present.end() || whose.empty())
      return Result::NOT_THAT;
    auto how = set.Of(*speaker);
    if (what == ".db" && std::abs(value) <= MAX_DB)
      how.db = std::round(value * 2) / 2 + 0.;
    else if (what == ".metres" && value >= MIN_METRES && value <= MAX_METRES)
      how.metres = std::round(value * 10) / 10;
    else
      return Result::NOT_THAT;
    set.Put(*speaker, how);
    heard = *speaker;
  }

  const std::string place(rest);
  const bool same = further && state && g_last.name == order.name && g_last.from == order.from &&
                    g_last.set == state->choice.filters;
  Choice choice;
  if (set.ChangesSound())
    choice = {std::make_shared<const SpeakerSet>(set), true};
  const auto now = choice.filters;
  if (!Choose(place, std::move(choice), same))
    return Result::NOTHING;
  g_last = {order.from, order.name, now};
  if (heard)
    Sound(*heard, set);
  return Result::DONE;
}
} // namespace

void Speakers(const Order& order, const CAnswer& answer)
{
  const auto done = [&answer](bool good) { answer(good ? Result::DONE : Result::NOTHING); };
  if (order.op == Op::SPEAKERS_PUT)
    return answer(Put(order));
  const auto state = StateNow();
  if (order.op == Op::SPEAKER)
  {
    if (order.number < 0)
    {
      Voice().Hush();
      return answer(Result::DONE);
    }
    const auto present = Present();
    return static_cast<size_t>(order.number) < present.size() ? done(Sound(present[order.number], SetOf(state)))
                                                              : answer(Result::NOT_THAT);
  }
  // Op::SPEAKERS_DO
  if (order.name == "undo")
    return done(Undo(order.text));
  if (order.name == "normal")
    return done(Choose(order.text, {}));
  if (order.name != "on" && order.name != "off")
    return answer(Result::NOT_THAT);
  done(state && state->choice.filters && Choose(order.text, {state->choice.filters, order.name == "on"}));
}

void TellSpeakers(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject), at(CVariant::VariantTypeArray), cuts(CVariant::VariantTypeArray);
  const auto state = StateNow();
  const SpeakerSet set = SetOf(state);
  const auto present = Present();
  const auto sounds = Voice().Sounds();
  out["can"] = state && !state->place.key.empty();
  out["place"] = state ? state->place.name : "";
  out["on"] = state && state->choice.on;
  out["any"] = state && state->choice.filters;
  out["undo"] = state && state->previous.has_value();
  out["lowered"] = set.LoweredDb();
  out["louder"] = set.louder;
  out["bass"] = set.MovesBass();
  out["sub"] = std::ranges::find(present, AE_CH_LFE) != present.end();
  out["speaks"] = -1;
  for (const auto speaker : present)
  {
    const auto how = set.Of(speaker);
    const auto group = GroupOf(speaker);
    CVariant one(CVariant::VariantTypeObject);
    one["n"] = CAEChannelInfo::GetChName(speaker);
    if (group)
      one["g"] = std::string(GROUPS[static_cast<size_t>(*group)]);
    one["db"] = how.db;
    one["m"] = how.metres;
    if (speaker == sounds)
      out["speaks"] = static_cast<int>(at.size());
    at.push_back(std::move(one));
  }
  for (const auto cut : set.cuts)
    cuts.push_back(cut);
  out["at"] = std::move(at);
  out["cuts"] = std::move(cuts);
  tell("speakers", Level::PICTURE, out);
}

void StopSpeakers()
{
  Voice().Hush();
  g_last = {};
}

} // namespace HADESWEB::PARTS
