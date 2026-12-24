/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the rectangles of the tile mask of what is drawn over a picture (dvbridge_source.h,
 * dvbridge_source_tiles_poll()), for the composite of Kodi's GUI to draw its quad under glScissor.
 *
 * Why that is exact. The composite is one quad over the whole raster whose fragment shader samples
 * the GUI texture and discards a fragment whose sample has an alpha of 0. The tile mask marks every
 * tile of the raster where a sample can have an alpha above 0 (pass 7 of the source packer: the
 * texels around those of all its pixels, with a margin, in a tile of the GUI texture that holds
 * anything drawn). The same quad drawn once for each rectangle of marked tiles, under glScissor,
 * has the fragments of the whole quad inside the rectangles and none outside: the scissor test is
 * a per-fragment test after rasterisation that does not change what rasterisation produces or what
 * the fragment shader computes for a fragment (OpenGL ES 3.0.6, section 4.1.2, Scissor Test: a
 * fragment outside the scissor rectangle is discarded; the rasterisation of a primitive, section
 * 3.5, does not depend on it, so the window coordinates and the varyings of each fragment are those
 * of the draw without it). The bytes inside
 * the rectangles are the whole quad's, and outside them the whole quad writes nothing (it
 * discards).
 * Rectangles of tiles are disjoint, so no fragment is drawn twice (it would blend twice). */
#ifndef DVBRIDGE_TILES_H
#define DVBRIDGE_TILES_H
#include <stdbool.h>
#include <stdint.h>

#define DVBRIDGE_TILE_RECTS_MAX 24
/* the tiles of the raster of the source transport: DVBRIDGE_SOURCE_TILE x DVBRIDGE_SOURCE_TILE
   pixels, in
 * DVBRIDGE_SOURCE_TILE_COLUMNS columns and DVBRIDGE_SOURCE_TILE_ROWS rows (dvbridge_source.c checks
 * them) */
#define DVBRIDGE_SOURCE_TILE 16
#define DVBRIDGE_SOURCE_TILE_COLUMNS 240
#define DVBRIDGE_SOURCE_TILE_ROWS 135

/* in tiles */
struct dvbridge_tile_rect {
    unsigned x, y, w, h;
};

/* The marked tiles of mask (cols x rows, row 0 first, nonzero: marked) as rectangles whose tiles
 * are all marked and that hold every marked tile once: runs of marked tiles in a row, joined with
 * the run of the row below where both have the same columns. Returns the number of rectangles
 * (0: no tile is marked), or -1 where there are more than max (the whole quad is then drawn), or
 * where the marked tiles are more than percent of all of them (not worth it). */
static inline int dvbridge_tiles_merge(const uint8_t *mask, unsigned cols, unsigned rows,
                                       struct dvbridge_tile_rect *out, unsigned max,
                                       unsigned percent)
{
    if (!mask || !out || !cols || !rows || max > DVBRIDGE_TILE_RECTS_MAX)
        return -1;
    unsigned marked = 0;
    for (unsigned i = 0; i < cols * rows; ++i)
        marked += mask[i] != 0;
    if (!marked)
        return 0;
    if ((unsigned long)marked * 100ul > (unsigned long)cols * rows * percent)
        return -1;
    /* open[]: the rectangles whose last row is the row before */
    unsigned count = 0;
    unsigned open[DVBRIDGE_TILE_RECTS_MAX], opened = 0;
    for (unsigned y = 0; y < rows; ++y) {
        unsigned still[DVBRIDGE_TILE_RECTS_MAX], kept = 0;
        unsigned x = 0;
        while (x < cols) {
            if (!mask[y * cols + x]) {
                ++x;
                continue;
            }
            unsigned end = x;
            while (end < cols && mask[y * cols + end])
                ++end;
            int joined = -1;
            for (unsigned k = 0; k < opened; ++k) {
                const struct dvbridge_tile_rect *r = &out[open[k]];
                if (r->x == x && r->w == end - x && r->y + r->h == y) {
                    joined = (int)open[k];
                    break;
                }
            }
            if (joined >= 0) {
                ++out[joined].h;
                still[kept++] = (unsigned)joined;
            } else {
                if (count == max)
                    return -1;
                out[count].x = x;
                out[count].y = y;
                out[count].w = end - x;
                out[count].h = 1;
                still[kept++] = count++;
            }
            x = end;
        }
        opened = kept;
        for (unsigned k = 0; k < kept; ++k)
            open[k] = still[k];
    }
    return (int)count;
}

