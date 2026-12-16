/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <limits>

namespace KODI
{
namespace VIDEOPLAYER
{

/*!
 * \brief Hades: the average bitrate of a whole file, which the player information shows next to the
 *        bitrate now (CVideoPlayer::OpenDemuxStream())
 *
 * The bitrate now is that of the video in the last seconds (BitstreamStats): at the start of a film,
 * a fade to black makes it low, and it was read as the film's own (issue #33). The average of the
 * file is its size over its length: everything in it (the video, the sound, the subtitles and the
 * container), over the time it plays. It is not known (0) where either of them is not (a stream that
 * has no size, such as one over HTTP without a length, or a demuxer that does not know the length),
 * nor where the source is read as it comes (a live stream: CDVDInputStream::IsRealtime()), whose size
 * is no file's.
 * \param bytes the size (CDVDInputStream::GetLength(); 0 or less: not known)
 * \param ms the length in milliseconds (CDVDDemux::GetStreamLength(); 0 or less: not known)
 * \param realtime the source is read as it comes
 * \return bits a second, 0 where it is not known
 */
constexpr int64_t FileBitRate(int64_t bytes, int64_t ms, bool realtime)
{
  if (bytes <= 0 || ms <= 0 || realtime)
    return 0;
  // (exact for any size: the whole bytes a millisecond first, then what is left of them; bytes * 8000
  // alone leaves 64 bits beyond 1 PB. A rate beyond 64 bits is the largest.)
  constexpr int64_t MAX = std::numeric_limits<int64_t>::max();
  constexpr int64_t BITS_MS = 8 * 1000;
  const int64_t whole = bytes / ms;
  const int64_t left = bytes % ms;
  if (whole >= MAX / BITS_MS)
    return MAX;
  return whole * BITS_MS + (left <= MAX / BITS_MS ? left * BITS_MS / ms : 0);
}

} // namespace VIDEOPLAYER
} // namespace KODI
