/*
 *  From the Dolby Vision module (dvbridge) of CroqueMr's Dolby Vision fork of LibreELEC
 *  (kodi-9990-native-dv), whose author offers his original contributions under GPL-2.0-or-later
 *  (CB1/docs/GPL2-MIGRATION.md and ADAPTER-MIGRATION.md of github.com/CroqueMr/libreelec-x86-DV).
 *  Changes: Copyright (C) 2026 Hades.
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Validate parsed Dolby Vision metadata before handing reshaping parameters to libplacebo. */
#include "dvbridge_placebo.h"
#include "dvbridge_metadata.h"
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/tone_mapping.h>
#include <libplacebo/utils/libav.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

/* The light levels of a level 6 block as the block has them, like those of an HDR10 stream: the content may be
 * brighter than the mastering display says. Only what cannot be a light level is left out: more than the signal can
 * carry, or a frame average above the brightest pixel. Either may be 0, not known, with the other one given. */
static void level6_light(struct dvbridge_hdr10_static *out, const AVDOVIDmData *l6)
{
    if (l6->l6.max_cll <= 10000) {
        out->max_cll = l6->l6.max_cll;
        if (l6->l6.max_fall <= (l6->l6.max_cll ? l6->l6.max_cll : 10000))
            out->max_fall = l6->l6.max_fall;
    }
}

bool dvbridge_hdr10_static(struct dvbridge_hdr10_static *out, const void *metadata, size_t bytes)
{
    if (!out || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata) ||
        !dvbridge_dv_readable(metadata, bytes))
        return false;
    *out = (struct dvbridge_hdr10_static){0};
    const AVDOVIMetadata *m = metadata;
    const AVDOVIDmData *l6 = av_dovi_find_level(m, 6);
    if (l6 && l6->l6.max_luminance > 0 && l6->l6.max_luminance <= 10000 &&
        l6->l6.min_luminance < l6->l6.max_luminance * 10000u) {
        out->level6 = true;
        out->max_luminance = l6->l6.max_luminance;
        out->min_luminance = l6->l6.min_luminance; /* 16 bits in the block */
        level6_light(out, l6);
        return true;
    }
    const AVDOVIColorMetadata *color = av_dovi_get_color(m);
    if (color->source_max_pq == 0 || color->source_max_pq > 4095 ||
        color->source_min_pq >= color->source_max_pq)
        return false;
    const float max = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, color->source_max_pq / 4095.0f);
    const float min = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, color->source_min_pq / 4095.0f);
    if (!(max >= 1) || max > 10000 || !(min >= 0) || min >= max)
        return false;
    out->max_luminance = (unsigned)(max + 0.5f);
    /* a black level above what the field holds (6.5535 cd/m2) is not one a mastering display has */
    out->min_luminance = min * 10000 + 0.5f < 65535 ? (unsigned)(min * 10000 + 0.5f) : 65535;
    /* Hades: a level 6 block of light levels alone, {0, 0, MaxCLL, MaxFALL}: they go with the range of the source,
     * as a licensed decoder sends them in HDR10 (measured in 2.0: the range of the source as the mastering display and
     * the light levels of the block; without the block, or with one of all four 0, none; the HDR10 metadata of the
     * container and of the base layer left out). A block whose mastering display is there and cannot be one is left
     * out whole, as before (not measured). */
    if (l6 && l6->l6.max_luminance == 0 && l6->l6.min_luminance == 0)
        level6_light(out, l6);
    return true;
}

bool dvbridge_hdr10_gamut_xy(enum dvbridge_hdr10_gamut gamut, float xy[8])
{
    enum pl_color_primaries prim;
    switch (gamut) {
    case DVBRIDGE_HDR10_GAMUT_BT2020: prim = PL_COLOR_PRIM_BT_2020; break;
    case DVBRIDGE_HDR10_GAMUT_P3_D65: prim = PL_COLOR_PRIM_DISPLAY_P3; break;
    case DVBRIDGE_HDR10_GAMUT_BT709:  prim = PL_COLOR_PRIM_BT_709; break;
    default: return false;
    }
    if (!xy)
        return false;
    const struct pl_raw_primaries *p = pl_raw_primaries_get(prim);
    const struct pl_cie_xy points[4] = {p->red, p->green, p->blue, p->white};
    for (int i = 0; i < 4; ++i) {
        xy[2 * i] = points[i].x;
        xy[2 * i + 1] = points[i].y;
    }
    return true;
}

/* Hades: how far a point is outside a triangle (CIE xy, counter-clockwise or not): the farthest it is past
 * one of its edges, 0 inside; and the nearest point of the triangle's edges */
static float outside_triangle(const float t[6], float px, float py)
{
    const float area = (t[2] - t[0]) * (t[5] - t[1]) - (t[4] - t[0]) * (t[3] - t[1]);
    float worst = 0;
    for (int e = 0; e < 3; ++e) {
        const float ax = t[2 * e], ay = t[2 * e + 1];
        const float bx = t[2 * ((e + 1) % 3)], by = t[2 * ((e + 1) % 3) + 1];
        float d = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / hypotf(bx - ax, by - ay);
        if (area < 0)
            d = -d;
        if (-d > worst)
            worst = -d;
    }
    return worst;
}

static void nearest_on_edges(const float t[6], float px, float py, float *qx, float *qy)
{
    float best = INFINITY;
    for (int e = 0; e < 3; ++e) {
        const float ax = t[2 * e], ay = t[2 * e + 1];
        const float bx = t[2 * ((e + 1) % 3)], by = t[2 * ((e + 1) % 3) + 1];
        const float vx = bx - ax, vy = by - ay;
        float k = ((px - ax) * vx + (py - ay) * vy) / (vx * vx + vy * vy);
        k = k < 0 ? 0 : k > 1 ? 1 : k;
        const float cx = ax + k * vx, cy = ay + k * vy, d = hypotf(px - cx, py - cy);
        if (d < best) {
            best = d;
            *qx = cx;
            *qy = cy;
        }
    }
}

/* Hades: the spectral locus of the CIE 1931 2-degree standard observer (CIE 015, the chromaticities of
 * monochromatic light, 380 to 700 nm), and the line of purples back to 380 nm: the colours that light can have. The
 * primaries of BT.2020 are on it (630, 532 and 467 nm), as the host test checks. */
static const float LOCUS[][2] = {
    {0.1741f, 0.0050f}, {0.1733f, 0.0048f}, {0.1714f, 0.0051f}, {0.1689f, 0.0069f}, {0.1644f, 0.0109f},
    {0.1566f, 0.0177f}, {0.1440f, 0.0297f}, {0.1355f, 0.0399f}, {0.1241f, 0.0578f}, {0.1096f, 0.0868f},
    {0.0913f, 0.1327f}, {0.0687f, 0.2007f}, {0.0454f, 0.2950f}, {0.0235f, 0.4127f}, {0.0082f, 0.5384f},
    {0.0039f, 0.6548f}, {0.0139f, 0.7502f}, {0.0389f, 0.8120f}, {0.0743f, 0.8338f}, {0.1142f, 0.8262f},
    {0.1547f, 0.8059f}, {0.1929f, 0.7816f}, {0.2296f, 0.7543f}, {0.3016f, 0.6923f}, {0.3731f, 0.6245f},
    {0.4441f, 0.5547f}, {0.5125f, 0.4866f}, {0.5752f, 0.4242f}, {0.6270f, 0.3725f}, {0.6658f, 0.3340f},
    {0.6915f, 0.3083f}, {0.7079f, 0.2920f}, {0.7190f, 0.2809f}, {0.7260f, 0.2740f}, {0.7300f, 0.2700f},
    {0.7334f, 0.2666f}, {0.7347f, 0.2653f},
};

float dvbridge_xy_outside_locus(float x, float y)
{
    const int n = (int)(sizeof(LOCUS) / sizeof(LOCUS[0]));
    double area = 0;
    for (int i = 0; i < n; ++i)
        area += (double)LOCUS[i][0] * (double)LOCUS[(i + 1) % n][1] - (double)LOCUS[(i + 1) % n][0] * (double)LOCUS[i][1];
    float worst = 0;
    for (int i = 0; i < n; ++i) {
        const float ax = LOCUS[i][0], ay = LOCUS[i][1], bx = LOCUS[(i + 1) % n][0], by = LOCUS[(i + 1) % n][1];
        const float len = hypotf(bx - ax, by - ay);
        if (len <= 0)
            continue;
        float d = ((bx - ax) * (y - ay) - (by - ay) * (x - ax)) / len;
        if (area < 0)
            d = -d;
        if (-d > worst)
            worst = -d;
    }
    return worst;
}

float dvbridge_hdr10_xy_onto_bt2020(float xy[6])
{
    if (!xy)
        return 0.0f;
    const struct pl_raw_primaries *bt = pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
    const float t[6] = {bt->red.x, bt->red.y, bt->green.x, bt->green.y, bt->blue.x, bt->blue.y};
    float moved = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float px = xy[2 * i], py = xy[2 * i + 1];
        if (!(outside_triangle(t, px, py) > 0))
            continue;
        float qx = px, qy = py;
        nearest_on_edges(t, px, py, &qx, &qy);
        const float d = hypotf(px - qx, py - qy);
        if (d > moved)
            moved = d;
        xy[2 * i] = qx;
        xy[2 * i + 1] = qy;
    }
    return moved;
}

/* Hades: polygons in xy, counter-clockwise */
struct xy_poly {
    int n;
    float p[16][2];
};

static float poly_area(const struct xy_poly *a)
{
    float s = 0;
    for (int i = 0; i < a->n; ++i)
        s += a->p[i][0] * a->p[(i + 1) % a->n][1] - a->p[(i + 1) % a->n][0] * a->p[i][1];
    return s / 2;
}

static struct xy_poly tri_ccw(const float t[6])
{
    struct xy_poly a = {3, {{t[0], t[1]}, {t[2], t[3]}, {t[4], t[5]}}};
    if (poly_area(&a) < 0) {
        a.p[1][0] = t[4];
        a.p[1][1] = t[5];
        a.p[2][0] = t[2];
        a.p[2][1] = t[3];
    }
    return a;
}

/* (Sutherland-Hodgman: a clipped by the convex b) */
static struct xy_poly poly_clip(struct xy_poly a, const struct xy_poly *b)
{
    for (int e = 0; e < b->n && a.n; ++e) {
        const float ax = b->p[e][0], ay = b->p[e][1];
        const float bx = b->p[(e + 1) % b->n][0], by = b->p[(e + 1) % b->n][1];
        struct xy_poly out = {0};
        for (int i = 0; i < a.n && out.n < 15; ++i) {
            const float *p = a.p[i], *q = a.p[(i + 1) % a.n];
            const float dp = (bx - ax) * (p[1] - ay) - (by - ay) * (p[0] - ax);
            const float dq = (bx - ax) * (q[1] - ay) - (by - ay) * (q[0] - ax);
            if (dp >= 0) {
                out.p[out.n][0] = p[0];
                out.p[out.n][1] = p[1];
                out.n++;
            }
            if ((dp >= 0) != (dq >= 0) && out.n < 15) {
                const float k = dp / (dp - dq);
                out.p[out.n][0] = p[0] + k * (q[0] - p[0]);
                out.p[out.n][1] = p[1] + k * (q[1] - p[1]);
                out.n++;
            }
        }
        a = out;
    }
    return a;
}

