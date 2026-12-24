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
/* Own frame metadata and commit serializer state only after a successful presentation. */
#include "dvbridge_limits.h"
#include "dvbridge_core.h"
#include "dvbridge_metadata.h"

struct dvbridge_context {
    struct dvbridge_dv state;
    uint64_t revision;
    /* Hades: dvbridge_set_display_management(); given to each frame's state when it is prepared
     * (not kept in the state: a commit puts back the state of its frame) */
    bool cm29_only;
    /* Hades: DVBRIDGE_CM40_V29_ONLY (dvbridge_set_cm40()): the v2.9 part only, whatever the display */
    bool cm29_forced;
    /* Hades: dvbridge_set_own_metadata(); given to each frame's state when it is prepared, as cm29_only */
    bool own_metadata;
    /* Hades (3.0): dvbridge_set_raster(), as dvbridge_dv::beyond; given to each frame's state as cm29_only */
    unsigned beyond[2];
};

struct dvbridge_candidate {
    struct dvbridge_dv state;
    const struct dvbridge_context *owner;
    uint64_t revision;
    /* Hades: what dvbridge_candidate_cover() makes the payload again from: the state before it was
     * made, a copy of the metadata and the arguments; and the edges it was made covered on */
    struct dvbridge_dv before;
    void *metadata;
    double pts;
    int source; /* dvbridge_dv_metadata() */
    unsigned cover;
    /* Hades: and how far into each bar it is drawn over, and its subtitles (dvbridge_candidate_cover_reach()) */
    unsigned drawn[4], subs[4];
};

struct dvbridge_context *dvbridge_create(void)
{
    return calloc(1, sizeof(struct dvbridge_context));
}

void dvbridge_destroy(struct dvbridge_context *context)
{
    free(context);
}

void dvbridge_reset(struct dvbridge_context *context)
{
    if (!context) return;
    dvbridge_dv_restart(&context->state);
    ++context->revision;
}

void dvbridge_set_frame_period(struct dvbridge_context *context, double period)
{
    if (context)
        context->state.period = isfinite(period) && period > 0 ? period : 0;
}

void dvbridge_set_display_management(struct dvbridge_context *context, unsigned version)
{
    if (context)
        context->cm29_only = version == 2 || version == 3;
}

bool dvbridge_set_raster(struct dvbridge_context *context, int width, int height)
{
    const bool small = width == 1920 && height == 1080;
    if (!context || (!small && (width != 3840 || height != 2160)))
        return false;
    context->beyond[0] = small ? 1920 : 0;
    context->beyond[1] = small ? 1080 : 0;
    return true;
}

void dvbridge_set_trims(struct dvbridge_context *context, bool send)
{
    if (context)
        context->state.no_trims = !send;
}

void dvbridge_set_own_metadata(struct dvbridge_context *context, bool own)
{
    if (context)
        context->own_metadata = own;
}

void dvbridge_set_cm40_default(struct dvbridge_context *context, bool add)
{
    if (context)
        context->state.cm40_default = add;
}

void dvbridge_set_refresh_all(struct dvbridge_context *context, bool all)
{
    if (context)
        context->state.refresh_all = all;
}

void dvbridge_set_cm40(struct dvbridge_context *context, int mode, unsigned display_peak_pq)
{
    if (!context)
        return;
    context->state.cm40_default = mode == DVBRIDGE_CM40_ADD;
    context->state.cm40_auto = mode == DVBRIDGE_CM40_AUTO || mode == DVBRIDGE_CM40_AUTO_NO_TRIMS;
    context->state.cm40_auto_no_trims = mode == DVBRIDGE_CM40_AUTO_NO_TRIMS;
    context->state.cm40_auto_peak_pq = display_peak_pq;
    context->cm29_forced = mode == DVBRIDGE_CM40_V29_ONLY;
}

/* (Hades: the values of dvbridge_core.h are those of dvbridge_metadata.h) */
_Static_assert(DVBRIDGE_BRIGHTER_OFF == DVBRIDGE_DV_BRIGHTER_OFF &&
                   DVBRIDGE_BRIGHTER_HIGHLIGHTS == DVBRIDGE_DV_BRIGHTER_HIGHLIGHTS &&
                   DVBRIDGE_BRIGHTER_MIDTONES == DVBRIDGE_DV_BRIGHTER_MIDTONES,
               "the modes of more brightness");
