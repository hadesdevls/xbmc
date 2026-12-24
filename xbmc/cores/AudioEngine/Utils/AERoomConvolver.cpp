/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AERoomConvolver.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AE::ROOM
{
namespace
{
constexpr size_t GROUP = 8;
typedef float Group __attribute__((vector_size(GROUP * sizeof(float)), aligned(16), may_alias));

// 140 dB under full scale: what is left of the arithmetic of a filter, not of a sound.
constexpr float SILENCE = 1.e-7f;

// Long filters share more work in long blocks. The engine plays blocks of a few
// hundred to a few thousand frames, and shorter ones than a block cost a transform.
size_t BlockFor(size_t taps)
{
  return taps > 32768 ? 4096 : taps > 8192 ? 2048 : taps > 1024 ? 1024 : 256;
}
} // namespace

Ring::Ring(size_t speakers, size_t frames) : m_speakers(speakers)
{
  size_t size = 1;
  while (size < frames)
    size *= 2;
  m_mask = size - 1;
  m_samples.resize(speakers * size);
}

void Ring::Write(std::span<float* const> planes, size_t frames)
{
  // (longer than all of it: the last ones stay)
  const size_t stride = planes.size() == 1 ? m_speakers : 1;
  int64_t sound = NEVER;
  for (size_t i = 0; i < m_speakers; ++i)
  {
    const float* sample = planes.empty() ? nullptr : planes.size() == 1 ? planes[0] + i : planes[i];
    float* const to = &m_samples[i * Size()];
    for (size_t n = 0; n < frames; ++n)
    {
      float value = sample ? sample[n * stride] : 0;
      // One damaged sample must not stay in the filters. One too small to be a
      // normal number would only make them slow.
      if (!(std::abs(value) > 1.e-30f && std::abs(value) < 1.e30f))
        value = 0;
      else if (std::abs(value) > SILENCE)
        sound = std::max(sound, m_end + static_cast<int64_t>(n));
      to[(m_end + n) & m_mask] = value;
    }
  }
  m_end += static_cast<int64_t>(frames);
  m_begin = std::max(m_begin, m_end - static_cast<int64_t>(Size()));
  m_lastSound = std::max(m_lastSound, sound);
}

void Ring::Read(size_t speaker, int64_t from, std::span<float> to) const
{
  const int64_t end = from + static_cast<int64_t>(to.size());
  const int64_t first = std::clamp(m_begin, from, end);
  const int64_t last = std::clamp(m_end, first, end);
  std::fill(to.begin(), to.begin() + (first - from), 0.f);
  std::fill(to.begin() + (last - from), to.end(), 0.f);
  const float* const samples = &m_samples[speaker * Size()];
  for (int64_t at = first; at < last;)
  {
    const size_t place = static_cast<size_t>(at) & m_mask;
    const size_t count = std::min(static_cast<size_t>(last - at), Size() - place);
    std::memcpy(&to[at - from], samples + place, count * sizeof(float));
    at += static_cast<int64_t>(count);
  }
}

void Ring::Clear()
{
  m_begin = m_end;
  m_lastSound = NEVER;
}

void Ring::Take(const Ring& other)
{
  m_end = other.m_end;
  m_begin = std::max(other.m_begin, m_end - static_cast<int64_t>(Size()));
  m_lastSound = other.m_lastSound;
  for (size_t i = 0; i < m_speakers; ++i)
    for (int64_t at = m_begin; at < m_end;)
    {
      const size_t place = static_cast<size_t>(at) & m_mask;
      const size_t count = std::min(static_cast<size_t>(m_end - at), Size() - place);
      other.Read(i, at, {&m_samples[i * Size() + place], count});
      at += static_cast<int64_t>(count);
    }
}

Convolver::Floats Convolver::Allocate(size_t count)
{
  return Floats(static_cast<float*>(av_calloc(count, sizeof(float))));
}

Convolver::Convolver(const std::vector<std::vector<float>>& filters, std::vector<Path> paths)
  : m_paths(std::move(paths))
{
  size_t longest = 0;
  for (const auto& path : m_paths)
  {
    longest = std::max(longest, filters[path.filter].size());
    if (std::find(m_inputs.begin(), m_inputs.end(), path.from) == m_inputs.end())
      m_inputs.push_back(path.from);
    if (std::find(m_outputs.begin(), m_outputs.end(), path.to) == m_outputs.end())
      m_outputs.push_back(path.to);
  }
  if (longest == 0)
    return;
  m_block = BlockFor(longest);
  m_parts = (longest + m_block - 1) / m_block;

  const auto length = static_cast<int>(2 * m_block);
  const float forward = 1;
  const float inverse = 1.f / static_cast<float>(length);
  AVTXContext* context = nullptr;
  if (av_tx_init(&context, &m_forwardRun, AV_TX_FLOAT_RDFT, 0, length, &forward, 0) < 0)
    return;
  m_forward.reset(context);
  context = nullptr;
  if (av_tx_init(&context, &m_inverseRun, AV_TX_FLOAT_RDFT, 1, length, &inverse, 0) < 0)
    return;
  m_inverse.reset(context);

  const size_t spectrum = 2 * m_block;
  m_filters = Allocate(filters.size() * m_parts * spectrum);
  m_sound = Allocate(m_inputs.size() * m_parts * spectrum);
  m_now = Allocate(m_inputs.size() * spectrum);
  m_rest = Allocate(m_outputs.size() * spectrum);
  m_time = Allocate(spectrum + GROUP);
  m_bins = Allocate(spectrum + 2 * GROUP);
  m_sum = Allocate(spectrum);
  if (!m_filters || !m_sound || !m_now || !m_rest || !m_time || !m_bins || !m_sum)
    return;

  for (size_t i = 0; i < filters.size(); ++i)
    for (size_t part = 0; part * m_block < filters[i].size() && part < m_parts; ++part)
    {
      const size_t count = std::min(m_block, filters[i].size() - part * m_block);
      std::memcpy(m_time.get(), &filters[i][part * m_block], count * sizeof(float));
      std::fill(m_time.get() + count, m_time.get() + spectrum, 0.f);
      Forward(Filter(i, part));
    }
  m_ready = true;
}

float* Convolver::Filter(size_t filter, size_t part) const
{
  return m_filters.get() + (filter * m_parts + part) * 2 * m_block;
}

float* Convolver::Sound(size_t input, size_t part) const
{
  const size_t slot = (m_newest + m_parts - (part - 1)) % m_parts;
  return m_sound.get() + (input * m_parts + slot) * 2 * m_block;
}

void Convolver::Forward(float* spectrum)
{
  float* const bins = m_bins.get();
  m_forwardRun(m_forward.get(), bins, m_time.get(), sizeof(float));
  for (size_t bin = 0; bin < m_block; bin += GROUP)
    for (size_t i = 0; i < GROUP; ++i)
    {
      spectrum[2 * bin + i] = bins[2 * (bin + i)];
      spectrum[2 * bin + GROUP + i] = bins[2 * (bin + i) + 1];
    }
  // The first and the last bin are real. They share a place.
  spectrum[GROUP] = bins[2 * m_block];
}

void Convolver::Add(float* sum, const float* a, const float* b, size_t block)
{
  const float first = sum[0] + a[0] * b[0];
  const float last = sum[GROUP] + a[GROUP] * b[GROUP];
  auto* to = reinterpret_cast<Group*>(sum);
  const auto* x = reinterpret_cast<const Group*>(a);
  const auto* y = reinterpret_cast<const Group*>(b);
  for (size_t i = 0; i < 2 * block / GROUP; i += 2)
  {
    to[i] += x[i] * y[i] - x[i + 1] * y[i + 1];
    to[i + 1] += x[i] * y[i + 1] + x[i + 1] * y[i];
  }
  sum[0] = first;
  sum[GROUP] = last;
}

void Convolver::Start(int64_t at)
{
  m_start = at;
  m_done = 0;
  m_filled = 0;
  m_toPrepare = m_parts - 1;
  if (m_parts == 1)
    Rest();
}

void Convolver::Prepare(const Ring& ring)
{
  if (m_toPrepare == 0)
    return;
  for (; m_toPrepare > 0; --m_toPrepare)
  {
    const int64_t from = m_start - static_cast<int64_t>(m_toPrepare * m_block);
    const int64_t end = from + static_cast<int64_t>(m_block);
    if (end > ring.End())
      return;
    if (end <= ring.Begin())
      continue; // Nothing yet.
    m_newest = (m_newest + 1) % m_parts;
    for (size_t i = 0; i < m_inputs.size(); ++i)
    {
      ring.Read(m_inputs[i], from - static_cast<int64_t>(m_block), {m_time.get(), 2 * m_block});
      Forward(Sound(i, 1));
    }
    ++m_filled;
  }
  Rest();
}

void Convolver::Rest()
{
  const size_t spectrum = 2 * m_block;
  std::fill_n(m_rest.get(), m_outputs.size() * spectrum, 0.f);
  for (const auto& path : m_paths)
  {
    const size_t to = std::find(m_outputs.begin(), m_outputs.end(), path.to) - m_outputs.begin();
    const size_t from = std::find(m_inputs.begin(), m_inputs.end(), path.from) - m_inputs.begin();
    for (size_t part = 1; part <= m_filled && part < m_parts; ++part)
      Add(m_rest.get() + to * spectrum, Filter(path.filter, part), Sound(from, part), m_block);
  }
}

void Convolver::Advance()
{
  const size_t spectrum = 2 * m_block;
  m_newest = (m_newest + 1) % m_parts;
  for (size_t i = 0; i < m_inputs.size(); ++i)
    std::memcpy(Sound(i, 1), m_now.get() + i * spectrum, spectrum * sizeof(float));
  m_filled = std::min(m_filled + 1, m_parts - 1);
  m_start += static_cast<int64_t>(m_block);
  m_done = 0;
  Rest();
}

void Convolver::Play(const Ring& ring, size_t frames, std::span<float* const> planes)
{
  const size_t spectrum = 2 * m_block;
  const size_t have = m_block + m_done + frames;
  for (size_t i = 0; i < m_inputs.size(); ++i)
  {
    ring.Read(m_inputs[i], m_start - static_cast<int64_t>(m_block), {m_time.get(), have});
    std::fill(m_time.get() + have, m_time.get() + spectrum, 0.f);
    Forward(m_now.get() + i * spectrum);
  }
  for (size_t o = 0; o < m_outputs.size(); ++o)
  {
    float* sum = m_sum.get();
    std::memcpy(sum, m_rest.get() + o * spectrum, spectrum * sizeof(float));
    for (const auto& path : m_paths)
    {
      if (path.to != m_outputs[o])
        continue;
      const size_t from = std::find(m_inputs.begin(), m_inputs.end(), path.from) - m_inputs.begin();
      Add(sum, Filter(path.filter, 0), m_now.get() + from * spectrum, m_block);
    }
    float* const bins = m_bins.get();
    for (size_t bin = 0; bin < m_block; bin += GROUP, sum += 2 * GROUP)
      for (size_t i = 0; i < GROUP; ++i)
      {
        bins[2 * (bin + i)] = sum[i];
        bins[2 * (bin + i) + 1] = sum[GROUP + i];
      }
    bins[2 * m_block] = bins[1];
    bins[2 * m_block + 1] = 0;
    bins[1] = 0;
    m_inverseRun(m_inverse.get(), m_time.get(), bins, 2 * sizeof(float));
    std::memcpy(planes[m_outputs[o]], m_time.get() + m_block + m_done, frames * sizeof(float));
  }
  m_done += frames;
  if (m_done == m_block)
    Advance();
}
} // namespace AE::ROOM
