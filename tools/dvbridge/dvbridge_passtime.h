/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the GPU time of each pass that draws the frames of native Dolby Vision output, gathered over
 * a window (dvbridge_render_time_passes(), dvbridge_render_take_pass_times()). Two kinds of timing
 * come in:
 *  - libplacebo's: a pass of a render keeps the times of its last 256 runs that have come back from
 *    the GPU, oldest first, with the count of all the times taken (pl_dispatch_info.samples,
 *    num_samples, num_total, libplacebo-9944), and hands them over after each run
 *    (pl_render_params.info_callback): the new ones are the last of the list, as many as the count
 *    grew;
 *  - the bridge's own passes (the rows of 4:2:2, the packing), one time each as it comes back.
 * Nothing here calls the GL: it is the arithmetic over what the timers gave, which a test runs on
 * the host. */
#ifndef DVBRIDGE_PASSTIME_H
#define DVBRIDGE_PASSTIME_H

#include <stdint.h>
#include <string.h>

#define DVBRIDGE_PASS_NAME 64
#define DVBRIDGE_PASSTIME_ENTRIES 64
/* a pass of either kind that had no time for this many windows in a row is forgotten (a picture
 * format, a level or a transport of an earlier video): its place serves a new one */
#define DVBRIDGE_PASSTIME_IDLE 3

/* what a pass took in a window: its name (libplacebo's description of the pass, or the bridge's),
 * how many times came back, their sum and the longest */
struct dvbridge_pass_time {
    char name[DVBRIDGE_PASS_NAME];
    unsigned count;
    double sum_ms, max_ms;
};

struct dvbridge_passtime_entry {
    uint64_t key;      /* libplacebo's signature of the pass, or the bridge's own key */
    struct dvbridge_pass_time t;
    uint64_t total;    /* the count of libplacebo's times at the last call */
    int known;         /* total holds a count */
    unsigned idle;     /* windows in a row without a time */
};

struct dvbridge_passtime {
    struct dvbridge_passtime_entry e[DVBRIDGE_PASSTIME_ENTRIES];
    unsigned n;
    unsigned unplaced; /* times of passes that found no place (more than ENTRIES at once) */
};

static inline void dvbridge_passtime_name(char *to, const char *name)
{
    strncpy(to, name ? name : "(no name)", DVBRIDGE_PASS_NAME - 1);
    to[DVBRIDGE_PASS_NAME - 1] = 0;
}

static inline struct dvbridge_passtime_entry *dvbridge_passtime_find(struct dvbridge_passtime *t,
                                                                     uint64_t key, const char *name)
{
    for (unsigned i = 0; i < t->n; i++)
        if (t->e[i].key == key)
            return &t->e[i];
    if (t->n >= DVBRIDGE_PASSTIME_ENTRIES)
        return NULL;
    struct dvbridge_passtime_entry *e = &t->e[t->n++];
    memset(e, 0, sizeof(*e));
    e->key = key;
    dvbridge_passtime_name(e->t.name, name);
    return e;
}

static inline void dvbridge_passtime_put(struct dvbridge_passtime_entry *e, uint64_t ns)
{
    const double ms = (double)ns / 1e6;
    e->t.count++;
    e->t.sum_ms += ms;
    if (ms > e->t.max_ms)
        e->t.max_ms = ms;
    e->idle = 0;
}

/* one time of a pass of the bridge's own */
static inline void dvbridge_passtime_add(struct dvbridge_passtime *t, uint64_t key, const char *name,
                                         uint64_t ns)
{
    struct dvbridge_passtime_entry *e = dvbridge_passtime_find(t, key, name);
    if (!e) {
        t->unplaced++;
        return;
    }
    dvbridge_passtime_put(e, ns);
}

