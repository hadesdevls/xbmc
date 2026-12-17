/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the profile of a DTS stream from its first frame, for a stream whose demuxer did not find
// it. FFmpeg decodes a frame of the stream to know its profile, and gives up past its probe size
// or its analysis time (a Matroska file whose first DTS frame comes after 5 MB, a live stream):
// the stream then opens with no profile, and the player took it for DTS and passed its core
// through, for the whole of it, also where the whole of DTS-HD could pass through.
//
// The frame is read as the passthrough codec reads it (CAEStreamParser, whole frames): a core with
// an extension substream whose first asset is XLL is DTS-HD Master Audio; with another extension
// (XBR, X96, XXCH, XCH or LBR), DTS-HD High Resolution, as FFmpeg's decoder says of them; a core
// alone, DTS.

#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

extern "C"
{
#include <libavcodec/defs.h>
}

namespace KODI::AE
{

class CDTSFirstFrame
{
public:
  //! What a stream may give before its profile is left as it is (taken for DTS, as before): two of
  //! the largest frames that the parser takes (MAX_IEC61937_PACKET) and the bytes between them
  static constexpr size_t MAX_BYTES = 4 * MAX_IEC61937_PACKET;

  CDTSFirstFrame() { m_parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_DTS_512); }
  ~CDTSFirstFrame() { delete[] m_frame; }
  CDTSFirstFrame(const CDTSFirstFrame&) = delete;
  CDTSFirstFrame& operator=(const CDTSFirstFrame&) = delete;

  //! Reads the bytes of a packet: the profile (AV_PROFILE_DTS, AV_PROFILE_DTS_HD_HRA or
  //! AV_PROFILE_DTS_HD_MA) once a whole frame has come, and from then on
  std::optional<int> Feed(const uint8_t* data, size_t size)
  {
    while (!m_profile && size > 0 && m_bytes < MAX_BYTES)
    {
      unsigned int frameSize = m_frameAllocated;
      const unsigned int take = static_cast<unsigned int>(std::min(size, MAX_BYTES - m_bytes));
      const int used = m_parser.AddData(const_cast<uint8_t*>(data), take, &m_frame, &frameSize);
      if (frameSize > 0)
      {
        m_frameAllocated = std::max(m_frameAllocated, frameSize);
        m_profile = Profile(m_parser.GetDataType());
      }
      if (used <= 0)
        break;
      data += used;
      size -= used;
      m_bytes += used;
    }
    return m_profile;
  }

  //! No whole frame in MAX_BYTES: the profile stays unknown
  bool GaveUp() const { return !m_profile && m_bytes >= MAX_BYTES; }
  //! How many bytes it read
  size_t Bytes() const { return m_bytes; }

  //! For the stream after a seek (what it read belongs to another place of it)
  void Reset()
  {
    m_parser.Reset();
    m_bytes = 0;
    m_profile.reset();
  }

  //! Whether a stream's profile is one of DTS (what FFmpeg's decoder says of a frame of it); any
  //! other value is no profile found
  static bool Known(int profile)
  {
    switch (profile)
    {
      case AV_PROFILE_DTS:
      case AV_PROFILE_DTS_ES:
      case AV_PROFILE_DTS_96_24:
      case AV_PROFILE_DTS_HD_HRA:
      case AV_PROFILE_DTS_HD_MA:
      case AV_PROFILE_DTS_HD_MA_X:
      case AV_PROFILE_DTS_HD_MA_X_IMAX:
      case AV_PROFILE_DTS_EXPRESS:
        return true;
      default:
        return false;
    }
  }

  static const char* Name(int profile)
  {
    switch (profile)
    {
      case AV_PROFILE_DTS_HD_MA:
        return "DTS-HD Master Audio";
      case AV_PROFILE_DTS_HD_HRA:
        return "DTS-HD High Resolution";
      default:
        return "DTS";
    }
  }

private:
  static std::optional<int> Profile(CAEStreamInfo::DataType type)
  {
    switch (type)
    {
      case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
        return AV_PROFILE_DTS_HD_MA;
      case CAEStreamInfo::STREAM_TYPE_DTSHD:
        return AV_PROFILE_DTS_HD_HRA;
      case CAEStreamInfo::STREAM_TYPE_DTS_512:
      case CAEStreamInfo::STREAM_TYPE_DTS_1024:
      case CAEStreamInfo::STREAM_TYPE_DTS_2048:
        return AV_PROFILE_DTS;
      default:
        return std::nullopt;
    }
  }

  CAEStreamParser m_parser;
  //! the parser's copy of the frame (it allocates it, it is freed here)
  uint8_t* m_frame = nullptr;
  unsigned int m_frameAllocated = 0;
  size_t m_bytes = 0;
  std::optional<int> m_profile;
};

} // namespace KODI::AE
