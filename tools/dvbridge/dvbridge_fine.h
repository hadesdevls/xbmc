/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_FINE_H
#define DVBRIDGE_FINE_H

/*
 * Hades: the fine adjustment of a display, in steps finer than those of its own menu: its black, its white and its
 * gamma, the gain and the offset of each colour, and the temperature and the tint of its white. It works on the signal
 * that goes to the display, each channel by itself, before the display's 3D LUT (dvbridge_lut_chain).
 *
 * What each value does, u being the signal as a share of the display's peak (in PQ where the output is PQ):
 *   gamma:       u to the power of (g + gamma) / g, g being the gamma of the display (2.4 where the output is PQ): the
 *                black and the peak stay where they are;
 *   white, gain, temperature and tint: a factor of the light of each channel. The factors never add up to more than the
 *                display has: where one of them would pass 1, the three are divided by it, and white takes the light down;
 *   black, offset: added to what comes out of that, all of it at black and none at the peak, by (1 - w) squared, w being
 *                its share of what the peak comes out as. What comes out always rises with what goes in.
 * With every value in its centre there is nothing to apply (dvbridge_fine_neutral()), and no shader is made for it.
 */

#include "dvbridge_lut.h"

#include <stdbool.h>

#define DVBRIDGE_FINE_TEMPERATURE 6500.0f

struct dvbridge_fine {
    float black;       /* % of the signal, -5 to 5 */
    float white;       /* % of the light, -50 to 0 */
    float gamma;       /* added to the gamma of the display, -0.5 to 0.5 */
    float gain[3];     /* % of the light of red, green and blue, -20 to 20 */
    float offset[3];   /* % of the signal of red, green and blue at black, -5 to 5 */
    float temperature; /* of the white, in kelvin: 4000 to 10000; 6500 (the centre): D65 */
    float tint;        /* thousandths of Duv: -20 (magenta) to 20 (green) */
};

/* the signal that it works on: PQ, up to the display's peak (cd/m2), or a gamma; and the primaries of the signal (the
 * container: the x and y of red, green, blue and white) */
struct dvbridge_fine_signal {
    bool pq;
    double peak;
    double gamma;
    double primaries[8];
};

/* every value in its centre */
void dvbridge_fine_centre(struct dvbridge_fine *fine);
bool dvbridge_fine_neutral(const struct dvbridge_fine *fine);
/* every value held within its limits; one that is no number, in its centre */
void dvbridge_fine_hold(struct dvbridge_fine *fine);

/* What a value of channel c (0: red) of the signal comes out as, in double precision */
double dvbridge_fine_at(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal, int c, double v);

/* The factors of light of red, green and blue (white, gain, temperature and tint together) */
void dvbridge_fine_light(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal, double factor[3]);

/* The step of a chain that applies it: a curve of DVBRIDGE_FINE_POINTS points a channel. NULL: every value in its
 * centre, or no memory */
#define DVBRIDGE_FINE_POINTS 4096
struct dvbridge_lut *dvbridge_fine_lut(const struct dvbridge_fine *fine, const struct dvbridge_fine_signal *signal);

#endif
