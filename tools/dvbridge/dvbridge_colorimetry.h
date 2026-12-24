/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_COLORIMETRY_H
#define DVBRIDGE_COLORIMETRY_H

/*
 * Hades: the arithmetic of colour that the fine adjustment of a display (dvbridge_fine.h) and the colour that the user
 * gives a film (dvbridge_colour.h) share, in double precision: the PQ curve (SMPTE ST 2084), the matrix of a set of
 * primaries (SMPTE RP 177), the LMS of BT.2100 and 3x3 matrices, by rows.
 */

#include <math.h>
#include <string.h>

/* cd/m2 to the signal of [0, 1], and back */
static inline double dvbridge_pq_of(double nits)
{
    const double y = pow(fmax(nits, 0.0) / 10000.0, 2610.0 / 16384.0);
    return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
}

static inline double dvbridge_pq_nits(double signal)
{
    const double e = pow(fmin(fmax(signal, 0.0), 1.0), 32.0 / 2523.0);
    return 10000.0 * pow(fmax(e - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * e), 16384.0 / 2610.0);
}

static inline void dvbridge_mat_mul(const double a[9], const double b[9], double out[9])
{
    double m[9];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m[3 * r + c] = a[3 * r] * b[c] + a[3 * r + 1] * b[3 + c] + a[3 * r + 2] * b[6 + c];
    memcpy(out, m, sizeof(m));
}

static inline void dvbridge_mat_apply(const double m[9], const double in[3], double out[3])
{
    const double v[3] = {in[0], in[1], in[2]};
    for (int r = 0; r < 3; ++r)
        out[r] = m[3 * r] * v[0] + m[3 * r + 1] * v[1] + m[3 * r + 2] * v[2];
}

/* false: it has none */
static inline int dvbridge_mat_invert(const double m[9], double out[9])
{
    const double a = m[4] * m[8] - m[5] * m[7], b = m[5] * m[6] - m[3] * m[8], c = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * a + m[1] * b + m[2] * c;
    if (!(fabs(det) > 1e-9))
        return 0;
    const double v[9] = {a, m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                         b, m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                         c, m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    for (int i = 0; i < 9; ++i)
        out[i] = v[i] / det;
    return 1;
}

/* the RGB of a set of primaries (the x and y of red, green, blue and white) to XYZ, its white at Y = 1 */
static inline int dvbridge_rgb_to_xyz(const double xy[8], double out[9])
{
    double m[9], inverse[9], white[3], scale[3];
    for (int c = 0; c < 3; ++c) {
        if (!(xy[2 * c + 1] > 1e-6))
            return 0;
        m[c] = xy[2 * c] / xy[2 * c + 1];
        m[3 + c] = 1.0;
        m[6 + c] = (1.0 - xy[2 * c] - xy[2 * c + 1]) / xy[2 * c + 1];
    }
    if (!(xy[7] > 1e-6) || !dvbridge_mat_invert(m, inverse))
        return 0;
    white[0] = xy[6] / xy[7];
    white[1] = 1.0;
    white[2] = (1.0 - xy[6] - xy[7]) / xy[7];
    dvbridge_mat_apply(inverse, white, scale);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out[3 * r + c] = m[3 * r + c] * scale[c];
    return 1;
}

static const double dvbridge_xy_bt709[8] = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
static const double dvbridge_xy_p3[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
static const double dvbridge_xy_bt2020[8] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};

#endif