enum dvbridge_ll_gamut dvbridge_ll_gamut_of(const float given[6], float out[6], const char **why)
{
    const char *unused;
    if (!why)
        why = &unused;
    *why = NULL;
    if (!given || !out)
        return DVBRIDGE_LL_GAMUT_REFUSED;
    memcpy(out, given, 6 * sizeof(float));
    const struct pl_raw_primaries *bt = pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
    const float t[6] = {bt->red.x, bt->red.y, bt->green.x, bt->green.y, bt->blue.x, bt->blue.y};
    bool past = false;
    float farthest = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (!(given[2 * i] > 0.0f && given[2 * i] < 1.0f && given[2 * i + 1] > 0.0f && given[2 * i + 1] < 1.0f)) {
            *why = "a primary that is no colour";
            return DVBRIDGE_LL_GAMUT_REFUSED;
        }
        const float out_bt = outside_triangle(t, given[2 * i], given[2 * i + 1]);
        past = past || out_bt > DVBRIDGE_CUSTOM_SLACK;
        if (out_bt > farthest)
            farthest = out_bt;
    }
    /* (within BT.2020 and the rounding of the block: as before, dvbridge_hdr10_custom_xy()) */
    if (!past)
        return DVBRIDGE_LL_GAMUT_AS_GIVEN;
    /* What no display has is refused, as before. The bounds are those of the blocks at hand: Hades' EDID corpus (224
     * unique Dolby VSVDBs) gives primaries past BT.2020 by 0.017 in xy at the most (63 of them past the rounding), and
     * past the spectral locus by 0.017 at the most (eight LG TVs and receivers that pass their EDID on, whose red and
     * blue are rounded past it: no light has those colours, but the displays are real); issue #25's laser projector,
     * past BT.2020 by 0.050 (its green), within the locus. So: a primary farther past BT.2020 than
     * DVBRIDGE_LL_MAX_PAST (1.5 times issue #25's: a version 2 block of zeros has its green 0.154 past it) or past
     * the locus by more than DVBRIDGE_LL_LOCUS_SLACK (the corpus's 0.017 and two steps of the block's 1/256);
     * primaries out of the order of red, green and blue; a white outside them or no triangle; and a gamut of which
     * less than DVBRIDGE_LL_MIN_AREA of BT.2020 is inside it. */
    if (farthest > DVBRIDGE_LL_MAX_PAST) {
        *why = "a primary farther past BT.2020 than any display's";
        return DVBRIDGE_LL_GAMUT_REFUSED;
    }
    for (int i = 0; i < 3; ++i)
        if (dvbridge_xy_outside_locus(given[2 * i], given[2 * i + 1]) > DVBRIDGE_LL_LOCUS_SLACK) {
            *why = "a primary past the spectral locus: no light has that colour";
            return DVBRIDGE_LL_GAMUT_REFUSED;
        }
    const struct pl_raw_primaries d = {.red = {given[0], given[1]}, .green = {given[2], given[3]},
                                       .blue = {given[4], given[5]}, .white = {0.3127f, 0.3290f}};
    if (!pl_primaries_compatible(&d, bt)) {
        *why = "primaries out of the order of red, green and blue";
        return DVBRIDGE_LL_GAMUT_REFUSED;
    }
    if (!pl_primaries_valid(&d)) {
        *why = "primaries whose triangle has no white (D65) inside it";
        return DVBRIDGE_LL_GAMUT_REFUSED;
    }
    const struct xy_poly bt_p = tri_ccw(t), disp = tri_ccw(given);
    const struct xy_poly inter = poly_clip(disp, &bt_p);
    if (inter.n < 3 || poly_area(&inter) < DVBRIDGE_LL_MIN_AREA * poly_area(&bt_p)) {
        *why = "a triangle of which too little is inside BT.2020 to be a display's";
        return DVBRIDGE_LL_GAMUT_REFUSED;
    }
    /* The triangle, chosen by measurement (the software bridge; Delta E ITP, ITU-R BT.2124, of what the display shows,
     * its own RGB clipped, against the picture with each colour that it cannot show brought in by the least chroma at
     * its intensity and hue; issue #25's projector, five blocks of the corpus and three made-up laser greens, on a
     * colour chart and three frames of the test videos, on a bench made for it): each primary past BT.2020
     * taken to the nearest point of BT.2020's edge, against the largest triangle inside the intersection of the
     * display's and BT.2020's (all of it a display can show; libplacebo's pl_primaries_clip() makes the same, to
     * within 0.001). The edge alters what
     * the display can show less (issue #25's: Delta E ITP 1.0 against 2.7 on those colours, 4.2 against 5.3 on the
     * whole picture, as libplacebo's perceptual mapping compresses more of what is inside a smaller target), and what it
     * cannot show is lost either way: the display clips the sliver of the target past its own edges (2.9 % of it for
     * issue #25's) where the intersection maps it in (the largest error of the two within 1.3 of each other). Over the
     * 24 cases of real blocks: a mean of 13.4 against 13.6, the 99th percentile 54.5 against 54.9. */
    float edge[6];
    memcpy(edge, given, sizeof(edge));
    dvbridge_hdr10_xy_onto_bt2020(edge);
    const struct pl_raw_primaries e = {.red = {edge[0], edge[1]}, .green = {edge[2], edge[3]},
                                       .blue = {edge[4], edge[5]}, .white = {0.3127f, 0.3290f}};
    if (!pl_primaries_valid(&e) || !pl_primaries_compatible(&e, bt)) {
        *why = "primaries that taken to BT.2020's edge make no triangle with the white inside it";
        return DVBRIDGE_LL_GAMUT_REFUSED;
    }
    memcpy(out, edge, sizeof(edge));
    *why = "each primary past BT.2020 taken to the nearest point of its edge";
    return DVBRIDGE_LL_GAMUT_EDGE;
}

bool dvbridge_hdr10_custom_xy(const struct dvbridge_hdr10_mapping *m, float xy[8])
{
    if (!m || !xy || m->gamut != DVBRIDGE_HDR10_GAMUT_CUSTOM)
        return false;
    for (int i = 0; i < 8; ++i)
        if (!(m->target_xy[i] > 0.0f && m->target_xy[i] < 1.0f))
            return false;
    const struct pl_raw_primaries *bt = pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
    const float t[6] = {bt->red.x, bt->red.y, bt->green.x, bt->green.y, bt->blue.x, bt->blue.y};
    for (int i = 0; i < 3; ++i) {
        float px = m->target_xy[2 * i], py = m->target_xy[2 * i + 1];
        const float out = outside_triangle(t, px, py);
        if (out > DVBRIDGE_CUSTOM_SLACK)
            return false;
        if (out > 0)
            nearest_on_edges(t, px, py, &px, &py);
        xy[2 * i] = px;
        xy[2 * i + 1] = py;
    }
    if (outside_triangle(t, m->target_xy[6], m->target_xy[7]) > 0)
        return false;
    xy[6] = m->target_xy[6];
    xy[7] = m->target_xy[7];
    const struct pl_raw_primaries p = {.red = {xy[0], xy[1]}, .green = {xy[2], xy[3]},
                                       .blue = {xy[4], xy[5]}, .white = {xy[6], xy[7]}};
    return pl_primaries_valid(&p);
}

bool dvbridge_hdr10_mapping_set_own(struct dvbridge_hdr10_mapping *m, const float xy[8], const char **why)
{
    float own[6];
    memcpy(own, xy, sizeof(own));
    if (dvbridge_ll_gamut_of(xy, own, why) == DVBRIDGE_LL_GAMUT_REFUSED)
        return false;
    const float triangle[6] = {xy[0], xy[1], xy[2], xy[3], xy[4], xy[5]};
    if (!(xy[6] > 0.0f && xy[6] < 1.0f && xy[7] > 0.0f && xy[7] < 1.0f) ||
        outside_triangle(triangle, xy[6], xy[7]) > 0.0f) {
        *why = "a white that is not inside the triangle of its primaries";
        return false;
    }
    /* (primaries within BT.2020 are as they were given: dvbridge_ll_gamut_of() says so of them alone) */
    const struct pl_raw_primaries *bt = pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
    const struct pl_raw_primaries d = {.red = {own[0], own[1]}, .green = {own[2], own[3]}, .blue = {own[4], own[5]},
                                       .white = {0.3127f, 0.3290f}};
    if (!pl_primaries_valid(&d) || !pl_primaries_compatible(&d, bt)) {
        *why = "primaries that are not a triangle of red, green and blue with D65 inside it";
        return false;
    }
    if (m->target == DVBRIDGE_HDR10_TARGET_HDR10) {
        m->gamut = DVBRIDGE_HDR10_GAMUT_CUSTOM;
        memcpy(m->target_xy, own, sizeof(own));
        m->target_xy[6] = 0.3127f;
        m->target_xy[7] = 0.3290f;
        return true;
    }
    const struct pl_raw_primaries *c = pl_raw_primaries_get(dvbridge_sdr_primaries(m));
    const float container[6] = {c->red.x, c->red.y, c->green.x, c->green.y, c->blue.x, c->blue.y};
    bool all = true;
    for (int i = 0; i < 3; ++i)
        all = all && outside_triangle(own, container[2 * i], container[2 * i + 1]) <= 0.001f;
    m->sdr_own = !all;
    if (all)
        return true;
    for (int i = 0; i < 3; ++i)
        if (outside_triangle(container, own[2 * i], own[2 * i + 1]) > 0.0f)
            nearest_on_edges(container, own[2 * i], own[2 * i + 1], &own[2 * i], &own[2 * i + 1]);
    memcpy(m->sdr_xy, own, sizeof(own));
    m->sdr_xy[6] = 0.3127f;
    m->sdr_xy[7] = 0.3290f;
    return true;
}

