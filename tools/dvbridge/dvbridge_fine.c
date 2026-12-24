/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_fine.h"

#include "dvbridge_colorimetry.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void dvbridge_fine_centre(struct dvbridge_fine *fine)
{
    memset(fine, 0, sizeof(*fine));
    fine->temperature = DVBRIDGE_FINE_TEMPERATURE;
}

bool dvbridge_fine_neutral(const struct dvbridge_fine *fine)
{
    return !fine || (fine->black == 0.0f && fine->white == 0.0f && fine->gamma == 0.0f && fine->gain[0] == 0.0f &&
                     fine->gain[1] == 0.0f && fine->gain[2] == 0.0f && fine->offset[0] == 0.0f &&
                     fine->offset[1] == 0.0f && fine->offset[2] == 0.0f &&
                     fine->temperature == DVBRIDGE_FINE_TEMPERATURE && fine->tint == 0.0f);
}

static float within(float v, float lo, float hi, float centre)
{
    return !isfinite(v) ? centre : v < lo ? lo : v > hi ? hi : v;
}

void dvbridge_fine_hold(struct dvbridge_fine *fine)
{
    fine->black = within(fine->black, -5.0f, 5.0f, 0.0f);
    fine->white = within(fine->white, -50.0f, 0.0f, 0.0f);
    fine->gamma = within(fine->gamma, -0.5f, 0.5f, 0.0f);
    for (int c = 0; c < 3; ++c) {
        fine->gain[c] = within(fine->gain[c], -20.0f, 20.0f, 0.0f);
        fine->offset[c] = within(fine->offset[c], -5.0f, 5.0f, 0.0f);
    }
    fine->temperature = within(fine->temperature, 4000.0f, 10000.0f, DVBRIDGE_FINE_TEMPERATURE);
    fine->tint = within(fine->tint, -20.0f, 20.0f, 0.0f);
}

/* the x and y of daylight of a temperature (CIE 15), whose constants are of the c2 of 1.4380: 6504 K is D65 */
static void daylight(double kelvin, double xy[2])
{
    const double t = 1000.0 / (kelvin * 1.4388 / 1.4380);
    xy[0] = kelvin <= 7000.0 ? ((-4.6070 * t + 2.9678) * t + 0.09911) * t + 0.244063
                             : ((-2.0064 * t + 1.9018) * t + 0.24748) * t + 0.237040;
    xy[1] = (-3.000 * xy[0] + 2.870) * xy[0] - 0.275;
}

/* the white of a temperature and a tint: daylight moved so that its centre is D65 to the last place, and then along
 * the normal of its locus in the u, v of CIE 1960 (Duv) */
static void white_of(double kelvin, double tint, double xy[2])
{
    double at[2], centre[2], before[2], after[2];
    daylight(kelvin, at);
    daylight((double)DVBRIDGE_FINE_TEMPERATURE, centre);
    daylight(kelvin - 50.0, before);
    daylight(kelvin + 50.0, after);
    xy[0] = 0.3127 + (at[0] - centre[0]);
    xy[1] = 0.3290 + (at[1] - centre[1]);
    if (tint == 0.0)
        return;
    double uv[3][2];
    const double *from[3] = {xy, before, after};
    for (int i = 0; i < 3; ++i) {
        const double d = -2.0 * from[i][0] + 12.0 * from[i][1] + 3.0;
        uv[i][0] = 4.0 * from[i][0] / d;
        uv[i][1] = 6.0 * from[i][1] / d;
    }
    /* (towards a higher temperature u and v fall: its normal to the side of green has v rising) */
    const double du = uv[2][0] - uv[1][0], dv = uv[2][1] - uv[1][1], length = hypot(du, dv);
    const double u = uv[0][0] + tint * 0.001 * dv / length, v = uv[0][1] - tint * 0.001 * du / length;
    const double d = 2.0 * u - 8.0 * v + 4.0;
    xy[0] = 3.0 * u / d;
    xy[1] = 2.0 * v / d;
}

void dvbridge_fine_light(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal, double factor[3])
{
    double white[3] = {1.0, 1.0, 1.0};
    double to_xyz[9], from_xyz[9];
    if ((fine->temperature != DVBRIDGE_FINE_TEMPERATURE || fine->tint != 0.0f) &&
        dvbridge_rgb_to_xyz(signal->primaries, to_xyz) && dvbridge_mat_invert(to_xyz, from_xyz)) {
        double xy[2];
        white_of((double)fine->temperature, (double)fine->tint, xy);
        const double xyz[3] = {xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]};
        dvbridge_mat_apply(from_xyz, xyz, white);
        const double most = fmax(fmax(white[0], white[1]), white[2]);
        for (int c = 0; c < 3; ++c)
            white[c] = fmax(white[c], 0.0) / most;
    }
    double most = 1.0;
    for (int c = 0; c < 3; ++c) {
        factor[c] = white[c] * (1.0 + (double)fine->gain[c] / 100.0);
        most = fmax(most, factor[c]);
    }
    for (int c = 0; c < 3; ++c)
        factor[c] = factor[c] / most * (1.0 + (double)fine->white / 100.0);
}

/* a value of the signal, with the factor of its channel worked out */
static double channel_at(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal, int c,
                         double factor, double v)
{
    const double top = signal->pq ? dvbridge_pq_of(signal->peak) : 1.0;
    const double gamma = signal->pq ? 2.4 : signal->gamma;
    v = fmin(fmax(v, 0.0), 1.0);
    double full = top;
    if (fine->gamma != 0.0f)
        v = top * pow(v / top, (gamma + (double)fine->gamma) / gamma);
    if (factor != 1.0) {
        v = signal->pq ? dvbridge_pq_of(dvbridge_pq_nits(v) * factor) : v * pow(factor, 1.0 / gamma);
        full = signal->pq ? dvbridge_pq_of(signal->peak * factor) : pow(factor, 1.0 / gamma);
    }
    /* (a share of what comes out of all of that: it always rises, as that does) */
    const double share = fmin(v / full, 1.0);
    const double low = ((double)fine->black + (double)fine->offset[c]) / 100.0;
    v += low * (1.0 - share) * (1.0 - share);
    return fmin(fmax(v, 0.0), 1.0);
}

double dvbridge_fine_at(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal, int c, double v)
{
    double factor[3];
    dvbridge_fine_light(fine, signal, factor);
    return channel_at(fine, signal, c, factor[c], v);
}

struct dvbridge_lut *dvbridge_fine_lut(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal)
{
    if (dvbridge_fine_neutral(fine))
        return NULL;
    struct dvbridge_lut *lut = dvbridge_lut_step_curve(DVBRIDGE_FINE_POINTS);
    if (!lut)
        return NULL;
    double factor[3];
    dvbridge_fine_light(fine, signal, factor);
    for (int i = 0; i < DVBRIDGE_FINE_POINTS; ++i)
        for (int c = 0; c < 3; ++c)
            lut->curve[3 * i + c] =
                (float)channel_at(fine, signal, c, factor[c], (double)i / (DVBRIDGE_FINE_POINTS - 1));
    dvbridge_lut_step_sign(lut);
    return lut;
}
