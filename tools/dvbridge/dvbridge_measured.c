/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_measured.h. */
#include "dvbridge_measured.h"

#include "dvbridge_hdr10plus.h"
#include "dvbridge_render.h"

#include <libavutil/dovi_meta.h>
#include <libavutil/mastering_display_metadata.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define KEPT 32 /* pictures given and not yet taken, at most */
#define GIVEN 8 /* cuts given whose picture has not gone into a scene yet, at most */

const struct dvbridge_measured_params dvbridge_measured_default_params = {
    .cut = 0.05f, .motion = 2.5f, .step = 0.7f, .avg_step = 24, .max_step = 16, .min_step = 4, .avg_window = 192,
    .avg_floor = DVBRIDGE_MEASURED_AVG_FLOOR,
};

struct scene {
    double max, min, sum;
    unsigned n;
    /* the averages of its last pictures (params avg_window), oldest at recent_at once it is full */
    float recent[DVBRIDGE_MEASURED_AVG_WINDOW_MAX];
    double recent_sum;
    unsigned recent_n, recent_at;
};

struct dvbridge_measured {
    struct dvbridge_measured_params p;
    struct dvbridge_measured_picture kept[KEPT];
    unsigned count;
    /* the active area of the stream: the union of the pictures' own; none until one has content */
    bool area_known;
    int area[4];
    int blocks_w, blocks_h;
    /* the last picture taken (or gone into the scene untaken) */
    bool started;
    float last_grid[DVBRIDGE_MEASURED_GRID];
    struct scene scene;
    struct dvbridge_measured_l1 sent;
    bool late_cut; /* a cut among pictures not taken: the next picture taken refreshes the scene */
    /* Hades: the times of the cuts given (dvbridge_measured_take_cut()) whose picture has not gone into a scene
     * yet, oldest first: each starts a scene at the first picture at or after its time that goes into one */
    double given[GIVEN];
    unsigned given_n;
    /* the grid differences of the last pictures (not of flashes), for the median that tells motion */
    float changes[12];
    unsigned changes_n, changes_at;
    /* Hades: the places of a picture by the code of their brightest, for params.leave_out */
    unsigned places[4096];
};

struct dvbridge_measured *dvbridge_measured_create(const struct dvbridge_measured_params *params)
{
    struct dvbridge_measured *m = calloc(1, sizeof(*m));
    if (m) {
        m->p = params ? *params : dvbridge_measured_default_params;
        if (m->p.avg_window > DVBRIDGE_MEASURED_AVG_WINDOW_MAX)
            m->p.avg_window = DVBRIDGE_MEASURED_AVG_WINDOW_MAX;
        if (!(m->p.leave_out > 0.0f))
            m->p.leave_out = 0.0f;
        else if (m->p.leave_out > DVBRIDGE_MEASURED_LEAVE_OUT_MAX)
            m->p.leave_out = DVBRIDGE_MEASURED_LEAVE_OUT_MAX;
    }
    return m;
}

void dvbridge_measured_destroy(struct dvbridge_measured *m)
{
    free(m);
}

void dvbridge_measured_reset(struct dvbridge_measured *m, bool keep_area)
{
    if (!m)
        return;
    const struct dvbridge_measured_params p = m->p;
    const bool known = m->area_known;
    int area[4], bw = m->blocks_w, bh = m->blocks_h;
    memcpy(area, m->area, sizeof(area));
    memset(m, 0, sizeof(*m));
    m->p = p;
    if (keep_area && known) {
        m->area_known = true;
        memcpy(m->area, area, sizeof(area));
        m->blocks_w = bw;
        m->blocks_h = bh;
    }
}

void dvbridge_measured_window(const struct dvbridge_measured *m, int blocks_w, int window[2])
{
    if (m && m->area_known && m->blocks_w == blocks_w) {
        window[0] = m->area[2];
        window[1] = m->area[3];
    } else {
        window[0] = 0;
        window[1] = blocks_w;
    }
}

