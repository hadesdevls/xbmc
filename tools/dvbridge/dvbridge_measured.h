/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_MEASURED_H
#define DVBRIDGE_MEASURED_H
/* Hades: HDR10 sent as Dolby Vision with metadata measured from the picture. An HDR10 video has no dynamic
 * metadata of its studio: what is sent is measured by Hades on each picture, in real time, as ST 2094-10:2021 6.1
 * defines level 1 (the reduced pixel set of 2x2 means of R'G'B', over the active area: min of minRGB, mean and max
 * of maxRGB, in PQ), and held per scene as Dolby Vision metadata are: a scene cut that is detected refreshes the
 * scene, and within a scene the level 1 block changes only when the scene so far (for the average, its last
 * pictures) says otherwise by more than a step. The active area (level 5) is the area of the picture that is ever not black. Nothing else is sent: no
 * trims (there is no colourist's grade to translate), no level 3 (CCM 001 reserves it).
 *
 * This part decides from the measurements (dvbridge_measure.c makes them on the GPU); it holds no GL. The
 * pictures are given in the order of presentation, ahead of their presentation as far as they are measured
 * (Kodi measures the pictures queued for presentation: a cut is detected before its first picture is shown when
 * that picture and the one after it are measured in time), and taken when they are presented. */
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DVBRIDGE_MEASURED_BANDS 16       /* column bands of the measurement of the rows */
#define DVBRIDGE_MEASURED_ROW_GROUPS 9   /* ... and groups of rows of the grid that cuts are told by */
#define DVBRIDGE_MEASURED_COLUMN_BANDS 8 /* row bands of the measurement of the columns */
#define DVBRIDGE_MEASURED_GRID (DVBRIDGE_MEASURED_BANDS * DVBRIDGE_MEASURED_ROW_GROUPS)
/* a block whose maxRGB (PQ) is above it is picture; the bars are what is never above it */
#define DVBRIDGE_MEASURED_BLACK 0.02f
/* Hades: the pictures measured after the one taken whose brightest of the scene is told (dvbridge_measured_l1), at
 * most */
#define DVBRIDGE_MEASURED_AHEAD_MAX 8

/* What the measurement of one picture gives (dvbridge_measure.c), on the reduced pixel set of blocks_w x blocks_h */
struct dvbridge_measured_raw {
    double pts;
    int blocks_w, blocks_h;
    int window[2]; /* the block columns [window[0], window[1]) that the values "in the window" are of */
    /* per block row r and band b, at (r * DVBRIDGE_MEASURED_BANDS + b) * 4: the max of maxRGB, the sum of maxRGB and
     * the min of minRGB of its blocks in the window (2 where none), and the max of maxRGB of all of its blocks */
    const float *rows;
    /* per block column c and row band k, at c * DVBRIDGE_MEASURED_COLUMN_BANDS + k: the max of maxRGB */
    const float *columns;
};

/* One picture, as the decisions take it */
struct dvbridge_measured_picture {
    double pts;
    bool content; /* it has blocks above the black level */
    float min, avg, max; /* level 1 over the active area, PQ in [0, 1] */
    float grid[DVBRIDGE_MEASURED_GRID]; /* the mean maxRGB of each cell of the active area (PQ) */
    int active[4]; /* its own rows [0], [1) and columns [2], [3) with blocks above the black level */
    int blocks_w, blocks_h;
    /* Hades (3.0): the darkest that is more than a few of its places (DVBRIDGE_MEASURED_DARK of them), PQ, for the black
     * of the film (dvbridge_film_black.h); and the rows [0], [1) of a text that was left out (params.leave_burnt; none:
     * both 0) */
    float dark;
    int burnt[2];
};

/* A scene cut is a picture whose grid differs from the one before by more than cut on average (PQ), and by more than
 * motion times the median of the last 12 such differences (a camera or a scene that moves differs much every
 * picture); where the picture after it is measured as well, that one has to be within step of it (a cut is a step:
 * the next picture is of the new scene) and away from the one before by more than cut (else it was one bright
 * picture: a flash, no cut). The average of a scene is that of its last avg_window pictures (0: of all of them):
 * within a long shot whose brightness drifts (a fade, a sunrise) the average of the whole shot so far lags behind
 * the picture, and no cut tells it to start again. */
