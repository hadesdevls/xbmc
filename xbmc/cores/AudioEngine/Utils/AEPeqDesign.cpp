/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqDesign.h"

#include <complex>
#include <numbers>

namespace AE::PEQ
{
namespace
{
using Reason = DesignError::Reason;
using Complex = std::complex<long double>;

// From the Audio EQ Cookbook by Robert Bristow-Johnson. A shelf has half its
// gain, in dB, at the frequency of the filter.
Biquad Section(const Band& band, unsigned int rate)
{
  const double a = std::pow(10., band.db / 40.);
  const double angle = 2. * std::numbers::pi * band.frequency / rate;
  const double alpha = std::sin(angle) / (2. * band.q);
  if (band.shape == Shape::PEAK)
  {
    const double scale = 1. / (1. + alpha / a);
    const double middle = -2. * std::cos(angle) * scale;
    return {(1. + alpha * a) * scale, middle, (1. - alpha * a) * scale, middle,
            (1. - alpha / a) * scale};
  }
  // A high shelf is a low shelf with the spectrum reversed.
  const double sign = band.shape == Shape::LOW_SHELF ? 1. : -1.;
  const double cosine = sign * std::cos(angle);
  const double slope = 2. * std::sqrt(a) * alpha;
  const double sum = (a + 1.) + (a - 1.) * cosine;
  const double difference = (a + 1.) - (a - 1.) * cosine;
  const double scale = 1. / (sum + slope);
  return {a * (difference + slope) * scale, sign * 2. * a * ((a - 1.) - (a + 1.) * cosine) * scale,
          a * (difference - slope) * scale, sign * -2. * ((a - 1.) + (a + 1.) * cosine) * scale,
          (sum - slope) * scale};
}

bool Stable(const Biquad& b)
{
  return std::isfinite(b.b0) && std::isfinite(b.b1) && std::isfinite(b.b2) &&
         std::abs(b.a2) < 1. && 1.L + b.a1 + b.a2 > 0 && 1.L - b.a1 + b.a2 > 0;
}

struct State
{
  long double x{}, y{};

  long double Next(const Biquad& b, long double input)
  {
    const long double output = b.b0 * input + x;
    x = b.b1 * input + y - b.a1 * output;
    y = b.b2 * input - b.a2 * output;
    return output;
  }
};

// With zero input the remaining response is (x + y/z) / ((1 - p/z)(1 - q/z)).
// Bound its absolute sum by the product of the two geometric series. When the
// poles are distinct the partial fractions can give a much tighter estimate.
struct Decay
{
  Complex p, q;
  long double left, right, gap, impulse;
  State state;

  long double Tail(const State& s) const
  {
    const long double product = (std::abs(s.x) + std::abs(s.y)) / (left * right);
    if (gap < 1.e-7L)
      return product;
    const long double separate =
        (std::abs(s.x * p + s.y) / left + std::abs(s.x * q + s.y) / right) / gap;
    return std::min(product, separate);
  }

