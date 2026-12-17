/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_HDR10PLUS_MAP_H
#define DVBRIDGE_HDR10PLUS_MAP_H
/* Hades: the HDR10+ metadata (SMPTE ST 2094-40:2020) of a picture that the bridge maps to a display itself
 * (dvbridge_render_plain() with a mapping on: an HDR10+ video adapted to the display, or mapped to SDR), as
 * dvbridge_hdr10plus_plain() takes them from FFmpeg's. Header-only and with no libplacebo or FFmpeg, so that
 * the renderer's header and the host tests include it.
 *
 * What the mapping does with them (dvbridge_render.c, map_to_display()):
 *  - the statistics: the scene's brightest is the highest MaxSCL (8.3), or, where every MaxSCL is 0, the last
 *    percentile of maxRGB (8.5), as ST 2094-40 Annex B.3 normalizes a picture; the curve maps from that
 *    brightest, not from the peak of the mastering display, so that a scene that the display can show goes out
 *    as mastered and a bright one is compressed by what it holds. The average of maxRGB (8.4) is the scene's
 *    average.
 *  - the tone curve (8.7: the knee point and the Bezier curve anchors, for a display of
 *    TargetedSystemDisplayMaximumLuminance, 7.1), where the picture carries one: the picture is mapped by it,
 *    with libplacebo's pl_tone_map_st2094_40, which is the curve of 8.7.4 on the maxRGB of each pixel
 *    normalized as B.3 (B.4.2: the same gain on the three components), its 1.0 the target. On a display of
 *    the target's peak that is the curve as the studio made it. On a display of another peak the standard
 *    defines no adaptation (B.4.1 leaves it to the device); libplacebo's moves the curve towards the identity
 *    as the display's peak goes up towards the scene's brightest (a scene that fits is not mapped) and towards
 *    a clip as it goes down.
 */
#include <math.h>
#include <stdbool.h>

#define DVBRIDGE_HDR10PLUS_ANCHORS_MAX 15

struct dvbridge_plain_hdr10plus {
    /* usable statistics of processing window 0 (dvbridge_hdr10plus_plain()); false, and every value 0, for
     * none: the picture is mapped by its static HDR10 metadata, as before, bit for bit */
    bool present;
    float scene_max[3]; /* the brightest of each component, cd/m2 (MaxSCL; see above where it is 0) */
    float scene_avg;    /* the average of maxRGB, cd/m2 */
    /* a usable tone curve: the picture is mapped by it */
    bool curve;
    float target; /* cd/m2: the display the curve is for */
    float knee_x, knee_y;
    /* the anchors P1..P(N-1) of 8.7.4. A curve of order 1 (no anchors: N = 1, B1(t) = t) is given as the same
     * curve of order 2, whose one anchor is 0.5 (2t(1-t) 0.5 + t^2 = t): libplacebo takes a curve without
     * anchors for no curve at all */
    unsigned anchors;
    float anchor[DVBRIDGE_HDR10PLUS_ANCHORS_MAX];
};

/* The tone mapping function f_N(s) of ST 2094-40 8.7.4, equations (1) to (5), on s in [0, 1] (0 below, 1
 * above), in double precision: for the check of a curve before it is used (dvbridge_hdr10plus_plain()). */
static inline double dvbridge_hdr10plus_curve_at(const struct dvbridge_plain_hdr10plus *h, double s)
{
    s = s < 0 ? 0 : s > 1 ? 1 : s;
    const double kx = h->knee_x, ky = h->knee_y;
    if (kx >= 1)
        return ky * s; /* (5) */
    if (kx > 0 && s < kx)
        return ky / kx * s; /* (4), the linear part */
    const unsigned n = h->anchors + 1;
    const double t = kx > 0 ? (s - kx) / (1 - kx) : s;
    /* B_N(t) = sum over k of C(N, k) t^k (1 - t)^(N - k) P_k, with P_0 = 0 and P_N = 1 */
    double b = 0, c = 1; /* c: C(N, k) */
    for (unsigned k = 0; k <= n; ++k) {
        const double p = k == 0 ? 0.0 : k == n ? 1.0 : (double)h->anchor[k - 1];
        b += c * pow(t, (double)k) * pow(1 - t, (double)(n - k)) * p;
        c = c * (double)(n - k) / (double)(k + 1);
    }
    return ky + (1 - ky) * b; /* (3), (4) */
}

#endif