bool dvbridge_hdr10_mapping_valid(const struct dvbridge_hdr10_mapping *m)
{
    if (!m)
        return false;
    if (!m->enabled)
        return true;
    if (!(m->peak >= DVBRIDGE_HDR10_PEAK_MIN && m->peak <= DVBRIDGE_HDR10_PEAK_MAX))
        return false;
    float xy[8];
    if (m->gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM) {
        /* Hades: a display's own gamut, inside the BT.2020 of the HDR10 signal */
        if (m->target != DVBRIDGE_HDR10_TARGET_HDR10 || !dvbridge_hdr10_custom_xy(m, xy))
            return false;
    } else if (!dvbridge_hdr10_gamut_xy(m->gamut, xy)) {
        return false;
    }
    if (m->curve != DVBRIDGE_HDR10_CURVE_SPLINE && m->curve != DVBRIDGE_HDR10_CURVE_BT2390 &&
        m->curve != DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO && m->curve != DVBRIDGE_HDR10_CURVE_ST2094_10 &&
        /* (Hades: this one for SDR only, where it was measured) */
        !(m->curve == DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS && m->target == DVBRIDGE_HDR10_TARGET_SDR))
        return false;
    /* Hades: a black of the display, of an HDR10 target only, at most DVBRIDGE_HDR10_BLACK_MAX (and so
     * far below the lowest peak); an SDR target keeps the black of BT.1886 */
    if (!(m->black >= 0.0f && m->black <= DVBRIDGE_HDR10_BLACK_MAX) ||
        (m->black > 0.0f && m->target != DVBRIDGE_HDR10_TARGET_HDR10))
        return false;
    /* Hades: the 2.2 EOTF is of an SDR target only */
    if (m->gamma22 && m->target != DVBRIDGE_HDR10_TARGET_SDR)
        return false;
    /* Hades: so is a gamma of a custom one, one that libplacebo has, and never with gamma22 */
    if (m->gamma != 0.0f && (m->target != DVBRIDGE_HDR10_TARGET_SDR || m->gamma22 ||
                             dvbridge_sdr_transfer(m) == PL_COLOR_TRC_UNKNOWN))
        return false;
    /* Hades: an SDR output is BT.709, or a container that Kodi tells the display: BT.2020 or DCI-P3 (D65)
     * (dvbridge_sdr_primaries()) */
    if (m->target != DVBRIDGE_HDR10_TARGET_HDR10 &&
        (m->target != DVBRIDGE_HDR10_TARGET_SDR || dvbridge_sdr_primaries(m) == PL_COLOR_PRIM_UNKNOWN))
        return false;
    /* Hades: a trade of a plain PQ picture's mapping, one that there is (map_trades() in dvbridge_render.c) */
    if (m->brightness < DVBRIDGE_HDR10_BRIGHTNESS_MASTERED || m->brightness > DVBRIDGE_HDR10_BRIGHTNESS_STOP ||
        !(m->highlight_detail >= 0.0f && m->highlight_detail <= DVBRIDGE_HDR10_DETAIL_MAX))
        return false;
    /* Hades: a curve by hand that rises; and the display's own primaries, of an SDR target, a triangle */
    if (!dvbridge_shape_valid(&m->shape))
        return false;
    if (m->sdr_own) {
        const struct pl_raw_primaries own = {.red = {m->sdr_xy[0], m->sdr_xy[1]}, .green = {m->sdr_xy[2], m->sdr_xy[3]},
                                             .blue = {m->sdr_xy[4], m->sdr_xy[5]}, .white = {m->sdr_xy[6], m->sdr_xy[7]}};
        if (m->target != DVBRIDGE_HDR10_TARGET_SDR || !pl_primaries_valid(&own))
            return false;
    }
    if (m->source_known) {
        for (int i = 0; i < 8; ++i)
            if (!(m->source_xy[i] > 0.0f && m->source_xy[i] < 1.0f))
                return false;
        const struct pl_raw_primaries p = {
            .red = {m->source_xy[0], m->source_xy[1]}, .green = {m->source_xy[2], m->source_xy[3]},
            .blue = {m->source_xy[4], m->source_xy[5]}, .white = {m->source_xy[6], m->source_xy[7]}};
        if (!pl_primaries_valid(&p))
            return false;
    }
    return true;
}

struct dvbridge_hdr10_mapping dvbridge_sdr_mapping(const float *source_xy)
{
    return dvbridge_sdr_mapping_for(DVBRIDGE_SDR_TARGET_REFERENCE, source_xy);
}

enum pl_color_primaries dvbridge_sdr_primaries(const struct dvbridge_hdr10_mapping *m)
{
    if (!m || m->target != DVBRIDGE_HDR10_TARGET_SDR)
        return PL_COLOR_PRIM_UNKNOWN;
    switch (m->gamut) {
    case DVBRIDGE_HDR10_GAMUT_BT709: return PL_COLOR_PRIM_BT_709;
    case DVBRIDGE_HDR10_GAMUT_BT2020: return PL_COLOR_PRIM_BT_2020;
    case DVBRIDGE_HDR10_GAMUT_P3_D65: return PL_COLOR_PRIM_DISPLAY_P3;
    default: return PL_COLOR_PRIM_UNKNOWN;
    }
}

enum pl_color_transfer dvbridge_sdr_transfer(const struct dvbridge_hdr10_mapping *m)
{
    if (!m || m->gamma == 0.0f)
        return m && m->gamma22 ? PL_COLOR_TRC_GAMMA22 : PL_COLOR_TRC_BT_1886;
    static const struct {
        float gamma;
        enum pl_color_transfer transfer;
    } powers[] = {{1.8f, PL_COLOR_TRC_GAMMA18}, {2.0f, PL_COLOR_TRC_GAMMA20}, {2.2f, PL_COLOR_TRC_GAMMA22},
                  {2.4f, PL_COLOR_TRC_BT_1886}, {2.6f, PL_COLOR_TRC_GAMMA26}, {2.8f, PL_COLOR_TRC_GAMMA28}};
    for (unsigned i = 0; i < sizeof(powers) / sizeof(*powers); ++i)
        if (m->gamma == powers[i].gamma)
            return powers[i].transfer;
    return PL_COLOR_TRC_UNKNOWN;
}

struct dvbridge_hdr10_mapping dvbridge_sdr_mapping_custom(float white, float gamma, const float *source_xy)
{
    struct dvbridge_hdr10_mapping m = dvbridge_sdr_mapping_for(DVBRIDGE_SDR_TARGET_REFERENCE, source_xy);
    if (!isfinite(white))
        white = DVBRIDGE_SDR_WHITE;
    if (!isfinite(gamma))
        gamma = 2.4f;
    m.peak = white < DVBRIDGE_SDR_WHITE_MIN ? DVBRIDGE_SDR_WHITE_MIN
             : white > DVBRIDGE_SDR_WHITE_MAX ? DVBRIDGE_SDR_WHITE_MAX
                                              : white;
    gamma = gamma < DVBRIDGE_SDR_GAMMA_MIN ? DVBRIDGE_SDR_GAMMA_MIN
            : gamma > DVBRIDGE_SDR_GAMMA_MAX ? DVBRIDGE_SDR_GAMMA_MAX
                                             : gamma;
    /* (the step of 0.2 as the exact floats of the table of dvbridge_sdr_transfer(); 2.4 is the reference's
     * BT.1886, 0 as for the reference itself: the same mapping) */
    static const float steps[] = {1.8f, 2.0f, 2.2f, 2.4f, 2.6f, 2.8f};
    const int k = (int)floorf((gamma - DVBRIDGE_SDR_GAMMA_MIN) / 0.2f + 0.5f);
    const float g = steps[k < 0 ? 0 : k > 5 ? 5 : k];
    m.gamma = g == 2.4f ? 0.0f : g;
    return m;
}

struct dvbridge_hdr10_mapping dvbridge_sdr_mapping_for(int sdr_target, const float *source_xy)
{
    struct dvbridge_hdr10_mapping m = {
        .enabled = true,
        .peak = DVBRIDGE_SDR_WHITE,
        .gamut = DVBRIDGE_HDR10_GAMUT_BT709,
        .curve = DVBRIDGE_HDR10_CURVE_BT2390,
        .target = DVBRIDGE_HDR10_TARGET_SDR,
    };
    if (sdr_target == DVBRIDGE_SDR_TARGET_BRIGHT_ROOM) {
        m.peak = DVBRIDGE_SDR_WHITE_BRIGHT_ROOM;
        m.gamma22 = true;
    } else if (sdr_target == DVBRIDGE_SDR_TARGET_PROJECTOR) {
        m.peak = DVBRIDGE_SDR_WHITE_PROJECTOR;
    }
    if (source_xy) {
        m.source_known = true;
        for (int i = 0; i < 8; ++i)
            m.source_xy[i] = source_xy[i];
        /* primaries that are no gamut are not used: then the BT.2020 of the signal */
        if (!dvbridge_hdr10_mapping_valid(&m)) {
            m.source_known = false;
            for (int i = 0; i < 8; ++i)
                m.source_xy[i] = 0.0f;
        }
    }
    return m;
}

bool dvbridge_hdr10_static_mapped(struct dvbridge_hdr10_static *out, const void *metadata,
                                  size_t bytes, const struct dvbridge_hdr10_mapping *m)
{
    if (!out || !m || !m->enabled || m->target != DVBRIDGE_HDR10_TARGET_HDR10 ||
        !dvbridge_hdr10_mapping_valid(m))
        return false;
    struct dvbridge_hdr10_static source;
    if (!dvbridge_hdr10_static(&source, metadata, bytes))
        return false;
    const unsigned peak = (unsigned)(m->peak + 0.5f);
    *out = (struct dvbridge_hdr10_static){0};
    out->level6 = source.level6;
    out->max_luminance = peak;
    /* the black of the source, below the peak (a mastering display of a black level at or above
     * the peak of this display is not one whose black can be kept: then not known) */
    out->min_luminance = source.min_luminance < peak * 10000u ? source.min_luminance : 0;
    out->max_cll = peak;
    out->max_fall = 0;
    return true;
}

/* Hades: why the metadata of a picture cannot be mapped, a fixed text; NULL when they can */
static const char *color_refusal(const AVDOVIMetadata *m, size_t bytes)
{
    if (!dvbridge_dv_readable(m, bytes))
        return "the metadata do not read as FFmpeg lays them out (their regions or blocks)";
    const AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    const AVDOVIDataMapping *map = av_dovi_get_mapping(m);
    const AVDOVIColorMetadata *color = av_dovi_get_color(m);
    if (h->bl_bit_depth < 8 || h->bl_bit_depth > 16 || h->coef_log2_denom > 30)
        return "a base layer of a bit depth outside 8 to 16, or coefficients of over 30 fractional bits";
    if (!h->disable_residual_flag &&
        (h->el_bit_depth < 8 || h->el_bit_depth > 16 ||
         map->nlq_method_idc != AV_DOVI_NLQ_LINEAR_DZ))
        return "a residual of a bit depth outside 8 to 16, or not quantized with NLQ_LINEAR_DZ";
    for (int c = 0; c < 3; ++c) {
        const AVDOVIReshapingCurve *curve = &map->curves[c];
        if (curve->num_pivots < 2 || curve->num_pivots > 9)
            return "a reshaping curve of fewer than 2 or more than 9 pivots";
        if (!color->ycc_to_rgb_offset[c].den)
            return "an offset of YCCtoRGB without a denominator";
        /* Hades: two pivots can be the same: ETSI GS CCM 001 makes each one the one before plus
         * pred_pivot_value, which can be 0, and picks the piece between them only for a sample below
         * the first pivot where the first two are the same (5.4.2.2), mapped at that pivot (5.4.2.3) */
        for (int p = 0; p < curve->num_pivots; ++p) {
            if (curve->pivots[p] >= (1u << h->bl_bit_depth) ||
                (p && curve->pivots[p] < curve->pivots[p - 1]))
                return "pivots of a reshaping curve above the codes of the base layer, or going down";
        }
        for (int p = 0; p + 1 < curve->num_pivots; ++p) {
            if (curve->mapping_idc[p] == AV_DOVI_MAPPING_POLYNOMIAL) {
                if (curve->poly_order[p] > 2)
                    return "a polynomial piece of an order over 2";
            } else if (curve->mapping_idc[p] == AV_DOVI_MAPPING_MMR) {
                if (curve->mmr_order[p] < 1 || curve->mmr_order[p] > 3)
                    return "an MMR piece of an order outside 1 to 3";
            } else {
                return "a piece of a mapping that is neither polynomial nor MMR";
            }
        }
    }
    for (int i = 0; i < 9; ++i)
        if (!color->ycc_to_rgb_matrix[i].den || !color->rgb_to_lms_matrix[i].den)
            return "a coefficient of YCCtoRGB or RGBtoLMS without a denominator";
    return NULL;
}

