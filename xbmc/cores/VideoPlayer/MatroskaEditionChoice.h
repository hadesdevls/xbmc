/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>

class CFileItem;

namespace MKV_EDITIONS
{

//! Item properties that carry the edition chosen before playback to VideoPlayer, which checks
//! them against its own demuxer (Chosen() in DVDDemuxers/MatroskaEditions.h).
constexpr const char* PROPERTY_INDEX = "hades.mkvedition";
constexpr const char* PROPERTY_UID = "hades.mkveditionuid";

/*!
 * \brief With "Ask which edition when a file has several" (videoplayer.hadesmkveditions) on, and a
 *        Matroska file with two or more editions that can be played, asks which one. Called on the
 *        application thread before the player opens the file (a question from the player's thread
 *        could leave Kodi waiting on itself if playback were stopped meanwhile), before the
 *        messages of the playback before it are taken out of the queue, with the path that plays
 *        (an add-on's item resolved: the URL it gave). Only what names the editions is read, on a
 *        thread of its own, while the busy dialog keeps the interface drawn and can cancel it; 10 s
 *        at most. A file over HTTP is read by byte ranges (MatroskaHttpRange.h: the start of the
 *        file and the elements that the SeekHead points to, 1 MiB at most, on the connection that
 *        the player then reuses; a server that does not accept ranges is not read), a file on this
 *        device or the local network by FFmpeg's demuxer. What was read of a path is kept for the
 *        session (a resume does not read it again). Where nothing is chosen, WithoutEdition().
 * \return a copy of the item with the choice in its properties, or nothing: the setting is off, the
 *         file is not a Matroska file with editions to choose from, it could not be read, or the
 *         question was not answered with a choice. With nothing, the file plays as it is stored.
 */
std::optional<CFileItem> AskBeforePlayback(const CFileItem& item);

/*!
 * \brief The item without an edition chosen in it, where it carries one (the item of an earlier
 *        playback, as Kodi's own state after a suspend): only AskBeforePlayback() puts one there,
 *        for the playback that asked. Nothing where it carries none (the item plays as it is).
 */
std::optional<CFileItem> WithoutEdition(const CFileItem& item);

/*!
 * \brief Kodi is closing (CApplication::Stop(), before the network services and the SMB client go
 *        away): every reading that AskBeforePlayback() left behind (cancelled, or past its
 *        deadline) is told to stop, and waited for. A reading over HTTP stops within 100 ms (2 s at
 *        most are waited); one blocked in a call to a file server (SMB, NFS) ends when that call
 *        returns, at the timeout of that client (30 s by default), which is waited for. One that
 *        is left after that is said in the log. No reading starts after this.
 */
void StopReadings();

} // namespace MKV_EDITIONS