bool dvbridge_measured_reduce(struct dvbridge_measured *m, const struct dvbridge_measured_raw *raw,
                              struct dvbridge_measured_picture *out)
{
    if (!m || !raw || !out || !raw->rows || !raw->columns || raw->blocks_w < DVBRIDGE_MEASURED_BANDS ||
        raw->blocks_h < DVBRIDGE_MEASURED_ROW_GROUPS || raw->window[0] < 0 || raw->window[1] > raw->blocks_w ||
        raw->window[0] >= raw->window[1])
        return false;
    const int bw = raw->blocks_w, bh = raw->blocks_h;
    memset(out, 0, sizeof(*out));
    out->pts = raw->pts;
    out->blocks_w = bw;
    out->blocks_h = bh;
    /* the picture's own active rows and columns */
    int y0 = -1, y1 = -1, x0 = -1, x1 = -1;
    for (int r = 0; r < bh; ++r) {
        float all = 0;
        for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; ++b)
            all = fmaxf(all, raw->rows[(r * DVBRIDGE_MEASURED_BANDS + b) * 4 + 3]);
        if (all > DVBRIDGE_MEASURED_BLACK) {
            if (y0 < 0)
                y0 = r;
            y1 = r + 1;
        }
    }
    for (int c = 0; c < bw; ++c) {
        float all = 0;
        for (int k = 0; k < DVBRIDGE_MEASURED_COLUMN_BANDS; ++k)
            all = fmaxf(all, raw->columns[c * DVBRIDGE_MEASURED_COLUMN_BANDS + k]);
        if (all > DVBRIDGE_MEASURED_BLACK) {
            if (x0 < 0)
                x0 = c;
            x1 = c + 1;
        }
    }
    out->content = y0 >= 0 && x0 >= 0;
    if (out->content) {
        out->active[0] = y0;
        out->active[1] = y1;
        out->active[2] = x0;
        out->active[3] = x1;
    }
    /* The area of the stream grows with the pictures whose black edges can be bars: as wide at the top as at the
     * bottom (and at the left as at the right), to within 4 blocks, around at least 40 % of the picture. A dark
     * picture with something bright in it says nothing of bars. (A new size starts it again.) */
    const bool bars = out->content && abs(y0 - (bh - y1)) <= 4 && abs(x0 - (bw - x1)) <= 4 &&
                      5 * (y1 - y0) >= 2 * bh && 5 * (x1 - x0) >= 2 * bw;
    if (m->area_known && (m->blocks_w != bw || m->blocks_h != bh))
        m->area_known = false;
    if (bars) {
        if (!m->area_known) {
            m->area_known = true;
            memcpy(m->area, out->active, sizeof(m->area));
            m->blocks_w = bw;
            m->blocks_h = bh;
        } else {
            m->area[0] = y0 < m->area[0] ? y0 : m->area[0];
            m->area[1] = y1 > m->area[1] ? y1 : m->area[1];
            m->area[2] = x0 < m->area[2] ? x0 : m->area[2];
            m->area[3] = x1 > m->area[3] ? x1 : m->area[3];
        }
    }
    /* level 1 over the rows of the area and the columns of the window */
    const int ry0 = m->area_known && m->blocks_h == bh ? m->area[0] : 0;
    const int ry1 = m->area_known && m->blocks_h == bh ? m->area[1] : bh;
    int per_band[DVBRIDGE_MEASURED_BANDS];
    for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; ++b) {
        const int c0 = b * bw / DVBRIDGE_MEASURED_BANDS, c1 = (b + 1) * bw / DVBRIDGE_MEASURED_BANDS;
        const int a = c0 > raw->window[0] ? c0 : raw->window[0];
        const int z = c1 < raw->window[1] ? c1 : raw->window[1];
        per_band[b] = z > a ? z - a : 0;
    }
    double sum = 0, grid_sum[DVBRIDGE_MEASURED_GRID] = {0};
    long count = 0, grid_count[DVBRIDGE_MEASURED_GRID] = {0};
    float mx = 0, mn = 2;
    for (int r = ry0; r < ry1; ++r) {
        const int gy = (r - ry0) * DVBRIDGE_MEASURED_ROW_GROUPS / (ry1 - ry0);
        for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; ++b) {
            if (!per_band[b])
                continue;
            const float *v = &raw->rows[(r * DVBRIDGE_MEASURED_BANDS + b) * 4];
            mx = fmaxf(mx, v[0]);
            mn = fminf(mn, v[2]);
            sum += (double)v[1];
            count += per_band[b];
            grid_sum[gy * DVBRIDGE_MEASURED_BANDS + b] += (double)v[1];
            grid_count[gy * DVBRIDGE_MEASURED_BANDS + b] += per_band[b];
        }
    }
    if (!count)
        return false;
    /* Hades: the brightest without the share of the brightest places that params.leave_out leaves out (the k
     * brightest of the n places of the rows and bands measured): the brightest of the others */
    if (m->p.leave_out > 0.0f) {
        memset(m->places, 0, sizeof(m->places));
        unsigned n = 0;
        for (int r = ry0; r < ry1; ++r)
            for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; ++b)
                if (per_band[b]) {
                    const float v = raw->rows[(r * DVBRIDGE_MEASURED_BANDS + b) * 4];
                    const float c = floorf(fminf(fmaxf(v, 0.0f), 1.0f) * 4095.0f + 0.5f);
                    m->places[(unsigned)c]++;
                    ++n;
                }
        const unsigned k = (unsigned)((double)n * (double)m->p.leave_out);
        unsigned above = 0;
        for (int c = 4095; c >= 0; --c) {
            above += m->places[c];
            if (above > k) {
                mx = fminf(mx, (float)c / 4095.0f);
                break;
            }
        }
    }
    out->max = mx;
    out->min = mn > 1 ? 0 : mn;
    out->avg = (float)(sum / count);
    for (int i = 0; i < DVBRIDGE_MEASURED_GRID; ++i)
        out->grid[i] = grid_count[i] ? (float)(grid_sum[i] / grid_count[i]) : 0;
    return true;
}