const char *dvbridge_map_color_refused(const void *metadata, size_t bytes)
{
    if (!metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata))
        return "no metadata, or metadata out of their alignment";
    return color_refusal(metadata, bytes);
}

bool dvbridge_map_color(struct dvbridge_color *out, const void *metadata,
                       size_t bytes, bool enhancement_layer_paired, bool *residual_omitted)
{
    if (residual_omitted)
        *residual_omitted = false;
    if (!out || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata))
        return false;
    const AVDOVIMetadata *m = metadata;
    if (color_refusal(m, bytes))
        return false;
    struct dvbridge_color candidate = {0};
    pl_map_avdovi_metadata(&candidate.color, &candidate.repr, &candidate.dovi, m);
    if (candidate.dovi.nlq_active && !enhancement_layer_paired) {
        if (!residual_omitted)
            return false;
        candidate.dovi.nlq_active = false;
        *residual_omitted = true;
    }
    /* Hades: a level 1 that contradicts itself is no scene (struct dvbridge_level1): the mastering display's range,
     * as without one. Without an average the mapping reads neither the minimum nor the clip trim either; its level 3
     * puts the scene back where it makes it whole (dvbridge_display_mapping()). */
    const AVDOVIDmData *l1 = av_dovi_find_level(m, 1);
    if (l1 && (l1->l1.max_pq < l1->l1.avg_pq || l1->l1.max_pq < l1->l1.min_pq))
        candidate.color.hdr.max_pq_y = candidate.color.hdr.avg_pq_y = 0.0f;
    *out = candidate;
    out->repr.dovi = &out->dovi;
    return true;
}

bool dvbridge_level1_bound(const void *metadata, size_t bytes, struct dvbridge_level1 *level1)
{
    if (!level1 || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata) ||
        !dvbridge_dv_readable(metadata, bytes))
        return false;
    /* (not below 2081, the lowest maximum that such a block is made with) */
    const unsigned source = av_dovi_get_color(metadata)->source_max_pq;
    const unsigned top = source < 2081 ? 2081 : source;
    if (top > 4095 || !(level1->max > top / 4095.0f) ||
        dvbridge_dv_pq_nits(level1->max) > 2.0 * dvbridge_dv_pq_nits(top / 4095.0))
        return false;
    level1->max = top / 4095.0f;
    if (level1->avg > (top - 1) / 4095.0f)
        level1->avg = (top - 1) / 4095.0f;
    level1->bounded = true;
    return true;
}

bool dvbridge_level1_effective(const void *metadata, size_t bytes, struct dvbridge_level1 *out)
{
    if (!out || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata) ||
        !dvbridge_dv_readable(metadata, bytes))
        return false;
    *out = (struct dvbridge_level1){0};
    const AVDOVIMetadata *m = metadata;
    const AVDOVIDmData *l1 = av_dovi_find_level(m, 1);
    if (!l1)
        return false;
    out->l1[0] = l1->l1.min_pq;
    out->l1[1] = l1->l1.max_pq;
    out->l1[2] = l1->l1.avg_pq;
    /* (as libplacebo maps level 1, so that a picture without level 3 is mapped as before) */
    out->min = l1->l1.min_pq / 4095.0f;
    out->max = l1->l1.max_pq / 4095.0f;
    out->avg = l1->l1.avg_pq / 4095.0f;
    const AVDOVIDmData *l3 = av_dovi_find_level(m, 3);
    if (!l3)
        return true;
    out->level3 = true;
    out->offset[0] = (int)l3->l3.min_pq_offset - 2048;
    out->offset[1] = (int)l3->l3.max_pq_offset - 2048;
    out->offset[2] = (int)l3->l3.avg_pq_offset - 2048;
    /* Hades: a minimum that its offset takes below 0 is taken as 0, the rest of the block kept (struct
     * dvbridge_level1: what a licensed decoder does) */
    double mn = l1->l1.min_pq / 4095.0 + out->offset[0] / 2048.0;
    mn = mn < 0.0 ? 0.0 : mn;
    const double mx = l1->l1.max_pq / 4095.0 + out->offset[1] / 2048.0;
    const double av = l1->l1.avg_pq / 4095.0 + out->offset[2] / 2048.0;
    if (!(mn < av && av < mx && mx <= 1))
        return true; /* ST 2094-10 6.1.9: the level 1 block alone */
    out->applied = true;
    /* (an offset of 0 leaves the value of level 1 as it is, bit for bit) */
    out->min += out->offset[0] / 2048.0f;
    out->min = out->min < 0.0f ? 0.0f : out->min;
    out->max += out->offset[1] / 2048.0f;
    out->avg += out->offset[2] / 2048.0f;
    return true;
}

/* Hades: the target of a level 8 block (12-bit PQ): that of the first level 10 block of its index in the same
 * metadata, or else that of a predefined target display whose peak is published
 * (dvbridge_trim_l8_preset_nits()); 0 where neither gives one */
static unsigned l8_target(const AVDOVIMetadata *m, const AVDOVIDmData *e)
{
    for (int j = 0; j < m->num_ext_blocks; ++j) {
        const AVDOVIDmData *t = av_dovi_get_ext(m, j);
        if (t->level == 10 && t->l10.target_display_index == e->l8.target_display_index &&
            t->l10.target_max_pq > t->l10.target_min_pq && t->l10.target_max_pq <= 4095)
            return t->l10.target_max_pq;
    }
    const double preset = dvbridge_trim_l8_preset_nits(e->l8.target_display_index);
    return preset > 0.0 ? dvbridge_trim_pq12(preset) : 0;
}

bool dvbridge_trim_select(const void *metadata, size_t bytes, float peak, struct dvbridge_trim *out)
{
    if (!out || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata) ||
        !dvbridge_dv_readable(metadata, bytes))
        return false;
    *out = (struct dvbridge_trim){0};
    if (!(peak >= 1.0f) || peak > 10000.0f)
        return true;
    const AVDOVIMetadata *m = metadata;
    const unsigned want = dvbridge_trim_pq12(peak);
    /* Hades: metadata of content mapping v4.0 (a level 254 block): a licensed decoder takes no level 2 block there
     * (dvbridge_trims.h), and nor does the pass; they are listed */
    bool cm40 = false;
    for (int i = 0; i < m->num_ext_blocks && !cm40; ++i)
        cm40 = av_dovi_get_ext(m, i)->level == 254;
    int best = -1;
    unsigned best_distance = 2;
    bool tie = false;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level != 2)
            continue;
        const unsigned target = e->l2.target_max_pq;
        if (out->blocks < 8)
            out->targets[out->blocks] = target;
        ++out->blocks;
        const unsigned distance = target > want ? target - want : want - target;
        if (distance > 1 || cm40)
            continue;
        if (best < 0 || distance < best_distance) {
            best = i;
            best_distance = distance;
            tie = false;
        } else if (distance == best_distance && target != av_dovi_get_ext(m, best)->l2.target_max_pq) {
            tie = true; /* two blocks of the codes either side of it: no pass */
        }
        /* (two blocks of one target: the first in the order of the metadata, as a licensed decoder takes them,
         * dvbridge_trims.h) */
    }
    /* Hades: where no level 2 block is for the display, a level 8 one (content mapping v4.0), its target from the
     * level 10 block of its index or from the predefined targets that are published (dvbridge_trims.h); the same
     * rule of one code, and of several such blocks the first in the order of the metadata, whatever their primaries
     * (as a licensed decoder takes them, dvbridge_trims.h). A level 2 block for the display goes first (not in
     * metadata of content mapping v4.0, above). */
    int best8 = -1;
    unsigned best8_target = 0;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level != 8)
            continue;
        const unsigned target = l8_target(m, e);
        if (!target)
            continue; /* a target that neither the metadata nor a published preset gives */
        if (out->blocks < 8)
            out->targets[out->blocks] = target;
        ++out->blocks;
        if (best >= 0 && !tie)
            continue; /* listed only: a level 2 block is for the display */
        const unsigned distance = target > want ? target - want : want - target;
        if (distance > 1 || best8 >= 0)
            continue;
        best8 = i;
        best8_target = target;
    }
    const struct dvbridge_trim listed = *out;
    if (best >= 0 && !tie) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, best);
        const unsigned code[5] = {e->l2.trim_slope, e->l2.trim_offset, e->l2.trim_power,
                                  e->l2.trim_chroma_weight, e->l2.trim_saturation_gain};
        if (dvbridge_trim_decode(out, 2, e->l2.target_max_pq, code))
            out->level = 2;
        else
            *out = (struct dvbridge_trim){0};
    } else if (best8 >= 0) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, best8);
        const unsigned code[5] = {e->l8.trim_slope, e->l8.trim_offset, e->l8.trim_power,
                                  e->l8.trim_chroma_weight, e->l8.trim_saturation_gain};
        if (dvbridge_trim_decode(out, 8, best8_target, code))
            out->level = 8;
        else
            *out = (struct dvbridge_trim){0};
    } else {
        return true;
    }
    out->blocks = listed.blocks;
    for (int i = 0; i < 8; ++i)
        out->targets[i] = listed.targets[i];
    return true;
}

/* Hades: the level 8 blocks whose clip trims a display of the peak `peak` (cd/m2) takes, and the share of each that
 * it takes, as dvbridge_trims.h says, in metadata of content mapping v4.0 (a level 254 block); targets are compared
 * as 12-bit PQ codes, as the trims compare them, T the display's:
 * - the first block for the display's target (to within one code), whole, and no other;
 * - where none is, a blend of the nearest target below T (Tb) and the nearest above it (Tu):
 *   (Tu - T) / (Tu - Tb) of the block below and (T - Tb) / (Tu - Tb) of the block above; with no block above, the
 *   source's peak S (source_max_pq) is the top of the blend and has no clip of its own: (S - T) / (S - Tb) of the
 *   block below; with no block below, the block above whole.
 * None (0) where it was not measured: a level 8 block whose target is not known, two blocks of the nearest target
 * on one side, a source no brighter than the display or than the block above. The blocks taken in block[], their
 * shares in weight[]; returns how many (0 to 2), and the picture is mapped as without it where none. */
