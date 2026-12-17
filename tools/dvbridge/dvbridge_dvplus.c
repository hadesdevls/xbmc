/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_dvplus.h. */
#include "dvbridge_dvplus.h"

#include <libavutil/dovi_meta.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

const uint8_t dvbridge_dvplus_percentages[DVBRIDGE_DVPLUS_PLACES] = {1, 5, 10, 25, 50, 75, 90, 95, 99};
/* the quantile of each place (the one at 99 made at 99.98 percent) */
static const double QUANTILES[DVBRIDGE_DVPLUS_PLACES] = {0.01, 0.05, 0.10, 0.25, 0.50, 0.75, 0.90, 0.95, 0.9998};

/* (measured, dvbridge_dvplus.h: of the steps tried, 32 in PQ with no step in codes moved what is sent least for what
 * it costs against the ideal; and 24 measured pictures between two changes within a scene, unless a value moves by more
 * than 64 in PQ, two fifths fewer changes for the same error) */
const struct dvbridge_dvplus_params dvbridge_dvplus_default_params = {
    .hysteresis = 0, .pq_step = 32, .lost = 48, .interval = 24, .big_step = 64};

/* (version 1: DistributionY100nit is a percentage, not a luminance; within a scene a move of it by more than DARK_STEP
 * points counts as a move, by more than DARK_BIG_STEP as one that may change what is sent at any time, as pq_step and
 * big_step do for a luminance; DistributionY99 is a luminance and moves by pq_step and big_step as the others.
 * Measured (2026-11-03) by replaying what goes out picture by picture, each picture's measurement taken one picture
 * late and the first of a scene waiting for its own, against each scene's ideal computed after the fact from every
 * pixel in float64: an open test film (18 192 pictures, the 100 scenes of its Dolby Vision metadata) and the base
 * layer of a profile 7 FEL stream (2878 pictures, 21 scenes). Mean |error| of DistributionY100nit in points and
 * changes of the packet within a scene per 1000 pictures, film / FEL:
 *   step 0: 1.694 / 4.135 at 38.98 / 26.75; step 1: 1.732 / 4.187 at 37.27 / 21.89; step 2: 1.740 / 4.288 at
 *   37.21 / 20.85; never: 1.745 / 4.293 at 37.21 / 20.85; every move sent, no interval: 1.639 / 3.903 at 68.72 / 64.28.
 * Step 2 adds no change of its own to what the other values already change, with a lower error than never: the
 * fewest changes, and the lowest error among those (an error within half a step of the InfoFrame of the best).
 * DARK_BIG_STEP makes no difference from 8 up on either stream (from 3 up on the second): 10 is kept for a scene
 * whose first pictures are unlike the rest. The error that remains is that of a scene not yet seen whole, which a
 * player that does not look ahead cannot have: 1.64 / 3.90 points with every move sent. For DistributionY99 the
 * shared steps are kept: 32 / 96 would change the packet 3.8 % less often on the film for 0.9 % more error, and nothing
 * on the second stream; not a clear gain.) */
#define DARK_STEP 2
#define DARK_BIG_STEP 10

#define RING 64

struct dvbridge_dvplus {
    struct dvbridge_dvplus_params params;
    double nits[65536]; /* cd/m2 of each 16-bit PQ code */
    int version;        /* of the metadata sent: 0 or 1 */
    /* the scene of now: what is measured of it, pooled */
    bool open;
    unsigned scene;
    uint64_t hist[DVBRIDGE_DVPLUS_BINS];
    uint64_t count;
    double sum;
    unsigned pictures;
    unsigned since_change; /* measured pictures of the scene since what is sent last changed */
    /* ... and of each picture measured, its luminance: the highest 99.99th percentile, and the sum of the percentages
     * at or below 100 cd/m2 of the pictures that had samples */
    unsigned y99;
    double dark_sum;
    unsigned dark_pictures;
    uint64_t scratch[DVBRIDGE_DVPLUS_BINS];
    /* the picture presented last */
    bool presented;
    double last_pts;
    struct dvbridge_dvplus_rpu last_rpu;
    bool last_send, last_refresh;
    struct dvbridge_dvplus_stats last_stats; /* what it went out with */
    /* what goes out */
    bool have;
    struct dvbridge_dvplus_stats sent;
    unsigned unmeasured; /* pictures presented since a measurement was taken */
    /* the pictures presented, to put their measurements in their scene */
    struct {
        double pts;
        unsigned scene;
        bool used;
    } ring[RING];
    unsigned ring_next;
    struct dvbridge_dvplus_counts counts;
};

