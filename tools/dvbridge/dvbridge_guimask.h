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
#endif
