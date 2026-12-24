/*
 *  Copyright (C) 2024 Team Kodi
 *  Copyright (C) 2010-2021 Hendrik Leppkes
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 *
 *  The TrueHD seamless-branch handling (output-timing discontinuity detection
 *  and padding carry-forward) is derived from the TrueHD MAT packer in LAV
 *  Filters by Hendrik Leppkes (Nevcairiel), decoder/LAVAudio/BitstreamMAT.cpp.
 */

#pragma once

#include <deque>
#include <stdint.h>
#include <utility>
#include <vector>

enum class Type
{
  PADDING,
  DATA,
};

class CPackerMAT
{
public:
  CPackerMAT();
  ~CPackerMAT() = default;

  /*!
   * \brief Hades: where a MAT frame is in the stream: the first unit that starts in it
   */
  struct SFrameStart
  {
    int64_t unit{-1}; //!< the number it came with, or -1: no unit starts in the frame
    uint32_t offset{0}; //!< where it starts
  };

  //! Where the first unit of a stream starts: after the burst header and the MAT start code
  static constexpr uint32_t FIRST_OFFSET = 28;
  //! What a unit takes on average, with its padding and the MAT codes
  static constexpr uint32_t UNIT_BYTES = 2560;

  /*!
   * \param unit Hades: a number for the unit (SFrameStart)
   * \return false only if this unit must be retried after reading the queued bursts
   */
  [[nodiscard]] bool TryPackTrueHD(const uint8_t* data, int size, int64_t unit = -1);
  //! Read every complete burst before providing the next access unit.
  bool HasOutput() const { return !m_outputQueue.empty(); }
  //! A timing jump invalidated the preceding audio and its timestamps.
  bool Restarted() const { return m_restarted; }
  //! Pad a final burst only on an explicit end of input.
  void Finish();
  std::vector<uint8_t> GetOutputFrame(SFrameStart* start = nullptr);
  //! \brief Hades: the next unit starts a stream, and nothing is kept of the one before
  void Reset();

private:
  struct MATState
  {
    bool init; // differentiates the first header

    // audio_sampling_frequency:
    //  0 -> 48 kHz
    //  1 -> 96 kHz
    //  2 -> 192 kHz
    //  8 -> 44.1 kHz
    //  9 -> 88.2 kHz
    // 10 -> 176.4 kHz
    int ratebits;

    // output timing parsed from the TrueHD major sync restart header (when
    // present) or inferred by advancing a counter. Used to detect a seamless
    // branch point: the value jumps when the stream branches.
    uint16_t outputTiming;
    bool outputTimingValid;

    // input timing of previous audio unit used to calculate padding bytes
    uint16_t prevFrametime;
    bool prevFrametimeValid;

    uint32_t matFramesize; // size in bytes of current MAT frame
    uint32_t prevMatFramesize; // size in bytes of previous MAT frame

    uint32_t padding; // padding bytes pending to write

    // frame-time to output-time offset, used to size the padding carry-forward
    // on the next branch point.
    int32_t nOutputTimeOffset;
  };

  void WriteHeader();
  void WritePadding();
  void AppendData(const uint8_t* data, int size, Type type);
  uint32_t GetCount() const { return m_bufferCount; }
  int FillDataBuffer(const uint8_t* data, int size, Type type);
  void FlushPacket();

  MATState m_state{};

  bool m_restarted{false};
  uint32_t m_bufferCount{0};
  std::vector<uint8_t> m_buffer;
  SFrameStart m_bufferStart;
  std::deque<std::pair<std::vector<uint8_t>, SFrameStart>> m_outputQueue;
};
