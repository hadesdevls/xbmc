/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_film_black.h. */
#include "dvbridge_film_black.h"

#include <math.h>

#define BIN (DVBRIDGE_FILM_BLACK_MOST / 64.0f)

static bool learned(const struct dvbridge_film_black *f)
{
    if (f->darkest < DVBRIDGE_FILM_BLACK_LEAST || f->darkest > DVBRIDGE_FILM_BLACK_MOST ||
        f->seconds < DVBRIDGE_FILM_BLACK_SECONDS || f->scenes < DVBRIDGE_FILM_BLACK_SCENES)
        return false;
    unsigned there = 0;
    for (int i = 0; i < DVBRIDGE_FILM_BLACK_BINS && (float)i * BIN <= f->darkest + DVBRIDGE_FILM_BLACK_STEP; ++i)
        there += f->at[i];
    return (float)there >= DVBRIDGE_FILM_BLACK_SHARE * (float)f->scenes;
}

float dvbridge_film_black_next(struct dvbridge_film_black *f, float dark, bool cut, float seconds)
{
    if (!(dark >= 0.0f) || !isfinite(dark))
        return f->black;
    if (!(seconds > 0.0f) || seconds > 1.0f)
        seconds = 0.0f;
    if (cut || !f->any) {
        /* (a scene of less than half a second is no scene: a flash, or a cut told twice) */
        if (f->any && f->scene_seconds >= 0.5f) {
            const int bin = (int)(f->scene / BIN);
            ++f->at[bin < DVBRIDGE_FILM_BLACK_BINS ? bin : DVBRIDGE_FILM_BLACK_BINS - 1];
            ++f->scenes;
        }
        f->scene = dark;
        f->scene_seconds = 0.0f;
    }
    f->scene = fminf(f->scene, dark);
    f->scene_seconds += seconds;
    f->seconds += seconds;
    f->darkest = f->any ? fminf(f->darkest, dark) : dark;
    f->any = true;
    if (cut)
        f->black = learned(f) ? f->darkest : 0.0f;
    f->black = fminf(f->black, f->darkest);
    return f->black;
}

double dvbridge_film_black_out(double black, double value)
{
    if (!(black > 0.0) || black >= 1.0)
        return value;
    return fmax(value - black * pow((1.0 - fmin(fmax(value, 0.0), 1.0)) / (1.0 - black), 16.0), 0.0);
}
