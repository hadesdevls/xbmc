/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_L5AREA_H
#define DVBRIDGE_L5AREA_H
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Hades: the active area of a picture as its Dolby Vision metadata give it in their level 5 block, read as the
 * serializer of native output reads that block (dvbridge_dv_margins() in dvbridge_metadata.h): as offsets of the
 * picture, or as those of a 3840x2160 master that the picture was cropped or scaled from, each side taking the
 * smaller of the two margins, so that a wrong reading can only leave a part of the bars in, never take picture out.
 * For the zoom to the active area (Kodi: ActiveAreaZoom.h).
 *
 * metadata, bytes: the AVDOVIMetadata of the picture as FFmpeg gives it (checked by dvbridge_dv_readable() before
 * anything is read); width, height: the picture's size in samples.
 * Returns NULL, with area holding the active area (left, top, right, bottom, in samples of the picture, right and
 * bottom excluded), or why there is none, a fixed text: the metadata cannot be read, the picture is of a size the
 * bridge does not take, the metadata have no level 5 block or more than one (the serializer refuses such a frame),
 * or the offsets fit no reading of the picture.
 * scene (may be NULL): the RPU marks the picture as the first of a scene (scene_refresh_flag); false where the
 * metadata cannot be read.
 * offsets (may be NULL): the offsets of the level 5 block as the RPU gives them (left, right, top, bottom), where
 * there is one block; else left as they are. */
const char *dvbridge_l5_area(const void *metadata, size_t bytes, int width, int height, int area[4],
                             bool *scene, unsigned offsets[4]);

#ifdef __cplusplus
}
#endif
#endif
