/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_LUT_ATLAS_H
#define DVBRIDGE_LUT_ATLAS_H

/*
 * Hades: the table of a 3D LUT of the display (dvbridge_lut.h, read and checked there) for the video shaders of Kodi's
 * own renderer (system/shaders/GLES/2.0/gles_lut3d.frag), which take it for the pictures that Kodi draws itself, as
 * the bridge takes it for those it maps (dvbridge_lut_shader()). Those shaders are of GLSL ES 1.00 too, which has no
 * 3D texture: the table is a 2D texture of 32-bit floats (RGB) that holds the N slices of blue side by side, cols of
 * them a row (a power of two, so that the shader finds the place of a slice exactly), each N x N with red along x and
 * green along y. The shader reads the four corners of a tetrahedron at the centres of their texels and interpolates
 * them as libplacebo's pl_shader_custom_lut() does: at the grid points the LUT gives the values of the file, to the
 * bit, and between them the same interpolation as the bridge.
 *
 * The values that the shader takes its input to the LUT's range and grid with, and its output back, are those of
 * dvbridge_lut_shader(): the input range of the LUT (full, or video levels), the shaper of two slopes of a .3dl of
 * Nuke's shaper, and the output range.
 *
 * Hades: a LUT with a 1D LUT (a .cube of LUT_1D_SIZE, alone or as Resolve's shaper, ArgyllCMS's .cal) has it in a
 * texture of its own (curve_*), applied before the table by gles_lut3d_curve.frag, as dvbridge_lut_shader() applies
 * it: each channel by its curve, linearly between the two points around it, read at the centres of their texels.
 */

#include <stdbool.h>
#include <stddef.h>

struct dvbridge_lut;

struct dvbridge_lut_atlas {
    int size;          /* N: points a side */
    int cols, rows;    /* slices of blue a row of the texture, and rows of slices */
    int width, height; /* texels: cols * N, rows * N */
    float *rgb;        /* width * height texels of 3 floats, the first row of glTexImage2D first */
    /* the uniforms of gles_lut3d.frag */
    float grid[4];     /* N - 1, cols, 1 / width, 1 / height */
    float in[2];       /* scale, offset: the signal in full range to the input range of the LUT (1, 0: full) */
    float shaper[4];   /* a .3dl of Nuke's shaper: knee, (N - 2) / knee, N - 2, 1 / (1 - knee); all 0: a uniform
                          grid */
    float out[2];      /* scale, offset: the output range of the LUT back to full (1, 0: full) */
    /* Hades: the 1D LUT applied before the table (dvbridge_lut::curve; curve_size 0: none), a texture of its own of
     * curve_width x curve_height texels of 3 floats: its points one after the other in rows of
     * DVBRIDGE_LUT_CURVE_ROW at most, the last row filled as far as they go (gles_lut3d_curve.frag), and the uniform of
     * that shader: points - 1, texels a row, 1 / width, 1 / height */
    int curve_size, curve_width, curve_height;
    float curve[4];
};

/*
 * The table of lut as a texture of at most max_texture_size texels a side (GL_MAX_TEXTURE_SIZE), and the values of
 * the shader. False where it does not fit (why says why, at most why_size bytes) or where there is no memory for it;
 * nothing is then kept. dvbridge_lut_atlas_free() lets it go.
 */
bool dvbridge_lut_atlas_make(const struct dvbridge_lut *lut, int max_texture_size, struct dvbridge_lut_atlas *atlas,
                             char *why, size_t why_size);
void dvbridge_lut_atlas_free(struct dvbridge_lut_atlas *atlas);

/*
 * Hades: the same without the copy of the table (rgb is NULL): its size, its place in a texture and the values of the
 * shader, for a caller that puts the slices of blue into the texture itself, each straight from the LUT
 * (dvbridge_lut_atlas_slice(), dvbridge_lut_atlas_slice_data()): Kodi's renderer, a part in each frame, so that a large
 * table is neither copied nor put on the GPU in one frame. The texels are the same as those of
 * dvbridge_lut_atlas_make().
 */
bool dvbridge_lut_atlas_layout(const struct dvbridge_lut *lut, int max_texture_size, struct dvbridge_lut_atlas *atlas,
                               char *why, size_t why_size);
/* Where slice b of blue begins in the texture (its N x N texels: red along x, green along y) */
void dvbridge_lut_atlas_slice(const struct dvbridge_lut_atlas *atlas, int b, int *x0, int *y0);
/* ... and its N x N texels of 3 floats in the LUT, the rows of green one after the other, as glTexSubImage2D() takes
 * them */
const float *dvbridge_lut_atlas_slice_data(const struct dvbridge_lut *lut, int b);

#endif