_Static_assert(DVBRIDGE_L5_PLACED == DVBRIDGE_DV_L5_PLACED && DVBRIDGE_L5_AS_GIVEN == DVBRIDGE_DV_L5_AS_GIVEN &&
                   DVBRIDGE_L5_NONE == DVBRIDGE_DV_L5_NONE && DVBRIDGE_L5_UNMADE == DVBRIDGE_DV_L5_UNMADE,
               "the forms of the level 5 block");

void dvbridge_set_form(struct dvbridge_context *context, int l5, unsigned form)
{
    if (!context)
        return;
    context->state.l5_form = l5 == DVBRIDGE_L5_AS_GIVEN || l5 == DVBRIDGE_L5_NONE || l5 == DVBRIDGE_L5_UNMADE
                                 ? (unsigned)l5
                                 : DVBRIDGE_DV_L5_PLACED;
    context->state.level_order = (form & DVBRIDGE_FORM_LEVEL_ORDER) != 0;
    context->state.l254_zero = (form & DVBRIDGE_FORM_L254_ZERO) != 0;
    context->state.l3_neutral = (form & DVBRIDGE_FORM_L3_NEUTRAL) != 0;
}

void dvbridge_set_black_step(struct dvbridge_context *context, int step)
{
    if (context)
        context->state.black_step = step < -2048 ? -2048 : step > 2047 ? 2047 : step;
}

void dvbridge_set_brighter(struct dvbridge_context *context, int mode)
{
    if (context)
        context->state.brighter = mode == DVBRIDGE_BRIGHTER_HIGHLIGHTS || mode == DVBRIDGE_BRIGHTER_MIDTONES
                                      ? (unsigned)mode
                                      : DVBRIDGE_DV_BRIGHTER_OFF;
}

void dvbridge_set_brighter_shape(struct dvbridge_context *context, int start, int held)
{
    if (context) {
        context->state.brighter_start = start;
        context->state.brighter_held = held;
    }
}

bool dvbridge_brighter_curve(const struct dvbridge_candidate *candidate, unsigned curve[3])
{
    if (!curve)
        return false;
    curve[0] = curve[1] = curve[2] = 0u;
    if (!candidate || candidate->state.bright[2] <= candidate->state.bright[1])
        return false;
    memcpy(curve, candidate->state.bright, 3 * sizeof(unsigned));
    return true;
}

void dvbridge_set_cm40_video(struct dvbridge_context *context, unsigned video, bool menus,
                             const struct dvbridge_cm40_decision *known)
{
    if (!context)
        return;
    struct dvbridge_dv *d = &context->state;
    d->cm40_menus = menus;
    if (d->cm40_video == video)
        return;
    const bool take = known && known->decided && known->video == video;
    d->cm40_video = video;
    d->cm40_auto_decided = take;
    d->cm40_auto_on = take && known->on;
    d->cm40_auto_revoked = take && known->revoked;
    d->cm40_auto_source = take ? known->source : 0;
}

void dvbridge_ignore_l5(struct dvbridge_context *context, unsigned video, const unsigned offsets[4],
                        const char *why)
{
    if (context && offsets)
        dvbridge_dv_ignore_l5_of(&context->state, video, offsets, why);
}

void dvbridge_l5_of_picture(struct dvbridge_context *context, unsigned video, bool on)
{
    if (context)
        dvbridge_dv_l5_of_picture(&context->state, video, on);
}

bool dvbridge_candidate_picture_bars(const struct dvbridge_candidate *candidate, unsigned bars[4],
                                     unsigned offsets[4])
{
    if (!candidate || !bars || !offsets || candidate->state.reading.l5_ignored)
        return false;
    memcpy(offsets, candidate->state.reading.l5, sizeof(candidate->state.reading.l5));
    return dvbridge_dv_picture_bars(&candidate->state, bars);
}

bool dvbridge_get_cm40_decision(const struct dvbridge_context *context, struct dvbridge_cm40_decision *decision)
{
    if (!context || !decision)
        return false;
    const struct dvbridge_dv *d = &context->state;
    *decision = (struct dvbridge_cm40_decision){d->cm40_auto_decided, d->cm40_auto_on, d->cm40_auto_revoked,
                                                d->cm40_auto_source, d->cm40_video};
    return d->cm40_auto_decided;
}

