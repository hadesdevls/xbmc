/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_shape.h"

#include "dvbridge_colorimetry.h"
#include "dvbridge_film_black.h"

#include <libplacebo/colorspace.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/tone_mapping.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

/* how much of each bump there is at the ends of its value: the slope of the sum stays at 0.3 or more */
#define SHADOWS_MOST 0.5
#define MIDTONES_MOST 0.8
#define SHOULDER_MOST 0.55
/* where the curve starts to compress at the ends of start, as a share of the display's peak */
#define START_EARLY 0.25
#define START_LATE 0.92
/* ... and that of what a curve of the user's own takes past where it may go: a fixed one on a display dimmer than its own,
 * and one over the automatic past the brightest of the scene */
#define POINTS_KNEE 0.75

static bool one(float v)
{
    return v >= -1.0f && v <= 1.0f;
}

bool dvbridge_shape_neutral(const struct dvbridge_shape *s)
{
    return !s || (s->start == 0.0f && s->shoulder == 0.0f && s->midtones == 0.0f && s->shadows == 0.0f &&
                  s->colour == 0.0f && s->curve == DVBRIDGE_SHAPE_NO_CURVE && s->film_black == 0.0f);
}

bool dvbridge_shape_valid(const struct dvbridge_shape *s)
{
    if (!one(s->start) || !one(s->shoulder) || !one(s->midtones) || !one(s->shadows) || !one(s->colour) ||
        !(s->film_black >= 0.0f && s->film_black <= DVBRIDGE_FILM_BLACK_MOST))
        return false;
    if (s->curve == DVBRIDGE_SHAPE_NO_CURVE)
        return true;
    if ((s->curve != DVBRIDGE_SHAPE_OVER && s->curve != DVBRIDGE_SHAPE_FIXED) || s->points < 1 ||
        s->points > DVBRIDGE_SHAPE_POINTS || (s->curve == DVBRIDGE_SHAPE_FIXED && !(s->made_for >= 10.0f && s->made_for <= 10000.0f)))
        return false;
    for (int i = 0; i < s->points; ++i) {
        const float *p = s->point[i];
        if (!(p[0] > 0.0f && p[0] <= 10000.0f && p[1] >= 0.0f && p[1] <= 10000.0f))
            return false;
        if (i > 0 && (!(p[0] > s->point[i - 1][0]) || p[1] < s->point[i - 1][1]))
            return false;
    }
    return true;
}

/* The curve of the points, in PQ: from (0, 0) to (1, end), a cubic between each two whose slopes are the weighted
 * harmonic mean of those at its sides (Fritsch and Butland): it never turns back, nor passes a point */
static double through_points(const struct dvbridge_shape *s, double x)
{
    enum { MOST = DVBRIDGE_SHAPE_POINTS + 2 };
    double px[MOST] = {0.0}, py[MOST] = {0.0}, wide[MOST], rise[MOST], slope[MOST];
    int n = 1;
    for (int i = 0; i < s->points; ++i, ++n) {
        px[n] = dvbridge_pq_of((double)s->point[i][0]);
        py[n] = s->point[i][1] > 0.0f ? dvbridge_pq_of((double)s->point[i][1]) : 0.0;
    }
    if (px[n - 1] < 1.0) {
        const double end = s->curve == DVBRIDGE_SHAPE_FIXED ? dvbridge_pq_of((double)s->made_for) : 1.0;
        px[n] = 1.0;
        py[n] = fmax(end, py[n - 1]);
        ++n;
    }
    if (x <= 0.0)
        return py[0];
    if (x >= 1.0)
        return py[n - 1];
    int at = 0;
    for (int i = 0; i + 1 < n; ++i) {
        wide[i] = px[i + 1] - px[i];
        rise[i] = (py[i + 1] - py[i]) / wide[i];
        if (x >= px[i])
            at = i;
    }
    slope[0] = rise[0];
    slope[n - 1] = rise[n - 2];
    for (int i = 1; i + 1 < n; ++i) {
        const double w1 = 2.0 * wide[i] + wide[i - 1], w2 = wide[i] + 2.0 * wide[i - 1];
        slope[i] = rise[i - 1] > 0.0 && rise[i] > 0.0 ? (w1 + w2) / (w1 / rise[i - 1] + w2 / rise[i]) : 0.0;
    }
    const double w = wide[at], t = (x - px[at]) / w, u = 1.0 - t;
    return py[at] * (1.0 + 2.0 * t) * u * u + slope[at] * w * t * u * u + py[at + 1] * t * t * (3.0 - 2.0 * t) -
           slope[at + 1] * w * t * t * u;
}

