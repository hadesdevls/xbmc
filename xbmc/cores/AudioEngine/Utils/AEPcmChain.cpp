/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPcmChain.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <utility>

namespace AE::SOUND
{
namespace
{
double BusySeconds()
{
  timespec now{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return static_cast<double>(now.tv_sec) + 1.e-9 * static_cast<double>(now.tv_nsec);
}
} // namespace

bool Load::Add(double busySeconds, double soundSeconds)
{
  // A computer that was asleep takes a moment to be fast. Something close to all the time
  // that there is does not wait: the output holds 200 ms.
  constexpr double PERIOD = 0.25;
  constexpr double AT_ONCE = 0.8;
  constexpr int IN_A_ROW = 4;
  m_busy += busySeconds;
  m_sound += soundSeconds;
  if (m_sound < PERIOD)
    return false;
  const double load = m_busy / m_sound;
  m_busy = m_sound = 0;
  m_high = load > ROOM::MAX_COST ? m_high + 1 : 0;
  return load > AT_ONCE || m_high == IN_A_ROW;
}

void Chain::Open(std::optional<Output> output, std::optional<Place> place)
{
  m_count = output ? output->speakers.size() : 0;
  m_rate = output ? output->sampleRate : 0;
  if (m_rate)
    m_limiter.SetSamplerate(static_cast<int>(m_rate));
  m_equalizer.Open(output, m_equalizerNow, place);
  m_room.Open(output, m_roomNow, place);
  m_speakers.Open(std::move(output), m_speakersNow, std::move(place));
  Refused();
}

void Chain::Move(const Place& place)
{
  m_equalizer.Move(place);
  m_room.Move(place);
  m_speakers.Move(place);
}

void Chain::Exchange(bool playing)
{
  if (m_equalizer.Pending())
    m_equalizer.Exchange(m_equalizerNow, playing);
  if (m_speakers.Pending())
    m_speakers.Exchange(m_speakersNow, playing);
  if (m_room.Pending())
  {
    m_room.Exchange(m_roomNow, playing || Rest() > 0);
    m_load.Clear();
    Refused();
  }
}

void Chain::Refused()
{
  if (!m_roomNow || !m_roomNow->Refused())
    return;
  const auto room = m_room.Get().choice.filters;
  if (room == m_refused && m_rate == m_refusedRate)
    return;
  m_refused = room;
  m_refusedRate = m_rate;
  if (const auto tell = m_tell.load())
    tell(Trouble::REFUSED, m_rate);
}

void Chain::Discontinuity()
{
  if (m_equalizerNow)
    m_equalizerNow->Discontinuity();
  if (m_roomNow)
    m_roomNow->Discontinuity();
  if (m_speakersNow)
    m_speakersNow->Discontinuity();
}

size_t Chain::Rest() const
{
  return (m_roomNow ? m_roomNow->Rest() : 0) + (m_speakersNow ? m_speakersNow->Rest() : 0);
}

void Chain::Enter(std::span<float* const> planes, size_t heard)
{
  if (m_speakersNow)
    m_speakersNow->MoveBass(planes, heard);
  if (m_equalizerNow)
    m_equalizerNow->Process(planes, m_count, heard);
}

void Chain::Take(std::span<float* const> planes, size_t heard, size_t frames)
{
  Enter(planes, heard);
  if (m_roomNow)
    m_roomNow->Take(planes, frames);
}

void Chain::Skip(size_t frames)
{
  if (m_roomNow)
    m_roomNow->Skip(frames);
}

size_t Chain::Process(std::span<float* const> planes, size_t heard, size_t frames, float volume)
{
  Enter(planes, heard);
  if (m_roomNow && !m_roomNow->Idle())
  {
    const double before = BusySeconds();
    const size_t given = m_roomNow->Process(planes, frames);
    if (m_load.Add(BusySeconds() - before, static_cast<double>(frames) / m_rate))
      if (const auto tell = m_tell.load())
        tell(Trouble::TOO_SLOW, m_rate);
    frames = given;
  }
  return Finish(planes, frames, volume);
}

size_t Chain::Release(std::span<float* const> planes, size_t frames, float volume)
{
  return Finish(planes, m_roomNow ? m_roomNow->Release(planes, frames) : 0, volume);
}

size_t Chain::Finish(std::span<float* const> planes, size_t frames, float volume)
{
  if (m_speakersNow)
    m_speakersNow->Trim(planes, frames);
  // A filter can put more together at one moment than there was, also when no frequency is any
  // louder. Without one, the sound is the business of who made it: the limiter only lets go.
  const bool filters = (m_roomNow && !m_roomNow->Idle()) ||
                       (m_speakersNow && (!m_speakersNow->Neutral() || m_speakersNow->Fading()));
  if (filters || m_limited)
    Limit(planes, frames, volume, filters);
  return frames;
}

void Chain::Limit(std::span<float* const> planes, size_t frames, float volume, bool hold)
{
  // Only what is still over the top once the volume has been applied.
  if (volume <= 0)
    return;
  m_limiter.SetAmplification(volume);
  const bool together = planes.size() == 1;
  std::array<float*, AE_CH_MAX> all{};
  std::copy(planes.begin(), planes.end(), all.begin());
  const size_t stride = together ? m_count : 1;
  float silence = 0;
  float* nothing[AE_CH_MAX]{&silence};
  for (size_t n = 0; n < frames; ++n)
  {
    const float scale = hold ? m_limiter.Run(all.data(), static_cast<int>(m_count),
                                             static_cast<int>(n * stride), !together)
                             : m_limiter.Run(nothing, 1);
    m_limited = scale < volume;
    if (!m_limited)
      continue;
    for (size_t i = 0; i < m_count; ++i)
      (together ? planes[0][n * stride + i] : planes[i][n]) *= scale / volume;
  }
}
} // namespace AE::SOUND