/* The scissor rectangle of a rectangle of tiles of tile x tile pixels (x, y, width, height in the
 * pixels of the target, as glScissor() takes them), within box where the quad is drawn under a
 * scissor rectangle of its own (Kodi's render system keeps the scissor test on, with the box of
 * what it draws: CRenderSystemGLES::SetScissors()); box NULL: the scissor test is off. The whole
 * quad under box draws the fragments inside box; the quad under each rectangle within box draws
 * those of the rectangles inside box, the same where the quad draws anything (see the top).
 * false: nothing of the rectangle is within box (not drawn). */
static inline bool dvbridge_tiles_scissor(const struct dvbridge_tile_rect *r, unsigned tile,
                                          const int box[4], int out[4])
{
    long long x0 = (long long)r->x * tile, y0 = (long long)r->y * tile;
    long long x1 = x0 + (long long)r->w * tile, y1 = y0 + (long long)r->h * tile;
    if (box) {
        const long long bx0 = box[0], by0 = box[1];
        const long long bx1 = bx0 + box[2], by1 = by0 + box[3];
        x0 = x0 > bx0 ? x0 : bx0;
        y0 = y0 > by0 ? y0 : by0;
        x1 = x1 < bx1 ? x1 : bx1;
        y1 = y1 < by1 ? y1 : by1;
    }
    if (x1 <= x0 || y1 <= y0 || x0 < -2147483647LL || y0 < -2147483647LL ||
        x1 - x0 > 2147483647LL || y1 - y0 > 2147483647LL)
        return false;
    out[0] = (int)x0;
    out[1] = (int)y0;
    out[2] = (int)(x1 - x0);
    out[3] = (int)(y1 - y0);
    return true;
}
/* Hades (pgs): the one rectangle that bounds the marked tiles of mask (cols x rows), for the
 * composite of the GUI over HDR10 and HLG (CWinSystemGbmGLESContext::CompositeGui()): where
 * dvbridge_tiles_merge() gives more rectangles than the composite takes (the words of the lines of a
 * subtitle, a tile or more apart, in rows of tiles that its letters fill unevenly), the rectangle
 * around them all draws the same bytes as the whole quad (the fragments of its unmarked tiles
 * discard, as they do in the whole quad), over the band of the subtitle instead of the whole raster.
 * Returns 1 (out set), 0 (no tile is marked), or -1 where the marked tiles are more than percent of
 * all of them (not worth it). */
static inline int dvbridge_tiles_bounds(const uint8_t *mask, unsigned cols, unsigned rows,
                                        struct dvbridge_tile_rect *out, unsigned percent)
{
    if (!mask || !out || !cols || !rows)
        return -1;
    unsigned marked = 0, x0 = cols, y0 = rows, x1 = 0, y1 = 0;
    for (unsigned y = 0; y < rows; ++y)
        for (unsigned x = 0; x < cols; ++x) {
            if (!mask[y * cols + x])
                continue;
            ++marked;
            if (x < x0)
                x0 = x;
            if (x + 1 > x1)
                x1 = x + 1;
            if (y < y0)
                y0 = y;
            y1 = y + 1;
        }
    if (!marked)
        return 0;
    if ((unsigned long)marked * 100ul > (unsigned long)cols * rows * percent)
        return -1;
    out->x = x0, out->y = y0, out->w = x1 - x0, out->h = y1 - y0;
    return 1;
}
#endif