static int clip_blocks(const AVDOVIMetadata *m, float peak, const AVDOVIDmData *block[2], double weight[2])
{
    bool cm40 = false;
    for (int i = 0; i < m->num_ext_blocks && !cm40; ++i)
        cm40 = av_dovi_get_ext(m, i)->level == 254;
    if (!cm40)
        return 0;
    const unsigned want = dvbridge_trim_pq12(peak);
    const AVDOVIDmData *own = NULL, *below = NULL, *above = NULL;
    unsigned below_target = 0, above_target = 0;
    unsigned below_next = 0, above_next = 0;
    bool unknown = false;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level != 8)
            continue;
        const unsigned target = l8_target(m, e);
        if (!target) {
            unknown = true;
            continue;
        }
        const unsigned distance = target > want ? target - want : want - target;
        if (distance <= 1) {
            if (!own)
                own = e;
        } else if (target < want) {
            if (!below || target > below_target) {
                below = e;
                below_next = below_target;
                below_target = target;
            } else if (target > below_next) {
                below_next = target;
            }
        } else if (!above || target < above_target) {
            above = e;
            above_next = above_target;
            above_target = target;
        } else if (!above_next || target < above_next) {
            above_next = target;
        }
    }
    if (own) {
        block[0] = own;
        weight[0] = 1.0;
        return 1;
    }
    /* The second nearest block on each side is enough to detect a tie to
     * within one PQ code. Compare them only once the nearest is known. */
    const bool below_twice = below_next && below_target - below_next <= 1;
    const bool above_twice = above_next && above_next - above_target <= 1;
    if (unknown || below_twice || above_twice)
        return 0;
    const double s = av_dovi_get_color(m)->source_max_pq / 4095.0;
    const double t = want / 4095.0, b = below_target / 4095.0, u = above_target / 4095.0;
    if (!(s <= 1.0))
        return 0;
    if (below && above) {
        if (!(u < s))
            return 0;
        block[0] = below;
        weight[0] = (u - t) / (u - b);
        block[1] = above;
        weight[1] = (t - b) / (u - b);
        return 2;
    }
    if (below) {
        if (!(t < s))
            return 0;
        block[0] = below;
        weight[0] = (s - t) / (s - b);
        return 1;
    }
    if (above) {
        if (!(u < s))
            return 0;
        block[0] = above;
        weight[0] = 1.0;
        return 1;
    }
    return 0;
}

void dvbridge_level1_clip(const void *metadata, size_t bytes, const struct dvbridge_hdr10_mapping *m,
                          struct dvbridge_level1 *level1)
{
    if (!level1)
        return;
    level1->clip_code[0] = level1->clip_code[1] = 0;
    level1->clip_weight[0] = level1->clip_weight[1] = 0.0f;
    level1->clip = 0.0f;
    if (!m || !m->trims || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata) ||
        !dvbridge_dv_readable(metadata, bytes) || !(m->peak >= 1.0f) || m->peak > 10000.0f)
        return;
    const AVDOVIDmData *block[2] = {NULL, NULL};
    double weight[2] = {0.0, 0.0};
    const int n = clip_blocks(metadata, m->peak, block, weight);
    /* one 12-bit PQ code of the scene's peak for each code of a clip trim, by its share */
    double add = 0.0;
    for (int i = 0; i < n; ++i) {
        const unsigned code = block[i]->l8.clip_trim;
        /* the one gate of the sign: codes from 2048 up, the side that took the mapping nearer to the decoder's
         * (dvbridge_trims.h: below 2048 it went further); FFmpeg leaves 0 where a block is too short to carry one
         * (fewer than 13 bytes) */
        if (code < DVBRIDGE_TRIM_NEUTRAL || code > 4095)
            return;
        add += weight[i] * ((double)code - DVBRIDGE_TRIM_NEUTRAL) / 4095.0;
    }
    /* the peak never past 4095 (a scene already there: none) */
    const double room = 1.0 - (double)level1->max;
    if (add == 0.0 || !(room > 0.0))
        return;
    for (int i = 0; i < n; ++i) {
        level1->clip_code[i] = block[i]->l8.clip_trim;
        level1->clip_weight[i] = (float)weight[i];
    }
    level1->clip = (float)(add < room ? add : room);
}

/* Hades: brighter than mastered (dvbridge_hdr10_mapping::expand), a choice that is not the most faithful, off by
 * default. With the display brighter than the scene, the mapping shows the scene as mastered; this takes it up
 * towards the display's peak instead, with libplacebo's inverse tone mapping and a curve of its own, in PQ: the
 * scene's brightest S (level 1 with level 3, as the mapping reads it; libplacebo takes 100 cd/m2 at least) goes to
 * T = S + s (P - S) in cd/m2, P the display's peak and s the smoothstep of S from 100 to 400 cd/m2 (expand_strength():
 * a scene whose brightest is under 100 cd/m2, a night or a dark room, is left as it is, and one from 400 on goes to
 * the peak). The user can set where it starts and how much of the rise it gives (dvbridge_hdr10_mapping::expand_start
 * and expand_held, the shape of dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h): s is then the smoothstep from
 * the start L to 4 L, times the share of the rise given, never more than the default's. Below a knee K a value is
 * left as it is; from K to S it goes to x + (T - S) ((x - K) / (S - K))^2, which
 * joins the identity at K with its slope and reaches T at S; what is above S (beyond the scene's level 1 maximum)
 * comes out at T, as libplacebo's table of the curve ends at S. K is halfway between the scene's average (10 cd/m2 at
 * least, and that where it has none) and S for DVBRIDGE_EXPAND_HIGHLIGHTS, or 10 cd/m2 for DVBRIDGE_EXPAND_MIDTONES,
 * which takes the mid-tones up too. The curve never lowers a value, never decreases and never passes the display's
 * peak; the black is then taken to the display's as the curve of the mapping takes it without this (the same call
 * of its own map, from the display's range to itself). Only a scene that it expands is drawn with it
 * (dvbridge_display_mapping()): one at or above the display's peak, or under 100 cd/m2, is drawn as without it, the
 * same bytes; nor does it change the gamut mapping, whose table does not depend on the tone curve. */
struct expand_curve {
    const struct pl_tone_map_function *under;
    int mode;
    float from;  /* where it starts, cd/m2 (L) */
    float share; /* the share of the rise given (1 - h) */
};

/* (with the default shape, L 100.0f and 1 - h 1.0f: 3 L is 300.0f, and the strength that of the curve before the
 * shape, bit for bit) */
static float expand_strength(const struct expand_curve *c, float s_nits)
{
    float t = (s_nits - c->from) / (3.0f * c->from);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return c->share * (t * t * (3.0f - 2.0f * t));
}

static void expand_forward(float *lut, const struct pl_tone_map_params *params)
{
    const struct expand_curve *c = params->function->priv;
    c->under->map(lut, params);
}

static void expand_inverse(float *lut, const struct pl_tone_map_params *params)
{
    const struct expand_curve *c = params->function->priv;
    const enum pl_hdr_scaling sc = params->function->scaling;
    const float s_nits = pl_hdr_rescale(sc, PL_HDR_NITS, params->input_max);
    const float p_nits = pl_hdr_rescale(sc, PL_HDR_NITS, params->output_max);
    const float s = pl_hdr_rescale(sc, PL_HDR_PQ, params->input_max);
    const float top = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, s_nits + expand_strength(c, s_nits) * (p_nits - s_nits));
    const float floor10 = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, 10.0f);
    float a = params->input_avg > 0.0f ? pl_hdr_rescale(sc, PL_HDR_PQ, params->input_avg) : floor10;
    a = a < floor10 ? floor10 : a > s ? s : a;
    const float knee = c->mode == DVBRIDGE_EXPAND_MIDTONES ? floor10 : a + 0.5f * (s - a);
    const float d = top - s;
    if (d > 0.0f && s - knee > 1e-4f) {
        for (size_t i = 0; i < params->lut_size; ++i) {
            const float x = pl_hdr_rescale(sc, PL_HDR_PQ, lut[i]);
            if (x <= knee)
                continue;
            const float u = x < s ? (x - knee) / (s - knee) : 1.0f;
            lut[i] = pl_hdr_rescale(PL_HDR_PQ, sc, x + d * u * u);
        }
    }
    /* the black: as the curve of the mapping takes a scene that the display shows whole (libplacebo maps it from the
     * display's range to itself there), nothing where the blacks are the same */
    struct pl_tone_map_params q = *params;
    q.input_max = q.output_max;
    if (!pl_tone_map_params_noop(&q))
        c->under->map(lut, &q);
}

#define EXPAND_FUNCTION(id, fun, scale, m)                                 \
    static const struct expand_curve id##_curve = {&fun, m, 100.0f, 1.0f}; \
    static const struct pl_tone_map_function id = {                        \
        .name = "hades-brighter-than-mastered",                            \
        .description = "Brighter than mastered (LibreELEC Hades)",         \
        .scaling = scale,                                                  \
        .map = expand_forward,                                             \
        .map_inverse = expand_inverse,                                     \
        .priv = (void *)&id##_curve,                                       \
    };
EXPAND_FUNCTION(expand_bt2390_h, pl_tone_map_bt2390, PL_HDR_PQ, DVBRIDGE_EXPAND_HIGHLIGHTS)
EXPAND_FUNCTION(expand_bt2390_m, pl_tone_map_bt2390, PL_HDR_PQ, DVBRIDGE_EXPAND_MIDTONES)
EXPAND_FUNCTION(expand_st2094_h, pl_tone_map_st2094_10, PL_HDR_NITS, DVBRIDGE_EXPAND_HIGHLIGHTS)
EXPAND_FUNCTION(expand_st2094_m, pl_tone_map_st2094_10, PL_HDR_NITS, DVBRIDGE_EXPAND_MIDTONES)
EXPAND_FUNCTION(expand_spline_h, pl_tone_map_spline, PL_HDR_PQ, DVBRIDGE_EXPAND_HIGHLIGHTS)
EXPAND_FUNCTION(expand_spline_m, pl_tone_map_spline, PL_HDR_PQ, DVBRIDGE_EXPAND_MIDTONES)
#undef EXPAND_FUNCTION

#define EXPAND_FUNCTIONS 6
static const struct pl_tone_map_function *const expand_all[EXPAND_FUNCTIONS] = {
    &expand_bt2390_h, &expand_bt2390_m, &expand_st2094_h, &expand_st2094_m, &expand_spline_h, &expand_spline_m};

/* the functions of the other shapes, one for each step of where it starts and of what is held back (as
 * minimum_functions: libplacebo makes the curve's table again only where the function or its parameters change,
 * pl_tone_map_params_equal(), so the shape is in which function it is), each made the first time it is asked for */