/* x as it is up to the knee, and from it to most a hyperbola that leaves it with its slope and ends at peak */
static double rolled_off(double x, double knee, double most, double peak)
{
    if (x <= knee || most <= peak)
        return fmin(x, peak);
    const double t = fmin((x - knee) / (most - knee), 1.0), c = (most - knee) / (peak - knee) - 1.0;
    return knee + (peak - knee) * (1.0 + c) * t / (1.0 + c * t);
}

double dvbridge_shape_before(const struct dvbridge_shape *s, double x, double most)
{
    return s->curve == DVBRIDGE_SHAPE_OVER ? rolled_off(through_points(s, x), POINTS_KNEE * most, through_points(s, most), most)
                                           : x;
}

/* the black of the display, added as BT.2390 does: all of it at black, and none at the peak */
static double lifted(double y, double black, double peak)
{
    const double v = 1.0 - y / peak;
    return y + black * v * v * v * v;
}

double dvbridge_shape_at(const struct dvbridge_shape *s, double x, double base, double most, double black, double peak)
{
    double y = fmin(fmax(base, black), peak);
    if (s->curve == DVBRIDGE_SHAPE_FIXED) {
        const double drawn = dvbridge_pq_of((double)s->made_for);
        y = lifted(rolled_off(fmin(through_points(s, x), fmax(drawn, peak)), POINTS_KNEE * peak, drawn, peak), black, peak);
    } else if (s->start != 0.0f && most > peak) {
        const double knee = (s->start < 0.0f ? START_EARLY : START_LATE) * peak, k = fabs((double)s->start);
        y += k * (lifted(rolled_off(dvbridge_shape_before(s, x, most), knee, most, peak), black, peak) - y);
    }
    const double u = (y - black) / (peak - black), v = 1.0 - u;
    const double bumps = SHADOWS_MOST * (double)s->shadows * u * v * v * v * v +
                         MIDTONES_MOST * (double)s->midtones * u * u * v * v +
                         SHOULDER_MOST * (double)s->shoulder * u * u * u * u * v;
    return fmin(fmax(y + (peak - black) * bumps, black), peak);
}

/* The functions that libplacebo is given. It makes the table of a curve again only where its function or its parameters
 * change (pl_tone_map_params_equal(), which compares functions by their address), so each shape over each curve has a function of its
 * own, of which the last KEPT are kept: a renderer holds the one that it drew with last. */
enum { KEPT = 256 };
static struct shaped {
    struct pl_tone_map_function function; /* (the first: shaped_run() finds the rest by it) */
    const struct pl_tone_map_function *under;
    bool whole; /* the display shows the scene whole: libplacebo gives the picture as it is, but for its black */
    struct dvbridge_shape shape;
} kept[KEPT];
static unsigned kept_next;
static pthread_mutex_t kept_lock = PTHREAD_MUTEX_INITIALIZER;

