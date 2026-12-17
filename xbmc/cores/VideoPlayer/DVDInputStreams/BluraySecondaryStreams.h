/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BluraySecondaryStreams.h
 * \brief Hades: the picture-in-picture streams of a Blu-ray are never what the player opens by itself.
 *
 * A clip of a Blu-ray can carry, beside the film, a secondary video (a picture-in-picture commentary or
 * featurette, PIDs 0x1B00 to 0x1B1F) and a secondary audio stream (its sound, or a commentary meant to
 * be mixed over the primary audio, PIDs 0x1A00 to 0x1A1F). A player shows them over the film when the
 * disc's menus ask for it; Kodi has neither the picture-in-picture nor the mixer. The demuxer gives them
 * as ordinary streams, so the player could take one of them for the film: the first video packet of a
 * title with the disc's menus (CVideoPlayer::IsBetterStream()), or the first video or the best-ranked
 * audio stream of a playlist played directly (CVideoPlayer::OpenDefaultStreams()). They stay among
 * the streams the user can choose.
 */

#include <algorithm>
#include <vector>

namespace KODI::BLURAYSTREAMS
{
constexpr int PID_SECONDARY_AUDIO_FIRST = 0x1A00;
constexpr int PID_SECONDARY_AUDIO_LAST = 0x1A1F;
constexpr int PID_SECONDARY_VIDEO_FIRST = 0x1B00;
constexpr int PID_SECONDARY_VIDEO_LAST = 0x1B1F;

//! Whether a stream of a Blu-ray, by its PID, is a picture-in-picture (secondary) video or audio stream
inline bool IsSecondary(int pid)
{
  return (pid >= PID_SECONDARY_AUDIO_FIRST && pid <= PID_SECONDARY_AUDIO_LAST) ||
         (pid >= PID_SECONDARY_VIDEO_FIRST && pid <= PID_SECONDARY_VIDEO_LAST);
}

/*!
 * \brief Put the secondary streams of a list ranked by the player's preferences after the others,
 *        each part in the order it had.
 * \param pidOf The PID of a stream of the list (0 where it has none)
 * \param chosen Whether the user chose that stream for this file (the video settings): it keeps its
 *        place, secondary or not
 */
template<typename Stream, typename PidOf, typename Chosen>
void SecondaryLast(std::vector<Stream>& streams, PidOf pidOf, Chosen chosen)
{
  std::stable_partition(streams.begin(), streams.end(), [&](const Stream& stream)
                        { return chosen(stream) || !IsSecondary(pidOf(stream)); });
}
} // namespace KODI::BLURAYSTREAMS