#define DVBRIDGE_MEASURED_AVG_WINDOW_MAX 256
struct dvbridge_measured_params {
    float cut, motion, step;
    unsigned avg_step, max_step, min_step; /* within a scene, the level 1 sent changes by more than these (codes) */
    unsigned avg_window; /* pictures, at most DVBRIDGE_MEASURED_AVG_WINDOW_MAX; 0: the whole scene */
    /* Hades: the level 1 average sent is at least this (codes of 4095): dovi_tool's floor of content
     * mapping v2.9, DVBRIDGE_MEASURED_AVG_FLOOR, by default; 0, none (an expert switch,
     * video/dvmeasurednoavgfloor). The tops of the minimum (12) and the floor of the maximum (2081) stay. Why
     * dovi_tool has that floor is not known: Dolby's own analysis writes averages of 0 to 812 (the XML of
     * an open test film), and without it the average sent came nearer to that of the studio in that film
     * (296.5 to 169.0 codes from it on average, picture by picture) and in the shots of another (182.6 to
     * 173.8), but not picture by picture in that other one (210.8 to 218.8). */
    unsigned avg_floor;
    /* Hades: the brightest of a picture leaves out this share of its brightest places (the maxima of maxRGB of the
     * rows of 2x2 blocks in each band of the measurement: 16 a row), so that the few brightest points of light do
     * not count (videoscreen.hadeshdr10specks, for a mapping that compresses less for them and clips them); 0, none
     * (the default): the brightest is the maximum of the picture, as level 1 defines it. At most
     * DVBRIDGE_MEASURED_LEAVE_OUT_MAX. */
    float leave_out;
    /* Hades (3.0): what is laid over the film, or beside it, does not count (videoscreen.hadesburntsubs, for a mapping by
     * its own scene): a line of text burnt into the picture that is its brightest thing (a white of one level, as wide as
     * a line, in the lower or the upper part: burnt_text() in dvbridge_measured.c) is left out of the brightest, the
     * average and the darkest; and the black bars of a picture that has them, where others of its stream have not (scenes
     * of another shape), are left out of the average. false (the default, and for metadata that are sent): all of the
     * active area counts, as level 1 defines it. The grid that cuts are told by takes all of it always. */
    bool leave_burnt;
};
#define DVBRIDGE_MEASURED_AVG_FLOOR 819
#define DVBRIDGE_MEASURED_LEAVE_OUT_MAX 0.01f
/* Hades: the share left out where the user asks for it (videoscreen.hadeshdr10specks): 0.1 %, at 3840x2160 the 17
 * brightest of the 17280 places (1080 rows of blocks, 16 bands), at 1920x1080 the 8 brightest of 8640 */
#define DVBRIDGE_MEASURED_SPECKS 0.001f
/* Hades (3.0): the share of the places that struct dvbridge_measured_picture's dark leaves out: at 3840x2160 8 of 17280 */
#define DVBRIDGE_MEASURED_DARK 0.0005f

/* What a picture is sent with */
struct dvbridge_measured_l1 {
    bool measured; /* from measurements (else nothing was measured yet: none) */
    bool refresh;  /* the picture is the first of a scene */
    unsigned min_pq, max_pq, avg_pq;  /* level 1, as a level 1 block carries it, clamped as dovi_tool clamps one
                                       * (Hades: the floor of the average, params.avg_floor) */
    unsigned area[4]; /* level 5: the offsets left, right, top, bottom, in pixels of the picture */
    /* Hades: the brightest of the scene up to the picture taken, without the pictures measured after it (max_pq
     * holds those too), clamped as max_pq; 0: none yet. Not in the metadata: for a mapping that follows a light on
     * the picture that brings it (dvbridge_scene_map.h). */
    unsigned shown_max_pq;
    /* Hades: the pictures measured after it that are of its scene (none where it was not measured in time), nearest
     * first, and the brightest of the scene up to each of them, clamped as max_pq (the last one is max_pq). Not in
     * the metadata: for a mapping that rises over the pictures before a light it knows is coming
     * (dvbridge_scene_map.h). */
    unsigned ahead_n;
    unsigned ahead_max_pq[DVBRIDGE_MEASURED_AHEAD_MAX];
    /* Hades: a cut was found among the pictures measured after it: its scene ends within them (a flash or a flicker
     * of a few pictures, or a shot as short). Not in the metadata: for a dynamic target that does not take the
     * average of such a scene (dvbridge_scene_map.h). */
    bool ahead_cut;
    /* Hades: the brightest of the picture taken alone, clamped as max_pq; 0: a black one, or one that was not measured
     * in time. Not in the metadata: for a mapping that the user lets fall within a scene (dvbridge_scene_map.h). */
    unsigned own_max_pq;
    /* Hades (3.0): the darkest of the picture taken alone (struct dvbridge_measured_picture), PQ; under 0: a black one,
     * or one that was not measured in time. And whether a text was left out of it. Not in the metadata. */
    float own_dark;
    bool own_burnt;
    /* Hades (3.0): the brightest of the picture taken alone as it was measured, PQ, without the floor that own_max_pq has;
     * under 0: it was not measured in time. Not in the metadata: for who watches how the mapping follows the film. */
    float own_light;
};

struct dvbridge_measured;
/* params: NULL for the defaults (dvbridge_measured_default_params) */
struct dvbridge_measured *dvbridge_measured_create(const struct dvbridge_measured_params *params);
void dvbridge_measured_destroy(struct dvbridge_measured *m);
/* A seek, or a new stream: what was measured goes; the active area stays only with keep_area (the same stream) */
void dvbridge_measured_reset(struct dvbridge_measured *m, bool keep_area);
extern const struct dvbridge_measured_params dvbridge_measured_default_params;