double dvbridge_dvplus_nits(double pq)
{
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32,
                 c3 = 2392.0 / 4096 * 32;
    if (!(pq > 0))
        return 0;
    if (pq > 1)
        pq = 1;
    const double p = pow(pq, 1 / m2);
    const double n = p - c1 > 0 ? p - c1 : 0;
    return 10000 * pow(n / (c2 - c3 * p), 1 / m1);
}

unsigned dvbridge_dvplus_vsif_code(unsigned value)
{
    const unsigned v = (value / 10 + 8) >> 4;
    return v > 255 ? 255 : v;
}

static unsigned units(double nits)
{
    const double u = floor(nits * 10 + 0.5);
    return u < 0 ? 0 : u > 100000 ? 100000 : (unsigned)u;
}

/* the quantile q of a histogram of count samples, in PQ: the quantile function through the bins, within a bin its
 * samples taken as spread evenly over it in PQ */
static double quantile_pq(const uint64_t *hist, unsigned bins, uint64_t count, double q)
{
    const double target = q * (double)count;
    uint64_t below = 0;
    unsigned b = 0;
    for (; b < bins; ++b) {
        if (hist[b] && (double)(below + hist[b]) >= target)
            break;
        below += hist[b];
    }
    if (b == bins) { /* (only by rounding) the highest bin that has any */
        for (b = bins; b-- > 0 && !hist[b];)
            ;
        below = count - hist[b];
    }
    double frac = (target - (double)below) / (double)hist[b];
    frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
    return (b + frac) / bins;
}

void dvbridge_dvplus_stats_of(const uint64_t *hist, unsigned bins, uint64_t count, double sum,
                              struct dvbridge_dvplus_stats *stats)
{
    memset(stats, 0, sizeof(*stats));
    if (!hist || !bins || !count)
        return;
    stats->average = units(sum / (double)count);
    for (unsigned i = 0; i < DVBRIDGE_DVPLUS_PLACES; ++i) {
        if (!QUANTILES[i])
            continue;
        stats->percentiles[i] = units(dvbridge_dvplus_nits(quantile_pq(hist, bins, count, QUANTILES[i])));
    }
    unsigned top = bins;
    while (top-- > 0 && !hist[top])
        ;
    stats->maxrgb = units(dvbridge_dvplus_nits((top + 1.0) / bins));
}

struct dvbridge_dvplus *dvbridge_dvplus_create(const struct dvbridge_dvplus_params *params)
{
    struct dvbridge_dvplus *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->params = params ? *params : dvbridge_dvplus_default_params;
    m->version = 1;
    for (unsigned i = 0; i < 65536; ++i)
        m->nits[i] = dvbridge_dvplus_nits(i / 65535.0);
    return m;
}

void dvbridge_dvplus_set_version(struct dvbridge_dvplus *m, int version)
{
    if (m)
        m->version = version == 0 ? 0 : 1;
}

static void scene_clear(struct dvbridge_dvplus *m)
{
    m->count = 0;
    m->sum = 0;
    m->pictures = 0;
    memset(m->hist, 0, sizeof(m->hist));
    m->y99 = 0;
    m->dark_sum = 0;
    m->dark_pictures = 0;
}

void dvbridge_dvplus_destroy(struct dvbridge_dvplus *m)
{
    free(m);
}

void dvbridge_dvplus_reset(struct dvbridge_dvplus *m)
{
    if (!m)
        return;
    const struct dvbridge_dvplus_counts counts = m->counts;
    const struct dvbridge_dvplus_params params = m->params;
    /* (the table of cd/m2 stays as it is) */
    m->open = false;
    m->presented = false;
    m->have = false;
    m->unmeasured = 0;
    scene_clear(m);
    memset(m->ring, 0, sizeof(m->ring));
    m->ring_next = 0;
    m->counts = counts;
    m->params = params;
}

