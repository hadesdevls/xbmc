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
 * logos of 16:9 under the film's offsets: the film that follows outvotes them). Plain C, no GL: the caller measures.
 *
 * Hades: the band between the two readings of the offsets (dvbridge_dv_margins() in dvbridge_metadata.h). Where a
 * picture is not 3840x2160 and its offsets fit it both as offsets of the picture (as ETSI GS CCM 001 counts them) and
 * as those of a 3840x2160 master that it was scaled or cropped from, the serializer takes the smaller margin of the two
 * on each side. The bars between the two (the band) are either bars (an RPU of the picture's own size: an HD stream
 * made with its own) or picture (an encode that kept the RPU of its master), and the metadata do not say which: the
 * pictures do. A picture whose rows (columns) of blocks next to the band, inside the larger reading, are of the picture
 * across it (as dvbridge_l5_band_contradicted() counts them) has the band black where it is bars (no block above the
 * black level of the measurement on any side that has one), and picture across it where it is picture (more than half
 * of its rows, on a side). A dark picture says neither. The row (column) of blocks at the edge of the larger reading is
 * left out of both, for a scaled edge that rings into the bar (dvbridge_l5_band_between()).
 *
 * The offsets of a video are read as offsets of its picture once DVBRIDGE_L5BAND_NEEDED pictures, the first and the last
 * at least DVBRIDGE_L5BAND_SPAN seconds apart, found the band black with picture next to it and none found picture across
 * it; one that finds picture across it takes that back for the rest of the video (fail-closed: the smaller reading
 * never takes picture out). What the offsets are counted in is the RPU's: the decision is of the video, for every value
 * of its offsets (a film whose scenes change shape changes its offsets, not their unit). Until it is made, a picture a
 * second is measured in the first DVBRIDGE_L5BAND_SEEK seconds of the video that have a band; while the offsets are
 * read so, a picture at each cut of the RPU at most every DVBRIDGE_L5BAND_WATCH_CUT seconds and one every
 * DVBRIDGE_L5BAND_WATCH_STEP seconds without one. Nothing is measured for it in a 3840x2160 picture, nor in one whose two
 * readings are one. */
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
#define DVBRIDGE_L5BAND_MIN 8 /* samples: a narrower band is not measured */
#define DVBRIDGE_L5BAND_NEEDED 4
#define DVBRIDGE_L5BAND_SPAN 3.0
#define DVBRIDGE_L5BAND_SEEK 60.0
#define DVBRIDGE_L5BAND_WATCH_CUT 1.0
#define DVBRIDGE_L5BAND_WATCH_STEP 5.0

/* Hades: how many bands of the measurement a row of blocks (rows) or a column of blocks is above the black level in */
static inline unsigned dvbridge_l5_lit(const struct dvbridge_measured_raw *raw, bool rows, int k)
{
    unsigned lit = 0;
    if (rows)
        for (int b = 0; b < DVBRIDGE_MEASURED_BANDS; b++)
            lit += raw->rows[(k * DVBRIDGE_MEASURED_BANDS + b) * 4 + 3] > DVBRIDGE_MEASURED_BLACK;
    else
        for (int b = 0; b < DVBRIDGE_MEASURED_COLUMN_BANDS; b++)
            lit += raw->columns[k * DVBRIDGE_MEASURED_COLUMN_BANDS + b] > DVBRIDGE_MEASURED_BLACK;
    return lit;
}

/* Hades: what a measured picture says of the band between the two readings of its level 5 offsets (smaller: the bars of
 * the reading that the serializer takes without a measurement; given: those of the offsets read as offsets of the
 * picture; left, right, top, bottom, in samples of the w x h picture): 1 it is bars, -1 it is picture, 0 the picture
 * does not tell (see the top of this file) */
static inline int dvbridge_l5_band_between(const struct dvbridge_measured_raw *raw, const unsigned smaller[4],
                                           const unsigned given[4], int w, int h)
{
    if (!raw || !raw->rows || !raw->columns || !smaller || !given || w <= 0 || h <= 0)
        return 0;
    bool any = false, black = true, lit = false;
    for (int i = 0; i < 4; i++) {
        if (given[i] < smaller[i] + DVBRIDGE_L5BAND_MIN)
            continue;
        const bool rows = i >= 2;
        const int size = rows ? h : w, blocks = rows ? raw->blocks_h : raw->blocks_w;
        const int s = (int)smaller[i], g = (int)given[i], other = (int)given[i ^ 1];
        /* the band in samples [from, to) and the picture next to it [nfrom, nto), as deep as the band, without the two
         * samples on either side of the edge of the larger reading */
        int from, to, nfrom, nto;
        if (i % 2 == 0) {
            from = s;
            to = g - 2;
            nfrom = g + 2;
            nto = g + 2 + (g - s);
            if (nto > size - other)
                nto = size - other;
        } else {
            from = size - g + 2;
            to = size - s;
            nto = size - g - 2;
            nfrom = nto - (g - s);
            if (nfrom < other)
                nfrom = other;
        }
        /* (the rows or columns of blocks wholly within them) */
        const int a = from < 0 ? 0 : (from + 1) / 2, b = to / 2 < blocks ? to / 2 : blocks;
        const int na = nfrom < 0 ? 0 : (nfrom + 1) / 2, nb = nto / 2 < blocks ? nto / 2 : blocks;
        const unsigned wide_at = rows ? DVBRIDGE_L5CHECK_WIDE_BANDS : DVBRIDGE_L5CHECK_WIDE_ROW_BANDS;
        unsigned wide = 0, dark = 0, all = 0, next_wide = 0, next_all = 0;
        for (int k = a; k < b; k++, all++) {
            const unsigned n = dvbridge_l5_lit(raw, rows, k);
            wide += n >= wide_at;
            dark += n == 0;
        }
        for (int k = na; k < nb; k++, next_all++)
            next_wide += dvbridge_l5_lit(raw, rows, k) >= wide_at;
        if (!all)
            continue;
        any = true;
        if (2 * wide > all)
            return -1;
        black = black && dark == all;
        lit = lit || (next_all && 2 * next_wide > next_all);
    }
    return any && black && lit ? 1 : 0;
}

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

/* Hades: the band between the two readings of the offsets, of a video (not of a value of its offsets: see the top of this
 * file). now: the picture given last has one (dvbridge_l5check_band()), of these bars; said: the caller told of the first
 * one; said_picture: ... and of the first picture that found picture across it; first: the time of the first picture
 * with one; bars and picture: the pictures that found it bars, and picture; bars_first and bars_last: the first and the
 * last of the former; decided: the offsets are read as offsets of the picture. at: the time of the last picture
 * counted, and its bars and size, for the log. */
struct dvbridge_l5band {
    bool now, said, said_picture, started;
    unsigned smaller[4], given[4];
    double first;
    unsigned bars, picture;
    double bars_first, bars_last;
    bool decided;
    double at;
    unsigned at_smaller[4], at_given[4];
    int at_w, at_h;
};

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
    /* the pictures given to the measurement and not measured yet: their time (as given), offsets and bars (Hades: and
     * the bars of the two readings, where they have a band between them) */
    struct {
        bool used;
        double pts;
        unsigned offsets[4], bars[4];
        int w, h;
        bool band;
        unsigned smaller[4], given[4];
    } pending[DVBRIDGE_L5CHECK_PENDING];
    /* Hades: the band between the two readings, of the video (struct dvbridge_l5band) */
    struct dvbridge_l5band band;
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
    /* (Hades: the band is of the video, and stays) */
    const struct dvbridge_l5band band = c->band;
    memset(c, 0, sizeof(*c));
    c->video = video;
    c->band = band;
    memcpy(c->offsets, offsets, sizeof(c->offsets));
    return ended;
}

/* Hades: the bars of the two readings of the offsets of the picture given now (left, right, top, bottom, in its samples:
 * smaller, the reading taken without a measurement; given, the offsets read as offsets of the picture), or NULL where
 * it has no level 5 block. It has a band where they differ by DVBRIDGE_L5BAND_MIN samples on a side. */
static inline void dvbridge_l5check_band(struct dvbridge_l5check *c, const unsigned smaller[4], const unsigned given[4])
{
    c->band.now = false;
    if (!smaller || !given)
        return;
    for (int i = 0; i < 4; i++)
        c->band.now = c->band.now || given[i] >= smaller[i] + DVBRIDGE_L5BAND_MIN;
    memcpy(c->band.smaller, smaller, sizeof(c->band.smaller));
    memcpy(c->band.given, given, sizeof(c->band.given));
}

/* Hades: whether the picture at t (seconds of the video), a cut of its RPU where refresh, is given to the measurement for
 * the band (the caller asks dvbridge_l5check_wanted() as well, and measures it for either); never once a picture found
 * picture across it */
static inline bool dvbridge_l5check_band_wanted(struct dvbridge_l5check *c, double t, bool refresh)
{
    if (!isfinite(t) || !c->band.now || c->band.picture)
        return false;
    if (!c->band.started) {
        c->band.started = true;
        c->band.first = t;
    }
    if (t < c->band.first)
        c->band.first = t;
    const double since = c->any && t >= c->last ? t - c->last : (double)INFINITY;
    if (c->band.decided)
        return since >= (refresh ? DVBRIDGE_L5BAND_WATCH_CUT : DVBRIDGE_L5BAND_WATCH_STEP);
    return t - c->band.first < DVBRIDGE_L5BAND_SEEK && since >= DVBRIDGE_L5CHECK_OPENING_STEP;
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
    /* (Hades: and the band of the picture, dvbridge_l5check_band()) */
    c->pending[slot].band = c->band.now;
    memcpy(c->pending[slot].smaller, c->band.smaller, sizeof(c->pending[slot].smaller));
    memcpy(c->pending[slot].given, c->band.given, sizeof(c->pending[slot].given));
}

/* Hades: what the measurement gave of the picture of pts (seconds of the video: t). 1: the offsets of the value are
 * left aside now; -1: they are taken again now; 0: nothing changes. A picture of another value is not counted.
 * Hades: band (may be NULL): 1, the offsets of the video are read as offsets of its picture now; -1, they are read as
 * before now; 0, no change. The band of a picture counts whatever value of the offsets it had. */
static inline int dvbridge_l5check_result(struct dvbridge_l5check *c, const struct dvbridge_measured_raw *raw,
                                          double pts, double t, int *band)
{
    if (band)
        *band = 0;
    int slot = -1;
    for (int i = 0; i < DVBRIDGE_L5CHECK_PENDING && slot < 0; i++)
        if (c->pending[i].used && c->pending[i].pts == pts)
            slot = i;
    if (slot < 0 || !raw)
        return 0;
    c->pending[slot].used = false;
    if (c->pending[slot].band && !c->band.picture) {
        struct dvbridge_l5band *b = &c->band;
        const int says = dvbridge_l5_band_between(raw, c->pending[slot].smaller, c->pending[slot].given,
                                                  c->pending[slot].w, c->pending[slot].h);
        if (says > 0) {
            if (!b->bars || t < b->bars_first)
                b->bars_first = t;
            if (!b->bars || t > b->bars_last)
                b->bars_last = t;
            b->bars++;
        } else if (says < 0)
            b->picture++;
        if (says) {
            b->at = t;
            memcpy(b->at_smaller, c->pending[slot].smaller, sizeof(b->at_smaller));
            memcpy(b->at_given, c->pending[slot].given, sizeof(b->at_given));
            b->at_w = c->pending[slot].w;
            b->at_h = c->pending[slot].h;
        }
        const bool now = !b->picture && b->bars >= DVBRIDGE_L5BAND_NEEDED &&
                         b->bars_last - b->bars_first >= DVBRIDGE_L5BAND_SPAN;
        if (band)
            *band = now == b->decided ? 0 : now ? 1 : -1;
        b->decided = now;
    }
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