struct dvbridge_candidate *dvbridge_prepare(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed)
{
    return dvbridge_prepare_why(context, metadata, bytes, pts, geometry, fel_reconstructed, false,
                                NULL);
}

struct dvbridge_candidate *dvbridge_prepare_transport(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed, int source)
{
    return dvbridge_prepare_why(context, metadata, bytes, pts, geometry, fel_reconstructed, source,
                                NULL);
}

struct dvbridge_candidate *dvbridge_prepare_why(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed, int source,
    const char **why)
{
    const char *unused;
    if (!why)
        why = &unused;
    *why = NULL;
    if (!context || !metadata || (uintptr_t)metadata % _Alignof(AVDOVIMetadata)) {
        *why = "no metadata, or metadata out of their alignment";
        return NULL;
    }
    if (geometry.source_width <= 0 || geometry.source_width > DVBRIDGE_SOURCE_MAX_WIDTH ||
        geometry.source_height <= 0 || geometry.source_height > DVBRIDGE_SOURCE_MAX_HEIGHT ||
        geometry.x < 0 || geometry.x > 3840 || geometry.y < 0 || geometry.y > 2160 ||
        geometry.width <= 0 || geometry.width > 3840 ||
        geometry.height <= 0 || geometry.height > 2160) {
        *why = "the picture is larger than 4096x2304, or its place is not on the 3840x2160 raster";
        return NULL;
    }
    if (context->beyond[0] && (geometry.x + geometry.width > 1920 || geometry.y + geometry.height > 1080)) {
        *why = "the place of the picture is not on the raster of 1920x1080 that is sent";
        return NULL;
    }
    const AVDOVIMetadata *m = metadata;
    if (!dvbridge_dv_readable(m, bytes)) {
        *why = "the metadata do not read as FFmpeg lays them out (their regions or blocks)";
        return NULL;
    }
    struct dvbridge_candidate *candidate = calloc(1, sizeof(*candidate));
    if (!candidate) {
        *why = "no memory";
        return NULL;
    }
    candidate->state = context->state;
    candidate->owner = context;
    candidate->revision = context->revision;
    candidate->state.fel_verified = fel_reconstructed;
    candidate->state.cm29_only = context->cm29_only || context->cm29_forced;
    candidate->state.own_metadata = context->own_metadata;
    memcpy(candidate->state.beyond, context->beyond, sizeof(context->beyond));
    /* (the serializer refuses more than one level 5 block, and sets the margins from the one
     * there is, or from none: dvbridge_dv_margins()) */
    /* (Hades: and the part of the picture drawn, where the geometry says it) */
    float view[4];
    dvbridge_geometry_view(&geometry, view);
    if (!dvbridge_dv_geometry_view(&candidate->state, geometry.source_width,
            geometry.source_height, geometry.x, geometry.y, geometry.width, geometry.height,
            dvbridge_geometry_has_view(&geometry) ? view : NULL)) {
        *why = candidate->state.refused;
        free(candidate);
        return NULL;
    }
    candidate->before = candidate->state;
    candidate->metadata = malloc(bytes);
    candidate->pts = pts;
    candidate->source = source;
    if (!candidate->metadata || !dvbridge_dv_metadata(&candidate->state, m, pts, source, 0)) {
        *why = candidate->metadata ? candidate->state.refused : "no memory";
        dvbridge_candidate_destroy(candidate);
        return NULL;
    }
    memcpy(candidate->metadata, metadata, bytes);
    return candidate;
}

bool dvbridge_candidate_cover(struct dvbridge_candidate *candidate, unsigned cover)
{
    return dvbridge_candidate_cover_reach(candidate, cover, NULL, NULL);
}

