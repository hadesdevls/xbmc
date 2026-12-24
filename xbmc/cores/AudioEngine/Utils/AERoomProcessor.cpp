/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AERoomProcessor.h"

#include "AEPeqProcessor.h"

#include <algorithm>
#include <ctime>

namespace AE::ROOM
{
namespace
{
constexpr size_t PART = 1024;

double ThreadSeconds()
{
  timespec now{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return static_cast<double>(now.tv_sec) + 1.e-9 * static_cast<double>(now.tv_nsec);
}

// What it has to keep of the past: the longest filter, what it takes to come out, and
// the blocks around them.
size_t Past(const Plan& plan)
{
  size_t past = plan.delay;
  for (const auto& speaker : plan.speakers)
    past = std::max(past, speaker.delay);
  for (const auto& filter : plan.filters)
    past = std::max(past, filter.size());
  return past;
}
} // namespace

Processor::Voice::Voice(Plan what) : plan(std::move(what)), filtered(plan.speakers.size())
{
  if (!plan.paths.empty())
    convolver = std::make_unique<Convolver>(plan.filters, plan.paths);
  // Without memory for it, the sound goes on without the filters.
  if (convolver && !*convolver)
  {
    convolver.reset();
    plan = {std::vector<Plan::Plain>(plan.speakers.size())};
  }
  for (const auto& path : plan.paths)
    filtered[path.to] = true;
  plan.filters = {};
}

void Processor::Voice::Start(const Ring& ring, int64_t from)
{
  at = from;
  if (!convolver)
    return;
  convolver->Start(from);
  convolver->Prepare(ring);
}

size_t Processor::Voice::Room() const
{
  return convolver ? std::min(PART, convolver->Room()) : PART;
}

void Processor::Voice::Play(const Ring& ring, size_t frames, std::span<float* const> to)
{
  for (size_t i = 0; i < to.size(); ++i)
  {
    if (filtered[i])
      continue;
    const auto& [delay, gain] = plan.speakers[i];
    ring.Read(i, at - static_cast<int64_t>(delay), {to[i], frames});
    if (gain != 1)
      for (size_t n = 0; n < frames; ++n)
        to[i][n] *= gain;
  }
  if (convolver)
    convolver->Play(ring, frames, to);
  at += static_cast<int64_t>(frames);
}

Processor::Processor(Plan plan, unsigned int sampleRate, bool refused)
  : m_rate(sampleRate),
    m_refused(refused),
    m_fadeFrames(static_cast<size_t>(PEQ::FADE_SECONDS * sampleRate))
{
  const size_t speakers = plan.speakers.size();
  // A change of filter needs the past of the new one, the difference between the two,
  // and the biggest block of the engine. The last is not known here: half a second.
  const size_t past = Past(plan);
  m_ring = std::make_unique<Ring>(speakers, 2 * past + sampleRate / 2 + 2 * 4096);
  m_last = std::make_unique<Voice>(Plan{std::vector<Plan::Plain>(speakers)});
  m_now = std::make_unique<Voice>(std::move(plan));
  m_now->Start(*m_ring, 0);
  m_samples.resize(2 * speakers * PART);
  for (size_t i = 0; i < speakers; ++i)
  {
    m_to.push_back(&m_samples[2 * i * PART]);
    m_from.push_back(&m_samples[(2 * i + 1) * PART]);
  }
}

std::unique_ptr<Processor> Processor::Follow(std::unique_ptr<Processor> previous, bool fade)
{
  m_fadeLeft = 0;
  if (!fade)
  {
    Discontinuity();
    return previous;
  }
  bool heard = true;
  if (previous && !previous->Idle())
  {
    // (one that waits for what it needs has not been heard. The one before it has)
    const bool waits = previous->m_fadeLeft == m_fadeFrames;
    heard = waits || previous->Needs() == 0;
    if (previous->m_ring->Size() >= m_ring->Size())
      std::swap(m_ring, previous->m_ring);
    else
      m_ring->Take(*previous->m_ring);
    std::swap(m_last, waits ? previous->m_last : previous->m_now);
  }
  else if (m_now->plan.Neutral())
  {
    Discontinuity();
    return previous;
  }
  else
  {
    // What came in until now was not kept. The untouched sound goes on from here.
    m_ring->Clear();
    m_last->at = m_ring->End();
  }
  m_now->Start(*m_ring, m_last->at + static_cast<int64_t>(m_now->plan.delay) -
                            static_cast<int64_t>(m_last->plan.delay));
  m_fadeLeft = heard ? m_fadeFrames : 0;
  return previous;
}

void Processor::Discontinuity()
{
  m_fadeLeft = 0;
  m_ring->Clear();
  m_now->Start(*m_ring, m_ring->End() + static_cast<int64_t>(m_now->plan.delay));
}

void Processor::Skip(size_t frames)
{
  if (Idle())
    return;
  frames = std::min(frames, Latency());
  m_fadeLeft = 0;
  m_now->Start(*m_ring, m_now->at + static_cast<int64_t>(frames));
}

size_t Processor::Latency() const
{
  return static_cast<size_t>(
      std::max<int64_t>(0, static_cast<int64_t>(m_now->plan.delay) + Ahead()));
}

size_t Processor::Surplus() const
{
  // (while one fades into the other, the last one needs what comes in)
  return m_fadeLeft > 0 ? 0 : static_cast<size_t>(std::max<int64_t>(0, Ahead()));
}

size_t Processor::Rest() const
{
  if (Idle() || m_ring->LastSound() == Ring::NEVER)
    return 0;
  const size_t length = std::max(m_now->plan.length, m_fadeLeft > 0 ? m_last->plan.length : 0);
  return static_cast<size_t>(
      std::max<int64_t>(0, m_ring->LastSound() + static_cast<int64_t>(length) - m_now->at));
}

void Processor::Take(std::span<float* const> planes, size_t frames)
{
  m_ring->Write(planes, frames);
  if (m_now->convolver)
    m_now->convolver->Prepare(*m_ring);
}

size_t Processor::Process(std::span<float* const> planes, size_t frames)
{
  if (Idle())
    return frames;
  Take(planes, frames);
  return Play(planes, std::min(frames, static_cast<size_t>(std::max<int64_t>(0, Ahead()))));
}

size_t Processor::Release(std::span<float* const> planes, size_t frames)
{
  return Play(planes, std::min(frames, Surplus()));
}

size_t Processor::Play(std::span<float* const> planes, size_t frames)
{
  const size_t speakers = m_to.size();
  const size_t stride = planes.size() == 1 ? speakers : 1;
  for (size_t done = 0; done < frames;)
  {
    size_t part = std::min(frames - done, m_now->Room());
    const bool fading = m_fadeLeft > 0;
    if (fading)
      part = std::min({part, m_last->Room(), m_fadeLeft});
    m_now->Play(*m_ring, part, m_to);
    if (fading)
      m_last->Play(*m_ring, part, m_from);
    for (size_t i = 0; i < speakers; ++i)
    {
      float* sample = (planes.size() == 1 ? planes[0] + i : planes[i]) + done * stride;
      const float* const to = m_to[i];
      const float* const from = m_from[i];
      if (!fading)
      {
        for (size_t n = 0; n < part; ++n)
          sample[n * stride] = to[n];
        continue;
      }
      for (size_t n = 0; n < part; ++n)
      {
        // Starts and ends without a corner, which would be heard as well.
        const float t = 1 - static_cast<float>(m_fadeLeft - n) / static_cast<float>(m_fadeFrames);
        sample[n * stride] = from[n] + t * t * (3 - 2 * t) * (to[n] - from[n]);
      }
    }
    if (fading)
      m_fadeLeft -= part;
    done += part;
  }
  return frames;
}

double Processor::Cost()
{
  if (!m_now->convolver)
    return 0;
  auto& convolver = *m_now->convolver;
  // Two blocks as the engine asks for them, the second with all that a block costs.
  const size_t frames = convolver.Block();
  convolver.Start(0);
  convolver.Prepare(*m_ring);
  convolver.Fill();
  const double before = ThreadSeconds();
  for (size_t done = 0; done < frames;)
  {
    const size_t part = std::min(m_now->Room(), frames - done);
    m_now->Play(*m_ring, part, m_to);
    done += part;
  }
  const double seconds = ThreadSeconds() - before;
  Discontinuity();
  return seconds * m_rate / static_cast<double>(frames);
}
} // namespace AE::ROOM
