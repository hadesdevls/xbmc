/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_DVPLUS_GL_H
#define DVBRIDGE_DVPLUS_GL_H
/* Hades: the samples of maxRGB and luminance that Dolby Vision sent as HDR10+ measures (dvbridge_dvplus.h), taken on the GPU from
 * the picture that goes out (dvbridge_render_hdr10(): R'G'B' in PQ, within [0, 1], in a float texture), without
 * waiting for it: one pass writes the samples of a grid over the place of the picture into a small target, which is
 * read back into a buffer; the samples of a picture are taken when its fence has passed (dvbridge_dvplus_gl_collect()),
 * a frame or more later. Every sample is one pixel of the picture as it is (no mean, no filter): the samples are a
 * subset of its pixels, spread evenly over it. The GL state of the caller is kept. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the columns of the grid at most (an even number), and its rows in the proportion of the place: 960 x 540 of a
 * 3840x2160 picture, one pixel in 16 (measured on Cosmos Laundromat: the same error as every pixel) */
#define DVBRIDGE_DVPLUS_GL_COLUMNS 960

struct dvbridge_dvplus_gl;
/* (a GL ES 3 context current, as the bridge's) */
struct dvbridge_dvplus_gl *dvbridge_dvplus_gl_create(void);
void dvbridge_dvplus_gl_destroy(struct dvbridge_dvplus_gl *g);
/* What is in flight is dropped (a seek, a new stream) */
void dvbridge_dvplus_gl_reset(struct dvbridge_dvplus_gl *g);
/* Queues the samples of the picture of pts: the GL texture texture (width x height, a float RGBA one whose first row
 * is the top of the picture), within the place x, y, w, h (from its top left). false: not queued (every slot is in
 * flight, the place is not in the texture, or GL failed: the picture is not measured). */
bool dvbridge_dvplus_gl_submit(struct dvbridge_dvplus_gl *g, unsigned texture, int width, int height, int x, int y,
                               int w, int h, double pts);
/* Waits, for at most timeout ns, for the GPU to finish the samples of the picture of pts (queued and not taken):
 * true when they are finished (dvbridge_dvplus_gl_collect() then gives them), false when they are not by then, or
 * there are none of that picture. */
bool dvbridge_dvplus_gl_wait(struct dvbridge_dvplus_gl *g, double pts, uint64_t timeout);
/* The samples that the GPU has finished, in the order they were queued, each to done(): maxRGB of each in codes and
 * its luminance in luminance (BT.2020, of the linear R, G and B), PQ in 1/65535; one not finished stops it. Returns how
 * many are still in flight. */
unsigned dvbridge_dvplus_gl_collect(struct dvbridge_dvplus_gl *g,
                                    void (*done)(double pts, const uint16_t *codes, const uint16_t *luminance,
                                                 size_t count, void *context),
                                    void *context);
/* The grid of a place: columns and rows (for the tests) */
void dvbridge_dvplus_gl_grid(int w, int h, int *columns, int *rows);

#ifdef __cplusplus
}
#endif
#endif