static struct expand_shaped {
    struct pl_tone_map_function function;
    struct expand_curve curve;
} expand_shaped[EXPAND_FUNCTIONS][DVBRIDGE_BRIGHTER_START_STEPS][DVBRIDGE_BRIGHTER_HELD_STEPS];
static pthread_mutex_t expand_shaped_lock = PTHREAD_MUTEX_INITIALIZER;

/* the function of brighter than mastered over the curve of a mapping, with the shape start, held (NULL: none, or one
 * whose scaling is not that of its curve); the default shape's is the function of before the shape itself */
static const struct pl_tone_map_function *expand_function(const struct pl_tone_map_function *under, int mode,
                                                          int start, int held)
{
    for (size_t i = 0; i < EXPAND_FUNCTIONS; ++i) {
        const struct expand_curve *c = expand_all[i]->priv;
        if (c->under != under || c->mode != mode || expand_all[i]->scaling != under->scaling)
            continue;
        const unsigned from = dvbridge_brighter_start_step(start), kept = dvbridge_brighter_held_step(held);
        if (!from && !kept)
            return expand_all[i];
        struct expand_shaped *e = &expand_shaped[i][from][kept];
        pthread_mutex_lock(&expand_shaped_lock);
        if (!e->function.map) {
            e->curve = *c;
            e->curve.from = (float)(DVBRIDGE_BRIGHTER_START_MIN + (int)from * DVBRIDGE_BRIGHTER_START_STEP);
            e->curve.share = (float)(100 - (int)kept * DVBRIDGE_BRIGHTER_HELD_STEP) / 100.0f;
            e->function = *expand_all[i];
            e->function.priv = &e->curve;
        }
        pthread_mutex_unlock(&expand_shaped_lock);
        return &e->function;
    }
    return NULL;
}

/* Hades: the response of a mapping to SDR to the scene's minimum (level 1 with level 3, struct dvbridge_level1),
 * which libplacebo does not read. A licensed decoder's tone table follows the minimum: measured (2.0) on scenes with
 * minima of 7 to 1023 against the same scenes at minimum 0, it moved their shadows by 1.3 to 52 12-bit PQ codes. The
 * structure of that response, put on Hades' own curve, was measured at the decoder's SDR display (100 cd/m2) on 19
 * scenes held out of its fit: with BT.2390 and libplacebo's knee (the automatic curve there until 3.0, and at the
 * reference's 203 cd/m2) 15 came nearer the decoder's table and none went further; with the report's knee 3 came nearer and the
 * others stayed as they were. On libplacebo's spline and on SMPTE ST 2094-10 it was mixed (10 nearer, 9 further),
 * and so it was on a display of HDR or Low-Latency (further in 3 to 8), where most of the decoder's change undoes the
 * black that it lifts and Hades does not: those mappings do not take it. On the curve e of the mapping, for a scene
 * whose average is A (the input's, PQ):
 *  - the minimum S is the scene's, but at most A - (e(A) - e(0)): where it is larger, the curve would climb more
 *    steeply than 1 between them;
 *  - from S to A an input x is read at phi(x) = x - S (1 - t)^2, t = (x - S) / (A - S): S is read as the black,
 *    and A as itself, with its slope;
 *  - under S, the line through (S, e(0)) whose slope is that of e at the black (over 8 codes) times phi'(S),
 *    1 + 2 S / (A - S), and nothing below 0;
 *  - from A up, e itself.
 * One function per 12-bit code of the minimum (minimum_functions[code], the code its index): libplacebo makes the
 * curve's table again only where the function or its parameters change (pl_tone_map_params_equal()), so the
 * minimum is in which function it is. A minimum of 0, and a scene without level 1, keep libplacebo's function
 * itself: the same table, bit for bit; a scene without an average, or whose S comes to 0 or less, is mapped by e
 * itself. */
#define MINIMUM_CODES 4096
static struct pl_tone_map_function minimum_functions[MINIMUM_CODES];
static pthread_once_t minimum_once = PTHREAD_ONCE_INIT;

static void minimum_map(float *lut, const struct pl_tone_map_params *params)
{
    const struct pl_tone_map_function *under = &pl_tone_map_bt2390;
    const float smin = (float)(params->function - minimum_functions) / 4095.0f;
    const float a = params->input_avg, lo = params->input_min;
    /* (one value at a time, with the same parameters: libplacebo's curves map each value of a table alone) */
    struct pl_tone_map_params one = *params;
    one.lut_size = 1;
    float e0 = lo, e8 = lo + 8.0f / 4095.0f, ea = a;
    under->map(&e0, &one);
    under->map(&e8, &one);
    under->map(&ea, &one);
    const float s = fminf(smin, a - (ea - e0));
    if (!(a > lo) || !(s > lo) || !(s < a)) {
        under->map(lut, params);
        return;
    }
    const float slope = (e8 - e0) / (8.0f / 4095.0f) * (1.0f + 2.0f * s / (a - s));
    for (size_t i = 0; i < params->lut_size; ++i) {
        float x = lut[i];
        if (x < s) {
            lut[i] = fmaxf(e0 + (x - s) * slope, 0.0f);
            continue;
        }
        if (x < a) {
            const float u = 1.0f - (x - s) / (a - s);
            x = fmaxf(x - s * u * u, lo);
        }
        under->map(&x, &one);
        lut[i] = x;
    }
}

static void minimum_fill(void)
{
    for (size_t i = 0; i < MINIMUM_CODES; ++i)
        minimum_functions[i] = (struct pl_tone_map_function){
            .name = "hades-level1-minimum",
            .description = "BT.2390 with the scene's minimum (LibreELEC Hades)",
            .scaling = PL_HDR_PQ,
            .map = minimum_map,
        };
}

/* the function of a scene's minimum over BT.2390 (either knee: the knee is in the curve's constants), for a
 * minimum of a code above 0; NULL for 0 */
static const struct pl_tone_map_function *minimum_function(float min)
{
    const float c = min * 4095.0f + 0.5f;
    if (!(c >= 1.0f))
        return NULL;
    pthread_once(&minimum_once, minimum_fill);
    return &minimum_functions[c >= 4095.0f ? 4095 : (int)c];
}

/* Hades: how much of the way from its own brightness to its place in the display's range libplacebo's spline takes
 * the average of a scene (knee_adaptation: 0 leaves the average as mastered, 1 keeps its place). libplacebo lowered
 * its default from 0.4 to 0.3, and no longer raises it for a scene whose average is far from the middle of its range:
 * the middle tones of a bright scene then stay nearly as mastered, flat against highlights that are compressed. The
 * scenes of level 1 take 0.4 again, and more where their average is above DVBRIDGE_SCENE_BRIGHT, up to
 * DVBRIDGE_SCENE_ADAPTATION_MOST at 100 cd/m2 (code 2081). Measured on 45 pictures of an open test film mastered at
 * 4000 cd/m2 (CC BY 4.0) against the version for 1000 cd/m2 that its studio delivers, the trims taken: the best value
 * was 0.4 in the middle for averages up to 1600, and 0.6 to 0.9 above; 22 pictures came nearer to that version
 * by more than 0.3 Delta E ITP and 6 went further, by 1.9 at most. An average that rises still comes out higher
 * (scenebright_test.c). For HDR displays of 1000 cd/m2 or more, where it was measured: a dimmer one keeps libplacebo's
 * value, and so does SDR, where the best one followed no average (0 to 1 over 117 pictures), and a picture without
 * level 1. */
#define DVBRIDGE_SCENE_ADAPTATION 0.4f
#define DVBRIDGE_SCENE_ADAPTATION_MOST 0.8f
#define DVBRIDGE_SCENE_BRIGHT (1600.0f / 4095.0f)
#define DVBRIDGE_SCENE_BRIGHT_FULL (2081.0f / 4095.0f)
#define DVBRIDGE_SCENE_ADAPTATION_PEAK 1000.0f
static float scene_adaptation(float average)
{
    const float way = (average - DVBRIDGE_SCENE_BRIGHT) / (DVBRIDGE_SCENE_BRIGHT_FULL - DVBRIDGE_SCENE_BRIGHT);
    return DVBRIDGE_SCENE_ADAPTATION + (DVBRIDGE_SCENE_ADAPTATION_MOST - DVBRIDGE_SCENE_ADAPTATION) *
                                           (!(way > 0.0f) ? 0.0f : way < 1.0f ? way : 1.0f);
}

/* Hades: libplacebo's spline with the shadows of BT.2390 (DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS), for Dolby Vision mapped
 * to SDR. Against the studios' own SDR grades of two open test films, the spline comes closer than BT.2390 from 10 cd/m2
 * of the master up, but it darkens what is below. Its toe goes in a single curve from black to the average of the scene,
 * which it moves down: every tone under the average is moved with it. The studios keep most of those tones, and so does
 * a licensed decoder, in dark scenes and in middling ones; both let them go down in bright ones. So, by the average of
 * the scene (level 1; 12-bit PQ codes: 1000 is 5 cd/m2, 1500 is 22, 2000 is 82, 2400 is 214):
 *  - the spline's pivot, the average, goes less far down the darker the scene is (knee_adaptation, SHADOWS_ADAPT);
 *  - the tones up to SHADOWS_FROM of the average are those of BT.2390 with libplacebo's knee, and give way to the
 *    spline until SHADOWS_TO of it: in full for an average up to that of SHADOWS_HELD.from, and less and less up to
 *    SHADOWS_HELD.to;
 *  - a scene whose average nears the display's white or passes it, which the spline makes too dark as a whole, is taken
 *    part of the way (SHADOWS_WHOLE) to BT.2390, in every tone.
 * The values are round numbers near those that a search found, which came out alike when it was given one half of the
 * films' shots or the other. The response to the scene's minimum (minimum_map()) is not taken: with it the shadows came
 * out further from the grades. What was measured: dvbridge_sdr_auto_curve(). */
#define SHADOWS_FROM 0.4f
#define SHADOWS_TO 1.25f
/* the way from {the average at which it starts, the one at which it ends} and {its value there, and there} */
struct shadows_way {
    float from, to, first, last;
};
static const struct shadows_way SHADOWS_ADAPT = {1000.0f, 1500.0f, 0.20f, 0.45f};
static const struct shadows_way SHADOWS_HELD = {1400.0f, 2200.0f, 1.0f, 0.0f};
static const struct shadows_way SHADOWS_WHOLE = {2000.0f, 2400.0f, 0.0f, 0.6f};
static float shadows_way(const struct shadows_way *w, float average)
{
    const float x = (average * 4095.0f - w->from) / (w->to - w->from);
    return w->first + (w->last - w->first) * (!(x > 0.0f) ? 0.0f : x < 1.0f ? x : 1.0f);
}

