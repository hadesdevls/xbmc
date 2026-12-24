/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqDesign.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace AE::PEQ
{
namespace
{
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

double Level(const Path& path, double angle)
{
  const std::complex<double> z(std::cos(angle), -std::sin(angle));
  double level = path.gain;
  for (const auto& b : path.sections)
    level *= std::abs((b.b0 + z * (b.b1 + z * b.b2)) / (1. + z * (b.a1 + z * b.a2)));
  return level;
}

// The highest point of the curve. Between two filters it is broad. Next to one
// it can be as narrow as that filter, so look closer there.
double Loudest(const Path& path, const Channel& channel, unsigned int rate)
{
  const double top = rate / 2.;
  std::vector<double> points{0, top};
  for (double f = 1; f < top; f *= std::exp2(1. / 48))
    points.push_back(f);
  for (const Band& band : channel.effects)
  {
    if (!band.on)
      continue;
    points.push_back(band.frequency);
    const double width = 1 / (band.q * std::pow(10., std::abs(band.db) / 40));
    for (double step = width / 8; step < 0.02; step *= std::numbers::sqrt2)
      for (const double f : {band.frequency * (1 - step), band.frequency * (1 + step)})
        if (f > 0 && f < top)
          points.push_back(f);
  }
  std::sort(points.begin(), points.end());

  const double scale = 2 * std::numbers::pi / rate;
  std::vector<double> levels;
  levels.reserve(points.size());
  for (const double f : points)
    levels.push_back(Level(path, f * scale));
  double best = *std::max_element(levels.begin(), levels.end());
  const double close = best / 2;
  for (size_t i = 1; i + 1 < points.size(); ++i)
  {
    if (levels[i] < close || levels[i] < levels[i - 1] || levels[i] < levels[i + 1])
      continue;
    double low = points[i - 1];
    double high = points[i + 1];
    for (int n = 0; n < 60; ++n)
    {
      const double a = low + (high - low) / 3;
      const double b = high - (high - low) / 3;
      const double x = Level(path, a * scale);
      const double y = Level(path, b * scale);
      best = std::max({best, x, y});
      (x < y ? low : high) = x < y ? a : b;
    }
  }
  return best;
}
} // namespace

std::variant<Failure, std::vector<Path>> Prepare(const Profile& profile,
                                                 double loweredDb,
                                                 std::span<const AEChannel> speakers,
                                                 unsigned int sampleRate)
{
  std::vector<Path> paths;
  paths.reserve(speakers.size());
  for (const auto speaker : speakers)
  {
    const auto& channel = profile.For(speaker);
    Path path{std::pow(10., (channel.preDb - loweredDb) / 20.), {}};
    for (const Band& band : channel.effects)
    {
      if (!band.on || band.db == 0)
        continue;
      if (band.frequency >= sampleRate / 2.)
        return Failure{Code::FREQUENCY, band.line};
      const auto section = Section(band, sampleRate);
      if (!Stable(section))
        return Failure{Code::FREQUENCY, band.line};
      path.sections.push_back(section);
    }
    paths.push_back(std::move(path));
  }
  return paths;
}

bool ChangesSound(const Profile& profile)
{
  return std::any_of(profile.channels.begin(), profile.channels.end(),
                     [](const Channel& channel)
                     {
                       return channel.preDb != 0 ||
                              std::any_of(channel.effects.begin(), channel.effects.end(),
                                          [](const Band& band) { return band.on && band.db != 0; });
                     });
}

double MissingDb(const Profile& profile)
{
  double loudest = 0;
  for (size_t i = 0; i < profile.channels.size(); ++i)
  {
    const auto& channel = profile.channels[i];
    const auto same = [&](const Channel& other)
    { return other.preDb == channel.preDb && other.effects == channel.effects; };
    if (std::any_of(profile.channels.begin(), profile.channels.begin() + i, same))
      continue;
    // Close to half the rate a filter has another curve at each rate.
    for (const unsigned int rate :
         {32000, 44100, 48000, 64000, 88200, 96000, 176400, 192000, 352800, 384000})
    {
      const auto made = Prepare(profile, 0, std::span(&channel.speaker, 1), rate);
      if (const auto* paths = std::get_if<std::vector<Path>>(&made))
        loudest = std::max(loudest, Loudest(paths->front(), channel, rate));
    }
  }
  // Many programs round the preamp that they write to one decimal.
  const double missing = 20 * std::log10(std::max(loudest, 1.));
  return missing <= 0.05 ? 0 : std::ceil(missing * 10 - 1.e-5) / 10;
}
} // namespace AE::PEQ
