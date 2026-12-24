/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelData.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace AE::SPEAKERS
{
// As loud as people talking in a film (dB under full scale, RMS). No speaker nor ear is
// surprised by it, and it can be compared with what will play.
constexpr double TEST_DB = -27;

// Pink noise with nothing outside of two frequencies, that can be repeated without a seam.
[[nodiscard]] std::vector<float> Noise(unsigned int sampleRate, double low, double high, double db);

// A sound to compare the speakers of an output: a soft hiss of the tones that the ear knows
// best (500 to 2000 Hz), and a rumble for the subwoofer (40 to 80 Hz). It goes from one to
// another little by little, without a click.
class TestSound
{
public:
  // Louder: what this subwoofer gets, it plays 10 dB louder than the others (SpeakerSet).
  TestSound(std::vector<AEChannel> speakers, unsigned int sampleRate, bool louder);
  // Which one sounds from now on. None: silence.
  void Play(std::optional<AEChannel> speaker);
  // The next frames, interleaved. False: they are silent, and so will be the next ones.
  bool Fill(float* to, size_t frames);

private:
  std::vector<AEChannel> m_speakers;
  std::vector<float> m_hiss;
  std::vector<float> m_rumble;
  size_t m_at{0};
  std::optional<size_t> m_now;
  std::optional<size_t> m_next;
  float m_level{0};
  float m_step;
};
} // namespace AE::SPEAKERS
