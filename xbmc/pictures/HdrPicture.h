/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the photos of HDR in the slideshow (GUIWindowSlideShow): an AVIF or a HEIF whose picture is PQ or HLG is
// shown by the video player, through the output of the videos (HDR10, HLG, or mapped to SDR where the display has no
// HDR), from a still made of it (HdrStill.h); so is a JPEG with a gain map where HDR10 goes out, from its HDR
// rendition (HdrGainMap.h), and an AVIF or a HEIF with a gain map of ISO 21496-1 where HDR10 goes out, from its
// rendition for the display's headroom (HdrGainMapHeif.h); one of those with a base of HDR is drawn by the slideshow
// from its SDR rendition where HDR10 does not go out; every other picture is drawn by the slideshow as before.

#include "pictures/HdrStill.h"

#include <cstdint>
#include <string>

namespace KODI::PICTURES::HDRPICTURE
{
//! The HDR signal of a picture file, as its header says (a look at its first 2 MB, kept for the path; a grid's first
//! tile decoded): an AVIF or a HEIF of PQ or HLG; PQ for one with a gain map of ISO 21496-1 where HDR10 goes out (the
//! display takes it, HDR is on in the settings), and NONE for one with a gain map and a base of HDR where it does not
//! (the whole file read where its head names the gain map but does not hold it); PQ for a JPEG whose segments before
//! its first scan (up to 512 KB) say it has a gain map, where HDR10 goes out and this Kodi has libultrahdr (elsewhere
//! NONE, its file not read); NONE for every other file, and for one whose still could not be made (MarkFailed())
HDRSTILL::Signal SignalOfFile(const std::string& path);

//! The still of a picture of HDR for the video player (special://temp/hades-hdr-picture-0.mkv or -1.mkv, in turn):
//! decoded as the slideshow decodes it (CFFmpegImage: grids, rotation), or the rendition of its gain map (for an AVIF
//! or a HEIF, for the headroom of the display: of the peak set for the mapping of HDR10 to it where that is on, else
//! of its EDID's; its base where that is of HDR and needs nothing of the map), at most the size of the display, the
//! display's frame rate, shown for holdMs. Empty when it cannot be made (the reason in kodi.log).
std::string MakeStillFile(const std::string& path, int64_t holdMs);

//! The file is a still of a picture (VideoPlayer: its pictures stay, its time is the file's)
bool IsStill(const std::string& path);

//! The still of that picture could not be made: it is drawn as a picture from now on
void MarkFailed(const std::string& path);
} // namespace KODI::PICTURES::HDRPICTURE