bool dvbridge_dvplus_rpu_of(const void *metadata, size_t size, struct dvbridge_dvplus_rpu *rpu)
{
    memset(rpu, 0, sizeof(*rpu));
    const AVDOVIMetadata *m = metadata;
    if (!m || size < sizeof(*m) || m->color_offset + sizeof(AVDOVIColorMetadata) > size ||
        m->num_ext_blocks < 0 || m->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS ||
        (m->num_ext_blocks && m->ext_block_offset + (size_t)m->num_ext_blocks * m->ext_block_size > size))
        return false;
    rpu->refresh = av_dovi_get_color(m)->scene_refresh_flag != 0;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level == 1) {
            rpu->level1 = true;
            rpu->min_pq = e->l1.min_pq;
            rpu->max_pq = e->l1.max_pq;
            rpu->avg_pq = e->l1.avg_pq;
            break;
        }
    }
    return true;
}

void dvbridge_dvplus_area(const void *metadata, size_t size, int width, int height, const float src[4],
                          const int dst[4], int area[4])
{
    for (int i = 0; i < 4; ++i)
        area[i] = dst[i];
    const AVDOVIMetadata *m = metadata;
    if (!m || size < sizeof(*m) || width < 1 || height < 1 || m->num_ext_blocks < 0 ||
        m->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS ||
        (m->num_ext_blocks && m->ext_block_offset + (size_t)m->num_ext_blocks * m->ext_block_size > size) ||
        !(src[2] > src[0]) || !(src[3] > src[1]) || dst[2] < 1 || dst[3] < 1)
        return;
    const AVDOVIDmData *l5 = NULL;
    for (int i = 0; i < m->num_ext_blocks && !l5; ++i)
        if (av_dovi_get_ext(m, i)->level == 5)
            l5 = av_dovi_get_ext(m, i);
    if (!l5)
        return;
    const double off[4] = {l5->l5.left_offset, l5->l5.right_offset, l5->l5.top_offset, l5->l5.bottom_offset};
    const bool fits = off[0] + off[1] < width && off[2] + off[3] < height;
    const bool raster = width == 3840 && height == 2160;
    const bool master = !raster && off[0] < 3840 && off[1] < 3840 - off[0] && off[2] < 2160 && off[3] < 2160 - off[2];
    if (!fits && !master)
        return;
    double v[4];
    const double s = fmin(3840.0 / width, 2160.0 / height);
    const double removed[2] = {fmax(0.0, 3840.0 - s * width), fmax(0.0, 2160.0 - s * height)};
    for (int i = 0; i < 4; ++i) {
        const double given = fits ? off[i] : 0;
        const double scaled = master ? fmax(0.0, off[i] - removed[i / 2]) / s : 0;
        v[i] = !master ? given : !fits ? scaled : fmin(given, scaled);
    }
    /* the film's samples, within those shown, at their place (inward: no pixel of a bar) */
    const double x0 = fmax(v[0], src[0]), x1 = fmin(width - v[1], src[2]);
    const double y0 = fmax(v[2], src[1]), y1 = fmin(height - v[3], src[3]);
    if (!(x1 > x0) || !(y1 > y0))
        return;
    const double sx = dst[2] / (src[2] - src[0]), sy = dst[3] / (src[3] - src[1]);
    const int ax0 = dst[0] + (int)ceil((x0 - (double)src[0]) * sx - 1e-6), ax1 = dst[0] + (int)floor((x1 - (double)src[0]) * sx + 1e-6);
    const int ay0 = dst[1] + (int)ceil((y0 - (double)src[1]) * sy - 1e-6), ay1 = dst[1] + (int)floor((y1 - (double)src[1]) * sy + 1e-6);
    if (ax1 - ax0 < 2 || ay1 - ay0 < 1)
        return;
    area[0] = ax0;
    area[1] = ay0;
    area[2] = ax1 - ax0;
    area[3] = ay1 - ay0;
}