void dvbridge_measured_add(struct dvbridge_measured *m, const struct dvbridge_measured_picture *p)
{
    if (!m || !p || !isfinite(p->pts))
        return;
    unsigned i = 0;
    while (i < m->count && m->kept[i].pts < p->pts)
        ++i;
    if (i < m->count && m->kept[i].pts == p->pts) {
        m->kept[i] = *p;
        return;
    }
    if (m->count == KEPT) {
        /* (no room: the latest is given up; the pictures kept are those that are presented first) */
        if (i == KEPT)
            return;
        --m->count;
    }
    memmove(&m->kept[i + 1], &m->kept[i], (m->count - i) * sizeof(m->kept[0]));
    m->kept[i] = *p;
    ++m->count;
}

static float mad(const float *a, const float *b)
{
    double d = 0;
    for (int i = 0; i < DVBRIDGE_MEASURED_GRID; ++i)
        d += fabs((double)a[i] - (double)b[i]);
    return (float)(d / DVBRIDGE_MEASURED_GRID);
}

static unsigned code(double v)
{
    const double c = floor(v * 4095 + 0.5);
    return c < 0 ? 0 : c > 4095 ? 4095 : (unsigned)c;
}

/* level 1 of a scene, clamped as dovi_tool clamps a level 1 block for CM v2.9 (as dvbridge_hdr10plus.c);
 * Hades: the average to avg_floor (dovi_tool's 819 by default, dvbridge_measured_params) */
static void codes(const struct scene *s, unsigned avg_floor, unsigned out[3])
{
    const double mean = s->recent_n ? s->recent_sum / s->recent_n : s->n ? s->sum / s->n : 0;
    unsigned mn = code(s->min), mx = code(s->max), avg = code(mean);
    mn = mn > 12 ? 12 : mn;
    mx = mx < 2081 ? 2081 : mx;
    avg = avg < avg_floor ? avg_floor : avg;
    if (avg > mx - 1)
        avg = mx - 1;
    out[0] = mn;
    out[1] = mx;
    out[2] = avg;
}

static void scene_add(struct scene *s, const struct dvbridge_measured_picture *p, unsigned window)
{
    if (!p->content)
        return; /* (a black picture: nothing to measure; the scene keeps what it had) */
    if (!s->n || (double)p->max > s->max)
        s->max = p->max;
    if (!s->n || (double)p->min < s->min)
        s->min = p->min;
    s->sum += (double)p->avg;
    ++s->n;
    if (window) {
        if (s->recent_n == window) {
            s->recent_sum -= (double)s->recent[s->recent_at];
            s->recent[s->recent_at] = p->avg;
            s->recent_at = (s->recent_at + 1) % window;
        } else
            s->recent[s->recent_n++] = p->avg;
        s->recent_sum += (double)p->avg;
    }
}

