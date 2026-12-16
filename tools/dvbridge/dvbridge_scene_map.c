/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_scene_map.h. */
#include "dvbridge_scene_map.h"

#include <math.h>
#include <stddef.h>

void dvbridge_scene_map_reset(struct dvbridge_scene_map *s)
{
    if (s)
        *s = (struct dvbridge_scene_map){0};
}

unsigned dvbridge_scene_map_peak_code(float nits)
{
    if (!(nits > 0.0f) || !(nits < 10000.0f))
        return 4095;
    /* SMPTE ST 2084, the inverse of its EOTF */
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128;
    const double c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    const double y = pow((double)nits / 10000.0, m1);
    const double n = pow((c1 + c2 * y) / (1 + c3 * y), m2);
    /* rounded down: a code above the peak would map from above it, and compress what the display can show a little
     * more than the static metadata do (the white of 1000 cd/m2 is 3078.7 codes) */
    const double c = floor(n * 4095);
    return c < 0 ? 0 : c > 4095 ? 4095 : (unsigned)c;
}

/* A rise within a scene is followed at once and whole. Followed by at most 4 codes a picture past a dead band of
 * 32 codes, as earlier builds did, a light that came in stayed above what the mapping took, brought to the
 * display's peak with its detail lost, for as long as it caught up: over the measurements of a test film, 8 % of
 * its pictures, by 232 codes on average and up to 890. Followed at once, the curve changes on the picture whose
 * content changes, and with BT.2390 only above its knee. */
bool dvbridge_scene_map_next(struct dvbridge_scene_map *s, const struct dvbridge_scene_map_picture *picture,
                             float *max_out)
{
    if (!s || !picture || !max_out)
        return false;
    const unsigned bound = dvbridge_scene_map_peak_code(picture->static_peak);
    unsigned max_pq = picture->max_pq > 4095 ? 4095 : picture->max_pq;
    unsigned shown = picture->shown_max_pq > 4095 ? 4095 : picture->shown_max_pq;
    const bool held_down = max_pq > bound || shown > bound;
    max_pq = max_pq > bound ? bound : max_pq;
    shown = shown > bound ? bound : shown;
    if (picture->measured && (picture->refresh || !s->present)) {
        /* a new scene (or the first one measured): taken as it is */
        s->present = true;
        s->max = max_pq;
        s->scenes++;
    } else if (picture->measured && s->present && shown > s->max) {
        /* within the scene: the brightest up to this picture, where it is above what the mapping has (never down) */
        s->max = shown;
        s->rises++;
    }
    if (!s->present || !s->max)
        return false;
    if (held_down)
        s->bounded++;
    *max_out = (float)s->max / 4095.0f;
    return true;
}
