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
 * held per scene, the cuts found from the picture), the mapping can take the brightest of the scene instead
 * (dvbridge_render.c, map_scene()): each scene is mapped as a film whose static metadata had the scene's brightest
 * as their peak.
 *
 * This decides, picture by picture in the order of presentation, the brightest the mapping is given:
 * - nothing measured yet (the start, after a seek): nothing (the static metadata map it, as before);
 * - the first picture of a scene (a cut, where the picture changes anyway): the brightest of the scene as
 *   measured, with the pictures of it already measured ahead;
 * - within a scene it never falls, and it rises on the picture that brings a brighter light, at once: to the
 *   brightest of the scene up to that picture, so that the light is not brought to the display's peak while the
 *   mapping catches up (its detail lost);
 * - where that light is measured ahead (the pictures queued for presentation, dvbridge_measured_l1::ahead_max_pq),
 *   the rise is shared out over the pictures up to it, an equal part on each, and the light's own picture takes the
 *   last part: no step as large as the whole rise, which at a dim display moved the curve by more than 1 Delta E
 *   ITP from one picture to the next (the pictures before the light are mapped a little more compressed than they
 *   need, never more than the light needs);
 * - it is never above what the static metadata map from (the peak of the mastering display, or MaxCLL without it,
 *   as libplacebo takes them: pl_color_space_nominal_luma_ex()): the colourist saw nothing brighter, and a mapping
 *   from above it would compress what the display can show more than the static metadata do;
 * - a picture that was not measured in time keeps what the one before it had.
 * The average of the scene, which only a dynamic target reads (dvbridge_render.c, map_trades()), is taken on the
 * first picture of a scene and held for it, but not from a scene known on its first picture to end within the
 * pictures measured after it: that one keeps the average of the scene before (dvbridge_scene_map_next()).
 * With BT.2390, whose curve leaves the picture as mastered up to a knee that is the higher the dimmer the
 * brightest it maps from, every picture is then mapped at least as near to the master as by the static metadata,
 * and the lights up to that peak keep their detail as they do with them.
 * And where the user gives a time to its rise or to its fall within a scene (dvbridge_scene_map_picture::rise and
 * fall; none: all of the above, to the bit), what the mapping is given eases towards it over that time (95 % of the
 * way there), a cut being taken at once all the same: a rise with a time leaves a light that comes in above the
 * display's peak while it lasts, and a fall gives a scene that darkens the light that the display has left for it.
 * Values are codes of 12-bit PQ (0 to 4095), as level 1 carries them. It holds no GL and allocates nothing. */
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DVBRIDGE_SCENE_MAP_AHEAD_MAX 8

/* What is known of the picture presented now */
struct dvbridge_scene_map_picture {
    bool measured;         /* a level 1 of measurements is held (dvbridge_measured_l1::measured): its own, or where
                            * it was not measured in time, what was taken last (the values below unchanged) */
    bool refresh;          /* it is the first picture of a scene, or the first taken after a cut found late
                            * (dvbridge_measured_l1::refresh) */
    unsigned max_pq;       /* the brightest of its scene, with the pictures of it measured ahead (codes) */
    unsigned shown_max_pq; /* ... up to it, without those (dvbridge_measured_l1::shown_max_pq; 0: none) */
    float static_peak;     /* what its static metadata map from, cd/m2: the white of the mastering display, or MaxCLL
                            * without it (0: neither, no bound) */
    /* the pictures of its scene measured after it, nearest first, and the brightest of the scene up to each
     * (dvbridge_measured_l1::ahead_n, ahead_max_pq); 0: none (no rise is shared out) */
    unsigned ahead_n;
    unsigned ahead_max_pq[DVBRIDGE_SCENE_MAP_AHEAD_MAX];
    unsigned avg_pq;       /* the average of its scene as measured (dvbridge_measured_l1::avg_pq, codes) */
    bool ahead_cut;        /* a cut among the pictures measured after it (dvbridge_measured_l1::ahead_cut) */
    /* the brightest of the picture alone (dvbridge_measured_l1::own_max_pq; 0: not known); how long the rise and the
     * fall take, in seconds (0: at once, and never within a scene); and the time since the picture before (0: the same
     * one again) */
    unsigned own_max_pq;
    float rise, fall, seconds;
};

struct dvbridge_scene_map {
    bool present;      /* a scene is being mapped by */
    unsigned max;      /* the brightest the mapping was given last (codes) */
    bool at_peak;      /* ... and it is the static peak: the picture is mapped by the static metadata themselves,
                        * byte for byte as without the setting (dvbridge_plain::scene) */
    unsigned avg;      /* the average of the scene as measured on its first picture, held for the scene (codes): for
                        * a dynamic target (videoscreen.hadeshdr10brightness), which the average moves; that of the
                        * scene before where this one ends within the pictures measured after its first; always
                        * below max */
    float eased;       /* what the mapping was given last, where a time eases it (codes) */
    unsigned scenes;   /* counts since the last reset, for the log: scenes begun, */
    unsigned rises;    /* pictures whose brightest rose within a scene with a light on them, */
    unsigned ramps;    /* pictures whose brightest rose toward a light measured ahead, */
    unsigned bounded;  /* pictures whose measured brightest the static peak held down, */
    unsigned kept;     /* and scenes that kept the average of the scene before */
};

/* A new video, a seek, or a failure of the measurement: nothing until the next scene is measured */
void dvbridge_scene_map_reset(struct dvbridge_scene_map *s);

/* The code of 12-bit PQ of a luminance in cd/m2 (ST 2084), rounded down; 4095 for 0 or less (no bound) */
unsigned dvbridge_scene_map_peak_code(float nits);

/* What the picture presented now is mapped by. Out: true and the brightest to map from, PQ in (0, 1]; false: none
 * (the static metadata). Held at the static peak (s->at_peak), the brightest is the peak itself, and the picture is
 * mapped by the static metadata. */
bool dvbridge_scene_map_next(struct dvbridge_scene_map *s, const struct dvbridge_scene_map_picture *picture,
                             float *max_out);

#ifdef __cplusplus
}
#endif
#endif
