/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>

/*!
 * \brief The lines of a subtitle file of pictures (VobSub .idx/.sub, PGS .sup) on the title's time
 *
 * The times of a subtitle file are the title's. On a Blu-ray played from its menus the player's
 * clock is the clock of the clip: on a play item whose IN time is 601.4 s, the lines of the file
 * came 601.4 s early (the first ten minutes of them at once). The lines of a text file are drawn by
 * libass at the picture's time in the title (CVideoPlayerSubtitle::Process()); those of a file of
 * pictures are read ahead and kept until their time, so:
 *  - a line of the file is kept on the file's time (CDVDOverlay::ToFileTime());
 *  - it is compared to the picture's time in the title (CDVDOverlayContainer::TimeFor()), where a
 *    title tells it (DemuxPacket::titleShift, CVideoPlayer::m_titleShift); elsewhere as before, to
 *    the player's time plus what the player took off the line's packet;
 *  - where the title's time jumps against the player's (another playlist: the disc's menus started
 *    the film, or a menu's playlist that loops), the file is read again from the picture's time in
 *    the title (Moved());
 *  - a seek in time is on the title's time already; a seek to a chapter and a file opened during
 *    the playback take the title's time of the player's (CVideoPlayer::SubtitleFileTimeOf()).
 */
namespace KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME
{
//! The ideal placement of a picture subtitle on the player's clock, in DVD_TIME_BASE units.
struct Placement
{
  double cue;
  double previous;
  double title;
  double picture;
};

constexpr Placement PlacementOf(double cue, double packetOffset, double titleShift,
                                 double delay, double picture)
{
  return {cue, cue - packetOffset + delay, cue - titleShift + delay, picture};
}

//! A jump of the title's time against the player's. The player takes off a jump of its own times of
//! a second or more (CVideoPlayer::CheckContinuity()): what is left smaller is a step it kept, which
//! the comparison follows; a second or more is another playlist, whose time starts again.
constexpr double MOVED = 1000000.0; // a second (DVD_TIME_BASE)

/*!
 * \brief The time a line kept on the file's time is compared to, for a picture of the player's time
 * \param pts the time of the picture in the player
 * \param titleShift the time of the title less the player's, at that picture; std::nullopt where no
 *        title tells one (not a Blu-ray)
 * \param fileOffset what the player took off the times of the line's packet (m_offset_pts when it
 *        was read): without a title, the line is compared at its time less that, as before
 */
constexpr double TimeFor(double pts, std::optional<double> titleShift, double fileOffset)
{
  return titleShift ? pts + *titleShift : pts + fileOffset;
}

/*!
 * \brief Whether the file is read again: the title's time of the picture shown is `shift` from the
 *        player's, and was `placed` from it when the file was read last (std::nullopt: no title told
 *        one yet; the file is where the start of the playback put it)
 */
constexpr bool Moved(std::optional<double> placed, double shift)
{
  return placed && (shift - *placed >= MOVED || *placed - shift >= MOVED);
}
} // namespace KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME
