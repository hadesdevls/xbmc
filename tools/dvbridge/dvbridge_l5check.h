/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_L5CHECK_H
#define DVBRIDGE_L5CHECK_H
/* Hades: level 5 offsets that say bars where the picture has picture. Such a block (the RPU of another framing of the
 * film: an "open matte" encode with the RPU of the letterboxed one, a picture cropped on both axes from its master)
 * blanks rows of the picture in native output (dvbridge_dv_l5() in dvbridge_metadata.h says how). Whether it does is
 * measured on a few pictures, with the measurement of HDR10 measured as Dolby Vision (dvbridge_measure.h: per row of
 * 2x2 blocks, the brightest block in each of 16 bands of columns; per column of blocks, in each of 8 bands of rows).
 *
 * Which pictures (dvbridge_l5check_wanted()), and only while the offsets make bars inside the picture: one a second in
 * the first DVBRIDGE_L5CHECK_OPENING seconds of a value of the offsets, then one at a cut of the RPU (scene_refresh_flag)
 * at most every DVBRIDGE_L5CHECK_SCENE_STEP seconds, and one every DVBRIDGE_L5CHECK_STEADY_STEP seconds without one.
 * The other pictures are not measured and cost nothing on the GPU.
 *
 * What contradicts a band (dvbridge_l5_band_contradicted()): picture across it, not something in it. A row of the band
 * is of the picture when blocks above the black level of the measurement (DVBRIDGE_MEASURED_BLACK) are in at least 12
 * of its 16 bands of columns (three quarters of the width): a picture that the band cuts fills the width, a logo or a
 * line of subtitles burnt into the band does not, nor noise, which stays under the black level. The band is
 * contradicted when more than half of its rows are such rows (a line of subtitles is a few dozen rows of a band of
 * 276). The same by columns for the bands at the sides (6 of 8 bands of rows).
 *
 * The decision (dvbridge_l5check_result()) is of one value of the offsets, and lasts while it holds: a picture that
 * comes with other offsets starts a count of its own, and a decision ends with its value (the window gives the
 * offsets back). The offsets are left aside when at least DVBRIDGE_L5CHECK_MEASURED pictures were measured with them
 * (the opening second by second), at least DVBRIDGE_L5CHECK_NEEDED contradict them, the first and the last of those at
 * least DVBRIDGE_L5CHECK_SPAN seconds apart, and they are more than half of the measured ones. The count goes on at the
 * low rate after that, and the offsets are taken again when the contradicting pictures are half or fewer (opening
 * logos of 16:9 under the film's offsets: the film that follows outvotes them). Plain C, no GL: the caller measures. */
#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "dvbridge_measured.h"

#define DVBRIDGE_L5CHECK_OPENING 10.0
#define DVBRIDGE_L5CHECK_OPENING_STEP 1.0
#define DVBRIDGE_L5CHECK_SCENE_STEP 10.0
#define DVBRIDGE_L5CHECK_STEADY_STEP 30.0
#define DVBRIDGE_L5CHECK_MEASURED 10
#define DVBRIDGE_L5CHECK_NEEDED 3
#define DVBRIDGE_L5CHECK_SPAN 2.0
#define DVBRIDGE_L5CHECK_WIDE_BANDS 12     /* of DVBRIDGE_MEASURED_BANDS */
#define DVBRIDGE_L5CHECK_WIDE_ROW_BANDS 6  /* of DVBRIDGE_MEASURED_COLUMN_BANDS */
#define DVBRIDGE_L5CHECK_PENDING 8

/* Hades: whether a measured picture has picture across a band that its offsets make (bars: left, right, top, bottom, in
 * samples of the w x h picture; dvbridge_dv_picture_bars()). rows[4]: the rows (columns) of each band that are of the
 * picture, and of how many (in blocks), for the log; may be NULL. */
static inline bool dvbridge_l5_band_contradicted(const struct dvbridge_measured_raw *raw, const unsigned bars[4], int w,
                                                 int h, unsigned rows[8])
{
    if (!raw || !raw->rows || !raw->columns || !bars || w <= 0 || h <= 0)
        return false;
    const int bw = raw->blocks_w, bh = raw->blocks_h;
    /* the bands in blocks: left, right, top, bottom ([from, to)) */
    const int from[4] = {0, bw - (int)(bars[1] / 2), 0, bh - (int)(bars[3] / 2)};
    const int to[4] = {(int)(bars[0] / 2), bw, (int)(bars[2] / 2), bh};
    bool contradicted = false;
    for (int i = 0; i < 4; i++) {
        unsigned wide = 0, all = 0;
        if (bars[i] >= 8 && from[i] >= 0 && to[i] <= (i < 2 ? bw : bh) && from[i] < to[i]) {
            for (int k = from[i]; k < to[i]; k++, all++) {
                unsigned lit = 0;
                if (i >= 2) {
                    for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; b++)
                        lit += raw->rows[(k * DVBRIDGE_MEASURED_BANDS + b) * 4 + 3] > DVBRIDGE_MEASURED_BLACK;
                    wide += lit >= DVBRIDGE_L5CHECK_WIDE_BANDS;
                } else {
                    for (int b = 0; b < DVBRIDGE_MEASURED_COLUMN_BANDS; b++)
                        lit += raw->columns[k * DVBRIDGE_MEASURED_COLUMN_BANDS + b] > DVBRIDGE_MEASURED_BLACK;
                    wide += lit >= DVBRIDGE_L5CHECK_WIDE_ROW_BANDS;
                }
            }
            contradicted = contradicted || 2 * wide > all;
        }
        if (rows) {
            rows[2 * i] = wide;
            rows[2 * i + 1] = all;
        }
    }
    return contradicted;
}