void dvbridge_dvplus_picture_add(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_picture *picture,
                                 const uint16_t *codes, const uint16_t *luminance, size_t count)
{
    if (!m || !picture || !codes)
        return;
    if (!luminance)
        luminance = codes;
    double sum = 0;
    uint32_t dark = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint16_t c = codes[i], y = luminance[i];
        ++picture->hist[c >> 4];
        sum += m->nits[c];
        ++picture->luminance_hist[y >> 4];
        dark += m->nits[y] <= DVBRIDGE_DVPLUS_DARK_NITS;
    }
    picture->sum += sum;
    picture->count += (uint32_t)count;
    picture->dark += dark;
}

static bool same_scene(const struct dvbridge_dvplus_rpu *a, const struct dvbridge_dvplus_rpu *b)
{
    if (a->level1 != b->level1)
        return false;
    if (a->level1 && (a->min_pq != b->min_pq || a->max_pq != b->max_pq || a->avg_pq != b->avg_pq))
        return false;
    /* a refresh that the picture before did not have (one on every picture marks nothing) */
    return !(b->refresh && !a->refresh);
}

bool dvbridge_dvplus_present(struct dvbridge_dvplus *m, double pts, const struct dvbridge_dvplus_rpu *rpu,
                             struct dvbridge_dvplus_stats *stats, bool *refresh)
{
    if (refresh)
        *refresh = false;
    if (!m)
        return false;
    const struct dvbridge_dvplus_rpu none = {0};
    if (!rpu)
        rpu = &none;
    if (m->presented && pts == m->last_pts) {
        /* the picture shown again: what it went out with */
        if (m->last_send && stats)
            *stats = m->last_stats;
        if (refresh)
            *refresh = m->last_refresh;
        return m->last_send;
    }
    const bool back = m->presented && pts < m->last_pts;
    const bool cut = !m->open || back || !same_scene(&m->last_rpu, rpu);
    if (back)
        memset(m->ring, 0, sizeof(m->ring));
    if (cut) {
        ++m->scene;
        m->open = true;
        scene_clear(m);
        m->since_change = 0;
        ++m->counts.scenes;
    }
    m->ring[m->ring_next].pts = pts;
    m->ring[m->ring_next].scene = m->scene;
    m->ring[m->ring_next].used = true;
    m->ring_next = (m->ring_next + 1) % RING;
    m->presented = true;
    m->last_pts = pts;
    m->last_rpu = *rpu;
    m->last_refresh = cut;
    if (m->unmeasured < UINT32_MAX)
        ++m->unmeasured;
    /* (what was sent last describes the scene before until this one is measured: nothing is made up for it) */
    m->last_send = m->have && m->unmeasured <= m->params.lost;
    if (m->last_send) {
        ++m->counts.sent;
        m->last_stats = m->sent;
        if (stats)
            *stats = m->sent;
    } else
        ++m->counts.unsent;
    if (refresh)
        *refresh = cut;
    return m->last_send;
}

/* PQ of a value in 1/100000, in 12-bit codes */
static double pq_code(unsigned value)
{
    const double y = value / 1e5; /* of 10000 cd/m2 */
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32,
                 c3 = 2392.0 / 4096 * 32;
    const double p = pow(y, m1);
    return 4095 * pow((c1 + c2 * p) / (1 + c3 * p), m2);
}

/* whether a value moves: its code in the InfoFrame by more than step, and the value itself by more than pq_step in
 * PQ (12-bit codes; 0 for any move): a value that drifts around the edge of a code does not flip it back and forth */
static bool value_moves(unsigned a, unsigned b, unsigned step, unsigned pq_step)
{
    const int d = (int)dvbridge_dvplus_vsif_code(a) - (int)dvbridge_dvplus_vsif_code(b);
    if ((unsigned)abs(d) <= step)
        return false;
    return !pq_step || fabs(pq_code(a) - pq_code(b)) > pq_step;
}

/* whether what is sent moves; version 1: its places of 5 and 10 percent carry y99 and y100nit, not those percentiles
 * (dark_step: the move of y100nit, in points, that counts) */
