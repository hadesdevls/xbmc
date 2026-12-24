/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Validate parsed Dolby Vision metadata before handing reshaping parameters to libplacebo. */
#include "dvbridge_placebo.h"
#include "dvbridge_metadata.h"
#include <libplacebo/utils/libav.h>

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

bool dvbridge_map_color(struct dvbridge_color *out, const void *metadata,
                       size_t bytes, bool enhancement_layer_paired, bool *residual_omitted)
{
    if (residual_omitted)
        *residual_omitted = false;
    if (!out || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata))
        return false;
    const AVDOVIMetadata *m = metadata;
    if (!dvbridge_dv_readable(m, bytes))
        return false;
    const AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    const AVDOVIDataMapping *map = av_dovi_get_mapping(m);
    const AVDOVIColorMetadata *color = av_dovi_get_color(m);
    if (h->bl_bit_depth < 8 || h->bl_bit_depth > 16 || h->coef_log2_denom > 30)
        return false;
    if (!h->disable_residual_flag &&
        (h->el_bit_depth < 8 || h->el_bit_depth > 16 ||
         map->nlq_method_idc != AV_DOVI_NLQ_LINEAR_DZ))
        return false;
    for (int c = 0; c < 3; ++c) {
        const AVDOVIReshapingCurve *curve = &map->curves[c];
        if (curve->num_pivots < 2 || curve->num_pivots > 9)
            return false;
        if (!color->ycc_to_rgb_offset[c].den)
            return false;
        for (int p = 0; p < curve->num_pivots; ++p) {
            if (curve->pivots[p] >= (1u << h->bl_bit_depth) ||
                (p && curve->pivots[p] <= curve->pivots[p - 1]))
                return false;
        }
        for (int p = 0; p + 1 < curve->num_pivots; ++p) {
            if (curve->mapping_idc[p] == AV_DOVI_MAPPING_POLYNOMIAL) {
                if (curve->poly_order[p] > 2)
                    return false;
            } else if (curve->mapping_idc[p] == AV_DOVI_MAPPING_MMR) {
                if (curve->mmr_order[p] < 1 || curve->mmr_order[p] > 3)
                    return false;
            } else {
                return false;
            }
        }
    }
    for (int i = 0; i < 9; ++i)
        if (!color->ycc_to_rgb_matrix[i].den || !color->rgb_to_lms_matrix[i].den)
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
