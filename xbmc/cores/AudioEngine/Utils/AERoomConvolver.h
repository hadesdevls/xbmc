/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

namespace AE::ROOM
{
// The sound that came in, by the place of each frame since the start. It holds the
// last ones, and silence stands for what it does not have.
class Ring
{
public:
  static constexpr int64_t NEVER = std::numeric_limits<int64_t>::min();

  Ring(size_t speakers, size_t frames);
  size_t Size() const { return m_mask + 1; }
  int64_t Begin() const { return m_begin; } // The place of the oldest frame.
  int64_t End() const { return m_end; } // And of the next one.
  int64_t LastSound() const { return m_lastSound; } // Of the last frame that was not silence.
  // One plane of interleaved samples, or one for each speaker. No planes: silence.
  void Write(std::span<float* const> planes, size_t frames);
  void Read(size_t speaker, int64_t from, std::span<float> to) const;
  // Nothing came before the next frame.
  void Clear();
  // What another one holds, in the same places.
  void Take(const Ring& other);

private:
  size_t m_speakers;
  size_t m_mask;
  std::vector<float> m_samples; // One speaker after another.
  int64_t m_begin{0};
  int64_t m_end{0};
  int64_t m_lastSound{NEVER};
};

// Long filters, in blocks of the same length and in the frequency domain, without a
// delay of its own: a block that is not complete yet is worked out with the frames
// that there are, and again when the rest comes. The transform is FFmpeg's.
class Convolver
{
public:
  struct Path
  {
    size_t from; // The speaker whose sound goes in...
    size_t to; // ... and the one that it is added to.
    size_t filter;
  };
  // The filters start at their first sample. Not for the audio thread.
  Convolver(const std::vector<std::vector<float>>& filters, std::vector<Path> paths);
  explicit operator bool() const { return m_ready; }
  size_t Block() const { return m_block; }

  // The next frame to play is the one at that place, which may still have to come in.
  void Start(int64_t at);
  // What it needs of the sound before that place, as it comes in.
  void Prepare(const Ring& ring);
  // How many frames can be played at once.
  size_t Room() const { return m_block - m_done; }
  // The next frames of one plane for each speaker. Only those of its paths are written.
  void Play(const Ring& ring, size_t frames, std::span<float* const> planes);
  // As if there was sound in all of it, to measure what it costs.
  void Fill()
  {
    m_filled = m_parts - 1;
    Rest();
  }

private:
  struct Free
  {
    void operator()(float* p) const { av_free(p); }
    void operator()(AVTXContext* p) const { av_tx_uninit(&p); }
  };
  using Floats = std::unique_ptr<float[], Free>;
  static Floats Allocate(size_t count);
  // Spectra are kept as groups of real parts and then of imaginary parts.
  void Forward(float* spectrum);
  static void Add(float* sum, const float* a, const float* b, size_t block);
  float* Filter(size_t filter, size_t part) const;
  float* Sound(size_t input, size_t part) const; // 1: the last complete block.
  void Advance();
  void Rest();

  std::vector<Path> m_paths;
  std::vector<size_t> m_inputs; // The speakers that go in.
  std::vector<size_t> m_outputs;
  size_t m_block{0};
  size_t m_parts{0};
  bool m_ready{false};
  std::unique_ptr<AVTXContext, Free> m_forward;
  std::unique_ptr<AVTXContext, Free> m_inverse;
  av_tx_fn m_forwardRun{};
  av_tx_fn m_inverseRun{};
  Floats m_filters;
  Floats m_sound; // The spectrum of each block that came in, the newest at m_newest.
  Floats m_now; // Of the block that is being played.
  Floats m_rest; // For each output, what the complete blocks add to this one.
  Floats m_time;
  Floats m_bins;
  Floats m_sum;
  size_t m_newest{0};
  size_t m_filled{0}; // Blocks before this one that hold sound.
  int64_t m_start{0}; // Of this block.
  size_t m_done{0}; // Frames of it that were played.
  size_t m_toPrepare{0};
};
} // namespace AE::ROOM