static bool moves(const struct dvbridge_dvplus_stats *a, const struct dvbridge_dvplus_stats *b, unsigned step,
                  unsigned pq_step, int version, unsigned dark_step)
{
    if (value_moves(a->average, b->average, step, pq_step))
        return true;
    for (unsigned i = 0; i < DVBRIDGE_DVPLUS_PLACES; ++i) {
        if (version && (i == 1 || i == 2))
            continue;
        if (QUANTILES[i] && value_moves(a->percentiles[i], b->percentiles[i], step, pq_step))
            return true;
    }
    if (version)
        return value_moves(a->y99, b->y99, step, pq_step) ||
               (unsigned)abs((int)a->y100nit - (int)b->y100nit) > dark_step;
    return false;
}

bool dvbridge_dvplus_measured(struct dvbridge_dvplus *m, const struct dvbridge_dvplus_picture *picture)
{
    if (!m || !picture || !picture->count)
        return false;
    int at = -1;
    for (unsigned i = 0; i < RING; ++i) {
        /* (the newest one of that pts) */
        const unsigned j = (m->ring_next + RING - 1 - i) % RING;
        if (m->ring[j].used && m->ring[j].pts == picture->pts) {
            at = (int)j;
            break;
        }
    }
    if (at < 0 || m->ring[at].scene != m->scene || !m->open) {
        if (at >= 0)
            m->ring[at].used = false;
        ++m->counts.dropped;
        return false;
    }
    m->ring[at].used = false;
    for (unsigned b = 0; b < DVBRIDGE_DVPLUS_BINS; ++b)
        m->hist[b] += picture->hist[b];
    m->count += picture->count;
    m->sum += picture->sum;
    ++m->pictures;
    m->unmeasured = 0;
    ++m->counts.measured;
    /* the luminance of the picture: its 99.99th percentile (the highest of the scene's is DistributionY99), and the
     * percentage of its samples at or below 100 cd/m2 (their average over the scene's pictures is
     * DistributionY100nit); the same samples as maxRGB, so the same count */
    for (unsigned b = 0; b < DVBRIDGE_DVPLUS_BINS; ++b)
        m->scratch[b] = picture->luminance_hist[b];
    const unsigned y99 = units(
        dvbridge_dvplus_nits(quantile_pq(m->scratch, DVBRIDGE_DVPLUS_BINS, picture->count, DVBRIDGE_DVPLUS_Y99_QUANTILE)));
    m->y99 = y99 > m->y99 ? y99 : m->y99;
    m->dark_sum += 100.0 * (picture->dark < picture->count ? picture->dark : picture->count) / picture->count;
    ++m->dark_pictures;
    struct dvbridge_dvplus_stats made;
    dvbridge_dvplus_stats_of(m->hist, DVBRIDGE_DVPLUS_BINS, m->count, m->sum, &made);
    made.y99 = m->y99;
    made.y100nit = (unsigned)floor(m->dark_sum / m->dark_pictures + 0.5);
    ++m->since_change;
    if (m->pictures == 1 || !m->have) {
        /* the scene's own, from its first picture measured */
        m->sent = made;
        m->have = true;
        m->since_change = 0;
    } else if (moves(&made, &m->sent, m->params.hysteresis, m->params.pq_step, m->version, DARK_STEP) &&
               (m->since_change >= m->params.interval ||
                (m->params.big_step &&
                 moves(&made, &m->sent, m->params.hysteresis, m->params.big_step, m->version, DARK_BIG_STEP)))) {
        m->sent = made;
        m->since_change = 0;
        ++m->counts.changes;
    }
    return true;
}

void dvbridge_dvplus_metadata(const struct dvbridge_dvplus_stats *s, AVDynamicHDRPlus *out)
{
    dvbridge_dvplus_metadata_version(s, 1, out);
}

