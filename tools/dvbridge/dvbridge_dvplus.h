/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_DVPLUS_H
#define DVBRIDGE_DVPLUS_H
/* Hades: Dolby Vision sent as HDR10+, for a display that takes HDR10+ and not Dolby Vision. The picture is the one
 * of "Dolby Vision as HDR10" (dvbridge_render_hdr10(): the base layer, the RPU and, where it is drawn, the residual
 * of the enhancement layer, in BT.2020 with PQ and without tone mapping), and with each frame go HDR10+ dynamic
 * metadata (SMPTE ST 2094-40:2020, application version 1, one processing window: the whole picture) that describe
 * that picture, measured from it by Hades. Only what HDR10+ calls the luminance parameters is made: the average of
 * maxRGB and the distribution of maxRGB, in linear light, and in application version 1 the two values of luminance
 * that its places of 5 and 10 percent carry (below). No tone mapping curve (no Bezier curve, no knee point) is
 * made: a curve would be a grade that nobody made, and HDR10+ without one is profile A, whose targeted system display
 * maximum luminance is 0 (hdr10plus_tool, MIT, read as data: hdr10plus/src/metadata.rs, validate(): "Invalid
 * targeted_system_display_maximum_luminance for profile A, must be zero"; its profile A sample has 0, its profile B
 * sample 400 with its curve). The display maps the picture with them, as it maps an HDR10+ film.
 *
 * Scenes: HDR10+ metadata are made per scene, and a Dolby Vision stream says where its scenes are: each RPU carries
 * the level 1 block of its scene (the colourist's shots, measured by the studio's tools on the whole shot) and a
 * scene refresh flag. A picture starts a scene when its level 1 block is not that of the picture before, or when its
 * scene refresh flag is set and the one before was not (a stream that sets it on every picture has its scenes in
 * level 1). Nothing is detected in the picture: the cuts are the colourist's.
 *
 * Measured, without waiting: the picture of a frame is sampled on the GPU after it is drawn (dvbridge_dvplus_gl.h) and
 * read back when the GPU has finished it, a frame or more later; the metadata of a frame are decided before it is
 * drawn, from what was measured of the pictures of its scene before it: the statistics of all of its pictures measured
 * so far, pooled (every sample of every picture counts once, as a scene's statistics are those of all of its pixels).
 * The first picture of a scene, of which nothing is measured yet, waits for its own measurement where that comes before
 * the next vblank (dvbridge_dvplus_wait_budget(), dvbridge_dvplus_present_again()); where it does not, it goes out with
 * the metadata of the scene before (nothing is made up for it: an estimate from its level 1 block was measured worse).
 * Within a scene they change only when a value that the HDR10+ InfoFrame carries (in units of 16 cd/m2) would change
 * and the value itself has moved by more than params.pq_step in PQ, and then only params.interval measured pictures
 * after the last change, unless a value moves by more than params.big_step: the display's mapping is not moved by every
 * picture, nor by a value that wavers at the edge of a code. Measured on Cosmos Laundromat (17 520 pictures, the 100
 * scenes of its Dolby Vision metadata) against the ideal (each scene's statistics with all of its pictures known, from
 * every pixel, in float64): 2.9 codes off on average over the eight values, the first pictures of scenes 6.2 (14.8 with
 * the scene before, 31.9 from level 1), 31 changes within a scene per 1000 pictures; a picture measured on its own (no
 * scenes, the picture waiting for the GPU, as the fork of CroqueMr does) 4.7 codes and 539 changes.
 *
 * This part decides; it holds no GL, so that a test runs it on the host. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The histogram of maxRGB of a picture: PQ in 4096 bins (bin b holds [b / 4096, (b + 1) / 4096)); at 1000 cd/m2 a
 * bin is about 2 cd/m2 wide, at 4000 cd/m2 about 8, under the 16 cd/m2 of the InfoFrame's values */
