/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#include "Parts.h"
#include "ServiceBroker.h"
#include "SoundCurve.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "cores/AudioEngine/Utils/AEPeqDesign.h"
#include "cores/AudioEngine/Utils/AEPeqImport.h"
#include "jobs/JobManager.h"
#include "settings/HadesEqualizer.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Variant.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace HADESWEB::PARTS
{
namespace
{
constexpr unsigned int RATE = 48000;

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

//! The speakers that Kodi is told there are (audiooutput.channels, as the engine reads it)
CAEChannelInfo Speakers()
{
  const int chosen = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  return CAEChannelInfo(static_cast<AEStdChLayout>(std::clamp<int>(chosen, AE_CH_LAYOUT_2_0, AE_CH_LAYOUT_7_1)));
}

// ---------------------------------------------------------------------------------- the equalizer

CVariant Drawn(const AE::PEQ::Filters& filters, const std::vector<AEChannel>& output, unsigned int rate)
{
  std::vector<AEChannel> speakers = output;
  // (those that the file names and this output does not have, too: the page writes the filters again from what it is told)
  for (const auto& channel : filters.profile.channels)
    if (channel.named && channel.speaker != AE_CH_NULL && std::ranges::find(speakers, channel.speaker) == speakers.end())
      speakers.push_back(channel.speaker);
  // (a filter that this rate cannot carry is not in the curve, as it is not in what sounds)
  const auto paths = AE::PEQ::Prepare(filters.profile, filters.loweredDb, speakers, rate);
  CVariant out(CVariant::VariantTypeArray);
  for (size_t i = 0; i < speakers.size(); ++i)
  {
    const auto& channel = filters.profile.For(speakers[i], output);
    CVariant one(CVariant::VariantTypeObject), bands(CVariant::VariantTypeArray), curve(CVariant::VariantTypeArray);
    one["n"] = CAEChannelInfo::GetChName(speakers[i]);
    one["pre"] = channel.preDb - filters.loweredDb;
    for (const auto& band : channel.effects)
    {
      CVariant b(CVariant::VariantTypeArray);
      b.push_back(band.shape == AE::PEQ::Shape::PEAK ? "peak" : band.shape == AE::PEQ::Shape::LOW_SHELF ? "low" : "high");
      b.push_back(band.frequency);
      b.push_back(band.db);
      b.push_back(band.q);
      b.push_back(band.on);
      bands.push_back(std::move(b));
    }
    one["bands"] = std::move(bands);
    for (int k = 0; k < CURVE_POINTS; ++k)
      curve.push_back(std::round(CurveDb(paths[i], CurveHertz(k), rate) * 100.0) / 100.0);
    one["curve"] = std::move(curve);
    // (those that sound the same are told once)
    const auto same = std::find_if(out.begin_array(), out.end_array(),
                                   [&one](const CVariant& o) { return o["bands"] == one["bands"] && o["pre"] == one["pre"]; });
    if (same != out.end_array())
      (*same)["n"] = (*same)["n"].asString() + " " + one["n"].asString();
    else
      out.push_back(std::move(one));
  }
  return out;
}

std::vector<AEChannel> Of(const std::optional<AE::PEQ::Output>& output)
{
  if (output)
    return output->speakers;
  const CAEChannelInfo layout = Speakers();
  std::vector<AEChannel> speakers;
  for (unsigned int i = 0; i < layout.Count(); ++i)
    speakers.push_back(layout[i]);
  return speakers;
}

CVariant Equalizer()
{
  CVariant out(CVariant::VariantTypeObject);
  const auto state = AE::PEQ::StateNow();
  out["can"] = state.has_value();
  if (!state)
    return out;
  out["on"] = state->choice.on;
  out["undo"] = state->previous.has_value();
  // (by its name, and never by its key. Without a key it cannot have one of its own)
  if (!state->place.key.empty())
    out["place"] = state->place.name;
  out["own"] = state->own;
  out["others"] = state->others;
  if (const auto& filters = state->choice.filters)
  {
    out["lowered"] = filters->loweredDb;
    out["speakers"] = Drawn(*filters, Of(state->output), state->output ? state->output->sampleRate : RATE);
  }
  return out;
}

/*!
 * A file of filters that the phone brought: what it says, and with "put", from now on, for what the output plays; with
 * "own", for this output alone. The text of the order is the output that the page showed: for another one, nothing.
 */
void Import(const Order& order, const CAnswer& answer)
{
  if (order.name != "look" && order.name != "put" && order.name != "own")
    return answer(Result::NOT_THAT);
  const auto state = AE::PEQ::StateNow();
  if (!state)
    return answer(Result::NOTHING);
  CServiceBroker::GetJobManager()->Submit(
      [answer, what = order.name, place = order.text, text = std::string(order.Text()), speakers = Of(state->output),
       rate = state->output ? state->output->sampleRate : RATE]
      {
        auto read = AE::PEQ::Import(text);
        CVariant out(CVariant::VariantTypeObject);
        if (const auto* failure = std::get_if<AE::PEQ::Failure>(&read))
        {
          static constexpr std::array NAMES{"large",     "long",   "text",    "empty",       "directive", "channel", "preamp",
                                            "filter",    "kind",   "hertz",   "gain",        "quality",   "many"};
          out["wrong"] = NAMES[std::min(static_cast<size_t>(failure->code), NAMES.size() - 1)];
          out["line"] = static_cast<int>(failure->line);
          return answer(out);
        }
        if (std::holds_alternative<AE::PEQ::InputError>(read))
        {
          out["wrong"] = "large";
          return answer(out);
        }
        const auto filters = std::make_shared<const AE::PEQ::Filters>(std::move(std::get<AE::PEQ::Filters>(read)));
        out["lowered"] = filters->loweredDb;
        out["changes"] = AE::PEQ::ChangesSound(filters->profile);
        out["speakers"] = Drawn(*filters, speakers, rate);
        if (what == "look")
          return answer(out);
        OnApplication(
            [answer, filters, out, own = what == "own", place]
            {
              const auto now = AE::PEQ::StateNow();
              const bool here = now && (now->place.key.empty() ? "" : now->place.name) == place;
              const AE::PEQ::Choice choice{filters, true};
              const bool done = here && (own ? AE::PEQ::ChooseOwn(place, choice) : AE::PEQ::Choose(choice));
              return done ? answer(out) : answer(Result::NOTHING);
            });
      },
      CJob::PRIORITY_NORMAL);
}

int g_changes = 0;
} // namespace

void Sound(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::EQUALIZER:
      return answer(Equalizer());
    case Op::EQUALIZER_ON:
    {
      const auto state = AE::PEQ::StateNow();
      if (!state || !state->choice.filters)
        return answer(Result::NOTHING);
      ++g_changes;
      return answer(AE::PEQ::Choose({state->choice.filters, order.number != 0}) ? Result::DONE : Result::NOTHING);
    }
    case Op::EQUALIZER_IN:
      ++g_changes;
      return Import(order, answer);
    case Op::EQUALIZER_UNDO:
      ++g_changes;
      return answer(AE::PEQ::Undo() ? Result::DONE : Result::NOTHING);
    case Op::EQUALIZER_OWN:
      if (order.name != "own" && order.name != "general")
        return answer(Result::NOT_THAT);
      ++g_changes;
      return answer((order.name == "own" ? AE::PEQ::ChooseOwn(order.text) : AE::PEQ::ChooseGeneral(order.text)) ? Result::DONE
                                                                                                               : Result::NOTHING);
    default:
      return;
  }
}

void TellSound(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject);
  // (the choice of now, by where it is: another one is another object. And whose it is)
  static std::optional<std::tuple<std::shared_ptr<const AE::PEQ::Filters>, std::string, bool, bool>> last;
  const auto state = AE::PEQ::StateNow();
  const auto filters = state ? state->choice.filters : nullptr;
  if (auto now = state ? std::make_tuple(filters, state->place.key, state->own, state->others) : decltype(last)::value_type(); last != now)
  {
    last = std::move(now);
    ++g_changes;
  }
  out["v"] = g_changes;
  out["eq"] = !state || !filters ? "none" : state->choice.on ? "on" : "off";
  out["asis"] = Player()->IsPlaying() && Player()->IsPassthrough();
  tell("sound", Level::PICTURE, out);
}

} // namespace HADESWEB::PARTS
