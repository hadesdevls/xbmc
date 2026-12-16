/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDAudioCodec.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
}

/*!
 * \brief Hades: the channels of a decoded frame, as the audio engine takes them
 *
 * Every frame is checked and taken by what it says itself. Kodi knows 18 of the channels that
 * FFmpeg names (CAEUtil::GetAEChannelLayout()).
 *
 * - channels that Kodi knows, in FFmpeg's order, go on as they are: the samples of the frame.
 * - the same channels in another order, or with others that have no place, are taken one by one,
 *   with their samples as they are.
 * - anything else (channels that Kodi does not know, more than the planes it holds, ambisonics) is
 *   mixed, in float, to the loudspeakers of 7.1 that it needs: no channel that has a place is left
 *   out. The places and gains are those of ITU-R BS.2127, as in libswresample. Ambisonics are
 *   decoded to four loudspeakers.
 * - channels that do not say their place are taken as the container says, or as FFmpeg's default
 *   for their number. Where there is none, the first eight are taken as 7.1.
 */
class CAudioFrameChannels
{
public:
  struct SOutput
  {
    AEDataFormat dataFormat{AE_FMT_INVALID};
    CAEChannelInfo layout;
    unsigned int planes{0};
    unsigned int samples{0}; //!< of each channel
    std::array<uint8_t*, DVD_AUDIO_MAX_PLANES> data{};
  };

  CAudioFrameChannels() = default;
  ~CAudioFrameChannels();
  CAudioFrameChannels(const CAudioFrameChannels&) = delete;
  CAudioFrameChannels& operator=(const CAudioFrameChannels&) = delete;

  /*!
   * \param hint the channels that the container gives (a mask of FFmpeg's) to a frame that does
   *             not say which ones it has, or 0
   * \param normalize whether a mix is kept within full scale, as those of the engine are
   *                  ("Maintain original volume on downmix" off)
   * \param out the samples: of the frame, or of this object until the next call
   * \return false if the frame has no samples that can be read
   */
  bool Convert(const AVFrame& frame, uint64_t hint, bool normalize, SOutput& out);

  //! \brief What is done with the frames, for the log, or nothing where they go on as they are
  std::string Describe() const;

private:
  struct SSource
  {
    int channel;
    float gain;
  };

  enum class Mode
  {
    DIRECT,
    SELECT,
    MIX,
  };

  bool Map(const AVChannelLayout& layout, int format, uint64_t hint, bool normalize);
  void Select(const AVFrame& frame, SOutput& out);
  void Mix(const AVFrame& frame, SOutput& out);
  uint8_t* Plane(unsigned int plane, size_t planeSize);

  // what the mapping is of
  bool m_mapped{false};
  AVChannelLayout m_layout{};
  int m_format{-1};
  uint64_t m_hint{0};
  bool m_normalize{true};

  Mode m_mode{Mode::DIRECT};
  AEDataFormat m_outputFormat{AE_FMT_INVALID};
  uint64_t m_outputMask{0};
  CAEChannelInfo m_outputLayout;
  std::vector<std::vector<SSource>> m_sources; //!< of each channel of the output

  std::vector<uint64_t> m_buffer;
};
