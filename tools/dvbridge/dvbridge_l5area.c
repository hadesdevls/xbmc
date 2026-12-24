/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_l5area.h"

#include "dvbridge_limits.h"
#include "dvbridge_metadata.h"

#include <math.h>
#include <string.h>

const char dvbridge_l5_no_block[] = "the metadata have no level 5 block";
const char dvbridge_l5_unreadable[] = "the Dolby Vision metadata cannot be read";

const char *dvbridge_l5_area(const void *metadata, size_t bytes, int width, int height, bool of_picture,
                             int area[4], bool *scene, unsigned offsets[4])
{
    if (scene)
        *scene = false;
    const AVDOVIMetadata *m = metadata;
    if (!m || !dvbridge_dv_readable(m, bytes))
        return dvbridge_l5_unreadable;
    if (scene)
        *scene = av_dovi_get_color(m)->scene_refresh_flag != 0;
    if (width < 2 || height < 2 || width > DVBRIDGE_SOURCE_MAX_WIDTH || height > DVBRIDGE_SOURCE_MAX_HEIGHT)
        return "the picture is of a size the bridge does not take";
    const AVDOVIDmData *l5 = NULL;
    for (int i = 0; i < m->num_ext_blocks; i++) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level != 5)
            continue;
        if (l5)
            return "the metadata have more than one level 5 block";
        l5 = e;
    }
    if (!l5)
        return dvbridge_l5_no_block;
    const unsigned given[4] = {l5->l5.left_offset, l5->l5.right_offset, l5->l5.top_offset, l5->l5.bottom_offset};
    if (offsets)
        memcpy(offsets, given, sizeof(given));
    return dvbridge_l5_offsets_area(width, height, given, of_picture, area);
}

const char *dvbridge_l5_offsets_area(int width, int height, const unsigned offsets[4], bool of_picture, int area[4])
{
    if (width < 2 || height < 2 || width > DVBRIDGE_SOURCE_MAX_WIDTH || height > DVBRIDGE_SOURCE_MAX_HEIGHT)
        return "the picture is of a size the bridge does not take";
    /* The serializer's reading of the offsets, of the picture placed in the raster as native output places a
     * picture drawn whole at its own shape: at its own size where it fits in 3840x2160, so that the margins are in
     * its samples; a larger one (up to 4096x2304) scaled down to fit, its margins brought back to its samples.
     * of_picture: the reading measured for a video (dvbridge_dv_l5_of_picture()), here for the video of this state,
     * 0 (cm40_video). */
    struct dvbridge_dv d;
    memset(&d, 0, sizeof(d));
    const double s = fmin(1.0, fmin(3840.0 / width, 2160.0 / height));
    d.source_w = width;
    d.source_h = height;
    d.dest_w = s < 1.0 ? (int)fmin(3840.0, (double)lround(width * s)) : width;
    d.dest_h = s < 1.0 ? (int)fmin(2160.0, (double)lround(height * s)) : height;
    dvbridge_dv_l5_of_picture(&d, 0, of_picture);
    unsigned v[4];
    if (!dvbridge_dv_margins(&d, offsets[0], offsets[1], offsets[2], offsets[3], v))
        return d.refused ? d.refused : "the level 5 offsets fit no reading of the picture";
    /* the margins less the place's own (the raster right of and below the place), in samples of the picture */
    const double kx = (double)width / d.dest_w, ky = (double)height / d.dest_h;
    const long left = lround(v[0] * kx), top = lround(v[2] * ky);
    const long right = lround(((double)v[1] - (3840 - d.dest_w)) * kx);
    const long bottom = lround(((double)v[3] - (2160 - d.dest_h)) * ky);
    if (left < 0 || top < 0 || right < 0 || bottom < 0 || left + right >= width || top + bottom >= height)
        return "the level 5 offsets leave no picture";
    area[0] = (int)left;
    area[1] = (int)top;
    area[2] = width - (int)right;
    area[3] = height - (int)bottom;
    return NULL;
}
