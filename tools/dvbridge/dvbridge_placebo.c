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
#include <libplacebo/utils/libav.h>
#include <math.h>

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
        /* The light levels as the block has them, like those of an HDR10 stream: the content may
         * be brighter than the mastering display says. Only what cannot be a light level is left
         * out: more than the signal can carry, or a frame average above the brightest pixel.
         * Either may be 0, not known, with the other one given. */
        if (l6->l6.max_cll <= 10000) {
            out->max_cll = l6->l6.max_cll;
            if (l6->l6.max_fall <= (l6->l6.max_cll ? l6->l6.max_cll : 10000))
                out->max_fall = l6->l6.max_fall;
        }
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
        m->curve != DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO)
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
    /* Hades: an SDR output is BT.709 (Kodi signals no other gamut there) */
    if (m->target != DVBRIDGE_HDR10_TARGET_HDR10 &&
        (m->target != DVBRIDGE_HDR10_TARGET_SDR || m->gamut != DVBRIDGE_HDR10_GAMUT_BT709))
        return false;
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
    *out = candidate;
    out->repr.dovi = &out->dovi;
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
    const double mn = l1->l1.min_pq / 4095.0 + out->offset[0] / 2048.0;
    const double mx = l1->l1.max_pq / 4095.0 + out->offset[1] / 2048.0;
    const double av = l1->l1.avg_pq / 4095.0 + out->offset[2] / 2048.0;
    if (!(0 <= mn && mn < av && av < mx && mx <= 1))
        return true; /* ST 2094-10 6.1.9: the level 1 block alone */
    out->applied = true;
    /* (an offset of 0 leaves the value of level 1 as it is, bit for bit) */
    out->min += out->offset[0] / 2048.0f;
    out->max += out->offset[1] / 2048.0f;
    out->avg += out->offset[2] / 2048.0f;
    return true;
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
        if (distance > 1)
            continue;
        if (best < 0 || distance < best_distance) {
            best = i;
            best_distance = distance;
            tie = false;
        } else if (distance == best_distance) {
            tie = true; /* two blocks of one target, or of the codes either side of it: no pass */
        }
    }
    if (best < 0 || tie)
        return true;
    const AVDOVIDmData *e = av_dovi_get_ext(m, best);
    const unsigned code[5] = {e->l2.trim_slope, e->l2.trim_offset, e->l2.trim_power,
                              e->l2.trim_chroma_weight, e->l2.trim_saturation_gain};
    const struct dvbridge_trim listed = *out;
    if (!dvbridge_trim_decode(out, e->l2.target_max_pq, code))
        *out = (struct dvbridge_trim){0};
    out->blocks = listed.blocks;
    for (int i = 0; i < 8; ++i)
        out->targets[i] = listed.targets[i];
    return true;
}
