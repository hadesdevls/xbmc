/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_LUT_GLSL_H
#define DVBRIDGE_LUT_GLSL_H

/*
 * Hades: a chain (dvbridge_lut_chain) as the text of a fragment shader that is not libplacebo's: Kodi's own video
 * shaders, for the pictures that Kodi's renderer draws itself, as dvbridge_lut_chain_shader() is for those that the
 * bridge draws. GLSL ES 1.00 and 3.x, in highp whatever the precision of the shader:
 *
 *     highp vec3 KodiLutChain(highp vec3 signal);
 *
 * takes the signal of the picture, in full or limited range (the uniform m_lut3dSignal, as gles_lut3d.frag has it: scale,
 * offset, whether it is applied, and the column of the window left of which the display's correction is not), through
 * each step of the chain.
 *
 * The 3D LUT of a file of one table or curve (dvbridge_lut_glsl_plain_file()) is left to gles_lut3d.frag, with its own
 * textures, whose KodiLut3d() is called: the caller puts it in before this text. The curves and the tables of the other
 * steps are in textures of 32-bit floats, one for each part that has any (a pack: its curves in rows, its tables as the
 * slices of blue side by side), read at the centres of their texels. A change of values that is no change of steps is
 * the same text (dvbridge_lut_glsl_shape()): only uniforms and texels change. (A step besides the file has a curve or a
 * table, not both: the greys of a display are a file of a 1D LUT alone.)
 */

#include "dvbridge_lut.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* whether the file of the chain is one that gles_lut3d.frag applies */
bool dvbridge_lut_glsl_plain_file(const struct dvbridge_lut_chain *chain);
/* whether it is all that there is: gles_lut3d.frag alone, and none of this */
bool dvbridge_lut_glsl_only_plain_file(const struct dvbridge_lut_chain *chain);

/* what the text depends on: 0 where there is none (an empty chain, or that file alone) */
uint64_t dvbridge_lut_glsl_shape(const struct dvbridge_lut_chain *chain);
/* the text, the caller's to free(); NULL: none, or no memory */
char *dvbridge_lut_glsl_text(const struct dvbridge_lut_chain *chain);

/* where the curves and the tables of a part are in its texture */
struct dvbridge_lut_pack {
    int width, height; /* texels; 0: the part has none */
    int steps;
    struct {
        float at[4]; /* the uniform: its first row, its points (of a curve, or a side of a table), the slices a row of
                      * a table (0: a curve) */
    } step[DVBRIDGE_LUT_STEPS];
    int blocks; /* what it is put on the GPU in (dvbridge_lut_pack_block()) */
};
/* False where it does not fit in a texture of max_texture_size texels a side (why says so) */
bool dvbridge_lut_pack_layout(const struct dvbridge_lut *first, int max_texture_size, struct dvbridge_lut_pack *pack,
                              char *why, size_t why_size);
/* Block i of a pack: its place in the texture (x, y, width, height), and its texels of 3 floats, straight from the step */
const float *dvbridge_lut_pack_block(const struct dvbridge_lut *first, const struct dvbridge_lut_pack *pack, int i,
                                     int at[4]);

/* The uniforms that the text reads besides m_lut3dSignal and KodiLut3d()'s: calls set for each, always in the same order
 * for the same shape. pack: that of each part. A sampler is told by its part (unit of the caller's choice), v NULL */
typedef void (*dvbridge_lut_glsl_set)(void *user, const char *name, const float (*v)[4], int count, int part);
void dvbridge_lut_glsl_uniforms(const struct dvbridge_lut_chain *chain,
                                const struct dvbridge_lut_pack pack[DVBRIDGE_LUT_PARTS], dvbridge_lut_glsl_set set,
                                void *user);

#endif