static void shaped_run(float *lut, const struct pl_tone_map_params *params, bool inverse)
{
    struct shaped e;
    pthread_mutex_lock(&kept_lock);
    e = *(const struct shaped *)params->function;
    pthread_mutex_unlock(&kept_lock);
    const enum pl_hdr_scaling sc = e.function.scaling;
    struct pl_tone_map_params under = *params;
    under.function = e.under;
    const double most = (double)pl_hdr_rescale(sc, PL_HDR_PQ, params->input_max);
    const double black = (double)pl_hdr_rescale(sc, PL_HDR_PQ, params->output_min);
    const double peak = (double)pl_hdr_rescale(sc, PL_HDR_PQ, params->output_max);
    /* (as pl_tone_map_params_noop() says: a scene that the display shows whole has a curve only for its black) */
    if (e.whole)
        under.input_max = params->output_max;
    const bool as_it_is = e.whole && fabsf(pl_hdr_rescale(sc, PL_HDR_NITS, params->input_min) -
                                           pl_hdr_rescale(sc, PL_HDR_NITS, params->output_min)) < 1e-4f;
    enum { PART = 64 };
    for (size_t at = 0; at < params->lut_size; at += under.lut_size) {
        float in[PART], *out = lut + at;
        under.lut_size = params->lut_size - at < PART ? params->lut_size - at : PART;
        for (size_t i = 0; i < under.lut_size; ++i) {
            in[i] = pl_hdr_rescale(sc, PL_HDR_PQ, out[i]);
            if (e.shape.film_black > 0.0f) {
                in[i] = (float)dvbridge_film_black_out((double)e.shape.film_black, (double)in[i]);
                out[i] = pl_hdr_rescale(PL_HDR_PQ, sc, in[i]);
            }
            if (e.shape.curve == DVBRIDGE_SHAPE_OVER)
                out[i] = pl_hdr_rescale(PL_HDR_PQ, sc, (float)dvbridge_shape_before(&e.shape, (double)in[i], most));
        }
        if (!as_it_is)
            (inverse ? e.under->map_inverse : e.under->map)(out, &under);
        for (size_t i = 0; i < under.lut_size; ++i)
            out[i] = pl_hdr_rescale(PL_HDR_PQ, sc,
                                    (float)dvbridge_shape_at(&e.shape, (double)in[i],
                                                             (double)pl_hdr_rescale(sc, PL_HDR_PQ, out[i]),
                                                             e.whole || inverse ? peak : most, black, peak));
    }
}

static void shaped_map(float *lut, const struct pl_tone_map_params *params)
{
    shaped_run(lut, params, false);
}

static void shaped_inverse(float *lut, const struct pl_tone_map_params *params)
{
    shaped_run(lut, params, true);
}

static struct shaped shaped_make(const struct pl_tone_map_function *under, bool whole, const struct dvbridge_shape *shape)
{
    return (struct shaped){.function = {.name = "hades-by-hand",
                                        .description = "The curve by hand (LibreELEC Hades)",
                                        .scaling = under->scaling,
                                        .map = shaped_map,
                                        .map_inverse = under->map_inverse ? shaped_inverse : NULL},
                           .under = under,
                           .whole = whole,
                           .shape = *shape};
}

static const struct pl_tone_map_function *shaped_of(const struct pl_tone_map_function *under, bool whole,
                                                    const struct dvbridge_shape *shape)
{
    const struct shaped *found = NULL;
    pthread_mutex_lock(&kept_lock);
    for (int i = 0; i < KEPT && !found; ++i)
        if (kept[i].under == under && kept[i].whole == whole && !memcmp(&kept[i].shape, shape, sizeof(*shape)))
            found = &kept[i];
    if (!found) {
        struct shaped *e = &kept[kept_next++ % KEPT];
        *e = shaped_make(under, whole, shape);
        found = e;
    }
    pthread_mutex_unlock(&kept_lock);
    return &found->function;
}

/* cd/m2 apart enough for libplacebo to make a curve between two peaks: it takes 0.01 cd/m2 and 1e-6 of PQ as nothing, and
 * its floats are out by up to 3e-5 of the light */
static float past_of(float nits)
{
    return nits + 0.02f + 2e-4f * nits;
}

