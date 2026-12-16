/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_lut_atlas.h"

#include "dvbridge_lut.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (as dvbridge_lut.c takes a range: full is 0 to 255) */
static bool full(struct dvbridge_lut_range r)
{
    return r.lo == 0.0f && r.hi == 255.0f;
}

bool dvbridge_lut_atlas_make(const struct dvbridge_lut *lut, int max_texture_size, struct dvbridge_lut_atlas *atlas,
                             char *why, size_t why_size)
{
    if (why && why_size)
        why[0] = '\0';
    if (!atlas)
        return false;
    memset(atlas, 0, sizeof(*atlas));
    if (!lut || !lut->data || lut->size < 2 || lut->size > DVBRIDGE_LUT_MAX_SIZE) {
        if (why)
            snprintf(why, why_size, "no LUT");
        return false;
    }
    const int n = lut->size;
    /* the slices a row: the smallest power of two whose square holds the N slices (2 to 16 for 2 to 256 points) */
    int cols = 1;
    while (cols * cols < n)
        cols *= 2;
    const int rows = (n + cols - 1) / cols;
    const int width = cols * n, height = rows * n;
    if (width > max_texture_size || height > max_texture_size) {
        if (why)
            snprintf(why, why_size, "its table of %d points a side needs a texture of %dx%d, and this GPU takes at most "
                                    "%d a side", n, width, height, max_texture_size);
        return false;
    }
    float *rgb = calloc((size_t)width * (size_t)height * 3, sizeof(float));
    if (!rgb) {
        if (why)
            snprintf(why, why_size, "no memory for its table of %d points a side (%zu MB)", n,
                     ((size_t)width * (size_t)height * 3 * sizeof(float)) >> 20);
        return false;
    }
    /* slice b at column b % cols and row b / cols of slices; in it, red along x and green along y (the file's values,
     * red fastest: dvbridge_lut.h) */
    for (int b = 0; b < n; ++b) {
        const int x0 = (b % cols) * n, y0 = (b / cols) * n;
        for (int g = 0; g < n; ++g) {
            const float *from = lut->data + (((size_t)b * (size_t)n + (size_t)g) * (size_t)n) * 3;
            float *to = rgb + (((size_t)(y0 + g) * (size_t)width) + (size_t)x0) * 3;
            memcpy(to, from, (size_t)n * 3 * sizeof(float));
        }
    }
    atlas->size = n;
    atlas->cols = cols;
    atlas->rows = rows;
    atlas->width = width;
    atlas->height = height;
    atlas->rgb = rgb;
    atlas->grid[0] = (float)(n - 1);
    atlas->grid[1] = (float)cols;
    atlas->grid[2] = (float)(1.0 / width);
    atlas->grid[3] = (float)(1.0 / height);
    /* the input: (lo + (hi - lo) c) / 255, as dvbridge_lut_shader(); nothing where it is full */
    if (full(lut->in)) {
        atlas->in[0] = 1.0f;
        atlas->in[1] = 0.0f;
    } else {
        atlas->in[0] = (float)(((double)lut->in.hi - (double)lut->in.lo) / 255.0);
        atlas->in[1] = (float)((double)lut->in.lo / 255.0);
    }
    /* a .3dl of Nuke's shaper: codes 0 to knee in N - 2 steps, knee to the maximum in one (the grid coordinate; the
     * reader takes it only with 3 points or more and a knee within (0, 1), which the shader's flag needs: knee > 0) */
    if (lut->shaper_two) {
        const double knee = lut->shaper_knee, steps = n - 2;
        atlas->shaper[0] = lut->shaper_knee;
        atlas->shaper[1] = (float)(steps / knee);
        atlas->shaper[2] = (float)steps;
        atlas->shaper[3] = (float)(1.0 / (1.0 - knee));
    }
    /* the output: (v 255 - lo) / (hi - lo), held within [0, 1] by the shader */
    if (full(lut->out)) {
        atlas->out[0] = 1.0f;
        atlas->out[1] = 0.0f;
    } else {
        const double span = (double)lut->out.hi - (double)lut->out.lo;
        atlas->out[0] = (float)(255.0 / span);
        atlas->out[1] = (float)(-(double)lut->out.lo / span);
    }
    return true;
}

void dvbridge_lut_atlas_free(struct dvbridge_lut_atlas *atlas)
{
    if (!atlas)
        return;
    free(atlas->rgb);
    memset(atlas, 0, sizeof(*atlas));
}