static float median(const float *v, unsigned n)
{
    float s[12];
    memcpy(s, v, n * sizeof(*s));
    for (unsigned i = 1; i < n; ++i)
        for (unsigned j = i; j > 0 && s[j - 1] > s[j]; --j) {
            const float x = s[j];
            s[j] = s[j - 1];
            s[j - 1] = x;
        }
    return n ? (n & 1 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2) : 0;
}

/* whether p, which differs by d from the picture before it (grid before), starts a scene; next: the picture after it
 * where it is measured. *flash: no, it is one picture unlike those around it. */
static bool is_cut(const struct dvbridge_measured *m, const float *before, const struct dvbridge_measured_picture *p,
                   const struct dvbridge_measured_picture *next, float d, bool *flash)
{
    *flash = false;
    if (d <= m->p.cut || (m->changes_n && d <= m->p.motion * median(m->changes, m->changes_n)))
        return false;
    if (next) {
        if (mad(next->grid, before) <= m->p.cut) {
            *flash = true;
            return false;
        }
        if (mad(next->grid, p->grid) >= m->p.step * d)
            return false;
    }
    return true;
}

/* the picture at kept[i] (the oldest) goes into the scene: a cut, or not; returns whether it starts one */
static bool step(struct dvbridge_measured *m, unsigned i)
{
    const struct dvbridge_measured_picture *p = &m->kept[i];
    const struct dvbridge_measured_picture *next = i + 1 < m->count ? &m->kept[i + 1] : NULL;
    /* (a cut given by the caller, for this picture or for one before it that never went into a scene: the
     * picture before may be of long ago, so its difference is no motion. A picture before the time of a cut
     * given, measured late, goes in without it.) */
    bool given = false;
    while (m->given_n && m->given[0] <= p->pts + 1e-6 * fabs(p->pts) + 1e-9) {
        given = true;
        --m->given_n;
        memmove(&m->given[0], &m->given[1], m->given_n * sizeof(m->given[0]));
    }
    bool cut = !m->started || given, flash = false;
    float d = 0;
    if (!cut) {
        d = mad(p->grid, m->last_grid);
        cut = is_cut(m, m->last_grid, p, next, d, &flash);
    }
    if (cut)
        memset(&m->scene, 0, sizeof(m->scene));
    scene_add(&m->scene, p, m->p.avg_window);
    if (m->scene.n) {
        unsigned shown[3];
        codes(&m->scene, m->p.avg_floor, shown);
        m->sent.shown_max_pq = shown[1];
    } else
        m->sent.shown_max_pq = 0;
    struct scene own = {0};
    unsigned alone[3] = {0};
    scene_add(&own, p, m->p.avg_window);
    if (own.n)
        codes(&own, m->p.avg_floor, alone);
    m->sent.own_max_pq = alone[1];
    /* what the scene is known to be: so far, and the pictures measured after this one that are of it */
    struct scene known = m->scene;
    const float *before = flash ? m->last_grid : p->grid;
    /* (Hades: and the brightest of the scene up to each of those, nearest first) */
    m->sent.ahead_n = 0;
    m->sent.ahead_cut = false;
    for (unsigned j = i + 1; j < m->count; ++j) {
        bool other;
        if (is_cut(m, before, &m->kept[j], j + 1 < m->count ? &m->kept[j + 1] : NULL,
                   mad(m->kept[j].grid, before), &other)) {
            m->sent.ahead_cut = true;
            break;
        }
        scene_add(&known, &m->kept[j], m->p.avg_window);
        if (known.n && m->sent.ahead_n < DVBRIDGE_MEASURED_AHEAD_MAX) {
            unsigned c[3];
            codes(&known, m->p.avg_floor, c);
            m->sent.ahead_max_pq[m->sent.ahead_n++] = c[1];
        }
        if (!other)
            before = m->kept[j].grid;
    }
    if (known.n) {
        unsigned c[3];
        codes(&known, m->p.avg_floor, c);
        if (cut || !m->sent.measured) {
            m->sent.min_pq = c[0];
            m->sent.max_pq = c[1];
            m->sent.avg_pq = c[2];
        } else {
            if (c[1] > m->sent.max_pq + m->p.max_step)
                m->sent.max_pq = c[1];
            if (c[0] + m->p.min_step < m->sent.min_pq)
                m->sent.min_pq = c[0];
            if (c[2] > m->sent.avg_pq + m->p.avg_step || c[2] + m->p.avg_step < m->sent.avg_pq)
                m->sent.avg_pq = c[2];
            if (m->sent.avg_pq > m->sent.max_pq - 1)
                m->sent.avg_pq = m->sent.max_pq - 1;
        }
        m->sent.measured = true;
    }
    if (m->area_known) {
        m->sent.area[0] = (unsigned)m->area[2] * 2;
        m->sent.area[1] = (unsigned)(m->blocks_w - m->area[3]) * 2;
        m->sent.area[2] = (unsigned)m->area[0] * 2;
        m->sent.area[3] = (unsigned)(m->blocks_h - m->area[1]) * 2;
    }
    if (!flash) {
        memcpy(m->last_grid, p->grid, sizeof(m->last_grid));
        if (m->started && !given) {
            m->changes[m->changes_at] = d;
            m->changes_at = (m->changes_at + 1) % 12;
            if (m->changes_n < 12)
                ++m->changes_n;
        }
    }
    m->started = true;
    memmove(&m->kept[0], &m->kept[1], (m->count - 1) * sizeof(m->kept[0]));
    --m->count;
    return cut;
}

