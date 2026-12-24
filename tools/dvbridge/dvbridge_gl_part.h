/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_GL_PART_H
#define DVBRIDGE_GL_PART_H
/* Hades: one part of a picture, its planes copied into textures of the part's own size: one view of a 3D picture,
 * whose two views lie side by side or one above the other in one picture (MV-HEVC and MVC as Kodi puts them side by
 * side, a side-by-side or top-and-bottom file), drawn by the bridge as a picture of its own.
 *
 * The bridge draws a picture from textures of its own size and nothing else (dvbridge_gl_frame_import()): every pass
 * that reads at an edge of a texture replicates the edge of the picture there, as the composer of ETSI GS CCM 001
 * and libplacebo's scalers do at the edge of a 2D picture. A view drawn as a crop of the picture of two would read
 * the other view's samples across the seam instead (and a picture of two 3840x2160 views is wider than the bridge
 * takes in). Copied into textures of its own, a view is drawn exactly as the same picture in 2D is: the same
 * samples, the same edges.
 *
 * The copy is glCopyImageSubData() (OpenGL ES 3.2; GL_EXT_copy_image and GL_OES_copy_image before it), which copies
 * the samples as they are, of any format, without a pass of its own. Current GL context required. */
#include "dvbridge_gl_frame.h"
#include <stdbool.h>
#include <stdint.h>

struct dvbridge_gl_part {
    unsigned textures[3];
    int widths[3], heights[3];
    unsigned formats[3];
    int planes;
    /* Hades: the part it holds (dvbridge_gl_part_copy_of()): of the picture so named (0: none), copied from those
     * planes of a picture of that layout and size, at x, y, of w x h */
    uint64_t picture;
    int layout, width, height, x, y, w, h;
    struct dvbridge_gl_plane from[3];
};

/* Whether the context has the copy (glCopyImageSubData() or one of its extensions). */
bool dvbridge_gl_part_available(void);

/* The part (x, y, width w, height h) of a picture (layout, width x height, its planes as
 * dvbridge_gl_frame_import() takes them) copied into the textures of *part (made again where the part's size or the
 * layout changes; zero it before the first copy), and those textures in out[], for dvbridge_gl_frame_import() with
 * w and h. The part lies within the picture; where the chroma is subsampled its corner and its size are even (a
 * part of half a chroma sample is no picture). False, and nothing in out[], where any of that does not hold or the
 * copy fails. */
bool dvbridge_gl_part_copy(struct dvbridge_gl_part *part, enum dvbridge_gl_layout layout, int width, int height,
                           const struct dvbridge_gl_plane planes[3], int x, int y, int w, int h,
                           struct dvbridge_gl_plane out[3]);

/* Hades: ... of the picture that the caller names picture (Kodi: its serial; 0: none named): where *part holds that
 * part of that picture already (the same picture, layout, size, planes and part, copied whole by a call of this
 * before, and nothing copied into it since), nothing is copied again and its textures are given in out[] as they
 * are. So the views of a 3D picture shown for more than one refresh are copied once. Otherwise as
 * dvbridge_gl_part_copy(), after which a part holds no picture named. */
#define DVBRIDGE_GL_PART_COPY_OF 1
bool dvbridge_gl_part_copy_of(struct dvbridge_gl_part *part, uint64_t picture, enum dvbridge_gl_layout layout,
                              int width, int height, const struct dvbridge_gl_plane planes[3], int x, int y, int w,
                              int h, struct dvbridge_gl_plane out[3]);

/* The textures of *part deleted (current GL context required), and *part zeroed. */
void dvbridge_gl_part_free(struct dvbridge_gl_part *part);
#endif
