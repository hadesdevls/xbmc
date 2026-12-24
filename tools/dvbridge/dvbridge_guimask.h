/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the tile mask of a GUI texture, made from the texture itself, for the composite of Kodi's
   GUI
 * over HDR10 or HLG video (where no packer of the source transport makes the tiles of pass 7:
 * dvbridge_source_tiles_request()).
 *
 * A tile of 16 x 16 texels is marked where a texel of it, or of one of the eight tiles around it,
 * has an
 * alpha above 0. The composite of the GUI draws a fragment only where the bilinear sample of the
 * texture
 * at the centre of its pixel has an alpha above 0; with the texture and the window of one size the
 * sample
 * of a pixel takes the texels around its own, so a pixel can be drawn only in a tile with such a
 * texel
 * within a tile: the mask holds every tile where the composite can draw (dvbridge_tiles.h says why
 * that
 * makes the quad under glScissor rectangles of it the same bytes).
 *
 * The cost is two small draws of the GUI texture (4 x 4 texels for each fragment of a quarter of
 * its
 * size, then of that) and the read-back of the result (60 x 34 .. 240 x 135 bytes), once for a
 * content of
 * the texture. The read is not waited for: a fence. All calls on the GL context of the texture,
 * GLES 3. */
#ifndef DVBRIDGE_GUIMASK_H
#define DVBRIDGE_GUIMASK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct dvbridge_guimask;

/* NULL where the programs cannot be made (not a GLES 3 context) */
struct dvbridge_guimask *dvbridge_guimask_create(void);
void dvbridge_guimask_destroy(struct dvbridge_guimask *mask);
/* The most tiles a mask has (a texture of up to 8192 x 4608 texels) */
#define DVBRIDGE_GUIMASK_TILES_MAX (512u * 288u)
/* Asks for the mask of the texture gui (width x height texels, 16 to 8192 by 16 to 4608), tagged
   serial.
 * false where it cannot be asked for (the size, a request still waiting, GL errors). */
bool dvbridge_guimask_request(struct dvbridge_guimask *mask, unsigned gui, int width, int height,
                              unsigned serial);
/* 1: it is back: tiles holds columns x rows bytes (0 or 1, row 0 the first row of the texture),
   with the
 * tiles around those with something drawn already marked, and the serial of its request; 0: not
 * back yet;
 * -1: nothing waits, or the request was lost. tiles: DVBRIDGE_GUIMASK_TILES_MAX bytes. */
int dvbridge_guimask_poll(struct dvbridge_guimask *mask, uint8_t *tiles, unsigned *columns,
                          unsigned *rows, unsigned *serial);
/* Hades: the rectangle of the 3840x2160 raster that the composite of native Dolby Vision (CompositeGui():
 * the texture over the whole raster, its last row at the raster's top, sampled bilinearly) can draw
 * into, from the mask of that texture (dvbridge_guimask_poll(): columns x rows, row 0 the texture's
 * first, each tile with something drawn marked with the eight around it): box, x0, y0, x1, y1 with rows
 * from the raster's top, x1 and y1 past the last. The marked tiles' bounds less the tile of that
 * marking (none at the texture's edge, where it cannot be told), a texel more on each side for the
 * bilinear sample, in texels of width x height, taken to the raster outwards. false: nothing is drawn
 * (or the mask does not fit the size). */
static inline bool dvbridge_guimask_raster_box(const uint8_t *tiles, unsigned columns, unsigned rows,
                                               int width, int height, int box[4])
{
    if (!tiles || !box || width < 16 || height < 16 || columns != (unsigned)((width + 15) / 16) ||
        rows != (unsigned)((height + 15) / 16))
        return false;
    int c0 = (int)columns, c1 = -1, r0 = (int)rows, r1 = -1;
    for (unsigned y = 0; y < rows; ++y)
        for (unsigned x = 0; x < columns; ++x)
            if (tiles[(size_t)y * columns + x]) {
                if ((int)x < c0) c0 = (int)x;
                if ((int)x > c1) c1 = (int)x;
                if ((int)y < r0) r0 = (int)y;
                if ((int)y > r1) r1 = (int)y;
            }
    if (c1 < 0)
        return false;
    /* (the tiles around a drawn one: one less on each side, where that side is not the texture's edge) */
    const int a0 = c0 > 0 ? c0 + 1 : c0, a1 = c1 < (int)columns - 1 ? c1 - 1 : c1;
    const int b0 = r0 > 0 ? r0 + 1 : r0, b1 = r1 < (int)rows - 1 ? r1 - 1 : r1;
    if (a0 <= a1) { c0 = a0; c1 = a1; }
    if (b0 <= b1) { r0 = b0; r1 = b1; }
    /* texels, a texel more each side: x0 .. x1, and rows of the texture t0 .. t1 (row 0 its first) */
    int x0 = c0 * 16 - 1, x1 = (c1 + 1) * 16 + 1, t0 = r0 * 16 - 1, t1 = (r1 + 1) * 16 + 1;
    x0 = x0 < 0 ? 0 : x0;
    t0 = t0 < 0 ? 0 : t0;
    x1 = x1 > width ? width : x1;
    t1 = t1 > height ? height : t1;
    /* the texture's last row is the raster's top */
    const int y0 = height - t1, y1 = height - t0;
    box[0] = (int)((long long)x0 * 3840 / width);
    box[1] = (int)((long long)y0 * 2160 / height);
    box[2] = (int)(((long long)x1 * 3840 + width - 1) / width);
    box[3] = (int)(((long long)y1 * 2160 + height - 1) / height);
    return true;
}
#endif
