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

/* SMPTE ST 2084, the inverse of its EOTF: nits (0, 10000) to PQ; 1 for anything else */
static double peak_pq(float nits)
{
    if (!(nits > 0.0f) || !(nits < 10000.0f))
        return 1.0;
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128;
    const double c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    const double y = pow((double)nits / 10000.0, m1);
    const double n = pow((c1 + c2 * y) / (1 + c3 * y), m2);
    return n < 0 ? 0 : n > 1 ? 1 : n;
}

unsigned dvbridge_scene_map_peak_code(float nits)
{
    /* rounded down: a code above the peak would map from above it, and compress what the display can show a little
     * more than the static metadata do (the white of 1000 cd/m2 is 3078.7 codes); a scene held at it is mapped by
     * the static metadata themselves (dvbridge_scene_map::at_peak) */
    const double c = floor(peak_pq(nits) * 4095);
    return c < 0 ? 0 : c > 4095 ? 4095 : (unsigned)c;
}

/* A rise within a scene is followed at once and whole. Followed by at most 4 codes a picture past a dead band of
 * 32 codes, as earlier builds did, a light that came in stayed above what the mapping took, brought to the
 * display's peak with its detail lost, for as long as it caught up: over the measurements of a test film, 8 % of
 * its pictures, by 232 codes on average and up to 890. Followed at once, the curve changes on the picture whose
 * content changes, and with BT.2390 only above its knee. Where the light is measured ahead, the rise starts on the
 * picture that knows of it, an equal part a picture: the light still has the whole of it on its own picture. */
bool dvbridge_scene_map_next(struct dvbridge_scene_map *s, const struct dvbridge_scene_map_picture *picture,
                             float *max_out)
{
    if (!s || !picture || !max_out)
        return false;
    const unsigned bound = dvbridge_scene_map_peak_code(picture->static_peak);
    unsigned max_pq = picture->max_pq > 4095 ? 4095 : picture->max_pq;
    unsigned shown = picture->shown_max_pq > 4095 ? 4095 : picture->shown_max_pq;
    const bool held_down = max_pq > bound || shown > bound;
    const bool eases = picture->rise > 0.0f || picture->fall > 0.0f;
    const bool cut = picture->measured && (picture->refresh || !s->present);
    const unsigned was = s->max;
    max_pq = max_pq > bound ? bound : max_pq;
    shown = shown > bound ? bound : shown;
    if (picture->measured && (picture->refresh || !s->present)) {
        /* a new scene (or the first one measured): taken as it is; but its average, which moves the whole picture
         * under a dynamic target, not where a cut is measured within the pictures after its first one: a scene that
         * short was more often a flash, an explosion, a flicker or fast motion within one shot than a shot of its
         * own (16 times in 25 over the measurements of two films, measured 2 pictures ahead), and its average, then
         * the next scene's, moved the whole picture by more than 1 Delta E ITP from one picture to the next within
         * the shot. It keeps the average of the scene before: a shot that short keeps the exposure of the one
         * before it, which is no change at all. (Over those films, mapped with libplacebo's dynamic target to
         * displays of 100, 203 and 600 cd/m2, the changes of the curve of more than 1 Delta E ITP within a shot
         * went from 19, 17 and 14 to 9, 8 and 7 on the one, and from 7, 2 and 4 to 5, 2 and 4 on the other; the
         * brightest is taken as before, and nothing is clipped.) */
        const bool keep = s->present && picture->ahead_cut;
        s->present = true;
        s->max = max_pq;
        if (keep)
            s->kept++;
        else
            s->avg = picture->avg_pq;
        if (s->avg >= s->max)
            s->avg = s->max ? s->max - 1 : 0;
        s->scenes++;
    } else if (picture->measured && s->present) {
        /* within the scene, never down: the brightest up to this picture, where it is above what the mapping has;
         * and toward each brighter light measured ahead, k pictures after the next one, 1 / (k + 2) of the way there
         * (rounded up): this picture, the k between and the light's own picture take equal parts, the last one on
         * the light's picture */
        unsigned next = shown > s->max ? shown : s->max;
        const unsigned n = picture->ahead_n < DVBRIDGE_SCENE_MAP_AHEAD_MAX ? picture->ahead_n
                                                                           : DVBRIDGE_SCENE_MAP_AHEAD_MAX;
        for (unsigned k = 0; k < n; ++k) {
            unsigned a = picture->ahead_max_pq[k] > 4095 ? 4095 : picture->ahead_max_pq[k];
            a = a > bound ? bound : a;
            if (a > s->max) {
                const unsigned share = s->max + (a - s->max + k + 1) / (k + 2);
                next = share > next ? share : next;
            }
        }
        if (next > s->max) {
            if (shown > s->max)
                s->rises++;
            else
                s->ramps++;
            s->max = next;
        }
    }
    if (!s->present || !s->max) {
        s->at_peak = false;
        return false;
    }
    if (held_down)
        s->bounded++;
    /* (the user's own times: towards the brightest of the scene up to now, or, where it may fall, that of the picture) */
    if (!eases || cut)
        s->eased = (float)s->max;
    else if (picture->seconds > 0.0f) {
        const unsigned own = picture->own_max_pq > bound ? bound : picture->own_max_pq;
        /* (a light measured ahead is still risen to over the pictures before it) */
        float to = picture->fall > 0.0f && s->max <= was ? (own ? (float)own : s->eased) : (float)s->max;
        const float time = to > s->eased ? picture->rise : picture->fall;
        if (time > 0.0f)
            to = s->eased + (to - s->eased) * (1.0f - expf(-3.0f * picture->seconds / time));
        if (to > s->eased || picture->fall > 0.0f)
            s->eased = to;
    }
    if (eases && s->eased < (float)bound) {
        s->at_peak = false;
        *max_out = fmaxf(s->eased, 1.0f) / 4095.0f;
        return true;
    }
    /* (held at the static peak: mapped by the static metadata themselves, not from the code under the peak nor from
     * the peak converted again: a picture at the film's white is mapped as without the setting, byte for byte) */
    s->at_peak = s->max >= bound;
    *max_out = s->at_peak ? (float)peak_pq(picture->static_peak) : (float)s->max / 4095.0f;
    return true;
}
