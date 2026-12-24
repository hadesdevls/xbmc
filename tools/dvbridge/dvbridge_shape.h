/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_SHAPE_H
#define DVBRIDGE_SHAPE_H

/*
 * Hades: the tone curve of a mapping to a display, touched up by hand. The curve that the mapping makes for each scene
 * stays (BT.2390, the spline, ST 2094-10, that of HDR10+, brighter than mastered...), and what is asked for goes over
 * it, in PQ:
 *
 *   start:     where it starts to compress. Under zero, earlier, which leaves more room for the highlights; over zero,
 *              later, which keeps more of the picture as it was mastered. Only for a scene that the display cannot show
 *              whole. At the ends the curve is that of a knee at a quarter or at 92 % of the display's peak (in PQ).
 *   shoulder, midtones, shadows: with u a value of the curve as a share of what is between the display's black and
 *              its peak, three bumps added to it: u^4 (1 - u), u^2 (1 - u)^2 and u (1 - u)^4. None moves the black or
 *              the peak, and together, at the ends of all three, the curve still rises by 0.3 of what it did or more,
 *              everywhere.
 *   colour:    how much of their colour the highlights that the curve compresses keep: under zero they go to white
 *              earlier, over zero they keep their own colour. It is the film response of libplacebo's mapping.
 *   points:    a curve of the user's own, of up to DVBRIDGE_SHAPE_POINTS points "light of the film: light of the display"
 *              in cd/m2, joined by a cubic that never turns back.
 *              DVBRIDGE_SHAPE_OVER: what the film has at the first is mapped as if it had the second, by the curve of
 *              the mapping: 100:120 gives what the film has at 100 the light that the mapping gives to 120. What would
 *              pass the brightest of the scene rolls off to it.
 *              DVBRIDGE_SHAPE_FIXED: the display shows the second, whatever the scene: the automatic curve is out, and
 *              so is start. A display dimmer than the one that it was drawn for rolls its end off to its own peak, and
 *              the black of a display that has one is added as BT.2390 does.
 *   film_black: the black of a film whose black is grey (dvbridge_film_black.h), in PQ: it is taken out of the picture before
 *              the curve, so that it comes out as the black of the display.
 *
 * The curve always rises, and never passes the display's peak. With all of it in the centre, nothing is changed: the
 * mapping's own function is used, not a copy of it (dvbridge_shape_apply()).
 */

#include <stdbool.h>

struct pl_color_space;
struct pl_color_map_params;
struct pl_tone_map_params;

#define DVBRIDGE_SHAPE_POINTS 16
enum {
    DVBRIDGE_SHAPE_NO_CURVE = 0,
    DVBRIDGE_SHAPE_OVER = 1,
    DVBRIDGE_SHAPE_FIXED = 2,
};

/* (all zero: the centre) */
struct dvbridge_shape {
    float start, shoulder, midtones, shadows, colour; /* -1 to 1 */
    int curve;                                        /* DVBRIDGE_SHAPE_* */
    int points;
    float made_for;                                   /* the peak of the display that a fixed curve was drawn for */
    float point[DVBRIDGE_SHAPE_POINTS][2];
    float film_black; /* PQ, 0: none */
};

bool dvbridge_shape_neutral(const struct dvbridge_shape *shape);
/* within its limits, and its points a curve that rises (the first of each strictly) */
bool dvbridge_shape_valid(const struct dvbridge_shape *shape);

/* The mapping (made already: the source, the target and the parameters that libplacebo is to be given) with the shape
 * over its curve. A neutral shape leaves all of it as it is. */
void dvbridge_shape_apply(const struct dvbridge_shape *shape, struct pl_color_space *source,
                          struct pl_color_space *target, struct pl_color_map_params *params);

/* What a value in PQ comes out as, in double precision: base is what the curve of the mapping gives for it (or for
 * dvbridge_shape_before() of it, where there are points over it), most the brightest of the scene, and black and peak
 * the display's, all in PQ */
double dvbridge_shape_before(const struct dvbridge_shape *shape, double x, double most);
double dvbridge_shape_at(const struct dvbridge_shape *shape, double x, double base, double most, double black,
                         double peak);

/* The curve that libplacebo is asked for by the parameters of a colour mapping (pl_shader_color_map_ex(), of the
 * libplacebo that this is built with), once pl_color_space_infer_map() went over the source and the target: the
 * parameters of its table, in PQ. \return what the light that comes out of it is multiplied by: 1, but for a dynamic
 * target and a gain (pl_color_map_params::dynamic_target and target_gain) */
float dvbridge_tone_params(const struct pl_color_space *source, const struct pl_color_space *target,
                           const struct pl_color_map_params *params, struct pl_tone_map_params *tone);

/* What a mapping makes of the greys of a film, with a shape over its curve (NULL: none), in cd/m2: the light that each
 * has in the film, and the one that it has on the display, whose black is lifted to black (0: it is not). It is worked
 * out as the picture is drawn, from the same tables, and changes nothing of it. brightest (or NULL): the most that the
 * scene, or the film, is said to have; film_peak (or NULL): the peak that a film of HLG is taken for. false: it cannot
 * be made, and nothing is written. */
bool dvbridge_shape_curve(const struct dvbridge_shape *shape, const struct pl_color_space *source,
                          const struct pl_color_space *target, const struct pl_color_map_params *params, float black,
                          const float *film, float *shown, int count, float *brightest, float *film_peak);

#endif
