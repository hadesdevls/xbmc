/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AESpeakerTest.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <utility>

extern "C"
{
#include <libavutil/tx.h>
}

namespace AE::SPEAKERS
{
namespace
{
constexpr double FADE_SECONDS = 0.06;
constexpr double SUBWOOFER_DB = 10;
} // namespace

std::vector<float> Noise(unsigned int sampleRate, double low, double high, double db)
{
  // More than a second: the ear does not hear that it repeats. (FFmpeg has no fast way for
  // anything longer than this.)
  const size_t length =
      std::min<size_t>(std::bit_ceil(static_cast<size_t>(sampleRate) * 2), 262144);
  std::vector<float> noise(length);
  AVTXContext* context = nullptr;
  av_tx_fn run{};
  const double unit = 1;
  if (av_tx_init(&context, &run, AV_TX_DOUBLE_RDFT, 1, static_cast<int>(length), &unit,
                 AV_TX_UNALIGNED) < 0)
    return noise;
  // As many tones as fit, with the same power in each octave, and each at its own moment.
  std::vector<std::complex<double>> tones(length / 2 + 16);
  std::vector<double> time(length + 16);
  std::mt19937 dice(1);
  const auto bin = [&](double frequency)
  { return static_cast<size_t>(std::lround(frequency * length / sampleRate)); };
  for (size_t i = std::max<size_t>(bin(low), 1); i <= bin(high) && i < length / 2; ++i)
    tones[i] = std::polar(1 / std::sqrt(i), 2 * std::numbers::pi * dice() / 4294967296.);
  run(context, time.data(), tones.data(), sizeof(std::complex<double>));
  av_tx_uninit(&context);

  double power = 0;
  for (size_t i = 0; i < length; ++i)
    power += time[i] * time[i];
  if (power <= 0)
    return noise;
  const double scale = std::pow(10., db / 20) / std::sqrt(power / length);
  for (size_t i = 0; i < length; ++i)
    noise[i] = static_cast<float>(time[i] * scale);
  return noise;
}

TestSound::TestSound(std::vector<AEChannel> speakers, unsigned int sampleRate, bool louder)
  : m_speakers(std::move(speakers)),
    m_hiss(Noise(sampleRate, 500, 2000, TEST_DB)),
    m_rumble(Noise(sampleRate, 40, 80, TEST_DB - (louder ? SUBWOOFER_DB : 0))),
    m_step(static_cast<float>(1 / (FADE_SECONDS * sampleRate)))
{
}

void TestSound::Play(std::optional<AEChannel> speaker)
{
  m_next.reset();
  if (const auto found =
          speaker ? std::find(m_speakers.begin(), m_speakers.end(), *speaker) : m_speakers.end();
      found != m_speakers.end())
    m_next = found - m_speakers.begin();
}

bool TestSound::Fill(float* to, size_t frames)
{
  const size_t count = m_speakers.size();
  std::fill_n(to, frames * count, 0.f);
  bool heard = false;
  for (size_t n = 0; n < frames; ++n)
  {
    if (m_now != m_next)
    {
      m_level = std::max(0.f, m_level - m_step);
      if (m_level == 0)
        m_now = m_next;
    }
    else if (m_now)
      m_level = std::min(1.f, m_level + m_step);
    if (!m_now)
      continue;
    const auto& noise = m_speakers[*m_now] == AE_CH_LFE ? m_rumble : m_hiss;
    to[n * count + *m_now] = noise[m_at % noise.size()] * m_level;
    ++m_at;
    heard = true;
  }
  return heard;
}
} // namespace AE::SPEAKERS