static void shadows_map(float *lut, const struct pl_tone_map_params *params)
{
    enum { PART = 64 };
    const float average = params->input_avg, range = params->input_max - params->input_min;
    /* (the pivot as libplacebo takes it: st2094_pick_knee()) */
    const float least = params->input_min + range * params->constants.knee_minimum;
    const float most = params->input_min + range * params->constants.knee_maximum;
    const float pivot = average < least ? least : average < most ? average : most;
    const float held = shadows_way(&SHADOWS_HELD, average), whole = shadows_way(&SHADOWS_WHOLE, average);
    struct pl_tone_map_params part = *params;
    part.constants.knee_adaptation = shadows_way(&SHADOWS_ADAPT, average);
    for (size_t at = 0; at < params->lut_size; at += part.lut_size) {
        float shadows[PART], in[PART], *out = lut + at;
        part.lut_size = params->lut_size - at < PART ? params->lut_size - at : PART;
        memcpy(in, out, part.lut_size * sizeof(*in));
        memcpy(shadows, out, part.lut_size * sizeof(*in));
        pl_tone_map_bt2390.map(shadows, &part);
        pl_tone_map_spline.map(out, &part);
        for (size_t i = 0; i < part.lut_size; ++i) {
            float t = (in[i] / pivot - SHADOWS_FROM) / (SHADOWS_TO - SHADOWS_FROM);
            t = !(t > 0.0f) ? 0.0f : t < 1.0f ? t : 1.0f;
            const float toe = held * (1.0f - t * t * (3.0f - 2.0f * t));
            out[i] += (toe + (1.0f - toe) * whole) * (shadows[i] - out[i]);
        }
    }
}

static const struct pl_tone_map_function shadows_function = {
    .name = "hades-spline-shadows",
    .description = "Spline with the shadows of BT.2390 (LibreELEC Hades)",
    .scaling = PL_HDR_PQ,
    .map = shadows_map,
};

/* Hades: map_to_display() of dvbridge_render.c without the renderer (moved here from there
 * unchanged, for dvbridge_sdr_tone_new()): the sizes of its gamut mapping table given (size).
 * gamut_ahead_start() takes the same, so that the table it makes ahead is the one the mapping
 * needs. */
void dvbridge_display_mapping(const struct dvbridge_hdr10_mapping *m, const int *size,
                              struct pl_color_space *source, struct pl_color_space *target,
                              struct pl_color_map_params *params,
                              const struct dvbridge_level1 *level1)
{
    /* Hades: the brightest and the average of the scene that libplacebo maps by
     * (PL_HDR_METADATA_CIE_Y: max_pq_y, avg_pq_y; it does not read the minimum, which only a mapping to SDR
     * follows: minimum_map()) are those of level 1
     * with the offsets of level 3 where the metadata have them and ST 2094-10 6.1.9 allows them
     * (dvbridge_level1_effective()); without level 3 they stay as dvbridge_map_color() set them, so
     * that such a picture is mapped as before, bit for bit. Measured on the software bridge (1.0 RC5): with
     * the level 3 offsets of the streams at hand (the averages under the floors of content mapping v2.9,
     * and black shots) BT.2390, spline and SDR give the same bytes; an offset that a colourist sets
     * moves the mapping as it moves level 1. */
    if (level1 && (level1->applied || level1->bounded)) {
        source->hdr.max_pq_y = level1->max;
        source->hdr.avg_pq_y = level1->avg;
    }
    /* Hades: ... and that brightest moved by the clip trim of level 8 where it is taken (dvbridge_level1_clip()):
     * the curve maps the scene as one whose brightest is there. None: as before, bit for bit. */
    if (level1 && level1->clip != 0.0f) {
        const float moved = level1->max + level1->clip;
        source->hdr.max_pq_y = moved < 1.0f ? moved : 1.0f;
    }
    if (m->source_known)
        source->hdr.prim = (struct pl_raw_primaries){
            .red = {m->source_xy[0], m->source_xy[1]}, .green = {m->source_xy[2], m->source_xy[3]},
            .blue = {m->source_xy[4], m->source_xy[5]}, .white = {m->source_xy[6], m->source_xy[7]}};
    source->hdr.min_luma = PL_COLOR_HDR_BLACK;
    float xy[8];
    /* Hades: or a display's own (DVBRIDGE_HDR10_GAMUT_CUSTOM: Low-Latency), inside BT.2020 */
    if (m->gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM)
        dvbridge_hdr10_custom_xy(m, xy);
    else
        dvbridge_hdr10_gamut_xy(m->gamut, xy);
    const bool sdr = m->target == DVBRIDGE_HDR10_TARGET_SDR;
    /* Hades: what the display shows of the container of an SDR signal, where the user measured it */
    if (sdr && m->sdr_own)
        memcpy(xy, m->sdr_xy, sizeof(xy));
    *target = (struct pl_color_space){
        .primaries = sdr ? dvbridge_sdr_primaries(m) : PL_COLOR_PRIM_BT_2020,
        .transfer = sdr ? dvbridge_sdr_transfer(m) : PL_COLOR_TRC_PQ,
        .hdr = {.min_luma = PL_COLOR_HDR_BLACK, .max_luma = m->peak,
                .prim = {.red = {xy[0], xy[1]}, .green = {xy[2], xy[3]}, .blue = {xy[4], xy[5]},
                         .white = {xy[6], xy[7]}}},
    };
    *params = pl_color_map_default_params;
    params->tone_mapping_function =
        m->curve == DVBRIDGE_HDR10_CURVE_BT2390 ||
                m->curve == DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO
            ? &pl_tone_map_bt2390
        : m->curve == DVBRIDGE_HDR10_CURVE_ST2094_10 ? &pl_tone_map_st2094_10
                                                     : &pl_tone_map_spline;
    /* Hades: SMPTE ST 2094-10 Annex B.2 (DVBRIDGE_HDR10_CURVE_ST2094_10): libplacebo's pl_tone_map_st2094_10 is
     * the curve of equations (2), (5) and (6), through the scene's minimum (here the black of the source, as for
     * every curve: libplacebo does not read the minimum of level 1), its average (the level 1 average, with the
     * offset of level 3: max_pq_y and avg_pq_y above) and its maximum, to the display's black, an adaptation point
     * and the display's peak. The standard's example of the adaptation point (equation 4: the geometric mean of
     * the scene's average and of the display's black and peak) is no curve where the display's black is 0, as
     * here and in 40 of 177 Dolby Vision blocks of displays (the point is then 0, and so is every output), and
     * with a black of 0.005 cd/m2 it put the average of six frames of an open test film (a 4000 cd/m2 master
     * under CC BY 4.0, whose studio also delivers a grade for 1000 cd/m2) at 0.27 to 0.69 of the luminance that grade gives it;
     * with the point that libplacebo picks (st2094_pick_knee(): the average moved towards its place in the
     * display's range, in PQ, by knee_adaptation, 0.3 by default) the curve came within 7 to 140 12-bit PQ codes
     * of that grade's tone curve (the median of its maxRGB for each level of the master's), where BT.2390 was
     * 52 to 238 codes from it, and over the whole pictures it came twice as close to the grade (a mean delta E
     * ITP of 13.3 for 25.3, about that of libplacebo's spline). The curve is monotonic wherever c3 is not
     * negative (B.2), and c3 never was over scenes of 101 to 10000 cd/m2, displays of 40 to 4000 and averages
     * from 0.01 cd/m2 to the scene's peak. A scene
     * that the display can show (its level 1 maximum at or below the peak) is left as it is by this curve
     * (pl_tone_map_params_noop(): it does not expand). */
    /* Hades: the BT.2390 curve with the knee of the EETF of ITU-R BT.2390, KS = 1.5 maxLum - 0.5
     * (DVBRIDGE_BT2390_KNEE_OFFSET): up to that knee the picture goes out as mastered, and only what is above it
     * is compressed. With libplacebo's default offset of 1.0 (KS = 2 maxLum - 1) the roll-off began far lower:
     * a master of 1000 cd/m2 shown on an SDR output with its white at 203 cd/m2 was compressed from 36 cd/m2 up
     * instead of from 88, its 100 cd/m2 came out at 86.7 instead of 99.3, and one of 4000 cd/m2 was compressed
     * from 5.8 cd/m2 up instead of from 40. The spline does not read the offset, nor does the curve of an HDR10+
     * picture's own metadata, which takes the place of this one (map_hdr10plus()); the gamut mapping table does
     * not depend on it (pl_color_map_gamut_table() keys the table by the gamut mapping alone), so the one made
     * ahead (gamut_ahead_start(), the same parameters) is still the one the mapping asks for.
     * DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO, the user's choice, keeps libplacebo's knee: the
     * parameters of the BT.2390 curve before the report's knee, bit for bit. */
    if (m->curve == DVBRIDGE_HDR10_CURVE_BT2390)
        params->tone_constants.knee_offset = DVBRIDGE_BT2390_KNEE_OFFSET;
    /* Hades: the spline with the shadows of BT.2390, which goes by the average of the scene: a picture that says none
     * takes BT.2390 with libplacebo's knee */
    if (m->curve == DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS)
        params->tone_mapping_function = source->hdr.max_pq_y > 0.0f && source->hdr.avg_pq_y > 0.0f ? &shadows_function
                                                                                                    : &pl_tone_map_bt2390;
    params->gamut_mapping = &pl_gamut_map_perceptual;
    params->metadata = PL_HDR_METADATA_ANY;
    params->inverse_tone_mapping = false;
    params->gamut_expansion = false;
    /* Hades: the table of the gamut mapping at twice libplacebo's resolution in each dimension
     * (96x64x512 entries of intensity, chroma and hue instead of 48x32x256). The GPU reads it with
     * linear interpolation, and where the mapping folds a colour onto the edge of the target's gamut
     * (a component at 0) an interpolated entry lands inside it: the dark component comes out lit,
     * and the steep EOTF near black shows it. Against libplacebo's mapping computed exactly, a
     * profile 5 chart mapped to SDR differed by at most 2.2 Delta E ITP (99.9 %: 1.3); now 1.1
     * (0.5). The table is 24 MB instead of 3, is made once for a video (on one core of the build
     * machine, 0.6 s instead of 0.08 s; its work is spread over the cores there is), and a picture
     * costs as much to draw as with the smaller one. (Hades: GAMUT_STANDARD; the finer one where it
     * is asked for, gamut_table_size().) */
    params->lut3d_size[0] = size[0];
    params->lut3d_size[1] = size[1];
    params->lut3d_size[2] = size[2];
    /* Hades: the response to the scene's minimum (minimum_map()), mapped to SDR by BT.2390 */
    if (sdr && level1 && params->tone_mapping_function == &pl_tone_map_bt2390) {
        const struct pl_tone_map_function *f = minimum_function(level1->min);
        if (f)
            params->tone_mapping_function = f;
    }
    /* Hades: brighter than mastered (expand_inverse()), for a scene that it takes up: its brightest (as libplacebo
     * reads it, 100 cd/m2 at least) below the display's peak and above where the curve starts (100 cd/m2 by default),
     * and some of the rise given */
    if ((m->expand == DVBRIDGE_EXPAND_HIGHLIGHTS || m->expand == DVBRIDGE_EXPAND_MIDTONES) && !sdr) {
        float s_nits = 0.0f;
        pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = source, .metadata = params->metadata,
                                                               .scaling = PL_HDR_NITS, .out_max = &s_nits));
        const float least = m->peak < 100.0f ? m->peak : 100.0f;
        s_nits = s_nits > least ? s_nits : least;
        const struct pl_tone_map_function *f =
            expand_function(params->tone_mapping_function, m->expand, m->expand_start, m->expand_held);
        if (f && s_nits < m->peak - 0.01f && expand_strength(f->priv, s_nits) > 0.0f) {
            params->tone_mapping_function = f;
            params->inverse_tone_mapping = true;
        }
    }
    /* Hades: a scene of level 1 compressed by the spline (scene_adaptation()), where libplacebo takes its average:
     * with a brightest (pl_color_space_nominal_luma_ex()) */
    if (!sdr && !params->inverse_tone_mapping && params->tone_mapping_function == &pl_tone_map_spline &&
        m->peak >= DVBRIDGE_SCENE_ADAPTATION_PEAK && source->hdr.max_pq_y > 0.0f && source->hdr.avg_pq_y > 0.0f)
        params->tone_constants.knee_adaptation = scene_adaptation(source->hdr.avg_pq_y);
}