/* own: the place for the function of a curve that is not for a renderer (NULL: one of those kept) */
static void shape_apply(const struct dvbridge_shape *shape, struct pl_color_space *source,
                        struct pl_color_space *target, struct pl_color_map_params *params, struct shaped *own)
{
    if (dvbridge_shape_neutral(shape) || !dvbridge_shape_valid(shape))
        return;
    /* (from what the mapping has, 0.3, down to none, and up to five times that) */
    if (shape->colour > 0.0f)
        params->film_strength *= 1.0f - shape->colour;
    else if (shape->colour < 0.0f)
        params->film_strength *= 1.0f - 4.0f * shape->colour;
    struct dvbridge_shape s = *shape;
    s.colour = 0.0f;
    if (dvbridge_shape_neutral(&s))
        return;
    const struct pl_tone_map_function *under = params->tone_mapping_function;
    if (under->scaling != PL_HDR_PQ && under->scaling != PL_HDR_NITS)
        return;
    /* The scene's brightest, as libplacebo takes it. A scene that the display shows whole goes out as it is, without a
     * curve, and libplacebo makes none for it: the shape is then drawn over the whole range of the display, over a
     * source said to be just past it. A picture that is raised (target_gain) always has one: libplacebo maps it into
     * the peak of the display, or its own where that is less, divided by the gain. */
    float brightest = 0.0f;
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = source, .metadata = params->metadata,
                                                           .scaling = PL_HDR_PQ, .out_max = &brightest));
    const float *most = source->hdr.scene_max;
    if (!params->inverse_tone_mapping)
        for (int i = 0; i < 3; ++i)
            brightest = fmaxf(brightest, pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, most[i]));
    /* (HLG on an HDR display has no curve: libplacebo makes the picture for the peak of the display, BT.2100) */
    if (source->transfer == PL_COLOR_TRC_HLG && target->transfer == PL_COLOR_TRC_PQ)
        brightest = 0.0f;
    if (s.curve == DVBRIDGE_SHAPE_FIXED) {
        /* (what the display shows of all that a film may have, whatever the scene) */
        params->inverse_tone_mapping = false;
        params->dynamic_target = false;
        params->target_gain = 1.0f;
    }
    const float past = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, past_of(target->hdr.max_luma));
    const bool whole = s.curve == DVBRIDGE_SHAPE_FIXED ||
                       (!params->inverse_tone_mapping && !(params->target_gain > 1.0f) && brightest < past);
    if (whole) {
        /* (nothing is past 10000 cd/m2: a display said to reach them ends just under) */
        if (past > 1.0f)
            target->hdr.max_luma = 9997.0f;
        source->hdr.max_pq_y = s.curve == DVBRIDGE_SHAPE_FIXED ? 1.0f : fminf(past, 1.0f);
        source->hdr.avg_pq_y = params->tone_constants.knee_default * source->hdr.max_pq_y;
        params->metadata = PL_HDR_METADATA_CIE_Y;
    }
    if (own)
        *own = shaped_make(under, whole, &s);
    params->tone_mapping_function = own ? &own->function : shaped_of(under, whole, &s);
    /* (four times libplacebo's table: the bumps bend more than its own curves near the black) */
    params->lut_size = 1024;
}

void dvbridge_shape_apply(const struct dvbridge_shape *shape, struct pl_color_space *source,
                          struct pl_color_space *target, struct pl_color_map_params *params)
{
    shape_apply(shape, source, target, params, NULL);
}

/* (libplacebo's pl_signal_black(), private to it: a black at the sentinel of an infinite contrast is 0) */
static float signal_black(float min)
{
    return min <= pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, PL_COLOR_HDR_BLACK) ? 0.0f : min;
}

static float greatest(const float v[3])
{
    return fmaxf(v[0], fmaxf(v[1], v[2]));
}