struct dvbridge_l5check {
    unsigned video;      /* the video this is of (0: none yet) */
    unsigned offsets[4]; /* the value of the level 5 offsets counted now (as the RPU gives them) */
    bool started;        /* a picture with bars came with them: first is its time */
    double first, last;  /* the first picture of the value, and the last one given to the measurement (seconds) */
    bool any;            /* one was given */
    unsigned measured, contradicted;
    double contradicted_first, contradicted_last;
    bool decided;        /* the offsets of this value are left aside */
    /* what the last contradicting picture showed: its bars, and the rows (columns) of each band of the picture */
    unsigned last_bars[4], last_rows[8];
    int width, height;
    /* the pictures given to the measurement and not measured yet: their time (as given), offsets and bars */
    struct {
        bool used;
        double pts;
        unsigned offsets[4], bars[4];
        int w, h;
    } pending[DVBRIDGE_L5CHECK_PENDING];
};

/* Hades: the pictures from now on are of video: another one than before starts the check again (true) */
static inline bool dvbridge_l5check_video(struct dvbridge_l5check *c, unsigned video)
{
    if (c->video == video)
        return false;
    memset(c, 0, sizeof(*c));
    c->video = video;
    return true;
}

/* Hades: the picture comes with these level 5 offsets: another value than the one counted starts its own count (true
 * where a decision of the value before ends with it: the caller gives those offsets back) */
static inline bool dvbridge_l5check_value(struct dvbridge_l5check *c, const unsigned offsets[4])
{
    if (!memcmp(c->offsets, offsets, sizeof(c->offsets)))
        return false;
    const bool ended = c->decided;
    const unsigned video = c->video;
    memset(c, 0, sizeof(*c));
    c->video = video;
    memcpy(c->offsets, offsets, sizeof(c->offsets));
    return ended;
}

/* Hades: whether the picture at t (seconds of the video), a cut of its RPU where refresh, whose level 5 offsets (of the
 * value counted: dvbridge_l5check_value()) make bars inside it (bars: dvbridge_dv_picture_bars()), is given to the
 * measurement. A jump back (a seek) measures the next picture. */
static inline bool dvbridge_l5check_wanted(struct dvbridge_l5check *c, double t, bool refresh, const unsigned bars[4])
{
    if (!isfinite(t) || !bars || !(bars[0] || bars[1] || bars[2] || bars[3]))
        return false;
    if (!c->started) {
        c->started = true;
        c->first = t;
    }
    if (t < c->first)
        c->first = t;
    const double since = c->any && t >= c->last ? t - c->last : (double)INFINITY;
    if (t - c->first < DVBRIDGE_L5CHECK_OPENING)
        return since >= DVBRIDGE_L5CHECK_OPENING_STEP;
    return since >= (refresh ? DVBRIDGE_L5CHECK_SCENE_STEP : DVBRIDGE_L5CHECK_STEADY_STEP);
}

/* Hades: the picture at t, pts as the measurement gives it back, was given to the measurement */
static inline void dvbridge_l5check_submitted(struct dvbridge_l5check *c, double t, double pts, const unsigned bars[4],
                                              int w, int h)
{
    c->any = true;
    c->last = t;
    int slot = 0;
    for (int i = 0; i < DVBRIDGE_L5CHECK_PENDING; i++)
        if (!c->pending[i].used || c->pending[i].pts < c->pending[slot].pts) {
            slot = i;
            if (!c->pending[i].used)
                break;
        }
    c->pending[slot].used = true;
    c->pending[slot].pts = pts;
    memcpy(c->pending[slot].offsets, c->offsets, sizeof(c->offsets));
    memcpy(c->pending[slot].bars, bars, sizeof(c->pending[slot].bars));
    c->pending[slot].w = w;
    c->pending[slot].h = h;
}

/* Hades: what the measurement gave of the picture of pts (seconds of the video: t). 1: the offsets of the value are
 * left aside now; -1: they are taken again now; 0: nothing changes. A picture of another value is not counted. */
static inline int dvbridge_l5check_result(struct dvbridge_l5check *c, const struct dvbridge_measured_raw *raw,
                                          double pts, double t)
{
    int slot = -1;
    for (int i = 0; i < DVBRIDGE_L5CHECK_PENDING && slot < 0; i++)
        if (c->pending[i].used && c->pending[i].pts == pts)
            slot = i;
    if (slot < 0 || !raw)
        return 0;
    c->pending[slot].used = false;
    if (memcmp(c->pending[slot].offsets, c->offsets, sizeof(c->offsets)))
        return 0;
    c->measured++;
    unsigned rows[8];
    if (dvbridge_l5_band_contradicted(raw, c->pending[slot].bars, c->pending[slot].w, c->pending[slot].h, rows)) {
        if (!c->contradicted || t < c->contradicted_first)
            c->contradicted_first = t;
        if (!c->contradicted || t > c->contradicted_last)
            c->contradicted_last = t;
        c->contradicted++;
        memcpy(c->last_bars, c->pending[slot].bars, sizeof(c->last_bars));
        memcpy(c->last_rows, rows, sizeof(c->last_rows));
        c->width = c->pending[slot].w;
        c->height = c->pending[slot].h;
    }
    const bool now = c->measured >= DVBRIDGE_L5CHECK_MEASURED && c->contradicted >= DVBRIDGE_L5CHECK_NEEDED &&
                     c->contradicted_last - c->contradicted_first >= DVBRIDGE_L5CHECK_SPAN &&
                     2 * c->contradicted > c->measured;
    const int change = now == c->decided ? 0 : now ? 1 : -1;
    c->decided = now;
    return change;
}
#endif
