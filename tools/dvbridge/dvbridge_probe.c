/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_probe.h. */
#include "dvbridge_probe.h"

#include "dvbridge_mel.h"

#include <stdlib.h>
#include <string.h>

/* (dvbridge_rpu_units(): any unit of type 63 is one of the enhancement layer) */
static bool find_layer_unit(const uint8_t *unit, size_t size, void *context)
{
    bool *found = context;
    if (size >= 2 && !(unit[0] & 0x80) && (unit[0] >> 1 & 0x3f) == 63) {
        *found = true;
        return false;
    }
    return true;
}

void dvbridge_rpu_probe_packet(const uint8_t *data, size_t size, int length_size,
                               struct dvbridge_rpu_probe *out)
{
    memset(out, 0, sizeof(*out));
    if (!data || !size || length_size < 0 || length_size > 4)
        return;

    bool layer = false;
    dvbridge_rpu_units(data, size, length_size, find_layer_unit, &layer);
    struct dvbridge_rpu_find find = {0};
    dvbridge_rpu_units(data, size, length_size, dvbridge_rpu_find_unit, &find);
    if (!find.rpu)
        return;
    uint8_t rpu[DVBRIDGE_RPU_BYTES];
    size_t n = dvbridge_rpu_unescape(find.rpu, find.size, rpu);
    while (n && !rpu[n - 1])
        --n;
    if (n < 5 || rpu[0] != 25) /* the prefix of an RPU in a NAL unit */
        return;

    /* the header, as ff_dovi_rpu_parse() reads it (rpu_data_header()) */
    struct dvbridge_rpu_bits b = {.data = rpu + 1, .size = n - 1};
    if (dvbridge_rpu_bits_get(&b, 6) != 2) /* rpu_type */
        return;
    const unsigned format = (unsigned)dvbridge_rpu_bits_get(&b, 11);
    const unsigned rpu_profile = (unsigned)dvbridge_rpu_bits_get(&b, 4);
    dvbridge_rpu_bits_get(&b, 4); /* vdr_rpu_level */
    if (!dvbridge_rpu_bits_get(&b, 1)) /* vdr_seq_info_present_flag */
        return;
    dvbridge_rpu_bits_get(&b, 1); /* chroma_resampling_explicit_filter_flag */
    const uint64_t type = dvbridge_rpu_bits_get(&b, 2);
    if (type > 1)
        return;
    if (type == 0) {
        const uint64_t denom = dvbridge_rpu_bits_ue(&b);
        if (denom < 13 || denom > 32)
            return;
    }
    dvbridge_rpu_bits_get(&b, 2); /* vdr_rpu_normalized_idc */
    const bool full_range = dvbridge_rpu_bits_get(&b, 1);
    if (format & 0x700)
        return;
    const uint64_t bl = dvbridge_rpu_bits_ue(&b), el = dvbridge_rpu_bits_ue(&b);
    const uint64_t vdr = dvbridge_rpu_bits_ue(&b);
    if (bl > 8 || (el & 0xff) > 8 || vdr > 8)
        return;
    dvbridge_rpu_bits_get(&b, 1); /* spatial_resampling_filter_flag */
    dvbridge_rpu_bits_get(&b, 3); /* reserved, or the compression of the metadata */
    const bool el_resampling = dvbridge_rpu_bits_get(&b, 1);
    const bool disabled = dvbridge_rpu_bits_get(&b, 1);
    if (b.over)
        return;

    out->rpu = true;
    out->layer = layer;
    out->rpu_profile = rpu_profile;
    out->vdr_bit_depth = (unsigned)vdr + 8;
    out->bl_full_range = full_range;
    out->el_resampling = el_resampling;
    out->residual_disabled = disabled;
    /* ff_dovi_guess_profile_hevc() */
    if (rpu_profile == 0 && full_range)
        out->profile = 5;
    else if (rpu_profile == 1 && el_resampling && !disabled)
        out->profile = out->vdr_bit_depth == 12 ? 7 : 4;
    else if (rpu_profile == 1)
        out->profile = 8;
}

struct dvbridge_residual_probe {
    struct dvbridge_rpu_nlq nlq;
    int length_size;
    struct dvbridge_residual_counts counts;
};

struct dvbridge_residual_probe *dvbridge_residual_probe_create(const uint8_t *extradata,
                                                               size_t size)
{
    struct dvbridge_residual_probe *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    /* as the enhancement-layer module frames the units of a base packet (unit_length_size()) */
    p->length_size = extradata && size >= 23 && extradata[0] == 1 ? (extradata[21] & 3) + 1 : 0;
    return p;
}

void dvbridge_residual_probe_destroy(struct dvbridge_residual_probe *probe)
{
    free(probe);
}

void dvbridge_residual_probe_packet(struct dvbridge_residual_probe *probe, const uint8_t *data,
                                    size_t size)
{
    if (!probe || !data || !size)
        return;
    ++probe->counts.packets;
    switch (dvbridge_rpu_nlq_packet(&probe->nlq, data, size, probe->length_size)) {
    case DVBRIDGE_RPU_NO_RESIDUAL:
        ++probe->counts.no_residual;
        break;
    case DVBRIDGE_RPU_RESIDUAL:
        ++probe->counts.residual;
        break;
    case DVBRIDGE_RPU_UNREAD:
        ++probe->counts.unread;
        break;
    case DVBRIDGE_RPU_NONE:
        break;
    }
}

struct dvbridge_residual_counts
dvbridge_residual_probe_counts(const struct dvbridge_residual_probe *probe)
{
    struct dvbridge_residual_counts none = {0};
    return probe ? probe->counts : none;
}
