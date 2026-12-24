/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AERoomDesign.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <map>
#include <numbers>
#include <numeric>
#include <tuple>

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace AE::ROOM
{
namespace
{
// Where the sound of a speaker is in an output. With one pair of surrounds, some
// systems call it the back and others the side: a correction that only has the other
// pair means this one. And before Windows had a name for the sides of 7.1, its files
// called them left and right of the center.
std::optional<size_t> Place(AEChannel speaker,
                            std::span<const AEChannel> output,
                            const Version& version)
{
  static constexpr std::pair<AEChannel, AEChannel> SAME[]{
      {AE_CH_BL, AE_CH_SL}, {AE_CH_BR, AE_CH_SR},   {AE_CH_SL, AE_CH_BL},
      {AE_CH_SR, AE_CH_BR}, {AE_CH_FLOC, AE_CH_SL}, {AE_CH_FROC, AE_CH_SR}};
  const auto find = [&](AEChannel wanted) -> std::optional<size_t>
  {
    const auto found = std::find(output.begin(), output.end(), wanted);
    return found == output.end() ? std::nullopt : std::optional<size_t>(found - output.begin());
  };
  if (const auto own = find(speaker))
    return own;
  // (with one pair of surrounds, that pair is for the back ones of such a file)
  if ((speaker == AE_CH_FLOC || speaker == AE_CH_FROC) && !(find(AE_CH_BL) && find(AE_CH_SL)))
    return {};
  for (const auto& [name, other] : SAME)
    if (name == speaker &&
        std::none_of(version.routes.begin(), version.routes.end(),
                     [&](const Route& route) { return route.from == other || route.to == other; }))
      return find(other);
  return {};
}

// The version for this rate. Otherwise one that has more, which loses nothing.
const Version& Closest(const Room& room, unsigned int sampleRate)
{
  for (const auto& version : room.versions)
    if (version.sampleRate >= sampleRate)
      return version;
  return room.versions.back();
}

// The same filter for another rate. It keeps a little silence before it: the first
// sample of a filter that starts with its main sound is not one moment any more.
std::vector<float> Resample(const std::vector<float>& filter, unsigned int from, unsigned int to)
{
  const unsigned int same = std::gcd(from, to);
  const unsigned int in = from / same;
  const unsigned int out = to / same;
  // (as many as half of what the resampler looks at, in groups of `in` frames)
  const size_t kept = 64 / std::min(in, out) + 1;
  const size_t dropped = kept;
  std::vector<double> source((kept + dropped) * in);
  source.insert(source.end(), filter.begin(), filter.end());
  source.resize(source.size() + (dropped + kept) * in);

  SwrContext* context = nullptr;
  const AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
  std::vector<float> made;
  if (swr_alloc_set_opts2(&context, &mono, AV_SAMPLE_FMT_DBL, static_cast<int>(to), &mono,
                          AV_SAMPLE_FMT_DBL, static_cast<int>(from), 0, nullptr) == 0)
  {
    av_opt_set_int(context, "filter_size", 128, 0);
    av_opt_set_int(context, "exact_rational", 1, 0);
    av_opt_set_int(context, "linear_interp", 0, 0);
    av_opt_set_double(context, "cutoff", 0.97, 0);
    av_opt_set_sample_fmt(context, "internal_sample_fmt", AV_SAMPLE_FMT_DBLP, 0);
    if (swr_init(context) == 0)
    {
      std::vector<double> result(source.size() * to / from + 4096);
      const auto* bytes = reinterpret_cast<const uint8_t*>(source.data());
      auto* place = reinterpret_cast<uint8_t*>(result.data());
      const int first = swr_convert(context, &place, static_cast<int>(result.size()), &bytes,
                                    static_cast<int>(source.size()));
      if (first >= 0)
      {
        place = reinterpret_cast<uint8_t*>(result.data() + first);
        const int last =
            swr_convert(context, &place, static_cast<int>(result.size()) - first, nullptr, 0);
        result.resize(first + std::max(last, 0));
        const size_t skip = dropped * out;
        // Each sample of a filter stands for less time at a higher rate.
        for (size_t i = skip; i < result.size(); ++i)
          made.push_back(static_cast<float>(result[i] * from / to));
      }
    }
  }
  swr_free(&context);
  return made;
}

// What a filter makes of each frequency: the first `count` of a transform of `length` points,
// one after another in groups. FFmpeg has no fast way for more than PART of them, so that a
// longer one is made of several.
constexpr int PART = 65536;
bool Transform(const std::vector<float>& filter, int length, size_t count, const auto& use)
{
  const int part = std::min(length, PART);
  const int parts = length / part;
  AVTXContext* context = nullptr;
  av_tx_fn run{};
  const double scale = 1;
  if (av_tx_init(&context, &run, AV_TX_DOUBLE_FFT, 0, part, &scale, AV_TX_UNALIGNED) < 0)
    return false;
  std::vector<std::complex<double>> time(part + 16);
  std::vector<std::complex<double>> bins(part + 16);
  for (int first = 0; first < parts; ++first)
  {
    std::fill(time.begin(), time.end(), 0.);
    const auto turn = std::polar(1., -2 * std::numbers::pi * first / length);
    std::complex<double> now = 1;
    for (size_t i = 0; i < filter.size(); ++i)
    {
      if (i % 1024 == 0)
        now = std::polar(1., -2 * std::numbers::pi * first * static_cast<double>(i) / length);
      time[i % part] += static_cast<double>(filter[i]) * now;
      now *= turn;
    }
    run(context, bins.data(), time.data(), sizeof(std::complex<double>));
    for (int i = 0; i < part && i * parts + first < static_cast<int>(count); ++i)
      use(i * parts + first, bins[i]);
  }
  av_tx_uninit(&context);
  return true;
}

// The loudest that the sum of some filters can make a frequency, whatever each one gets.
double Loudest(const Version& version, const std::vector<const Route*>& routes)
{
  size_t longest = 0;
  for (const auto* route : routes)
    longest = std::max(longest, version.filters[route->filter].size());
  int length = 64;
  while (static_cast<size_t>(length) < 4 * longest)
    length *= 2;
  std::vector<double> levels(length / 2 + 1);
  for (const auto* route : routes)
    if (!Transform(version.filters[route->filter], length, levels.size(),
                   [&](int i, std::complex<double> value)
                   { levels[i] += std::abs(route->level) * std::abs(value); }))
      return 1;

  const auto top = std::max_element(levels.begin(), levels.end());
  double best = *top;
  // The highest point can be between two of these.
  const auto exact = [&](double place)
  {
    double sum = 0;
    const auto turn = std::polar(1., -2 * std::numbers::pi * place / length);
    for (const auto* route : routes)
    {
      const auto& filter = version.filters[route->filter];
      std::complex<double> total = 0;
      for (auto value = filter.rbegin(); value != filter.rend(); ++value)
        total = total * turn + static_cast<double>(*value);
      sum += std::abs(route->level) * std::abs(total);
    }
    return sum;
  };
  double low = static_cast<double>(top - levels.begin()) - 1;
  double high = low + 2;
  for (int i = 0; i < 12; ++i)
  {
    const double a = low + (high - low) / 3;
    const double b = high - (high - low) / 3;
    const double x = exact(a);
    const double y = exact(b);
    best = std::max({best, x, y});
    (x < y ? low : high) = x < y ? a : b;
  }
  return best;
}

size_t Peak(const std::vector<float>& filter)
{
  return std::max_element(filter.begin(), filter.end(),
                          [](float a, float b) { return std::abs(a) < std::abs(b); }) -
         filter.begin();
}
} // namespace

std::optional<Heard> Listen(const Room& room,
                            std::span<const AEChannel> speakers,
                            unsigned int sampleRate)
{
  if (room.versions.empty())
    return {};
  const auto& version = Closest(room, sampleRate);
  Heard heard{&version, std::vector<std::vector<const Route*>>(speakers.size())};
  bool any = false;
  for (const auto& route : version.routes)
  {
    if (route.from == AE_CH_NULL)
    {
      for (auto& speaker : heard.speakers)
        speaker.push_back(&route);
      any |= !speakers.empty();
      continue;
    }
    const auto from = Place(route.from, speakers, version);
    const auto to = Place(route.to, speakers, version);
    if (from && to)
    {
      heard.speakers[*to].push_back(&route);
      any = true;
    }
    // Sound that this output has would go nowhere.
    else if (from)
      return {};
  }
  return any ? std::optional(std::move(heard)) : std::nullopt;
}

std::optional<Plan> Prepare(const Room& room,
                            std::span<const AEChannel> speakers,
                            unsigned int sampleRate)
{
  const auto heard = Listen(room, speakers, sampleRate);
  if (!heard)
    return {};
  const auto& version = *heard->version;
  const float lowered = static_cast<float>(std::pow(10., -room.loweredDb / 20));
  std::vector<std::vector<float>> made(version.filters.size());

  Plan plan;
  std::map<std::tuple<size_t, double, double>, size_t> known;
  std::optional<size_t> first; // When the first speaker gives its main sound.
  std::optional<size_t> subwoofer;
  for (size_t to = 0; to < speakers.size(); ++to)
  {
    float loudest = 0;
    size_t main = 0;
    for (const auto* route : heard->speakers[to])
    {
      auto& filter = made[route->filter];
      if (filter.empty())
        filter = version.sampleRate == sampleRate
                     ? version.filters[route->filter]
                     : Resample(version.filters[route->filter], version.sampleRate, sampleRate);
      if (filter.empty())
        return {};
      const auto [entry, added] =
          known.try_emplace({route->filter, route->level, route->delayMs}, plan.filters.size());
      if (added)
      {
        const auto delay = std::lround(route->delayMs * sampleRate / 1000);
        auto& taps = plan.filters.emplace_back(delay);
        for (const float value : filter)
          taps.push_back(static_cast<float>(static_cast<double>(value) * route->level) * lowered);
      }
      const size_t from = route->from == AE_CH_NULL ? to : *Place(route->from, speakers, version);
      plan.paths.push_back({from, to, entry->second});
      const auto& taps = plan.filters[entry->second];
      const size_t peak = Peak(taps);
      if (std::abs(taps[peak]) > loudest)
      {
        loudest = std::abs(taps[peak]);
        main = peak;
      }
    }
    if (heard->speakers[to].empty())
      continue;
    auto& when = speakers[to] == AE_CH_LFE ? subwoofer : first;
    when = std::min(when.value_or(main), main);
  }
  plan.delay = first.value_or(subwoofer.value_or(0));
  plan.speakers.assign(speakers.size(), {plan.delay, lowered});
  plan.length = plan.delay + 1;
  for (const auto& taps : plan.filters)
  {
    const float quiet = std::abs(taps[Peak(taps)]) * 1.e-5f;
    const auto last =
        std::find_if(taps.rbegin(), taps.rend(), [&](float tap) { return std::abs(tap) > quiet; });
    plan.length = std::max<size_t>(plan.length, taps.rend() - last);
  }
  return plan;
}

std::vector<double> Response(const Heard& heard, size_t speaker, std::span<const double> hertz)
{
  const auto& all = heard.speakers[speaker];
  if (all.empty())
    return {};
  const auto own = [](const Route* route)
  { return route->from == AE_CH_NULL || route->from == route->to; };
  const auto first = std::find_if(all.begin(), all.end(), own);
  const auto* one = first == all.end() ? all.front() : *first;

  const double rate = heard.version->sampleRate;
  int length = PART;
  while (length < rate)
    length *= 2;
  std::vector<std::complex<double>> sum(length / 2 + 1);
  for (const auto* route : all)
  {
    if (route != one && !(own(one) ? own(route) : route->from == one->from))
      continue;
    const double turn = -2 * std::numbers::pi * route->delayMs / 1000 * rate / length;
    if (!Transform(heard.version->filters[route->filter], length, sum.size(),
                   [&](int i, std::complex<double> value)
                   { sum[i] += route->level * std::polar(1., turn * i) * value; }))
      return {};
  }

  std::vector<double> levels;
  const double half = std::exp2(1. / 24);
  for (const double frequency : hertz)
  {
    const double place = frequency * length / rate;
    const auto last = std::min<int64_t>(std::llround(place * half), length / 2);
    double power = 0;
    int64_t count = 0;
    for (auto i = std::llround(place / half); i <= last; ++i, ++count)
      power += std::norm(sum[i]);
    levels.push_back(count == 0 || power == 0
                         ? SILENCE_DB
                         : std::max(SILENCE_DB, 10 * std::log10(power / count)));
  }
  return levels;
}

double MissingDb(const Room& room)
{
  double loudest = 1;
  for (const auto& version : room.versions)
  {
    std::map<AEChannel, std::vector<const Route*>> speakers;
    for (const auto& route : version.routes)
      speakers[route.to].push_back(&route);
    for (const auto& [speaker, routes] : speakers)
      loudest = std::max(loudest, Loudest(version, routes));
  }
  const double missing = 20 * std::log10(loudest);
  return missing <= 0.05 ? 0 : std::ceil(missing * 10 - 1.e-5) / 10;
}

std::unique_ptr<Processor> Correction::Make(const Room* room, const SOUND::Output& output)
{
  bool refused = false;
  if (auto plan = room ? Prepare(*room, output.speakers, output.sampleRate) : std::nullopt)
  {
    auto processor = std::make_unique<Processor>(std::move(*plan), output.sampleRate);
    if (processor->Cost() < MAX_COST)
      return processor;
    refused = true;
  }
  return std::make_unique<Processor>(Plan{std::vector<Plan::Plain>(output.speakers.size())},
                                     output.sampleRate, refused);
}

std::string Correction::Write(const Choice& choice)
{
  return (choice.on ? " on\n" : " off\n") + Pack(*choice.filters);
}

std::optional<Choice> Correction::Parse(std::string text)
{
  const bool on = text.starts_with(" on\n");
  if (!on && !text.starts_with(" off\n"))
    return {};
  auto room = Unpack(std::string_view(text).substr(on ? 4 : 5));
  if (!room)
    return {};
  return Choice{std::make_shared<const Room>(std::move(*room)), on};
}
} // namespace AE::ROOM

template class AE::SOUND::Control<AE::ROOM::Correction>;