bool dvbridge_measured_take(struct dvbridge_measured *m, double pts, struct dvbridge_measured_l1 *l1)
{
    if (!m || !l1)
        return false;
    /* (pictures given before it and not presented, or measured after their presentation: into the scene as they
     * were; a cut among them is signalled now, on the first picture presented after it) */
    while (m->count && m->kept[0].pts < pts - 1e-6 * fabs(pts) - 1e-9)
        m->late_cut = step(m, 0) || m->late_cut;
    bool found = m->count && fabs(m->kept[0].pts - pts) <= 1e-6 * fabs(pts) + 1e-9;
    bool cut = false;
    if (found)
        cut = step(m, 0);
    *l1 = m->sent;
    /* (Hades: what is ahead is told of a picture that was measured: else it is of another one) */
    if (!found) {
        l1->ahead_n = 0;
        l1->ahead_cut = false;
        l1->own_max_pq = 0;
    }
    l1->refresh = m->sent.measured && (cut || m->late_cut);
    if (m->sent.measured)
        m->late_cut = false;
    return found && m->sent.measured;
}

bool dvbridge_measured_take_cut(struct dvbridge_measured *m, double pts, struct dvbridge_measured_l1 *l1)
{
    if (!m || !l1)
        return false;
    /* (Hades: kept with its time, so that a picture before it that is measured late goes into the scene before;
     * a time that is not finite: the next picture that goes into a scene. With more cuts waiting than are kept,
     * the measurement is far behind: the oldest goes.) */
    const double at = isfinite(pts) ? pts : -(double)INFINITY;
    unsigned i = 0;
    while (i < m->given_n && m->given[i] < at)
        ++i;
    if (i == m->given_n || m->given[i] != at) {
        if (m->given_n == GIVEN) {
            memmove(&m->given[0], &m->given[1], (GIVEN - 1) * sizeof(m->given[0]));
            --m->given_n;
            if (i)
                --i;
        }
        memmove(&m->given[i + 1], &m->given[i], (m->given_n - i) * sizeof(m->given[0]));
        m->given[i] = at;
        ++m->given_n;
    }
    /* (the pictures before it go into the scene before, without the cut: dvbridge_measured_take()) */
    return dvbridge_measured_take(m, pts, l1);
}

static double pq(double nits)
{
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128;
    const double c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    const double y = pow(nits < 0 ? 0 : nits > 10000 ? 1 : nits / 10000, m1);
    return pow((c1 + c2 * y) / (1 + c3 * y), m2);
}

