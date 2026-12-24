/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_graphics.h"

#include "dvbridge_gl_pack.h" /* (dvbridge_brighter_curve_of(); no GL in it) */
#include "dvbridge_hdr10plus.h"

#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
#include <math.h>

/* SMPTE ST 2084, as dvbridge_hdr10plus.c has it */
#define PQ_M1 (2610.0 / 16384)
#define PQ_M2 (2523.0 / 4096 * 128)
#define PQ_C1 (3424.0 / 4096)
#define PQ_C2 (2413.0 / 4096 * 32)
#define PQ_C3 (2392.0 / 4096 * 32)

static double pq_from_linear(double y)
{
    y = y < 0 ? 0 : y > 1 ? 1 : y;
    const double p = pow(y, PQ_M1);
    return pow((PQ_C1 + PQ_C2 * p) / (1 + PQ_C3 * p), PQ_M2);
}

static unsigned code12(double e)
{
    const double c = floor(e * 4095 + 0.5);
    return c < 0 ? 0 : c > 4095 ? 4095 : (unsigned)c;
}

/* dovi_tool, dolby_vision/src/rpu/extension_metadata/blocks/level1.rs: L1_MAX_PQ_MIN_VALUE (100 cd/m2) and
 * L1_AVG_PQ_MIN_VALUE (content mapping v2.9) */
#define GRAPHICS_MAX_FLOOR 2081u
#define GRAPHICS_AVG_FLOOR 819u
/* a black of at most 0.001 cd/m2, as dovi_tool and dvbridge_profile81_metadata() write it */
#define GRAPHICS_BLACK 7u

bool dvbridge_graphics_range_of(double white_nits, struct dvbridge_graphics_range *range)
{
    if (!range || !isfinite(white_nits) || white_nits < DVBRIDGE_GRAPHICS_WHITE_MIN - 1e-9 ||
        white_nits > DVBRIDGE_GRAPHICS_WHITE_MAX + 1e-9)
        return false;
    range->white = code12(pq_from_linear(white_nits / 10000));
    range->source_min = GRAPHICS_BLACK;
    range->source_max = range->white > GRAPHICS_MAX_FLOOR ? range->white : GRAPHICS_MAX_FLOOR;
    /* CCM 001 6.2.2: what a missing level 1 block is inferred to be, from the source display */
    range->min = range->source_min;
    range->max = range->source_max;
    range->avg = (range->source_min + range->source_max) / 2;
    if (range->avg < GRAPHICS_AVG_FLOOR)
        range->avg = GRAPHICS_AVG_FLOOR;
    if (range->avg > range->max - 1)
        range->avg = range->max - 1;
    range->knee = range->top = 0;
    return true;
}

unsigned dvbridge_graphics_pq_code(double nits)
{
    return code12(pq_from_linear((isfinite(nits) ? nits : 0) / 10000));
}

bool dvbridge_graphics_range_expanded(double white_nits, bool midtones, unsigned peak_pq,
                                      struct dvbridge_graphics_range *range, const char **why)
{
    return dvbridge_graphics_range_expanded_shaped(white_nits, midtones, 0, 0, peak_pq, range, why);
}

bool dvbridge_graphics_range_expanded_shaped(double white_nits, bool midtones, int start, int held, unsigned peak_pq,
                                             struct dvbridge_graphics_range *range, const char **why)
{
    if (why)
        *why = NULL;
    if (!dvbridge_graphics_range_of(white_nits, range))
        return false;
    unsigned knee = 0, top = 0;
    /* (the scene: the GUI's white its brightest; no display it was mastered on that limits it: 4095) */
    const char *no = dvbridge_brighter_curve_shaped(midtones, start, held, range->white, range->avg, peak_pq, 4095u,
                                                    &knee, &top);
    if (no) {
        if (why)
            *why = no;
        return true;
    }
    range->knee = knee;
    range->top = top;
    range->min = dvbridge_brighter_code(range->min, knee, range->white, top);
    range->avg = dvbridge_brighter_code(range->avg, knee, range->white, top);
    range->max = top;
    range->source_max = top;
    if (range->avg > range->max - 1)
        range->avg = range->max - 1;
    return true;
}

AVDOVIMetadata *dvbridge_graphics_metadata(double white_nits, bool scene_refresh, size_t *size)
{
    struct dvbridge_graphics_range range;
    if (!size || !dvbridge_graphics_range_of(white_nits, &range))
        return NULL;
    return dvbridge_graphics_metadata_of(&range, white_nits, scene_refresh, size);
}

AVDOVIMetadata *dvbridge_graphics_metadata_of(const struct dvbridge_graphics_range *r, double white_nits,
                                              bool scene_refresh, size_t *size)
{
    if (!r || !size)
        return NULL;
    const struct dvbridge_graphics_range range = *r;
    /* the source display as dvbridge_profile81_metadata() takes it: its white in cd/m2 is the one whose PQ code
     * source_max is (the top of an expanded video, the GUI's white, or 100 cd/m2), its black 0 (written as code 7) */
    const double source_white = range.top ? dvbridge_dv_pq_nits(range.top / 4095.0)
                                : range.source_max == range.white ? white_nits
                                                                  : 100.0;
    AVMasteringDisplayMetadata mastering = {0};
    mastering.has_luminance = 1;
    mastering.min_luminance = (AVRational){0, 10000};
    mastering.max_luminance = (AVRational){(int)floor(source_white * 10000 + 0.5), 10000};
    AVDOVIMetadata *m = dvbridge_profile81_metadata(range.min, range.max, range.avg, NULL, &mastering, NULL,
                                                    scene_refresh, size);
    if (!m)
        return NULL;
    /* (dvbridge_profile81_metadata() writes the code of that white again: the same, as the tests check) */
    if (av_dovi_get_color(m)->source_max_pq != range.source_max ||
        av_dovi_get_color(m)->source_min_pq != range.source_min) {
        av_free(m);
        return NULL;
    }
    return m;
}