void dvbridge_dvplus_metadata_version(const struct dvbridge_dvplus_stats *s, int version, AVDynamicHDRPlus *out)
{
    memset(out, 0, sizeof(*out));
    out->itu_t_t35_country_code = 0xB5;
    out->application_version = version == 0 ? 0 : 1;
    out->num_windows = 1;
    out->targeted_system_display_maximum_luminance = (AVRational){0, 1};
    AVHDRPlusColorTransformParams *w = &out->params[0];
    for (int i = 0; i < 3; ++i)
        w->maxscl[i] = (AVRational){(int)s->maxrgb, 100000};
    w->average_maxrgb = (AVRational){(int)s->average, 100000};
    w->num_distribution_maxrgb_percentiles = DVBRIDGE_DVPLUS_PLACES;
    for (int i = 0; i < DVBRIDGE_DVPLUS_PLACES; ++i) {
        w->distribution_maxrgb[i].percentage = dvbridge_dvplus_percentages[i];
        w->distribution_maxrgb[i].percentile = (AVRational){(int)s->percentiles[i], 100000};
    }
    if (out->application_version == 1) {
        /* DistributionY99, a luminance in the units of the others; DistributionY100nit, a percentage, which the
         * InfoFrame carries as it is coded (MakeVsif()) */
        w->distribution_maxrgb[1].percentile = (AVRational){(int)s->y99, 100000};
        w->distribution_maxrgb[2].percentile = (AVRational){(int)(s->y100nit > 100 ? 100 : s->y100nit), 100000};
    }
    w->fraction_bright_pixels = (AVRational){0, 1000};
    w->tone_mapping_flag = 0;
    w->color_saturation_mapping_flag = 0;
}

bool dvbridge_dvplus_provisional(const struct dvbridge_dvplus_rpu *rpu, struct dvbridge_dvplus_stats *stats)
{
    if (stats)
        memset(stats, 0, sizeof(*stats));
    if (!rpu || !rpu->level1 || !stats)
        return false;
    double mn = rpu->min_pq / 4095.0, av = rpu->avg_pq / 4095.0, mx = rpu->max_pq / 4095.0;
    /* (a block out of order is put in order: the function never decreases) */
    av = av < mn ? mn : av;
    mx = mx < av ? av : mx;
#define DVPLUS_L1_Q(p) ((p) <= 0.5 ? mn + (av - mn) * (p) / 0.5 : av + (mx - av) * ((p)-0.5) / 0.5)
    double sum = 0;
    const int n = 4000;
    for (int i = 0; i < n; ++i)
        sum += dvbridge_dvplus_nits(DVPLUS_L1_Q((i + 0.5) / n));
    stats->average = units(sum / n);
    for (unsigned i = 0; i < DVBRIDGE_DVPLUS_PLACES; ++i)
        stats->percentiles[i] = units(dvbridge_dvplus_nits(DVPLUS_L1_Q(QUANTILES[i])));
    stats->maxrgb = units(dvbridge_dvplus_nits(mx));
    /* (that function taken as the luminance: the quantile of DistributionY99, and the share of it at or below 100
     * cd/m2, found on it as it never decreases) */
    stats->y99 = units(dvbridge_dvplus_nits(DVPLUS_L1_Q(DVBRIDGE_DVPLUS_Y99_QUANTILE)));
    unsigned dark = 0;
    for (int i = 0; i < n; ++i)
        dark += dvbridge_dvplus_nits(DVPLUS_L1_Q((i + 0.5) / n)) <= DVBRIDGE_DVPLUS_DARK_NITS;
    stats->y100nit = (unsigned)floor(100.0 * dark / n + 0.5);
#undef DVPLUS_L1_Q
    return true;
}

bool dvbridge_dvplus_present_again(struct dvbridge_dvplus *m, double pts, struct dvbridge_dvplus_stats *stats)
{
    if (!m || !m->presented || pts != m->last_pts || !m->have || m->unmeasured > m->params.lost)
        return false;
    if (!m->last_send) {
        ++m->counts.sent;
        if (m->counts.unsent)
            --m->counts.unsent;
    }
    m->last_send = true;
    m->last_stats = m->sent;
    if (stats)
        *stats = m->sent;
    return true;
}

int64_t dvbridge_dvplus_wait_budget(int64_t now, int64_t last_vblank, int64_t period, int64_t margin)
{
    if (period <= 0 || last_vblank <= 0 || now < last_vblank || now - last_vblank > 1000000000 || margin < 0)
        return 0;
    const int64_t next = last_vblank + ((now - last_vblank) / period + 1) * period;
    return next - margin - now;
}

bool dvbridge_dvplus_sent(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_stats *stats)
{
    if (!m || !m->have || m->unmeasured > m->params.lost)
        return false;
    if (stats)
        *stats = m->sent;
    return true;
}

void dvbridge_dvplus_get_counts(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_counts *counts)
{
    if (m && counts)
        *counts = m->counts;
}
