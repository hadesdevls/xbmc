/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_HDR10PLUS_H
#define DVBRIDGE_HDR10PLUS_H
/* Hades: Dolby Vision metadata made from the HDR10+ metadata of a picture (SMPTE ST 2094-40:2020), for a display
 * that takes Dolby Vision and not HDR10+. What is made is what an RPU of profile 8.1 says of a picture that is
 * the HDR10 picture itself: an identity mapping (the picture is not changed), the colour of BT.2020 PQ, the
 * mastering display as the source range, and a level 1 block with the range of the scene that the HDR10+
 * statistics describe. Nothing is invented: the level 1 block is a translation of what the studio's HDR10+
 * metadata measures, and what HDR10+ has no counterpart for is left out (see dvbridge_hdr10plus_level1()).
 * The rule for the level 1 block from HDR10+ statistics, and the profile 8.1 defaults, follow dovi_tool's
 * generator (MIT, read as data); the average is made otherwise, measured (see below). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <libavutil/dovi_meta.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>

#include "dvbridge_hdr10plus_map.h"

#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_hdr10plus_l1 {
    /* the level 1 block, as 12-bit PQ codes: min, max and average, clamped as dovi_tool clamps a
     * level 1 block that it makes for CM v2.9 (min at most 12, max at least 2081, the average from
     * 819 to max - 1) */
    unsigned min_pq, max_pq, avg_pq;
    /* ... and before that clamp (for the tests): the brightest (dvbridge_hdr10plus_level1()) and the estimated
     * average */
    unsigned max_measured, avg_measured;
    unsigned knots; /* the points of the distribution that were taken */
};

/* The level 1 block of a picture from its HDR10+ metadata (the statistics of processing window 0, the whole
 * picture). ST 2094-10:2021 6.1 defines level 1 on the picture (min and max of minRGB and maxRGB, and the mean of
 * maxRGB, in PQ); HDR10+ carries, in linear light, MaxSCL (the maximum of each component), AverageMaxRGB (the mean
 * of maxRGB) and percentiles of maxRGB (ST 2094-40 8.3 to 8.5). They are taken so:
 *  - max: PQ of the brightest: the highest MaxSCL, or, where every MaxSCL is 0 (not given), the last percentile of
 *    maxRGB, as ST 2094-40 B.3 takes it; never below that last percentile. From MaxSCL it is never below a pixel of
 *    the picture: nothing is clipped by it.
 *  - min: 0, as dovi_tool makes it: HDR10+ has no minimum.
 *  - average: the mean over the picture of PQ(maxRGB), from the percentiles: the quantile function goes through
 *    them, linear in PQ between them, and from the last one to the brightest. Between the 95th and the last
 *    one, where the points are farthest apart (99.98: ST 2094-40 8.5.3 and 8.5.4 have the entry at 99 made at
 *    99.98 percent), it is shaped as t^k in PQ, with k such that the linear mean of the quantile function is the
 *    AverageMaxRGB that HDR10+ gives exactly. (dovi_tool takes PQ of AverageMaxRGB, the PQ of the linear mean,
 *    which is higher than the mean in PQ. Measured on 166 pictures of four test streams, against the level 1 of ST
 *    2094-10 computed on the pictures themselves: that rule 112 codes too high on average and up to 512; this
 *    one 11 codes off on average, 9 too low.)
 * The entries at 5 and 10 percent of ApplicationVersion 1, which are not percentiles (ST 2094-40 8.5.4: 0 and
 * 0.00255), are left out. false: no level 1 block can be made (no distribution, percentages that do not ascend,
 * percentiles that go down, values out of range, or no brightest in a picture with light: every MaxSCL and the last
 * percentile 0 and the average above 0); the picture then has no Dolby Vision metadata of its own. A picture whose
 * statistics are all 0 is black: its block is that of a black picture (the clamp's 2081 and 819). */
bool dvbridge_hdr10plus_level1(const AVDynamicHDRPlus *metadata, struct dvbridge_hdr10plus_l1 *l1);

/* Whether a picture's HDR10+ metadata are of the scene of the one before, as hdr10plus_tool tells its scenes:
 * the same luminance parameters (MaxSCL, AverageMaxRGB and the distribution of each window), number of
 * windows and targeted system display maximum luminance, and, where a curve is carried, the same curve. */
bool dvbridge_hdr10plus_same_scene(const AVDynamicHDRPlus *a, const AVDynamicHDRPlus *b);

/* The Dolby Vision metadata of the picture (av_free() it; *size its bytes): profile 8.1 over a 10-bit base layer,
 * identity mapping, BT.2020 PQ as dovi_tool's profile 8.1 has it, the source range of the mastering display (PQ
 * codes; at most 0.001 cd/m2 is 7, as dovi_tool has it), level 1, level 5 (the whole picture) and level 6 (the static
 * metadata). CM v2.9: no trims, no CM v4.0 blocks. NULL without the luminance of the mastering display. */
AVDOVIMetadata *dvbridge_hdr10plus_metadata(const struct dvbridge_hdr10plus_l1 *l1,
                                            const AVMasteringDisplayMetadata *mastering,
                                            const AVContentLightMetadata *light, bool scene_refresh,
                                            size_t *size);

/* The same with a level 1 block given (12-bit PQ codes) and a level 5 block of area (the offsets left, right, top,
 * bottom, in pixels of the picture; NULL: the whole picture, all four 0): for HDR10 measured as Dolby Vision
 * (dvbridge_measured.h). (Hades: the level 5 block is there without area too: these are Hades' own metadata, and the
 * serializer makes none for metadata without one where the picture fills the raster, dvbridge_dv_made_area().) */