/* the list of a pass of libplacebo after one of its runs: samples[0 .. num) oldest first, and the
 * count of all its times (total). The new ones are the last total - (the count at the last call)
 * of the list; the list holds at most its own length of them. A pass seen for the first time is
 * new (its first run has at most the few times of the runs that its timer can have in flight,
 * DVBRIDGE_PASSTIME_FIRST): those are taken. One with more had its place given to another
 * (dvbridge_passtime_take()): its list is of earlier windows, and only its count is taken. */
#define DVBRIDGE_PASSTIME_FIRST 8
static inline void dvbridge_passtime_ring(struct dvbridge_passtime *t, uint64_t key, const char *name,
                                          const uint64_t *samples, int num, uint64_t total)
{
    if (num < 0)
        return;
    struct dvbridge_passtime_entry *e = dvbridge_passtime_find(t, key, name);
    if (!e) {
        t->unplaced++;
        return;
    }
    uint64_t fresh = e->known ? (total >= e->total ? total - e->total : 0)
                              : (total <= DVBRIDGE_PASSTIME_FIRST ? total : 0);
    if (fresh > (uint64_t)num)
        fresh = (uint64_t)num;
    for (int i = num - (int)fresh; i < num; i++)
        dvbridge_passtime_put(e, samples[i]);
    e->total = total;
    e->known = 1;
}

/* the passes of the window, merged by name (passes of one kind in several variants), the most time
 * first; up to max of them in out. The window starts again; passes idle for long are forgotten.
 * Returns how many there are in all. */
static inline unsigned dvbridge_passtime_take(struct dvbridge_passtime *t, struct dvbridge_pass_time *out,
                                              unsigned max)
{
    struct dvbridge_pass_time merged[DVBRIDGE_PASSTIME_ENTRIES];
    unsigned m = 0;
    for (unsigned i = 0; i < t->n; i++) {
        const struct dvbridge_pass_time *p = &t->e[i].t;
        if (!p->count)
            continue;
        unsigned j = 0;
        while (j < m && strcmp(merged[j].name, p->name))
            j++;
        if (j == m)
            merged[m++] = *p;
        else {
            merged[j].count += p->count;
            merged[j].sum_ms += p->sum_ms;
            if (p->max_ms > merged[j].max_ms)
                merged[j].max_ms = p->max_ms;
        }
    }
    /* the most time first (insertion sort: a few dozen at most) */
    for (unsigned i = 1; i < m; i++) {
        struct dvbridge_pass_time v = merged[i];
        unsigned j = i;
        while (j > 0 && merged[j - 1].sum_ms < v.sum_ms) {
            merged[j] = merged[j - 1];
            j--;
        }
        merged[j] = v;
    }
    for (unsigned i = 0; i < m && i < max && out; i++)
        out[i] = merged[i];
    /* the next window: counts kept (libplacebo's), sums and times dropped; where the places are
     * running out, the passes idle for long are forgotten */
    const int crowded = t->n > DVBRIDGE_PASSTIME_ENTRIES * 3 / 4;
    unsigned kept = 0;
    for (unsigned i = 0; i < t->n; i++) {
        struct dvbridge_passtime_entry e = t->e[i];
        if (!e.t.count && ++e.idle >= DVBRIDGE_PASSTIME_IDLE && crowded)
            continue;
        if (e.t.count)
            e.idle = 0;
        e.t.count = 0;
        e.t.sum_ms = e.t.max_ms = 0;
        t->e[kept++] = e;
    }
    t->n = kept;
    t->unplaced = 0;
    return m;
}

/* the times of the window are not to be trusted (GL_GPU_DISJOINT_EXT: the GPU lost the time between
 * them): dropped; the counts stay, so that what comes after is told apart as before */
static inline void dvbridge_passtime_drop(struct dvbridge_passtime *t)
{
    for (unsigned i = 0; i < t->n; i++) {
        t->e[i].t.count = 0;
        t->e[i].t.sum_ms = t->e[i].t.max_ms = 0;
    }
}

#endif
