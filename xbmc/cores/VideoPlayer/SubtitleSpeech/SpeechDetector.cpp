/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SpeechDetector.h"

#include "SpeechAlign.h"

#include <algorithm>
#include <cmath>

#include <fvad.h>

namespace KODI::SUBTITLES::SPEECH
{
namespace
{
constexpr double PI = 3.14159265358979323846;
// libfvad's strictest mode: the fewest frames of music and noise taken for speech (measured on the
// test films of the speech sync: 4 to 14 % against 46 to 60 % at mode 2)
constexpr int VAD_MODE = 3;
// a jump in the time of the sound larger than this starts anew (ms)
constexpr double JUMP_MS = 40.0;

void SetUp(Fvad* vad)
{
  fvad_set_mode(vad, VAD_MODE);
  fvad_set_sample_rate(vad, CSpeechDetector::RATE);
}
} // namespace

CSpeechDetector::CSpeechDetector()
{
  m_vad = fvad_new();
  if (m_vad)
    SetUp(m_vad);
  m_frame.reserve(FRAME);
  // a square root of a periodic Hann window, for analysis and again for synthesis: their product,
  // overlapped by half, sums to one
  for (int i = 0; i < FFT; ++i)
    m_window[i] = std::sqrt(0.5 - 0.5 * std::cos(2.0 * PI * i / FFT));
}

CSpeechDetector::~CSpeechDetector()
{
  if (m_vad)
    fvad_free(m_vad);
}

void CSpeechDetector::Reset()
{
  if (m_vad)
  {
    fvad_reset(m_vad);
    SetUp(m_vad);
  }
  m_channels = 0;
  m_nextInMs = -1.0;
  m_frame.clear();
  m_left.fill(0.0f);
  m_right.fill(0.0f);
  m_out.fill(0.0);
  m_filled = 0;
  m_sinceHop = 0;
  m_pos = 0;
}

void CSpeechDetector::Start(double timeMs, int channels)
{
  Reset();
  m_channels = channels;
  m_nextInMs = timeMs;
  m_frameMs = timeMs;
}

void CSpeechDetector::Add(
    const float* samples, size_t count, int channels, double timeMs, std::vector<int8_t>& timeline)
{
  if (!m_vad || count == 0 || (channels != 1 && channels != 2))
    return;
  if (m_nextInMs < 0.0 || channels != m_channels || std::fabs(timeMs - m_nextInMs) > JUMP_MS)
    Start(timeMs, channels);
  for (size_t i = 0; i < count; ++i)
  {
    if (channels == 1)
      PushMono(samples[i], timeline);
    else
      PushStereo(samples[2 * i], samples[2 * i + 1], timeline);
  }
  m_nextInMs = timeMs + static_cast<double>(count) * 1000.0 / RATE;
}

void CSpeechDetector::PushMono(float sample, std::vector<int8_t>& timeline)
{
  const float s = std::clamp(sample, -1.0f, 1.0f);
  m_frame.push_back(static_cast<int16_t>(std::lrint(s * 32767.0f)));
  if (m_frame.size() < static_cast<size_t>(FRAME))
    return;
  const int voice = fvad_process(m_vad, m_frame.data(), m_frame.size());
  m_frame.clear();
  const double frameMs = m_frameMs;
  m_frameMs += 1000.0 * FRAME / RATE;
  if (voice < 0)
    return;
  ++m_frames;
  if (voice > 0)
    ++m_speechFrames;
  const long long k = std::llround(frameMs / FRAME_MS);
  if (k < 0 || static_cast<size_t>(k) >= MAX_FRAMES)
    return;
  if (timeline.size() <= static_cast<size_t>(k))
    timeline.resize(static_cast<size_t>(k) + 1, NOT_HEARD);
  timeline[static_cast<size_t>(k)] = voice > 0 ? SPEECH : NO_SPEECH;
}

void CSpeechDetector::PushStereo(float left, float right, std::vector<int8_t>& timeline)
{
  // the last FFT samples in a ring; the oldest at m_pos once it is full
  m_left[m_pos] = left;
  m_right[m_pos] = right;
  m_pos = (m_pos + 1) % FFT;
  if (m_filled < FFT)
  {
    if (++m_filled < FFT)
      return;
    CentreFrame(timeline);
    m_sinceHop = 0;
    return;
  }
  if (++m_sinceHop == HOP)
  {
    CentreFrame(timeline);
    m_sinceHop = 0;
  }
}

void CSpeechDetector::CentreFrame(std::vector<int8_t>& timeline)
{
  // left and right in one transform (left real, right imaginary), split by symmetry
  std::array<std::complex<double>, FFT> x;
  for (int i = 0; i < FFT; ++i)
  {
    const int at = (m_pos + i) % FFT;
    x[i] = std::complex<double>(static_cast<double>(m_left[at]) * m_window[i],
                                static_cast<double>(m_right[at]) * m_window[i]);
  }
  Transform(x, false);
  std::array<std::complex<double>, FFT> c;
  for (int k = 0; k < FFT; ++k)
  {
    const std::complex<double> a = x[k];
    const std::complex<double> b = std::conj(x[(FFT - k) % FFT]);
    const std::complex<double> l = 0.5 * (a + b);
    const std::complex<double> r = std::complex<double>(0.0, -0.5) * (a - b);
    // how much of the bin is the same in both channels: 1 for a sound panned to the centre, about 0
    // for sounds that differ (music and effects spread over the sides) or are in opposite phase
    const double energy = std::norm(l) + std::norm(r);
    double same = energy > 1e-20 ? 2.0 * (l * std::conj(r)).real() / energy : 0.0;
    same = std::max(0.0, same);
    c[k] = 0.5 * (l + r) * (same * same);
  }
  Transform(c, true);
  for (int i = 0; i < FFT; ++i)
    m_out[i] += c[i].real() / FFT * m_window[i];
  // the first half is complete: it goes to the detector
  for (int i = 0; i < HOP; ++i)
    PushMono(static_cast<float>(m_out[i]), timeline);
  std::move(m_out.begin() + HOP, m_out.end(), m_out.begin());
  std::fill(m_out.begin() + HOP, m_out.end(), 0.0);
}

void CSpeechDetector::Transform(std::array<std::complex<double>, FFT>& data, bool inverse)
{
  // iterative radix-2 Cooley-Tukey, in place
  for (int i = 1, j = 0; i < FFT; ++i)
  {
    int bit = FFT >> 1;
    for (; j & bit; bit >>= 1)
      j ^= bit;
    j ^= bit;
    if (i < j)
      std::swap(data[i], data[j]);
  }
  for (int len = 2; len <= FFT; len <<= 1)
  {
    const double angle = 2.0 * PI / len * (inverse ? 1.0 : -1.0);
    const std::complex<double> step(std::cos(angle), std::sin(angle));
    for (int i = 0; i < FFT; i += len)
    {
      std::complex<double> w(1.0, 0.0);
      for (int j = 0; j < len / 2; ++j)
      {
        const std::complex<double> u = data[i + j];
        const std::complex<double> v = data[i + j + len / 2] * w;
        data[i + j] = u + v;
        data[i + j + len / 2] = u - v;
        w *= step;
      }
    }
  }
}

} // namespace KODI::SUBTITLES::SPEECH
