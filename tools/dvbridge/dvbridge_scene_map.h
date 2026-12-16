/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_SCENE_MAP_H
#define DVBRIDGE_SCENE_MAP_H
/* Hades: an HDR10 picture mapped to a display by its own scene, measured (videoscreen.hadeshdr10scenes). An
 * HDR10 video carries one brightness for the whole film (its mastering display, or MaxCLL); mapped to a projector
 * or to SDR by that, a dark scene is compressed as much as the brightest scene of the film. Where Hades measures
 * each scene (dvbridge_measured.h, as for HDR10 sent as Dolby Vision: level 1 of ST 2094-10 over the active area,
 * held per scene, the cuts found from the picture), the mapping can take the brightest and the average of the
 * scene instead, as it takes level 1 of a Dolby Vision video shown as HDR10 (dvbridge_render.c, display_mapping():
 * PL_HDR_METADATA_CIE_Y).
 *
 * This decides, picture by picture in the order of presentation, what the mapping is given, with hysteresis, so
 * that the picture does not pump within a shot:
 * - nothing measured yet (the start, after a seek): nothing (the static metadata map it, as before);
 * - the first picture of a scene (a cut, where the picture changes anyway): the scene as measured;
 * - within a scene the measurement of the scene so far can still rise (a highlight that comes in): a change of
 *   the brightest or of the average smaller than its dead band is not followed, and a larger one is followed
 *   gradually, by at most a step of codes a picture, so that the curve never jumps in the middle of a shot;
 * - a picture that was not measured in time keeps what the one before it had.
 * Values are codes of 12-bit PQ (0 to 4095), as level 1 carries them. It holds no GL and allocates nothing. */
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_scene_map_params {
    unsigned max_band, avg_band; /* changes within a scene smaller than these are not followed (codes) */
    unsigned max_rate, avg_rate; /* within a scene, the most a value moves in one picture (codes) */
};
extern const struct dvbridge_scene_map_params dvbridge_scene_map_default_params;

struct dvbridge_scene_map {
    struct dvbridge_scene_map_params p;
    bool present;          /* a scene is being mapped by */
    float max, avg;        /* what the mapping was given last (codes, fractional while it moves) */
    unsigned target_max, target_avg; /* what it moves towards within the scene */
    unsigned scenes, moves; /* counts since the last reset, for the log: scenes begun, pictures that moved */
};

/* params NULL: the defaults. Starts with nothing (present false). */
void dvbridge_scene_map_init(struct dvbridge_scene_map *s, const struct dvbridge_scene_map_params *params);
/* A seek, a new stream, or a failure of the measurement: nothing until the next scene is measured */
void dvbridge_scene_map_reset(struct dvbridge_scene_map *s);

/* What the picture presented now is mapped by. measured: its scene was measured (dvbridge_measured_take()
 * returned true, or a level 1 of measurements is held: dvbridge_measured_l1::measured); refresh: it is the first
 * picture of a scene; max_pq, avg_pq: the level 1 of its scene so far (codes). Out: true and the brightest and
 * the average to map by, PQ in [0, 1] (the average at least one code: libplacebo takes the pair only with both
 * above 0); false: none (the static metadata). */
bool dvbridge_scene_map_next(struct dvbridge_scene_map *s, bool measured, bool refresh, unsigned max_pq,
                             unsigned avg_pq, float *max_out, float *avg_out);

#ifdef __cplusplus
}
#endif
#endif