#define DVBRIDGE_DVPLUS_BINS 4096
/* The nine places of the distribution of maxRGB, as the InfoFrame carries them (KODI::UTILS::HDR10PLUS::
 * VSIF_PERCENTAGES): 1, 5, 10, 25, 50, 75, 90, 95 and 99 percent, the last one made at 99.98 percent (ST 2094-40
 * 8.5.3, as dvbridge_hdr10plus.h reads it). In application version 0 every place carries its percentile of maxRGB,
 * measured. In application version 1 two places carry something else, as the HDR10+ LLC specification defines them
 * (its text as quietvoid quoted it in the CoreELEC forum, thread 51770, post 369; the specification itself is given
 * to adopters only and is not here):
 *  - the place of 5 percent, DistributionY99: the highest, in the scene, of the 99.99th percentile of the linear
 *    luminance of each picture, a luminance in the units of the others (DVBRIDGE_DVPLUS_Y99_QUANTILE);
 *  - the place of 10 percent, DistributionY100nit: the average, in the scene, of the percentage (0 to 100) of the
 *    pixels of each picture whose luminance is at most 100 cd/m2 (DVBRIDGE_DVPLUS_DARK_NITS), which the InfoFrame
 *    carries as it is coded (KODI::UTILS::HDR10PLUS::MakeVsif()).
 * The luminance is that of BT.2020, of the linear R, G and B of the picture (ITU-R BT.2020: 0.2627 R + 0.6780 G +
 * 0.0593 B), measured on the GPU from the same samples as maxRGB (dvbridge_dvplus_gl.h). What a licensed player
 * sends with films of version 1 fits the place of 10 percent: 78 to 100 there (cinema-ONE, three films measured on
 * its HDMI output, issue 10 of LibreELEC Hades); in 1.0 RC5 Hades put the percentile of maxRGB there, which as coded
 * in version 1 is in units of 0.1 cd/m2 and clamped to 255. Until 1.0 RC4 it put 0 and 0.00255 in the two places.
 * The place of 5 percent differs between titles (hdr10plus_tool's samples carry a value near the peak there, as the
 * definition has it; the licensed player's three films one between their 1 and 25 percent): the definition is
 * followed. */
#define DVBRIDGE_DVPLUS_PLACES 9
extern const uint8_t dvbridge_dvplus_percentages[DVBRIDGE_DVPLUS_PLACES];
#define DVBRIDGE_DVPLUS_Y99_QUANTILE 0.9999
#define DVBRIDGE_DVPLUS_DARK_NITS 100.0

/* What is measured of one picture: the maxRGB and the luminance of each of its samples */
struct dvbridge_dvplus_picture {
    double pts;
    uint32_t count;
    double sum; /* of maxRGB, cd/m2 */
    uint32_t hist[DVBRIDGE_DVPLUS_BINS];
    uint32_t luminance_hist[DVBRIDGE_DVPLUS_BINS]; /* of the luminance, PQ, the same bins */
    uint32_t dark; /* samples whose luminance is at most DVBRIDGE_DVPLUS_DARK_NITS */
};

/* The luminance parameters sent with a picture, in the units of ST 2094-40 (1/100000 of 10000 cd/m2: 0.1 cd/m2) */
struct dvbridge_dvplus_stats {
    unsigned average;                             /* average_maxrgb */
    unsigned percentiles[DVBRIDGE_DVPLUS_PLACES]; /* at dvbridge_dvplus_percentages, each measured */
    unsigned maxrgb; /* the highest maxRGB sampled; the InfoFrame does not carry MaxSCL, this is for the log */
    /* what the places of 5 and 10 percent carry in application version 1: DistributionY99, 1/100000, and
     * DistributionY100nit, 0 to 100 */
    unsigned y99, y100nit;
};

/* What a picture's RPU says of its scene */
struct dvbridge_dvplus_rpu {
    bool level1;                   /* it has a level 1 block */
    unsigned min_pq, max_pq, avg_pq; /* ... its values (12-bit PQ) */
    bool refresh;                  /* scene_refresh_flag */
};

struct dvbridge_dvplus_params {
    /* within a scene, the metadata sent change only when a value of the InfoFrame (16 cd/m2 units) would change by
     * more than this */
    unsigned hysteresis;
    /* ... and only when the value itself moves by more than this in PQ (12-bit codes; 0: any move) */
    unsigned pq_step;
    /* pictures presented in a row without a measurement taken: from there on nothing is sent (the display is sent
     * HDR10) until a measurement comes again */
    unsigned lost;
    /* within a scene, measured pictures since the last change before the next one may be made (0: any time), unless a
     * value moves by more than big_step in PQ (12-bit codes; 0: never) */
    unsigned interval, big_step;
};
extern const struct dvbridge_dvplus_params dvbridge_dvplus_default_params;

