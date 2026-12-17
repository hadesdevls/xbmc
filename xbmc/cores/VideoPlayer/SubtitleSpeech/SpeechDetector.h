/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: where there is speech in the sound, 10 ms at a time, for the speech sync of subtitles
// (SpeechAlign.h). Takes the sound at 16 kHz: the centre channel alone (mono), or left and right, of
// which the part that is the same in both (the centre of a stereo mix, where dialogue is) is kept.
// The detector is libfvad (WebRTC's voice activity detector) at its strictest mode. Without Kodi:
// tested on the build host.

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

struct Fvad;

namespace KODI::SUBTITLES::SPEECH
{

class CSpeechDetector
{
public:
  static constexpr int RATE = 16000;
  //! the sound is cut in 10 ms frames for the detector
  static constexpr int FRAME = RATE / 100;
  //! frames of the timeline kept at most (12 hours)
  static constexpr size_t MAX_FRAMES = 12 * 3600 * 100;

  CSpeechDetector();
  ~CSpeechDetector();
  CSpeechDetector(const CSpeechDetector&) = delete;
  CSpeechDetector& operator=(const CSpeechDetector&) = delete;

  //! false if libfvad could not be set up
  bool IsReady() const { return m_vad != nullptr; }

  /*!
   * \brief More sound, at RATE: `channels` 1 (the centre channel) or 2 (left, right interleaved).
   * \param timeMs the video's time of the first sample; a jump from where the sound before ended
   *        starts anew there
   * \param timeline the speech heard, one value a 10 ms frame (SpeechAlign.h), grown as needed
   */
  void Add(const float* samples,
           size_t count,
           int channels,
           double timeMs,
           std::vector<int8_t>& timeline);

  //! the sound stops here (a seek, another track): what is pending is dropped
  void Reset();

  //! frames given to the detector so far, and of them, speech
  uint64_t Frames() const { return m_frames; }
  uint64_t SpeechFrames() const { return m_speechFrames; }

private:
  static constexpr int FFT = 512;
  static constexpr int HOP = FFT / 2;

  void Start(double timeMs, int channels);
  void PushMono(float sample, std::vector<int8_t>& timeline);
  void PushStereo(float left, float right, std::vector<int8_t>& timeline);
  void CentreFrame(std::vector<int8_t>& timeline);
  static void Transform(std::array<std::complex<double>, FFT>& data, bool inverse);

  Fvad* m_vad{nullptr};
  int m_channels{0};
  //! the video's time of the next sample given, and of the next frame for the detector (ms)
  double m_nextInMs{-1.0};
  double m_frameMs{0.0};
  std::vector<int16_t> m_frame;
  // the centre of a stereo mix: the last FFT samples of left and right (a ring), the overlap-add of
  // the centre, and how many new samples since the last transform
  std::array<float, FFT> m_left{};
  std::array<float, FFT> m_right{};
  std::array<double, FFT> m_out{};
  std::array<double, FFT> m_window{};
  int m_filled{0};
  int m_sinceHop{0};
  int m_pos{0};
  uint64_t m_frames{0};
  uint64_t m_speechFrames{0};
};

} // namespace KODI::SUBTITLES::SPEECH
