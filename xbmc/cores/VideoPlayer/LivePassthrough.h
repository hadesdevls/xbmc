/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \brief Hades: what CVideoPlayerAudio does with the audio of a realtime (live) stream, by the
 *        setting audiooutput.hadeslivepassthrough
 *
 * For a realtime stream VideoPlayer slows the clock while the audio queue runs low, and decoded
 * audio is resampled to follow it (SYNC_RESAMPLE). Audio that is passed through cannot follow it:
 * VideoPlayer leaves the clock alone for it, and it is kept in sync as that of any other stream
 * (SYNC_DISCON: the clock follows the audio), so a live source whose clock runs slower than this
 * device's ends in a short rebuffer now and then.
 *
 * With the setting off, these are Kodi's rules: no passthrough for a realtime stream or while the
 * audio is resampled, and a codec that passes through is made again when the stream turns out to
 * be realtime. With it on, a live stream passes through as any other; its decoded audio is still
 * resampled. "Sync playback to display" rules passthrough out either way.
 */
namespace LIVEAUDIO
{
//! A codec that is made now may pass the audio through.
//! \param resampling the audio of the stream is resampled now (SYNC_RESAMPLE)
constexpr bool MayPassThrough(bool syncToDisplay,
                              bool livePassthrough,
                              bool realtime,
                              bool resampling)
{
  if (syncToDisplay)
    return false;
  if (livePassthrough)
    return true;
  return !realtime && !resampling;
}

//! The audio of a stream that opens is resampled (SYNC_RESAMPLE), not kept in sync by the clock.
//! \param passthrough its codec passes it through
constexpr bool ResampleAtOpen(bool syncToDisplay,
                              bool livePassthrough,
                              bool realtime,
                              bool passthrough)
{
  if (syncToDisplay)
    return true;
  return realtime && !(livePassthrough && passthrough);
}

//! A stream that turns out to be realtime once it plays: its audio is resampled from now on.
constexpr bool ResampleWhenRealtime(bool livePassthrough, bool passthrough)
{
  return !(livePassthrough && passthrough);
}

//! ... and its codec is made again (Kodi's rule: one that passes through gives way to one that
//! decodes).
constexpr bool RemakeCodecWhenRealtime(bool livePassthrough)
{
  return !livePassthrough;
}

/*!
 * \brief Hades: whether "Sync playback to display" is what keeps the audio of a stream from
 *        passing through: it is on, and the audio engine would pass that stream through
 *        (CAudioSinkAE::GetPassthroughStreamType() names a type: passthrough is on for its codec and
 *        the output takes it). As in Kodi: with that setting the speed of decoded sound is adjusted
 *        to the display's clock, which cannot be done with sound that is passed through (issue #71
 *        of CroqueMr's build: everything came out as PCM, and nothing said why).
 */
constexpr bool SyncToDisplayKeepsPassthrough(bool syncToDisplay, bool wouldPassThrough)
{
  return syncToDisplay && wouldPassThrough;
}

//! ... for the audio stream that plays (CVideoPlayerAudio, when its codec is made), for the player
//! information (hades.audio.why)
void SetSyncToDisplayKeepsPassthrough(bool keeps);
bool SyncToDisplayKeepsPassthroughNow();
} // namespace LIVEAUDIO
