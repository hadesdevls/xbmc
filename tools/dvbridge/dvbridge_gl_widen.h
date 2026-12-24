/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_GL_WIDEN_H
#define DVBRIDGE_GL_WIDEN_H
/* Hades: an 8-bit 4:2:0 picture (NV12: an R8 luma plane and an RG8 chroma plane) given to the bridge as the same
 * picture in 10 bits (P010: R16 and RG16, the 10 bits at the top), each code v written as (v << 2) << 6, for HLG sent
 * as Dolby Vision (DVBRIDGE_BASE_HLG_TO_PQ of dvbridge_render.h) from an 8-bit HLG video.
 *
 * The conversion to ST 2084, the measurement of its metadata and the RPU of profile 8.1 are written for a 10-bit
 * picture: its RPU says a base layer of 10 bits, and the bridge draws a base layer only at the depth its RPU gives.
 * Drawn from the 8-bit planes, libplacebo would normalise each sample as v / 255 and take the limited range in 8-bit
 * constants, where the same picture in 10 bits is v10 / 1023 in 10-bit ones: the same values in exact arithmetic,
 * other operations in floats, and not the same bytes in the transport. Widened, the 8-bit picture is the 10-bit
 * picture of the codes v << 2, sample for sample: every pass after this one (the conversion, the measurement, the
 * metadata) is the one of 10-bit HLG, and its output the same bytes as for that picture given in 10 bits.
 *
 * The pass reads each code with texelFetch(), takes it back to the integer v (round(s * 255)) and writes 256 v plus a
 * quarter of a step: a value within a small fraction of a step of the code 256 v, so that the conversion of the
 * output to 16 bits gives that code whether it rounds to nearest or truncates; dithering is off for the pass. The
 * GL state of the caller is kept. Current GL context required (OpenGL ES 3 with GL_EXT_texture_norm16, as the import
 * of P010 surfaces needs). */
#include "dvbridge_gl_frame.h"
#include <stdbool.h>

/* the program of the pass (one for any number of pictures); zero it before the first use */
struct dvbridge_gl_widen {
    unsigned program, vao, framebuffer;
    int sampler;
    bool failed;
};

/* the two textures of one widened picture, made again where its size changes; zero it before the first use */
struct dvbridge_gl_widened {
    unsigned textures[2];
    int widths[2], heights[2];
};

/* The NV12 picture of width x height in in[0] (R8, width x height) and in[1] (RG8, half size rounded up), widened
 * into *widened, whose textures are given in out[] as dvbridge_gl_frame_import() takes them for DVBRIDGE_P010.
 * False, and nothing in out[], where the planes are not of those sizes, or the pass cannot be made or fails. */
bool dvbridge_gl_widen_nv12(struct dvbridge_gl_widen *widen, struct dvbridge_gl_widened *widened, int width,
                            int height, const struct dvbridge_gl_plane in[3], struct dvbridge_gl_plane out[3]);

/* The textures of *widened deleted, and it zeroed (current GL context required). */
void dvbridge_gl_widened_free(struct dvbridge_gl_widened *widened);
/* The program of the pass deleted, and *widen zeroed (current GL context required). */
void dvbridge_gl_widen_free(struct dvbridge_gl_widen *widen);
#endif