/* The picture of what the GPU measured, over the rows of the active area known now (the area grows with it) */
bool dvbridge_measured_reduce(struct dvbridge_measured *m, const struct dvbridge_measured_raw *raw,
                              struct dvbridge_measured_picture *picture);
/* A picture measured, in the order of presentation (one with the time of one given before replaces it) */
void dvbridge_measured_add(struct dvbridge_measured *m, const struct dvbridge_measured_picture *picture);
/* The metadata of the picture of pts, which is presented now: pictures before it that were given and not taken
 * (not presented, or measured too late for their presentation) go into the scene as they were, and a cut among
 * them refreshes the scene on this picture (a cut found late). false: it was not measured; *l1 then holds what
 * was sent last (measured false when nothing was), with a refresh only for such a cut. */
bool dvbridge_measured_take(struct dvbridge_measured *m, double pts, struct dvbridge_measured_l1 *l1);
/* The same where the caller knows that the picture of pts starts a scene (HDR10+ sent as Dolby Vision, at a cut of
 * its HDR10+ metadata or where the measurement takes over from them: CDVHdr10PlusFill): it starts one, whatever the
 * measurement says, and the pictures given before it and not taken go into the scene before. Hades: the cut is
 * kept with its time: where that picture was not measured in time, it starts the scene when it goes into one
 * (measured late), or the first picture after it does where it never does; a picture before it that is measured
 * late goes into the scene before, without the cut (also where it comes after this call). */
bool dvbridge_measured_take_cut(struct dvbridge_measured *m, double pts, struct dvbridge_measured_l1 *l1);
/* The block columns that the next measurements are to be made over: those of the active area known now, all
 * of them before any is known */
void dvbridge_measured_window(const struct dvbridge_measured *m, int blocks_w, int window[2]);

struct AVDOVIMetadata;
struct AVMasteringDisplayMetadata;
struct AVContentLightMetadata;
/* The metadata that a picture of such a stream carries from its decoder (dvbridge_profile81_metadata(): profile 8.1,
 * identity mapping, the mastering display as the source range), with level 1 from the static metadata until it is
 * measured: max PQ(MaxCLL) (or of the mastering display's peak), average PQ(MaxFALL), clamped as dovi_tool clamps
 * one. NULL without the luminance of the mastering display: no Dolby Vision. */
struct AVDOVIMetadata *dvbridge_measured_placeholder(const struct AVMasteringDisplayMetadata *mastering,
                                                     const struct AVContentLightMetadata *light, size_t *size);
/* Hades: the same for an HLG video sent as Dolby Vision (DVBRIDGE_BASE_HLG_TO_PQ,
   dvbridge_render.h), which has no
 * mastering display to take the source range from: that of the reference HLG display of BT.2100,
 * 1000 cd/m2
 * (DVBRIDGE_HLG_NOMINAL_PEAK) over a black of 0, the picture that goes out being made for it. Level
 * 1 from that
 * peak until the picture is measured. */
struct AVDOVIMetadata *dvbridge_measured_placeholder_hlg(size_t *size);
/* Hades: what a picture in IPT-PQ-c2 (the base layer of profiles 5, 10.0 and 20.0) is composed with while the metadata
 * of its own (RPU) are missing: those of the last picture that had them, without what they say of its scene (the
 * blocks of levels 1 to 5, 8 and 10; the ones that say something of the whole film stay). NULL without memory or
 * for metadata that cannot be read. */
struct AVDOVIMetadata *dvbridge_without_scene(const struct AVDOVIMetadata *last, size_t size);
/* ... and where none ever came: the matrices of IPT-PQ-c2, which are the same in every such film, and the codes taken
 * as they are, in full range; or, narrow, from the narrow range of BT.2100 to the full one, as the RPU of the 3D films
 * made for the Vision Pro does (profile 20; that of dovi_tool's tests gives these very coefficients). The source range
 * is that of the mastering display, or up to 4000 cd/m2 where none is known, so that nothing is clipped. The colours
 * are approximate: what the film's own curves did to them is not known. */
struct AVDOVIMetadata *dvbridge_ipt_placeholder(const struct AVMasteringDisplayMetadata *mastering,
                                                const struct AVContentLightMetadata *light, bool narrow, size_t *size);
/* The metadata of a picture made from those, as it is presented: its level 1 block, its scene refresh and its level
 * 5 block (added, or replaced) from l1. false: they cannot take it (no level 1 block, no room). */
bool dvbridge_measured_apply(struct AVDOVIMetadata *metadata, size_t size, const struct dvbridge_measured_l1 *l1);
/* The same with the level 1 block and the scene refresh only: a level 5 block is left as the metadata have it, or
 * none (HDR10+ sent as Dolby Vision, whose metadata of its own carry none: the active area does not change with the
 * source of a scene's level 1) */
bool dvbridge_measured_apply_level1(struct AVDOVIMetadata *metadata, size_t size,
                                    const struct dvbridge_measured_l1 *l1);

#ifdef __cplusplus
}
#endif
#endif