AVDOVIMetadata *dvbridge_profile81_metadata(unsigned min_pq, unsigned max_pq, unsigned avg_pq, const unsigned area[4],
                                            const AVMasteringDisplayMetadata *mastering,
                                            const AVContentLightMetadata *light, bool scene_refresh, size_t *size);

/* What a decoder keeps of a stream from one picture to the next, to make the metadata of each
 * (dvbridge_hdr10plus_next()): made once a scene. */
struct dvbridge_hdr10plus_scene;
struct dvbridge_hdr10plus_scene *dvbridge_hdr10plus_scene_create(void);
void dvbridge_hdr10plus_scene_destroy(struct dvbridge_hdr10plus_scene *scene);
/* A seek, or a new stream: the next picture refreshes the scene, and none gets metadata from before. */
void dvbridge_hdr10plus_scene_reset(struct dvbridge_hdr10plus_scene *scene);
/* The metadata of the next picture (NULL: none), owned by scene until the next call (the caller copies them), from
 * its own HDR10+ metadata and the static metadata of the stream (the luminance of the mastering display is needed):
 * made when its scene is another than the last one made (with a scene refresh), the same bytes as for the picture
 * before when it is of that scene (without one). A picture without HDR10+ metadata of its own, or with metadata
 * from which no level 1 block can be made (dvbridge_hdr10plus_level1()), or without the mastering display, gets the
 * last metadata made, *repeated: as FFmpeg's HEVC decoder gives the last RPU to a picture without one, so that it
 * counts as a picture without metadata of its own. NULL when nothing was made yet. */
const AVDOVIMetadata *dvbridge_hdr10plus_next(struct dvbridge_hdr10plus_scene *scene,
                                              const AVDynamicHDRPlus *hdr10plus,
                                              const AVMasteringDisplayMetadata *mastering,
                                              const AVContentLightMetadata *light, size_t *size,
                                              bool *repeated);

/* What a picture is, for HDR10+ sent as Dolby Vision where the stream's statistics are missing (the window system
 * measures those pictures: CDVHdr10PlusFill): its metadata are made from its own HDR10+ metadata (OWN); it has HDR10+
 * metadata from which none can be made (INCOMPLETE: no level 1 block, dvbridge_hdr10plus_level1(), or no luminance of
 * the mastering display); it has no HDR10+ metadata (NONE). With CUT, the picture is the first of a scene of its HDR10+
 * metadata: for one of its own, its metadata carry the scene refresh; for an incomplete one, its HDR10+ metadata are
 * another scene (dvbridge_hdr10plus_same_scene()) than those of the last picture that had any, or none had any since
 * the last reset. Never for one without: nothing there tells a scene. */
#define DVBRIDGE_HDR10PLUS_OWN 1u
#define DVBRIDGE_HDR10PLUS_INCOMPLETE 2u
#define DVBRIDGE_HDR10PLUS_NONE 3u
#define DVBRIDGE_HDR10PLUS_KIND 0x0fu
#define DVBRIDGE_HDR10PLUS_CUT 0x10u
/* dvbridge_hdr10plus_next(), the same metadata, and *of (may be NULL) what the picture is (above) */
const AVDOVIMetadata *dvbridge_hdr10plus_next_of(struct dvbridge_hdr10plus_scene *scene,
                                                 const AVDynamicHDRPlus *hdr10plus,
                                                 const AVMasteringDisplayMetadata *mastering,
                                                 const AVContentLightMetadata *light, size_t *size,
                                                 bool *repeated, unsigned *of);

/* Hades: the HDR10+ metadata of a picture that the bridge maps to a display itself, as the mapping takes them
 * (dvbridge_hdr10plus_map.h), from those of processing window 0. false, and *out all 0, where there are no
 * statistics to map by: no metadata or no window, an application version above 1 (ST 2094-40 9.1: 0 or 1), a
 * value out of its range (8.3 to 8.5: [0, 1] of 10000 cd/m2), no brightest (every MaxSCL 0 and no last
 * percentile above 0) or an average of maxRGB of 0; *why then says which (a fixed text). The tone curve is
 * taken where the metadata carry one (tone_mapping_flag) that ST 2094-40 allows: a targeted system display of
 * 1 to 10000 cd/m2 (7.1), at most 15 anchors and at most 9 in application version 1 (8.7.3), every value in
 * [0, 1] (8.7.2, 8.7.3), and a curve that never goes down (the condition of 8.7.4, equation (2): f_N checked at
 * 1025 points of s where its anchors go down anywhere). A curve that is not taken leaves the statistics
 * (out->curve false) and *curve_why says why (NULL: there was none). why and curve_why may be NULL. */
bool dvbridge_hdr10plus_plain(const AVDynamicHDRPlus *metadata, struct dvbridge_plain_hdr10plus *out,
                              const char **why, const char **curve_why);

/* The units of an access unit (a length of length_size bytes before each, or start codes with 0), each to
 * found(unit, size, context) from its header, until it returns false (dvbridge_rpu_units()): for the probe of a
 * stream's HDR10+ metadata, which reads its SEI with Kodi's own parser. */
void dvbridge_hdr10plus_units(const uint8_t *data, size_t size, int length_size,
                              bool (*found)(const uint8_t *unit, size_t size, void *context), void *context);

#ifdef __cplusplus
}
#endif
#endif