struct dvbridge_dvplus;
/* params: NULL for the defaults */
struct dvbridge_dvplus *dvbridge_dvplus_create(const struct dvbridge_dvplus_params *params);
void dvbridge_dvplus_destroy(struct dvbridge_dvplus *m);
/* A seek, or a new stream: nothing of before is sent or kept */
void dvbridge_dvplus_reset(struct dvbridge_dvplus *m);

/* The scene of a picture from its Dolby Vision metadata (an AVDOVIMetadata of FFmpeg, size bytes): false when they
 * are not that (then the picture counts as one without an RPU: no level 1, no refresh) */
bool dvbridge_dvplus_rpu_of(const void *metadata, size_t size, struct dvbridge_dvplus_rpu *rpu);

/* The part of the place of a picture that is the film's, where its samples are taken: the active area that the level
 * 5 block of its Dolby Vision metadata gives (read as dvbridge_dv_margins() reads it: as offsets of the picture of
 * width x height, and as those of a 3840x2160 master that it was cropped or scaled from, the smaller margin of the two
 * on each side), within the part of the picture that is shown (src: x0, y0, x1, y1, in its samples) at its place (dst:
 * x, y, w, h, in pixels of the output); area: x, y, w, h. The bars of a film coded with them are not of the film: the
 * same film coded without them is shown the same way, and is described the same way. The whole place without a level
 * 5 block, or where its offsets fit no reading. */
void dvbridge_dvplus_area(const void *metadata, size_t size, int width, int height, const float src[4],
                          const int dst[4], int area[4]);

/* A picture into what is measured of it: count samples, the maxRGB of each in codes and its luminance in luminance,
 * PQ in 1/65535 (a picture starts with count 0: zero it, and set pts). luminance NULL (a test of maxRGB alone): each
 * sample's luminance is taken as its maxRGB, which it never exceeds. */
void dvbridge_dvplus_picture_add(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_picture *picture,
                                 const uint16_t *codes, const uint16_t *luminance, size_t count);

/* The application version of the metadata that go out (CWinSystemGbm::HDR10PlusOutputVersion(); 1 until it is set,
 * any other than 0 is taken as 1): in version 1 a move of DistributionY99 or DistributionY100nit is a move of what is
 * sent, as a move of a percentile is (in version 0 those places carry percentiles, and only those count). */
void dvbridge_dvplus_set_version(struct dvbridge_dvplus *m, int version);

/* A picture is presented now (before it is drawn): its pts and what its RPU says of its scene. true: *stats are what
 * goes out with it; false: nothing (nothing is measured of any scene yet, or measurements stopped coming). The same
 * pts again (the picture shown again) is given the same. *refresh (may be NULL): the picture starts a scene. */
bool dvbridge_dvplus_present(struct dvbridge_dvplus *m, double pts, const struct dvbridge_dvplus_rpu *rpu,
                             struct dvbridge_dvplus_stats *stats, bool *refresh);
/* What was measured of a picture presented before (by its pts): into its scene, where that is the scene of now (a
 * picture of a scene that has ended adds nothing). false: it was not taken. */
bool dvbridge_dvplus_measured(struct dvbridge_dvplus *m, const struct dvbridge_dvplus_picture *picture);
/* The picture presented last (pts), once its own measurement was taken after it was presented (the first picture of
 * a scene that waited for it): what goes out with it from now on, made again from what is measured now, also when it is
 * shown again. false: nothing (it is not the picture presented last, or nothing is to be sent). */
bool dvbridge_dvplus_present_again(struct dvbridge_dvplus *m, double pts, struct dvbridge_dvplus_stats *stats);
/* What goes out with the next picture of the scene of now, as it stands (false: nothing): for the log, and for a
 * test that takes a picture's own measurement before it is presented */
bool dvbridge_dvplus_sent(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_stats *stats);

