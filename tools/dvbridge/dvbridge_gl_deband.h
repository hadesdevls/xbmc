/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_GL_DEBAND_H
#define DVBRIDGE_GL_DEBAND_H
/* Hades: the bands of an 8-bit SDR picture, taken out of its planes before anything else draws them.
 *
 * An 8-bit picture has rounded a slow gradient (a sky, a wall, a fade) to steps of a whole code, and a low bit rate
 * leaves nothing of the grain that hid them. What the disc had before it was rounded is somewhere within half a code
 * of what it carries: this pass looks for it there and nowhere else. A sample is touched only where the twelve
 * around it are all within one code of it and most of them the same (a plateau: grain, texture and edges are not),
 * and takes the mean of what lies on both sides of it along four directions, up to 32 samples away and no further
 * than the first step of more than a code, never more than half a code from its own. Everything else keeps its value:
 * c of 255 is exactly 257 c of the 65535 of the planes given back.
 *
 * The planes given back are of 16 bits, so whoever draws them has the values between the codes; they are of use only
 * where the output has more than 8 bits, or is dithered. Current GL context required (OpenGL ES 3 with
 * GL_EXT_texture_norm16). The GL state of the caller is kept. */
#include "dvbridge_gl_frame.h"
#include <stdbool.h>

/* zero it before the first use */
struct dvbridge_gl_deband {
    unsigned program, vao, framebuffer;
    int plane, pick, limits, reach;
    bool failed;       /* the GPU did not take the pass: it is not tried again */
    unsigned textures[3];
    int widths[3], heights[3], components[3];
    bool cr_alpha;
};

/* The 4:2:0 picture of width x height in in[] (the chroma of half its size, rounded up): planar, Y, Cb and Cr in three
 * planes, or Y and CbCr in two. cr_alpha: Cr is read in the alpha of its plane (GL_LUMINANCE_ALPHA, GL_ALPHA), not in
 * the green of it (GL_RG8) or in the red (GL_R8). The planes without bands are given in out[], of the same sizes and
 * read as the ones given are: by Kodi's shaders, which take each channel where these textures have it, and by the
 * bridge. False, and nothing in out[], where the planes are not of those sizes or the pass cannot be made or fails. */
bool dvbridge_gl_deband_draw(struct dvbridge_gl_deband *deband, int width, int height,
                             const struct dvbridge_gl_plane in[3], bool planar, bool cr_alpha,
                             struct dvbridge_gl_plane out[3]);

/* Everything of the pass deleted, and *deband zeroed (current GL context required). */
void dvbridge_gl_deband_free(struct dvbridge_gl_deband *deband);
#endif