/* Hades: dvbridge_sdr_tone_new() and dvbridge_sdr_tone_pq(), the tone mapping step of libplacebo's colour
 * mapping (pl_shader_color_map_ex(), src/shaders/colorspace.c of the libplacebo this is built with) on the CPU. */
struct dvbridge_sdr_tone {
    bool active;    /* whether the curve changes anything: a source brighter than the white */
    bool mastering; /* mapped in the space of the mastering primaries, as libplacebo maps there */
    pl_matrix3x3 to_mastering, from_mastering, rgb2lms, lms2rgb;
    float input_min, input_range;
    float knee_in, knee_gain, flare, film;
    int lut_size;
    float lut[];
};

/* libplacebo's use_mastering_space(), which it does not publish: the mastering primaries where they are valid,
 * not the container's and inside it */
static bool sdr_tone_mastering_space(const struct pl_color_space *csp, pl_matrix3x3 *to, pl_matrix3x3 *from)
{
    const struct pl_raw_primaries *cont = pl_raw_primaries_get(csp->primaries);
    const struct pl_raw_primaries *mast = &csp->hdr.prim;
    if (!pl_primaries_valid(mast) || pl_raw_primaries_equal(mast, cont))
        return false;
    const pl_matrix3x3 m2c = pl_get_color_mapping_matrix(mast, cont, PL_INTENT_RELATIVE_COLORIMETRIC);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            if (m2c.m[i][j] < -0.01f)
                return false;
    *to = pl_get_color_mapping_matrix(cont, mast, PL_INTENT_RELATIVE_COLORIMETRIC);
    *from = m2c;
    return true;
}

/* (libplacebo's pl_signal_black(), private to it: a black at the sentinel of an infinite contrast is 0) */
static float sdr_tone_black(float min)
{
    return min <= pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, PL_COLOR_HDR_BLACK) ? 0.0f : min;
}

struct dvbridge_sdr_tone *dvbridge_sdr_tone_new(float max_luma, float max_cll, float max_fall, const float *source_xy)
{
    /* the mapping of the SDR output to the reference (dvbridge_sdr_mapping()), with the parameters the renderer
     * gives libplacebo for it */
    const struct dvbridge_hdr10_mapping m = dvbridge_sdr_mapping(source_xy);
    struct pl_color_space source = {
        .primaries = PL_COLOR_PRIM_BT_2020,
        .transfer = PL_COLOR_TRC_PQ,
        .hdr = {.max_luma = max_luma > 0 ? max_luma : 0, .max_cll = max_cll > 0 ? max_cll : 0,
                .max_fall = max_fall > 0 ? max_fall : 0},
    };
    struct pl_color_space target;
    struct pl_color_map_params params;
    static const int size[3] = {48, 32, 256}; /* (of a gamut mapping table, which is not made here) */
    dvbridge_display_mapping(&m, size, &source, &target, &params, NULL);
    pl_color_space_infer_map(&source, &target);

    /* the curve as pl_shader_color_map_ex() sets it up for a picture without dynamic metadata, without a
     * dynamic target (the renderer does not ask for one) and without inverse tone mapping */
    struct pl_tone_map_params tone = {
        .function = params.tone_mapping_function ? params.tone_mapping_function : &pl_tone_map_clip,
        .constants = params.tone_constants,
        .input_scaling = PL_HDR_PQ,
        .output_scaling = PL_HDR_PQ,
        .lut_size = params.lut_size ? params.lut_size : pl_color_map_default_params.lut_size,
        .hdr = source.hdr,
    };
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = &source, .metadata = params.metadata,
                                                          .scaling = tone.input_scaling,
                                                          .out_min = &tone.input_min,
                                                          .out_max = &tone.input_max,
                                                          .out_avg = &tone.input_avg));
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = &target, .metadata = PL_HDR_METADATA_HDR10,
                                                          .scaling = tone.output_scaling,
                                                          .out_min = &tone.output_min,
                                                          .out_max = &tone.output_max));
    pl_tone_map_params_infer(&tone);
    if (fabsf(tone.input_max - tone.output_max) < 1e-6f)
        tone.output_max = tone.input_max;
    if (fabsf(tone.input_min - tone.output_min) < 1e-6f)
        tone.output_min = tone.input_min;
    tone.input_min = sdr_tone_black(tone.input_min);
    tone.output_min = sdr_tone_black(tone.output_min);
    tone.input_max = fmaxf(tone.input_max, tone.output_max);
    if (!(tone.lut_size > 1) || tone.input_max <= tone.input_min)
        return NULL;

    struct dvbridge_sdr_tone *t = calloc(1, sizeof(*t) + (size_t)tone.lut_size * sizeof(float));
    if (!t)
        return NULL;
    t->active = !pl_tone_map_params_noop(&tone);
    t->mastering = sdr_tone_mastering_space(&source, &t->to_mastering, &t->from_mastering);
    const struct pl_raw_primaries *space = t->mastering ? &source.hdr.prim : pl_raw_primaries_get(source.primaries);
    t->rgb2lms = pl_ipt_rgb2lms(space);
    t->lms2rgb = pl_ipt_lms2rgb(space);
    t->input_min = tone.input_min;
    t->input_range = tone.input_max - tone.input_min;
    t->lut_size = tone.lut_size;
    pl_tone_map_generate(t->lut, &tone);

    /* the film response (shader: knee_in, knee_gain, flare_frac, film_str) */
    const struct pl_tone_map_constants *tc = &tone.constants;
    const float lo = tone.input_min, hi = tone.input_max;
    float knee = tone.input_avg ? tone.input_avg : lo + (hi - lo) * tc->knee_default;
    const float knee_lo = lo + (hi - lo) * tc->knee_minimum, knee_hi = lo + (hi - lo) * tc->knee_maximum;
    knee = knee < knee_lo ? knee_lo : knee > knee_hi ? knee_hi : knee;
    t->flare = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, tone.output_min) / 10000.0f;
    t->knee_in = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, knee) / 10000.0f;
    const float knee_out = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, pl_tone_map_sample(knee, &tone)) / 10000.0f;
    t->knee_gain = fmaxf(knee_out - t->flare, 1e-9f) / fmaxf(t->knee_in, 1e-9f);
    t->film = params.film_strength < 0.0f ? 0.0f : params.film_strength > 2.0f ? 2.0f : params.film_strength;
    return t;
}

/* the curve at x (PQ), as the shader reads its table: linearly between its entries */
static float sdr_tone_curve(const struct dvbridge_sdr_tone *t, float x)
{
    float u = (x - t->input_min) / t->input_range;
    u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
    const float p = u * (float)(t->lut_size - 1);
    const int i = (int)p;
    if (i >= t->lut_size - 1)
        return t->lut[t->lut_size - 1];
    return t->lut[i] + (t->lut[i + 1] - t->lut[i]) * (p - (float)i);
}

static float sdr_tone_clamp1(float x)
{
    return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
}

void dvbridge_sdr_tone_pq(const struct dvbridge_sdr_tone *t, float pq[3])
{
    if (!t || !t->active)
        return;
    const float white = PL_COLOR_SDR_WHITE / 10000.0f;
    /* linear, 1 at the white (pl_shader_linearize()), in the space of the mapping */
    float c[3];
    for (int i = 0; i < 3; i++)
        c[i] = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NORM, pq[i]);
    if (t->mastering)
        pl_matrix3x3_apply(&t->to_mastering, c);
    /* the cones, and the curve on each of them (tm_o) */
    float lms[3] = {c[0], c[1], c[2]};
    pl_matrix3x3_apply(&t->rgb2lms, lms);
    float o[3];
    for (int i = 0; i < 3; i++) {
        const float lmspq = pl_hdr_rescale(PL_HDR_NORM, PL_HDR_PQ, fmaxf(lms[i], 0.0f));
        o[i] = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, sdr_tone_curve(t, lmspq)) / 10000.0f;
    }
    /* the gain of the brightest channel (tm_lx, tm_ga) and the film response (tm_u, tm_s, tm_w) */
    const float lx = sdr_tone_clamp1(white * fmaxf(c[0], fmaxf(c[1], c[2])));
    const float vx = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, lx * 10000.0f);
    const float ox = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, sdr_tone_curve(t, vx)) / 10000.0f;
    const float ga = fmaxf(ox - t->flare, 0.0f) / fmaxf(lx, 1e-9f);
    float u = lx > t->knee_in ? sdr_tone_clamp1(1.0f - ga / t->knee_gain) : 0.0f;
    u *= u;
    const float lmax = fmaxf(fmaxf(lms[0], fmaxf(lms[1], lms[2])), 1e-9f);
    float r[3];
    for (int i = 0; i < 3; i++) {
        const float s = sdr_tone_clamp1(lms[i] / lmax);
        const float w = t->film * (s + (1.0f - s) * u);
        const float a = lms[i] * ga * white, b = o[i] - t->flare;
        r[i] = t->flare + a + (b - a) * w;
    }
    pl_matrix3x3_apply(&t->lms2rgb, r);
    for (int i = 0; i < 3; i++)
        r[i] *= 10000.0f / PL_COLOR_SDR_WHITE;
    /* back to the container, coded in PQ (what is below black is black) */
    if (t->mastering)
        pl_matrix3x3_apply(&t->from_mastering, r);
    for (int i = 0; i < 3; i++)
        pq[i] = pl_hdr_rescale(PL_HDR_NORM, PL_HDR_PQ, fmaxf(r[i], 0.0f));
}

void dvbridge_sdr_tone_free(struct dvbridge_sdr_tone *t)
{
    free(t);
}