/* The HDR10+ metadata of stats, as FFmpeg's AVDynamicHDRPlus (for KODI::UTILS::HDR10PLUS::MakeVsif(), which codes the
 * InfoFrame of a film's own metadata the same way): application version 1, one processing window, the luminance
 * parameters, no tone mapping and a targeted system display maximum luminance of 0 (profile A); MaxSCL, which the
 * InfoFrame does not carry, is the highest maxRGB sampled for all three components, and the fraction of bright pixels
 * 0 (not measured; nor carried) */
struct AVDynamicHDRPlus;
void dvbridge_dvplus_metadata(const struct dvbridge_dvplus_stats *stats, struct AVDynamicHDRPlus *out);
/* ... of application version 0 or 1 (another is taken as 1): the one a display of version 0 takes, 1 for one of
 * version 1 or later (CWinSystemGbm::HDR10PlusOutputVersion()). In version 0 every place carries its percentile of
 * maxRGB; in version 1 the place of 5 percent carries y99 and that of 10 percent y100nit (above). */
void dvbridge_dvplus_metadata_version(const struct dvbridge_dvplus_stats *stats, int version,
                                      struct AVDynamicHDRPlus *out);

/* Provisional statistics of a picture not measured yet, from the level 1 block of its RPU alone (false without one):
 * the quantile function linear in PQ from min_pq through avg_pq at the median to max_pq, the average of maxRGB of
 * that function, its peak max_pq. Far from what the picture holds (29 codes of the InfoFrame on average against 2.9
 * measured, in the bench of 1.0 RC4), so used only where HDR10+ must be in a commit before any measurement can be
 * (CWinSystemGbmGLESContext::DVPlusModeStart(): i915 at 2160p24, 25 and 30), and replaced by the first measurement.
 * The level 1 block knows maxRGB only: y99 and y100nit are those of that function taken as the luminance (an upper
 * bound of DistributionY99, a lower one of DistributionY100nit, as the luminance never exceeds maxRGB). */
bool dvbridge_dvplus_provisional(const struct dvbridge_dvplus_rpu *rpu, struct dvbridge_dvplus_stats *stats);

/* The statistics of a histogram, as the module makes them (for the tests): hist of bins entries over [0, 1] in PQ,
 * count samples, sum of their maxRGB in cd/m2 (y99 and y100nit, which are of a scene's pictures, are left 0) */
void dvbridge_dvplus_stats_of(const uint64_t *hist, unsigned bins, uint64_t count, double sum,
                              struct dvbridge_dvplus_stats *stats);
/* A value in 1/100000 as the InfoFrame carries it: units of 16 cd/m2, rounded, 255 at most
 * (KODI::UTILS::HDR10PLUS::CodedMaxRgb()) */
unsigned dvbridge_dvplus_vsif_code(unsigned value);
/* cd/m2 of a PQ value (SMPTE ST 2084) */
double dvbridge_dvplus_nits(double pq);

/* How long the first picture of a scene may wait for its own measurement (ns; 0 or less: not at all): until margin
 * before the next vblank, the one after now of those of period from the last one (last_vblank, both on the clock of
 * now). Its commit is then made by that vblank, as without waiting, where the GPU has finished the frame in time: the
 * flip of a frame waits for its GPU work anyway (its in-fence), and what waiting adds is the time from the end of that
 * work to the commit (the samples read, the statistics, the InfoFrame), which margin covers. The vblank the frame flips
 * at may be a later one (its flip waits for the one of the frame before): then this is less than it could wait,
 * never more. Nothing without a vblank of the last second or a period. */
int64_t dvbridge_dvplus_wait_budget(int64_t now, int64_t last_vblank, int64_t period, int64_t margin);
#define DVBRIDGE_DVPLUS_WAIT_MARGIN 4000000 /* ns */

/* What the module counted, for the log: pictures presented with metadata, without, scenes started, changes of the
 * metadata within a scene, measurements taken and dropped (of a scene that had ended, or not presented) */
struct dvbridge_dvplus_counts {
    unsigned sent, unsent, scenes, changes, measured, dropped;
};
void dvbridge_dvplus_get_counts(const struct dvbridge_dvplus *m, struct dvbridge_dvplus_counts *counts);

#ifdef __cplusplus
}
#endif
#endif