float dvbridge_tone_params(const struct pl_color_space *source, const struct pl_color_space *target,
                           const struct pl_color_map_params *params, struct pl_tone_map_params *tone)
{
    *tone = (struct pl_tone_map_params){
        .function = params->tone_mapping_function ? params->tone_mapping_function : &pl_tone_map_clip,
        .constants = params->tone_constants,
        .input_scaling = PL_HDR_PQ,
        .output_scaling = PL_HDR_PQ,
        .lut_size = params->lut_size ? params->lut_size : pl_color_map_default_params.lut_size,
        .hdr = source->hdr,
    };
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = source, .metadata = params->metadata,
                                                          .scaling = tone->input_scaling,
                                                          .out_min = &tone->input_min,
                                                          .out_max = &tone->input_max,
                                                          .out_avg = &tone->input_avg));
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = target, .metadata = PL_HDR_METADATA_HDR10,
                                                          .scaling = tone->output_scaling,
                                                          .out_min = &tone->output_min,
                                                          .out_max = &tone->output_max));
    pl_tone_map_params_infer(tone);
    if (fabsf(tone->input_max - tone->output_max) < 1e-6f)
        tone->output_max = tone->input_max;
    if (fabsf(tone->input_min - tone->output_min) < 1e-6f)
        tone->output_min = tone->input_min;
    tone->input_min = signal_black(tone->input_min);
    tone->output_min = signal_black(tone->output_min);
    if (params->inverse_tone_mapping)
        return 1.0f;
    const float scene = greatest(source->hdr.scene_max);
    float own = tone->input_max;
    if (scene > 0.0f)
        own = fmaxf(own, pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, scene));
    tone->input_max = fmaxf(own, tone->output_max);
    /* the dynamic target: a scene brighter than the display on average is mapped to a peak between both, and all of it
     * is then taken down by what that is past the display's */
    float exposure = 1.0f;
    float average = source->hdr.scene_avg;
    if (!(average > 0.0f) && source->hdr.avg_pq_y > 0.0f)
        average = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, source->hdr.avg_pq_y);
    if (params->dynamic_target && average > 0.0f && tone->input_max > tone->output_max + 1e-4f) {
        const float to = tone->output_max, below = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, average) - 0.09f;
        const float into = fminf(fmaxf(0.5f * (to + below) + hypotf(0.5f * (to - below), 0.04f), to), tone->input_max);
        if (into > to + 1e-4f && into < tone->input_max - 1e-4f) {
            exposure = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, to) / pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, into);
            tone->output_max = into;
            tone->output_min = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ,
                                              pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, tone->output_min) / exposure);
        }
    }
    /* the gain: mapped to the peak divided by it, and raised by it */
    if (params->target_gain > 1.0f && params->target_gain < 100.0f) {
        const float gain = params->target_gain;
        tone->output_max = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ,
                                          pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, tone->output_max) / gain);
        tone->output_min = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ,
                                          pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, tone->output_min) / gain);
        tone->input_max = fmaxf(own, tone->output_max);
        exposure *= gain;
    }
    return exposure;
}

bool dvbridge_shape_curve(const struct dvbridge_shape *shape, const struct pl_color_space *source,
                          const struct pl_color_space *target, const struct pl_color_map_params *params, float black,
                          const float *film, float *shown, int count, float *brightest, float *film_peak)
{
    struct pl_color_space from = *source, to = *target;
    struct pl_color_map_params how = *params;
    struct shaped own;
    pl_color_space_infer_map(&from, &to);
    float most = 0.0f;
    pl_color_space_nominal_luma_ex(pl_nominal_luma_params(.color = &from, .metadata = params->metadata,
                                                          .scaling = PL_HDR_NITS, .out_max = &most));
    const float said = fmaxf(most, greatest(from.hdr.scene_max)), taken_for = from.hdr.max_luma;
    from = *source;
    to = *target;
    shape_apply(shape, &from, &to, &how, &own);
    pl_color_space_infer_map(&from, &to);
    struct pl_tone_map_params tone;
    const float exposure = dvbridge_tone_params(&from, &to, &how, &tone);
    if (!(tone.input_max > tone.input_min))
        return false;
    const bool maps = !pl_tone_map_params_noop(&tone) || exposure != 1.0f;
    const float peak = target->hdr.max_luma, top = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, peak);
    const float lift = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, black) / top;
    for (int i = 0; i < count; ++i) {
        float out = film[i];
        if (maps)
            out = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS,
                                 pl_tone_map_sample(pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, film[i]), &tone)) * exposure;
        out = fminf(out, peak);
        if (black > 0.0f) {
            /* (as the picture has it: DISPLAY_BLACK_LIFT, dvbridge_render.c) */
            const float e = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, out) / top, f = 1.0f - e;
            out = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, (e + lift * powf(f, lift > 0.25f ? 1.0f / lift : 4.0f)) * top);
        }
        shown[i] = out;
    }
    if (brightest)
        *brightest = said;
    if (film_peak)
        *film_peak = taken_for;
    return true;
}
