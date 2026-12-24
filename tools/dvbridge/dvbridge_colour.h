/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_COLOUR_H
#define DVBRIDGE_COLOUR_H

/*
 * Hades: the colour that the user gives a film: its saturation and its hue, of all of it and of each of six colours
 * (red, yellow, green, cyan, blue and magenta), as a step of the chain at the end of the picture's colour
 * (dvbridge_lut_chain), before anything that corrects the display.
 *
 * It works in the ICtCp of BT.2100 (PQ), with I left as it is: saturation is the length of (Ct, Cp) and hue its angle,
 * with Ct at half its scale, as Delta E ITP measures them (BT.2124). A colour between two of the six takes from both,
 * smoothly; the hues never cross each other, whatever is asked of two neighbours. A grey stays the grey that it is.
 *
 * Nothing leaves what the display shows, nor turns dark for it: more saturation goes as far as there is room for it,
 * softly, so that what is told apart inside is not lost at the edge, and a colour that is on the edge already stays as
 * it is; a hue that would be outside comes back towards the grey of its luminance in the same soft way; and what would
 * pass the peak has the light of the three taken down. With every value in its centre there is nothing to apply.
 */

#include "dvbridge_lut.h"

#include <stdbool.h>

enum { DVBRIDGE_COLOUR_RED, DVBRIDGE_COLOUR_YELLOW, DVBRIDGE_COLOUR_GREEN, DVBRIDGE_COLOUR_CYAN,
       DVBRIDGE_COLOUR_BLUE, DVBRIDGE_COLOUR_MAGENTA, DVBRIDGE_COLOURS };

struct dvbridge_colour {
    float saturation;                       /* %: -100 (none) to 100 (twice) */
    float hue;                              /* degrees, -30 to 30 */
    float saturation_of[DVBRIDGE_COLOURS];  /* ... of each colour, on top of the general one */
    float hue_of[DVBRIDGE_COLOURS];
};

/* the signal that it works on: PQ, or a gamma whose white is white cd/m2; its primaries (the container: the x and y of
 * red, green, blue and white), those of what the display shows, and the most that it gives (cd/m2; the white of an SDR
 * signal) */
struct dvbridge_colour_signal {
    bool pq;
    double gamma, white;
    double container[8], gamut[8];
};

bool dvbridge_colour_neutral(const struct dvbridge_colour *colour);
void dvbridge_colour_hold(struct dvbridge_colour *colour);

/* The step of a chain that applies it. NULL: every value in its centre, primaries that are none, or no memory. Another
 * colour of the same signal is the same shader with other values. */
struct dvbridge_lut *dvbridge_colour_lut(const struct dvbridge_colour *colour,
                                         const struct dvbridge_colour_signal *signal);

#endif
