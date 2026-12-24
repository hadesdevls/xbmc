/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_scene_map.h. */
#include "dvbridge_scene_map.h"

#include <stddef.h>

/* The dead bands and the steps, in codes of 12-bit PQ. Within a scene, the measurement of the scene so far
 * already moves only by more than 16 codes for the brightest and 24 for the average (dvbridge_measured.c,
 * max_step, avg_step), which is right for metadata that a TV filters in time on its own; mapped here, every
 * change moves the curve of every pixel, so the bands are wider (32 codes is about 7 % of the luminance near
 * 1000 cd/m2) and a change is spread over at least 8 pictures (a third of a second at 24 fps). */
const struct dvbridge_scene_map_params dvbridge_scene_map_default_params = {
    .max_band = 32, .avg_band = 32, .max_rate = 4, .avg_rate = 4,
};

void dvbridge_scene_map_init(struct dvbridge_scene_map *s, const struct dvbridge_scene_map_params *params)
{
    if (!s)
        return;
    *s = (struct dvbridge_scene_map){0};
    s->p = params ? *params : dvbridge_scene_map_default_params;
}

void dvbridge_scene_map_reset(struct dvbridge_scene_map *s)
{
    if (!s)
        return;
    const struct dvbridge_scene_map_params p = s->p;
    *s = (struct dvbridge_scene_map){0};
    s->p = p;
}

/* the value moved towards its target by at most rate */
static float approach(float value, unsigned target, unsigned rate)
{
    const float t = (float)target;
    if (value < t)
        return value + (float)rate < t ? value + (float)rate : t;
    return value - (float)rate > t ? value - (float)rate : t;
}

static unsigned distance(float value, unsigned target)
{
    const float d = value > (float)target ? value - (float)target : (float)target - value;
    return (unsigned)(d + 0.5f);
}

bool dvbridge_scene_map_next(struct dvbridge_scene_map *s, bool measured, bool refresh, unsigned max_pq,
                             unsigned avg_pq, float *max_out, float *avg_out)
{
    if (!s || !max_out || !avg_out)
        return false;
    if (max_pq > 4095)
        max_pq = 4095;
    if (avg_pq > max_pq)
        avg_pq = max_pq;
    if (measured && (refresh || !s->present)) {
        /* a new scene (or the first one measured): taken as it is */
        s->present = true;
        s->max = (float)max_pq;
        s->avg = (float)avg_pq;
        s->target_max = max_pq;
        s->target_avg = avg_pq;
        s->scenes++;
    } else if (measured) {
        /* within the scene: a target that moved past its band is the new target */
        if (distance(s->max, max_pq) > s->p.max_band)
            s->target_max = max_pq;
        if (distance(s->avg, avg_pq) > s->p.avg_band)
            s->target_avg = avg_pq;
    }
    if (!s->present)
        return false;
    const float before_max = s->max, before_avg = s->avg;
    s->max = approach(s->max, s->target_max, s->p.max_rate);
    s->avg = approach(s->avg, s->target_avg, s->p.avg_rate);
    if (s->avg > s->max)
        s->avg = s->max;
    if (s->max != before_max || s->avg != before_avg)
        s->moves++;
    *max_out = s->max / 4095.0f;
    /* libplacebo maps by the pair only where both are above 0 (pl_hdr_metadata_contains()) */
    *avg_out = (s->avg < 1.0f ? 1.0f : s->avg) / 4095.0f;
    if (*avg_out > *max_out)
        *avg_out = *max_out;
    return *max_out > 0.0f;
}