struct AVDOVIMetadata *dvbridge_measured_placeholder(const struct AVMasteringDisplayMetadata *mastering,
                                                     const struct AVContentLightMetadata *light, size_t *size)
{
    if (!mastering || !mastering->has_luminance || mastering->max_luminance.den <= 0)
        return NULL;
    const double peak = light && light->MaxCLL ? light->MaxCLL : av_q2d(mastering->max_luminance);
    struct scene s = {.max = pq(peak), .min = 0, .sum = light && light->MaxFALL ? pq(light->MaxFALL) : 0, .n = 1};
    unsigned c[3];
    codes(&s, DVBRIDGE_MEASURED_AVG_FLOOR, c); /* (static metadata, before anything is measured) */
    return dvbridge_profile81_metadata(c[0], c[1], c[2], NULL, mastering, light, false, size);
}

struct AVDOVIMetadata *dvbridge_measured_placeholder_hlg(size_t *size)
{
    AVMasteringDisplayMetadata mastering = {0};
    mastering.has_luminance = 1;
    mastering.max_luminance = (AVRational){(int)DVBRIDGE_HLG_NOMINAL_PEAK, 1};
    mastering.min_luminance = (AVRational){0, 1};
    return dvbridge_measured_placeholder(&mastering, NULL, size);
}

bool dvbridge_measured_apply(struct AVDOVIMetadata *m, size_t size, const struct dvbridge_measured_l1 *l1)
{
    if (!m || !l1 || size < sizeof(*m) || m->num_ext_blocks < 0 || m->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS ||
        m->ext_block_offset + (size_t)AV_DOVI_MAX_EXT_BLOCKS * m->ext_block_size > size || l1->min_pq > l1->max_pq ||
        l1->max_pq > 4095 || l1->avg_pq > 4095)
        return false;
    AVDOVIDmData *level1 = NULL, *level5 = NULL;
    for (int i = 0; i < m->num_ext_blocks; ++i) {
        AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level == 1 && !level1)
            level1 = e;
        else if (e->level == 5 && !level5)
            level5 = e;
    }
    if (!level1)
        return false;
    if (!level5) {
        if (m->num_ext_blocks == AV_DOVI_MAX_EXT_BLOCKS)
            return false;
        level5 = av_dovi_get_ext(m, m->num_ext_blocks++);
        memset(level5, 0, sizeof(*level5));
        level5->level = 5;
    }
    level1->l1.min_pq = (uint16_t)l1->min_pq;
    level1->l1.max_pq = (uint16_t)l1->max_pq;
    level1->l1.avg_pq = (uint16_t)l1->avg_pq;
    level5->l5.left_offset = (uint16_t)l1->area[0];
    level5->l5.right_offset = (uint16_t)l1->area[1];
    level5->l5.top_offset = (uint16_t)l1->area[2];
    level5->l5.bottom_offset = (uint16_t)l1->area[3];
    av_dovi_get_color(m)->scene_refresh_flag = l1->refresh;
    return true;
}

bool dvbridge_measured_apply_level1(struct AVDOVIMetadata *m, size_t size, const struct dvbridge_measured_l1 *l1)
{
    if (!m || !l1 || size < sizeof(*m) || m->num_ext_blocks < 0 || m->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS ||
        (m->num_ext_blocks && m->ext_block_offset + (size_t)m->num_ext_blocks * m->ext_block_size > size) ||
        m->color_offset + sizeof(AVDOVIColorMetadata) > size || l1->min_pq > l1->max_pq || l1->max_pq > 4095 ||
        l1->avg_pq > 4095)
        return false;
    AVDOVIDmData *level1 = NULL;
    for (int i = 0; i < m->num_ext_blocks && !level1; ++i)
        if (av_dovi_get_ext(m, i)->level == 1)
            level1 = av_dovi_get_ext(m, i);
    if (!level1)
        return false;
    level1->l1.min_pq = (uint16_t)l1->min_pq;
    level1->l1.max_pq = (uint16_t)l1->max_pq;
    level1->l1.avg_pq = (uint16_t)l1->avg_pq;
    av_dovi_get_color(m)->scene_refresh_flag = l1->refresh;
    return true;
}