bool dvbridge_candidate_cover_reach(struct dvbridge_candidate *candidate, unsigned cover,
                                    const unsigned drawn[4], const unsigned subs[4])
{
    static const unsigned whole[4] = {0};
    if (!candidate || !candidate->metadata ||
        cover >= DVBRIDGE_DV_SUBTITLES_GONE * 2u)
        return false;
    if (!drawn)
        drawn = whole;
    if (!subs)
        subs = whole;
    if (cover == candidate->cover && !memcmp(drawn, candidate->drawn, sizeof(candidate->drawn)) &&
        !memcmp(subs, candidate->subs, sizeof(candidate->subs)))
        return true;
    struct dvbridge_dv state = candidate->before;
    memcpy(state.reach_drawn, drawn, sizeof(state.reach_drawn));
    memcpy(state.reach_subs, subs, sizeof(state.reach_subs));
    if (!dvbridge_dv_metadata(&state, candidate->metadata, candidate->pts, candidate->source, cover))
        return false;
    candidate->state = state;
    candidate->cover = cover;
    memcpy(candidate->drawn, drawn, sizeof(candidate->drawn));
    memcpy(candidate->subs, subs, sizeof(candidate->subs));
    return true;
}

void dvbridge_subtitles_gone(struct dvbridge_context *context)
{
    if (context)
        dvbridge_dv_subtitles_let_go(&context->state, "the subtitles were turned off or changed");
}

void dvbridge_seeked(struct dvbridge_context *context)
{
    if (context)
        context->state.sub_seek = true;
}

unsigned dvbridge_candidate_subtitle_held(const struct dvbridge_candidate *candidate, const char **why)
{
    if (why)
        *why = candidate ? candidate->state.sub_why : NULL;
    return candidate ? candidate->state.sub_held : 0u;
}

void dvbridge_candidate_destroy(struct dvbridge_candidate *candidate)
{
    if (candidate)
        free(candidate->metadata);
    free(candidate);
}

bool dvbridge_commit(struct dvbridge_context *context, const struct dvbridge_candidate *candidate)
{
    if (!context || !candidate || candidate->owner != context ||
        candidate->revision != context->revision) return false;
    /* Hades: a seek told after the candidate was prepared (dvbridge_seeked()) stays for the frames after it */
    const bool seek = context->state.sub_seek && !candidate->before.sub_seek;
    context->state = candidate->state;
    context->state.sub_seek = context->state.sub_seek || seek;
    ++context->revision;
    return true;
}

const uint32_t *dvbridge_packets(const struct dvbridge_candidate *candidate, unsigned *count)
{
    if (count) *count = candidate ? candidate->state.count : 0;
    return candidate ? candidate->state.packets : NULL;
}

bool dvbridge_active_area(const struct dvbridge_candidate *candidate, unsigned margins[4])
{
    if (!candidate || !margins)
        return false;
    memcpy(margins, candidate->state.margins, sizeof(candidate->state.margins));
    return true;
}

unsigned dvbridge_cover_edges(const unsigned margins[4], const int box[4])
{
    if (!margins || !box || box[2] <= box[0] || box[3] <= box[1])
        return 0;
    unsigned edges = 0;
    if (margins[0] && box[0] < (int)margins[0])
        edges |= 1;
    if (margins[1] && box[2] > 3840 - (int)margins[1])
        edges |= 2;
    if (margins[2] && box[1] < (int)margins[2])
        edges |= 4;
    if (margins[3] && box[3] > 2160 - (int)margins[3])
        edges |= 8;
    return edges;
}

void dvbridge_cover_reach(const unsigned margins[4], const int box[4], unsigned reach[4])
{
    for (int i = 0; i < 4; i++)
        reach[i] = 0;
    const unsigned edges = dvbridge_cover_edges(margins, box);
    if (edges & 4)
        reach[2] = margins[2] - (unsigned)(box[1] < 0 ? 0 : box[1]);
    if (edges & 8)
        reach[3] = (unsigned)(box[3] > 2160 ? 2160 : box[3]) - (2160 - margins[3]);
}

