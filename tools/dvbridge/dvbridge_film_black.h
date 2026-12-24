/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_FILM_BLACK_H
#define DVBRIDGE_FILM_BLACK_H
/* Hades (3.0): the black of a film whose black is grey: a transfer that was made with it raised, on which no scene ever
 * goes under a certain light (videoscreen.hadesraisedblack).
 *
 * It is learned over the whole film and never of a scene: a scene in fog has no black either, and it is to stay as it is.
 * What is given is the darkest of each picture (struct dvbridge_measured_picture's dark, or the minimum of level 1 of a
 * Dolby Vision film) and where each scene starts. The black of the film is then the darkest seen so far, and it counts only
 * where the film shows that it is one:
 *   - DVBRIDGE_FILM_BLACK_SECONDS of it were seen, in DVBRIDGE_FILM_BLACK_SCENES scenes or more;
 *   - a good part of those scenes, DVBRIDGE_FILM_BLACK_SHARE, has its darkest there, at the same light within a step: scenes
 *     of a film with a true black have theirs at any light, and this one's end at the same;
 *   - it is over DVBRIDGE_FILM_BLACK_LEAST, or nobody would see it, and under DVBRIDGE_FILM_BLACK_MOST, or it is no black.
 * It is then taken out from the first cut on, so that no scene changes while it is seen, and a picture darker than all
 * before takes it back at once to what that picture has: nothing of the film goes under black. No GL, no allocation. */
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DVBRIDGE_FILM_BLACK_SECONDS 300.0f
#define DVBRIDGE_FILM_BLACK_SCENES 20
/* (of the scenes of a real film of 52, the most that end within a step of the darkest that is left, whichever the light
 * that its darker scenes are taken away under, is a quarter; and of a film with a black, a third or more) */
#define DVBRIDGE_FILM_BLACK_SHARE 0.3f
#define DVBRIDGE_FILM_BLACK_STEP 0.004f  /* PQ: the scenes that end at the same light */
#define DVBRIDGE_FILM_BLACK_LEAST 0.012f /* PQ: 0.003 cd/m2 */
#define DVBRIDGE_FILM_BLACK_MOST 0.12f   /* PQ: 0.5 cd/m2 */
#define DVBRIDGE_FILM_BLACK_BINS 128

/* (all zero: a film that starts) */
struct dvbridge_film_black {
    bool any;       /* a picture was given */
    float darkest;  /* ... and the darkest of all, PQ */
    float seconds;  /* of pictures given */
    float scene;    /* the darkest of the scene of now; */
    float scene_seconds;
    unsigned scenes;
    unsigned at[DVBRIDGE_FILM_BLACK_BINS]; /* the scenes by their darkest, a bin each DVBRIDGE_FILM_BLACK_MOST / 64 */
    float black; /* what is taken out now, PQ; 0: none */
};

/* A picture that is presented: its darkest (PQ), whether it starts a scene, and the seconds since the one before (0 at the
 * first one, or after a jump). Returns what is taken out of it (PQ; 0: nothing). A black picture says nothing: it is not
 * given. */
float dvbridge_film_black_next(struct dvbridge_film_black *film, float dark, bool cut, float seconds);

/* What a value of the film comes out as with that black taken out of it: all of it at the black, less and less over it,
 * and nothing at the peak. How it was raised is not known: in light, as a lens or a projector does, or by a lift of the
 * signal, which goes much further up. Taken out as one of the two, a film raised as the other ends further from what it was
 * than it began; this leaves both nearer, on average and at their worst (film_black_test.c, over two films). PQ in and
 * out. */
double dvbridge_film_black_out(double black, double value);

#ifdef __cplusplus
}
#endif
#endif