  bool Init(const Biquad& b)
  {
    const long double half = -static_cast<long double>(b.a1) / 2;
    const auto offset = std::sqrt(Complex{half * half - b.a2, 0});
    p = half + offset;
    q = half - offset;
    left = 1 - std::abs(p);
    right = 1 - std::abs(q);
    gap = std::abs(p - q);
    if (!(left > 0 && right > 0))
      return false;
    State unit;
    const long double first = unit.Next(b, 1);
    impulse = std::abs(first) + Tail(unit);
    return std::isfinite(impulse);
  }
};

using Estimate = std::variant<Reason, double>;

Estimate Check(const Path& path, std::stop_token stop, size_t& budget)
{
  // A sinusoidal sweep alone cannot bound a transient. Sum the absolute
  // impulse of the cascade, then propagate each stage's remaining state
  // through its successors. Reserve a margin for arithmetic and rounding.
  constexpr long double ceiling = 0.99999L;
  if (path.Neutral())
    return 1.;
  if (path.sections.empty())
  {
    if (path.gain > ceiling)
      return Reason::INSUFFICIENT_HEADROOM;
    return path.gain;
  }

  const size_t count = path.sections.size();
  std::vector<Decay> stages(count);
  for (size_t i = 0; i < count; ++i)
    if (!stages[i].Init(path.sections[i]))
      return Reason::UNSTABLE;

  long double sum = 0;
  constexpr size_t batch = 128;
  for (size_t n = 0; n < (1u << 20); n += batch)
  {
    if (stop.stop_requested())
      return Reason::CANCELLED;
    if (budget < count * batch)
      return Reason::INDETERMINATE;
    budget -= count * batch;
    for (size_t j = 0; j < batch; ++j)
    {
      long double value = n == 0 && j == 0 ? path.gain : 0.L;
      for (size_t i = 0; i < count; ++i)
        value = stages[i].state.Next(path.sections[i], value);
      sum += std::abs(value);
    }
    if (!std::isfinite(sum))
      return Reason::INDETERMINATE;
    if (sum > ceiling)
      return Reason::INSUFFICIENT_HEADROOM;

    long double tail = 0;
    for (const auto& stage : stages)
      tail = tail * stage.impulse + stage.Tail(stage.state);
    if (std::isfinite(tail) && sum + tail <= ceiling)
      return static_cast<double>(sum + tail);
  }
  return Reason::INDETERMINATE;
}
} // namespace

DesignResult Prepare(std::string_view text,
                     std::span<const AEChannel> layout,
                     unsigned int sampleRate,
                     std::stop_token stop)
{
  if (stop.stop_requested())
    return DesignError{Reason::CANCELLED, AE_CH_NULL, 0};
  const auto read = Read(text);
  if (auto* error = std::get_if<Failure>(&read))
    return *error;

  Preview result;
  for (const auto speaker : layout)
  {
    result.profile.channels.push_back(std::get<Profile>(read).For(speaker));
    result.profile.channels.back().speaker = speaker;
  }
  result.paths.reserve(layout.size());
  size_t budget = 1u << 25; // Total section evaluations across all speakers.
  for (const auto& channel : result.profile.channels)
  {
    if (stop.stop_requested())
      return DesignError{Reason::CANCELLED, AE_CH_NULL, 0};
    Path path;
    path.gain = std::pow(10., channel.preDb / 20.);
    if (!(path.gain > 0) || !std::isfinite(path.gain))
      return DesignError{Reason::INDETERMINATE, channel.speaker, channel.preampLine};
    size_t first = channel.preampLine;
    for (const Band& band : channel.effects)
    {
      if (!band.on || band.db == 0)
        continue;
      if (band.frequency >= sampleRate * 0.5)
        return Failure{Code::FREQUENCY, band.line};
      const auto section = Section(band, sampleRate);
      if (!Stable(section))
        return DesignError{Reason::UNSTABLE, channel.speaker, band.line};
      if (!first)
        first = band.line;
      path.sections.push_back(section);
    }

    // A shared setting often covers every speaker. Reuse only the estimate,
    // never the filter history of another channel.
    const auto same = std::find_if(result.paths.begin(), result.paths.end(), [&](const auto& old) {
      return old.gain == path.gain && old.sections == path.sections;
    });
    if (same != result.paths.end())
      path.peakBound = same->peakBound;
    else
    {
      const auto checked = Check(path, stop, budget);
      if (const auto* error = std::get_if<Reason>(&checked))
        return DesignError{*error, channel.speaker, first};
      path.peakBound = std::get<double>(checked);
    }
    result.paths.emplace_back(std::move(path));
  }
  if (stop.stop_requested())
    return DesignError{Reason::CANCELLED, AE_CH_NULL, 0};
  return result;
}
} // namespace AE::PEQ