bool dvbridge_candidate_reading(const struct dvbridge_candidate *candidate,
                                struct dvbridge_reading *reading)
{
    if (!candidate || !reading)
        return false;
    const struct dvbridge_dv_reading *r = &candidate->state.reading;
    *reading = (struct dvbridge_reading){0};
    reading->l5_master = r->l5_master;
    reading->l5_picture = r->l5_picture;
    memcpy(reading->l5, r->l5, sizeof(reading->l5));
    memcpy(reading->as_given, r->as_given, sizeof(reading->as_given));
    memcpy(reading->margins, candidate->state.margins, sizeof(reading->margins));
    /* (Hades: as those of the raster that is sent) */
    dvbridge_dv_sent(&candidate->state, reading->as_given);
    dvbridge_dv_sent(&candidate->state, reading->margins);
    reading->l5_ignored = r->l5_ignored;
    reading->l5_none = r->l5_none;
    reading->l1_none = r->l1_none;
    reading->l1_made = r->l1_made;
    memcpy(reading->l1_capped, r->l1_capped, sizeof(reading->l1_capped));
    reading->skipped = r->skipped;
    reading->skipped_level = r->skipped_level;
    reading->cm40_left_out = r->cm40_left_out;
    reading->cm40_dropped = r->cm40_dropped;
    reading->cm40_why = candidate->state.cm40_why;
    reading->cm40_level = candidate->state.cm40_level;
    reading->cm40_length = candidate->state.cm40_length;
    reading->cm40_added = r->cm40_added;
    reading->l5_left_out = r->l5_left_out;
    reading->l5_as_given = r->l5_as_given;
    reading->level_order = r->level_order;
    reading->l3_added = r->l3_added;
    reading->l254_zeroed = r->l254_zeroed;
    reading->black_step = candidate->state.black_step;
    reading->black_l2 = r->black_l2;
    reading->black_l8 = r->black_l8;
    reading->black_clamped = r->black_clamped;
    reading->black_l2_added = r->black_l2_added;
    reading->black_l2_none = r->black_l2_none;
    reading->brighter = (int)candidate->state.brighter;
    memcpy(reading->bright, candidate->state.bright, sizeof(reading->bright));
    reading->bright_left_out = r->bright_left_out;
    reading->bright_l3 = r->bright_l3;
    reading->bright_none = r->bright_none;
    reading->l2_repeated = r->l2_repeated;
    reading->cm40_auto = candidate->state.cm40_auto && candidate->state.cm40_auto_on;
    reading->cm40_auto_source = candidate->state.cm40_auto_source;
    reading->cm40_auto_revoked = candidate->state.cm40_auto_revoked;
    reading->packets = candidate->state.count;
    reading->scene_refresh = candidate->state.size > 1 && candidate->state.payload[1] == 1;
    reading->metadata_id = candidate->state.id;
    return true;
}

int dvbridge_sent_blocks(const struct dvbridge_candidate *candidate, uint8_t *levels,
                         unsigned max, unsigned l5[4])
{
    if (!candidate || !l5)
        return -1;
    const struct dvbridge_dv *d = &candidate->state;
    unsigned pos = d->blocks_at;
    if (!pos || pos >= d->size || d->size > sizeof(d->payload))
        return -1;
    /* As dvbridge_dv_metadata() writes each block: its length (32 bits), its level, its data.
     * A payload has one level 5 block, from the metadata or made for the raster (Hades: or none, where
     * the metadata have none and the picture fills the raster: dvbridge_dv_made_area()). */
    const unsigned count = d->payload[pos++];
    bool area = false;
    for (unsigned i = 0; i < count; ++i) {
        if (d->size - pos < 5)
            return -1;
        const uint32_t length = (uint32_t)d->payload[pos] << 24 | (uint32_t)d->payload[pos + 1] << 16 |
                                (uint32_t)d->payload[pos + 2] << 8 | (uint32_t)d->payload[pos + 3];
        const uint8_t level = d->payload[pos + 4];
        pos += 5;
        if (length > d->size - pos)
            return -1;
        if (level == 5) {
            if (length != 8 || area)
                return -1;
            for (unsigned j = 0; j < 4; ++j)
                l5[j] = (unsigned)d->payload[pos + 2 * j] << 8 | d->payload[pos + 2 * j + 1];
            area = true;
        }
        if (levels && i < max)
            levels[i] = level;
        pos += length;
    }
    if (pos != d->size || (!area && !d->reading.l5_none && !d->reading.l5_left_out))
        return -1;
    if (!area)
        for (unsigned j = 0; j < 4; ++j)
            l5[j] = DVBRIDGE_SENT_NO_L5;
    return (int)count;
}
