/*
 *  From the Dolby Vision module (dvbridge) of CroqueMr's Dolby Vision fork of LibreELEC
 *  (kodi-9990-native-dv), whose author offers his original contributions under GPL-2.0-or-later
 *  (CB1/docs/GPL2-MIGRATION.md and ADAPTER-MIGRATION.md of github.com/CroqueMr/libreelec-x86-DV).
 *  Changes: Copyright (C) 2026 Hades.
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_PLACEBO_H
#define DVBRIDGE_PLACEBO_H
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <libplacebo/colorspace.h>
#include <libplacebo/shaders/colorspace.h>
#include "dvbridge_core.h"
#include "dvbridge_shape.h"
#include "dvbridge_trims.h"
#include "dvbridge_gl_pack.h" /* (Hades: dvbridge_brighter_start_step(); no GL in it) */

struct dvbridge_color {
    struct pl_color_space color;
    struct pl_color_repr repr;
    struct pl_dovi_metadata dovi;
};

/* Hades: what an HDR10 output says of a picture reconstructed with this metadata, which is the
 * picture as it was mastered. From the level 6 block when the metadata has one. Without it, the
 * luminance range of the source as the metadata gives it, and the light levels not known; with
 * one of light levels alone ({0, 0, MaxCLL, MaxFALL}), that range and those light levels.
 * Every value fits the 16 bits it has in the HDMI infoframe. */
struct dvbridge_hdr10_static {
    bool level6;            /* the mastering display taken from a level 6 block */
    unsigned max_luminance; /* of the mastering display, cd/m2: 1 to 10000 */
    unsigned min_luminance; /* ... in 0.0001 cd/m2: at most 65535 */
    unsigned max_cll;       /* cd/m2, at most 10000; 0: not known */
    unsigned max_fall;      /* cd/m2, at most max_cll when that is known; 0: not known */
};
bool dvbridge_hdr10_static(struct dvbridge_hdr10_static *out, const void *metadata, size_t bytes);

/* Hades: the picture for output as HDR10 mapped to the display it goes to, for displays that map
 * HDR10 poorly (projectors above all). Off (the default): the picture as it was mastered, which
 * the display maps; nothing of this is used. On: libplacebo's own tone mapping (Hades: for Dolby
 * Vision, libplacebo's spline by default; the curve of SMPTE ST 2094-10 Annex B.2, the BT.2390 EETF
 * with the knee of the report, or with libplacebo's knee where the user chooses it:
 * dvbridge_hdr10_curve_of_setting()) guided scene by scene by the level 1 metadata of the picture (the maximum and the average
 * of the shot, in PQ), and its perceptual gamut mapping, to the peak and the gamut of the display,
 * with nothing above that peak. The black of the source is kept, or taken to the display's where
 * that is set (dvbridge_hdr10_mapping::black). How the tones below the peak change depends on the
 * curve (BT.2390 with the report's knee: not at all below the knee); libplacebo's lowering of a
 * whole shot whose brightest is above the peak (a virtual target between the two) is not asked for
 * (pl_color_map_params::dynamic_target, libplacebo-9943), but where the user trades for it on a plain HDR10
 * picture (dvbridge_hdr10_mapping::brightness). The creative trims of the metadata:
 * level 2 is applied with the meanings of ETSI TS 103 572 and equation (1) of SMPTE ST 2094-10, in PQ as a
 * licensed decoder applies it, for a display of the target that a level 2 block is for
 * (dvbridge_hdr10_mapping::trims, dvbridge_trims.h); Hades: where no level 2 block is for the display, or the
 * metadata are of content mapping v4.0, the trims of a level 8 block for it, as the decoder reads them (no
 * standard defines level 8: dvbridge_trims.h says what was measured and what is applied). */
enum dvbridge_hdr10_gamut {
    DVBRIDGE_HDR10_GAMUT_BT2020 = 0,
    DVBRIDGE_HDR10_GAMUT_P3_D65 = 1,
    DVBRIDGE_HDR10_GAMUT_BT709 = 2,
    /* Hades: the gamut that dvbridge_hdr10_mapping::target_xy gives: a display's own primaries, as
     * Dolby Vision Low-Latency maps a picture to (the Dolby VSVDB's), inside BT.2020 */
    DVBRIDGE_HDR10_GAMUT_CUSTOM = 3,
};
enum dvbridge_hdr10_curve {
    DVBRIDGE_HDR10_CURVE_SPLINE = 0, /* libplacebo's default tone mapping */
    DVBRIDGE_HDR10_CURVE_BT2390 = 1, /* the EETF of ITU-R BT.2390 */
    /* Hades: the same curve with libplacebo's default knee (KS = 2 maxLum - 1 instead of the
     * report's 1.5 maxLum - 0.5): what the display could show as mastered comes out darker, and
     * what is above its peak keeps more of its gradation. A choice of the user, never a default. */
    DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO = 2,
    /* Hades: the curve of SMPTE ST 2094-10 Annex B.2, the public description of the display mapping that
     * Dolby Vision's metadata is made for: Lm = (c1 + c2 L) / (1 + c3 L) in cd/m2 through three points, the
     * scene's minimum to the display's black, its average to an adaptation point, its maximum to the display's
     * peak (libplacebo's pl_tone_map_st2094_10; the adaptation point is libplacebo's st2094_pick_knee(), as the
     * standard's own example (equation 4) is no curve with a display black of 0: dvbridge_display_mapping() says
     * why). Unlike BT.2390, it does not end flat at the peak: what is brightest in the scene keeps its
     * gradation (a scene of 4000 cd/m2 on a display of 1000: its last 1000 cd/m2 span about 90 cd/m2 instead of
     * 2), and the middle tones of a scene brighter than the display come out darker, as the level 2 trims of
     * the metadata take them to be (ST 2094-10 B.3 gives them on this curve; a licensed decoder's own curve is
     * not of its form: dvbridge_trims.h). For Dolby Vision only: its
     * level 1 gives the average of each scene, which an HDR10 picture lacks. */
    DVBRIDGE_HDR10_CURVE_ST2094_10 = 3,
    /* Hades: libplacebo's spline with the shadows of BT.2390 (shadows_map(), in dvbridge_placebo.c). For Dolby Vision
     * mapped to SDR only: it was made for a display of 100 cd/m2 and measured there. */
    DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS = 4,
};
/* Hades: the knee of the BT.2390 curve, where the EETF of ITU-R BT.2390 puts it: KS = 1.5 maxLum - 0.5 (Report
 * ITU-R BT.2408-9 (03/2026) Annex 5, step 2, the text that BT.2390-12 now refers to for display mapping). It is the
 * knee offset of libplacebo's pl_tone_map_bt2390, whose KS is (1 + offset) maxLum - offset; libplacebo's own
 * default offset is 1.0 (KS = 2 maxLum - 1), which its header says differs from the spec. */
#define DVBRIDGE_BT2390_KNEE_OFFSET 0.5f
/* Hades: this bridge has DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO (for whoever builds against it) */
#define DVBRIDGE_HDR10_CURVE_LIBPLACEBO_KNEE 1
/* Hades: the curves as the log names them */
static inline const char *dvbridge_hdr10_curve_name(enum dvbridge_hdr10_curve curve)
{
    return curve == DVBRIDGE_HDR10_CURVE_BT2390 ? "BT.2390"
           : curve == DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO
               ? "BT.2390 (with libplacebo's knee, KS = 2 maxLum - 1, as chosen)"
           : curve == DVBRIDGE_HDR10_CURVE_ST2094_10      ? "SMPTE ST 2094-10 (Annex B.2)"
           : curve == DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS ? "spline with the shadows kept"
                                                           : "spline";
}
/* Hades: the value of videoscreen.hadesdvhdr10curve that picks the curve by the picture (the default):
 * libplacebo's spline for Dolby Vision, BT.2390 for HDR10, HDR10+ and HLG */
#define DVBRIDGE_HDR10_CURVE_SETTING_AUTO 3
/* Hades: ... and the value that picks SMPTE ST 2094-10 for Dolby Vision (BT.2390 for the others) */
#define DVBRIDGE_HDR10_CURVE_SETTING_ST2094 4
/* Hades: the curve of the setting videoscreen.hadesdvhdr10curve for a picture of Dolby Vision
 * (dolby_vision) or not: 3 (DVBRIDGE_HDR10_CURVE_SETTING_AUTO) libplacebo's spline for Dolby Vision and
 * BT.2390 for the others, 4 (DVBRIDGE_HDR10_CURVE_SETTING_ST2094) SMPTE ST 2094-10 for Dolby Vision and
 * BT.2390 for the others, 1 BT.2390 (the report's knee), 2 BT.2390 with libplacebo's knee, any other
 * value the spline (as before: anything but 1 was the spline).
 * Why the spline for Dolby Vision: a Dolby Vision master mapped to 1000 cd/m2 with each curve, with and
 * without the trim pass, was measured against the studio's own HDR10 grade of the film at 1000 cd/m2
 * (Delta E ITP, one picture of every shot): the spline came closest, with the trim pass closest of all,
 * and closer than SMPTE ST 2094-10 in every band of brightness of the master; BT.2390 keeps as mastered,
 * up to its knee, much of what the grade darkens. */
static inline enum dvbridge_hdr10_curve dvbridge_hdr10_curve_of_setting(int value, bool dolby_vision)
{
    return value == DVBRIDGE_HDR10_CURVE_SETTING_AUTO
               ? (dolby_vision ? DVBRIDGE_HDR10_CURVE_SPLINE : DVBRIDGE_HDR10_CURVE_BT2390)
           : value == DVBRIDGE_HDR10_CURVE_SETTING_ST2094
               ? (dolby_vision ? DVBRIDGE_HDR10_CURVE_ST2094_10 : DVBRIDGE_HDR10_CURVE_BT2390)
           : value == 1 ? DVBRIDGE_HDR10_CURVE_BT2390
           : value == 2 ? DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO
                        : DVBRIDGE_HDR10_CURVE_SPLINE;
}
/* Hades: the default of videoscreen.hadesdvllcurve: libplacebo's spline (0), measured closest to the studio's
 * grade, as for videoscreen.hadesdvhdr10curve (dvbridge_hdr10_curve_of_setting()) */
#define DVBRIDGE_LL_CURVE_SETTING_DEFAULT 0
/* Hades: the curve of the setting videoscreen.hadesdvllcurve (Low-Latency): 1 BT.2390 (the report's knee), 3
 * the curve of SMPTE ST 2094-10 Annex B.2, any other value libplacebo's spline (0, the default) */
static inline enum dvbridge_hdr10_curve dvbridge_ll_curve_of_setting(int value)
{
    return value == 1 ? DVBRIDGE_HDR10_CURVE_BT2390
           : value == 3 ? DVBRIDGE_HDR10_CURVE_ST2094_10
                        : DVBRIDGE_HDR10_CURVE_SPLINE;
}
#define DVBRIDGE_HDR10_PEAK_MIN 10.0f
#define DVBRIDGE_HDR10_PEAK_MAX 10000.0f
/* Hades: the signal the mapped picture is written in. HDR10 (the default, 0): PQ in BT.2020, for a
 * display of the peak and gamut below. SDR: for an output that takes no HDR10 (an SDR display or
 * the panel of a laptop, or HDR turned off), what every SDR picture of Kodi's is there: BT.709
 * primaries and the BT.1886 EOTF of a reference display (black at zero, a pure 2.4 power), its
 * white at the peak, in the gamut BT.709. That is what the picture of a stream whose base layer is
 * no picture by itself (profile 5) needs there: without it, nothing but that base layer, in the
 * wrong colours.
 * Hades: or, for a display that takes SDR in a wider gamut (a projector or a TV that the output tells BT.2020 or
 * DCI-P3 in its colorimetry), an SDR signal of BT.2020 or of DCI-P3 (D65) primaries: the gamut of the mapping is
 * then that container (dvbridge_hdr10_mapping::gamut, DVBRIDGE_SDR_CONTAINERS), the picture is mapped into it
 * directly, by the same perceptual gamut mapping and curve, and nothing of the source that the container holds is
 * clipped to BT.709 on the way. */
#define DVBRIDGE_SDR_MAPPING 1
/* Hades: this bridge maps SDR into the containers BT.2020 and DCI-P3 (D65) as well as BT.709 */
#define DVBRIDGE_SDR_CONTAINERS 1
enum dvbridge_hdr10_target {
    DVBRIDGE_HDR10_TARGET_HDR10 = 0,
    DVBRIDGE_HDR10_TARGET_SDR = 1,
};
/* The white of an SDR output in cd/m2 of the source, for DVBRIDGE_HDR10_TARGET_SDR: the reference
 * white of ITU-R BT.2408, which an SDR picture's white stands for in its conversions (libplacebo's
 * PL_COLOR_SDR_WHITE). A scene that is no brighter goes out as mastered. */
#define DVBRIDGE_SDR_WHITE 203.0f
/* Hades: the display that an SDR output is made for (videoscreen.hadesdvsdrtarget), as the white
   that it
 * shows in cd/m2 and the gamma of its EOTF. REFERENCE is the output as it always was
 * (DVBRIDGE_SDR_WHITE,
 * the pure 2.4 power of BT.1886 with no black). BRIGHT_ROOM is a display that shows white at 300
 * cd/m2 with
 * gamma 2.2: the picture keeps the luminance that it was made for on a brighter display, so its
 * codes are
 * lower. PROJECTOR is one that shows white at 100 cd/m2: the codes are higher and the highlights
 * above its
 * white are compressed (the BT.2390 curve maps the scene to that peak). */
enum dvbridge_sdr_target {
    DVBRIDGE_SDR_TARGET_REFERENCE = 0,
    DVBRIDGE_SDR_TARGET_BRIGHT_ROOM = 1,
    DVBRIDGE_SDR_TARGET_PROJECTOR = 2,
    /* Hades: a display of the white and the gamma that the user sets (dvbridge_sdr_mapping_custom()) */
    DVBRIDGE_SDR_TARGET_CUSTOM = 3,
};
#define DVBRIDGE_SDR_WHITE_BRIGHT_ROOM 300.0f
#define DVBRIDGE_SDR_WHITE_PROJECTOR 100.0f
/* Hades: the white of a custom SDR target, cd/m2, and its gammas: the pure powers that libplacebo has as the
 * EOTF of an SDR signal (PL_COLOR_TRC_GAMMA18 to _GAMMA28), 2.4 being BT.1886's of the reference */
#define DVBRIDGE_SDR_WHITE_MIN 20.0f
#define DVBRIDGE_SDR_WHITE_MAX 1500.0f
#define DVBRIDGE_SDR_GAMMA_MIN 1.8f
#define DVBRIDGE_SDR_GAMMA_MAX 2.8f
struct dvbridge_hdr10_mapping {
    bool enabled;
    float peak;                      /* of the display, cd/m2 (for SDR, its white) */
    /* of the display, inside the BT.2020 signal (SDR: the container of the signal, BT.709, BT.2020 or DCI-P3
     * (D65), whose whole gamut the display is taken to show: dvbridge_sdr_primaries()) */
    enum dvbridge_hdr10_gamut gamut;
    enum dvbridge_hdr10_curve curve;
    /* The gamut of the mastering display, when its metadata gives it (the HDR10 metadata of the
     * stream): where the colours of the picture can be at all. CIE 1931 xy of red, green, blue
     * and white. Not known: the BT.2020 of the signal. */
    bool source_known;
    float source_xy[8];
    /* Hades: the signal of the mapped picture (0, HDR10, where nothing sets it) */
    enum dvbridge_hdr10_target target;
    /* Hades: with DVBRIDGE_HDR10_GAMUT_CUSTOM, the gamut of the display: CIE 1931 xy of red,
     * green, blue and white, inside BT.2020 (of an HDR10 target only; see dvbridge_hdr10_custom_xy()) */
    float target_xy[8];
    /* Hades: the black of the display, cd/m2, of an HDR10 target: the black of the source is taken to it with
     * the black level lift of ITU-R BT.2390, so that what is just above black does not sink into the display's
     * own black: for Dolby Vision Low-Latency (mask_low_latency() in dvbridge_render.c) and, Hades, for a picture
     * mapped for output as HDR10 (dvbridge_render_hdr10_mapping(): Dolby Vision as HDR10 mapped to the display,
     * HDR10 adapted to the display; clamp_to_display()). 0: the black of the source kept, as before, bit for
     * bit. At most DVBRIDGE_HDR10_BLACK_MAX. */
    float black;
    /* Hades: an SDR target with the pure 2.2 power as its EOTF, not BT.1886's 2.4
       (dvbridge_sdr_mapping_for()).
     * Of an SDR target only. false where nothing sets it: as before, bit for bit. */
    bool gamma22;
    /* Hades: an SDR target with the pure power of this gamma as its EOTF (DVBRIDGE_SDR_GAMMA_MIN to _MAX in steps
     * of 0.2; 2.4 is BT.1886's, as the reference has it), for a custom one (dvbridge_sdr_mapping_custom()). Of an
     * SDR target only, without gamma22. 0 where nothing sets it: BT.1886's 2.4, or 2.2 with gamma22, as before,
     * bit for bit. */
    float gamma;
    /* Hades: the trim pass (level 2 or 8) of a picture's metadata is applied where one is for this
       display's peak
     * (dvbridge_trim_select(), dvbridge_trims.h). false where nothing sets it: as before, bit for
     * bit. On by default for an HDR display, off for SDR: dvbridge_hdr10_mapping_set_trims(). */
    bool trims;
    /* Hades: where trims is false, why (DVBRIDGE_TRIMS_OFF_*): for a line of the log, once in a
     * stream, where a block of the metadata is for the display's peak and is not applied. Not a
     * value of the picture. DVBRIDGE_TRIMS_OFF_UNSAID where nothing sets it: nothing looked for,
     * nothing said, as before, bit for bit. */
    int trims_off;
    /* Hades: brighter than mastered (DVBRIDGE_EXPAND_*), a choice that is not the most faithful: a scene whose
     * brightest is below the display's peak is taken up towards it (dvbridge_display_mapping()), for an HDR10
     * target. DVBRIDGE_EXPAND_OFF where nothing sets it: as before, bit for bit; another value counts as it. */
    int expand;
    /* Hades: ... where it starts and how much of its rise it gives (videoscreen.hadesdvbrighterstart and
     * videoscreen.hadesdvbrighteramount): expand_start in cd/m2 and expand_held, the percent of the rise held back, the
     * shape of dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h, never a curve above the default's. 0, 0 where
     * nothing sets them: the curve as before, bit for bit. */
    int expand_start;
    int expand_held;
    /* Hades: of a plain PQ picture (HDR10, HDR10+), a trade of its brightness that the user asked for, none of
     * them the most faithful (DVBRIDGE_HDR10_BRIGHTNESS_*, map_trades() in dvbridge_render.c). 0, as mastered,
     * where nothing sets it: as before, bit for bit. */
    int brightness;
    /* Hades: ... and the strength of libplacebo's contrast recovery, which gives back some of the fine detail
     * of the highlights that the curve compresses, 0 to DVBRIDGE_HDR10_DETAIL_MAX. 0 where nothing sets it: none,
     * as before, bit for bit. */
    float highlight_detail;
    /* Hades: the curve of the mapping touched up by hand (dvbridge_shape.h). All zero where nothing sets it: as
     * before, bit for bit. */
    struct dvbridge_shape shape;
    /* Hades: the primaries that the user measured of the display (CIE 1931 xy of red, green, blue and white), of an SDR
     * target: what the display shows of its container. Of an HDR10 target they are DVBRIDGE_HDR10_GAMUT_CUSTOM and
     * target_xy. false where nothing sets it: the display shows all of the container, as before, bit for bit. */
    bool sdr_own;
    float sdr_xy[8];
};
/* Hades: dvbridge_hdr10_mapping::expand */
enum {
    DVBRIDGE_EXPAND_OFF = 0,
    DVBRIDGE_EXPAND_HIGHLIGHTS = 1, /* from halfway between the scene's average and its brightest, in PQ */
    DVBRIDGE_EXPAND_MIDTONES = 2,   /* from 10 cd/m2: the mid-tones too */
};
/* Hades: why the trim pass of a mapping is not drawn (dvbridge_hdr10_mapping::trims_off) */
enum {
    DVBRIDGE_TRIMS_OFF_UNSAID = 0,   /* not said: the pass is on, or nothing set it */
    DVBRIDGE_TRIMS_OFF_DEFAULT = 1,  /* not asked for: off by default (to SDR: DVBRIDGE_TRIM_PASS_SDR_DEFAULT) */
    DVBRIDGE_TRIMS_OFF_LEFT_OUT = 2, /* the trims are left out (of native output too) */
    DVBRIDGE_TRIMS_OFF_ASKED = 3,    /* turned off by the user, where it is on by default (an HDR display) */
};
#define DVBRIDGE_HDR10_BLACK_MAX 1.0f
/* Hades: the brightness of a plain PQ picture's mapping (dvbridge_hdr10_mapping::brightness): as mastered, the most
 * faithful, or a trade, none of them the most faithful (map_trades() in dvbridge_render.c) */
enum {
    DVBRIDGE_HDR10_BRIGHTNESS_MASTERED = 0,   /* as before, bit for bit */
    DVBRIDGE_HDR10_BRIGHTNESS_HIGHLIGHTS = 1, /* libplacebo's dynamic target by the scene's average (libplacebo-9943):
                                               * a bright scene lowered a little, for room for its highlights */
    DVBRIDGE_HDR10_BRIGHTNESS_THIRD = 2,      /* the whole picture raised by a third of a stop (libplacebo-9100) */
    DVBRIDGE_HDR10_BRIGHTNESS_TWO_THIRDS = 3, /* ... by two thirds */
    DVBRIDGE_HDR10_BRIGHTNESS_STOP = 4,       /* ... by a stop */
};
/* Hades: the most contrast recovery of a plain PQ picture's mapping (dvbridge_hdr10_mapping::highlight_detail) */
#define DVBRIDGE_HDR10_DETAIL_MAX 1.0f
/* A mapping that dvbridge_render_hdr10_mapping() takes: off, or on with values it can use (an SDR
 * one in the gamut BT.709 only; Hades: or in the container BT.2020 or DCI-P3 (D65); one of
 * DVBRIDGE_HDR10_GAMUT_CUSTOM to HDR10 only, with a target_xy that is a gamut inside BT.2020). */
bool dvbridge_hdr10_mapping_valid(const struct dvbridge_hdr10_mapping *m);
/* Hades: two mappings that draw the same picture: every value that dvbridge_render_hdr10_mapping()
 * and dvbridge_render_set_low_latency() take of one, the primaries of the source where they are
 * known and the gamut of the display where it is its own (two that are off are the same). For
 * whoever sets a mapping again only where it changed: one value left out of the comparison keeps
 * the renderer on the old mapping when only that value changes. */
static inline bool dvbridge_hdr10_mapping_same(const struct dvbridge_hdr10_mapping *a,
                                               const struct dvbridge_hdr10_mapping *b)
{
    if (a->enabled != b->enabled)
        return false;
    if (!a->enabled)
        return true;
    if (a->peak != b->peak || a->gamut != b->gamut || a->curve != b->curve ||
        a->target != b->target || a->source_known != b->source_known || a->black != b->black ||
        a->gamma22 != b->gamma22 || a->gamma != b->gamma || a->trims != b->trims ||
        a->trims_off != b->trims_off || a->expand != b->expand || a->brightness != b->brightness ||
        a->highlight_detail != b->highlight_detail || a->sdr_own != b->sdr_own ||
        memcmp(&a->shape, &b->shape, sizeof(a->shape)))
        return false;
    /* (the shape of brighter than mastered, by its steps, where it is on) */
    if ((a->expand == DVBRIDGE_EXPAND_HIGHLIGHTS || a->expand == DVBRIDGE_EXPAND_MIDTONES) &&
        (dvbridge_brighter_start_step(a->expand_start) != dvbridge_brighter_start_step(b->expand_start) ||
         dvbridge_brighter_held_step(a->expand_held) != dvbridge_brighter_held_step(b->expand_held)))
        return false;
    for (int i = 0; i < 8; ++i)
        if ((a->source_known && a->source_xy[i] != b->source_xy[i]) ||
            (a->gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM && a->target_xy[i] != b->target_xy[i]) ||
            (a->sdr_own && a->sdr_xy[i] != b->sdr_xy[i]))
            return false;
    return true;
}
/* Hades: the trim pass by default, by output: on where Dolby Vision is mapped to an HDR display (HDR10
 * adjusted to it, Low-Latency: videoscreen.hadesdvtrimpasshdr), off where it is mapped to SDR
 * (videoscreen.hadesdvtrimpass). The trims are drawn on the bridge's own curve, not on that of the licensed
 * decoder they are made for, so they were measured against studios' own grades (Delta E ITP, one picture
 * of every shot of a film): for 1000 cd/m2, they brought the picture mapped with each curve closer to the
 * studio's HDR10 grade on average (with the spline, the curve by default, 8.90 against 9.68 without them);
 * for SDR of 100 cd/m2, the only peak of SDR that the blocks of the films measured were for, they took the
 * shadows, below 1 cd/m2, further from the studios' SDR grades in both films (by 1.75 and 2.72 with the
 * curve by default there) */
#define DVBRIDGE_TRIM_PASS_HDR_DEFAULT true
#define DVBRIDGE_TRIM_PASS_SDR_DEFAULT false
/* Hades: the trim pass of a mapping (trims, trims_off) from what the user set: drawn where it is asked
 * for (asked: videoscreen.hadesdvtrimpasshdr for an HDR display, videoscreen.hadesdvtrimpass for SDR)
 * and the trims are not left out (left_out: videoscreen.hadesdvnotrims); where it is not drawn, why:
 * left out, turned off where it is on by default (on_by_default: DVBRIDGE_TRIM_PASS_HDR_DEFAULT,
 * DVBRIDGE_TRIM_PASS_SDR_DEFAULT), or off by default. */
static inline void dvbridge_hdr10_mapping_set_trims(struct dvbridge_hdr10_mapping *m, bool asked,
                                                    bool left_out, bool on_by_default)
{
    m->trims = asked && !left_out;
    m->trims_off = m->trims        ? DVBRIDGE_TRIMS_OFF_UNSAID
                   : left_out      ? DVBRIDGE_TRIMS_OFF_LEFT_OUT
                   : on_by_default ? DVBRIDGE_TRIMS_OFF_ASKED
                                   : DVBRIDGE_TRIMS_OFF_DEFAULT;
}
/* Hades: the mapping of a picture to an SDR output: on, to DVBRIDGE_SDR_WHITE, in BT.709, with the
 * BT.2390 curve. source_xy as for any mapping (NULL: not known). */
struct dvbridge_hdr10_mapping dvbridge_sdr_mapping(const float *source_xy);
/* ... for the display that dvbridge_sdr_target says (an unknown value is REFERENCE; Hades: CUSTOM is
 * REFERENCE here, its values are dvbridge_sdr_mapping_custom()'s) */
struct dvbridge_hdr10_mapping dvbridge_sdr_mapping_for(int sdr_target, const float *source_xy);
/* Hades: ... for a display of this white (cd/m2) and gamma, held within DVBRIDGE_SDR_WHITE_MIN to _MAX and
 * DVBRIDGE_SDR_GAMMA_MIN to _MAX, the gamma at the nearest step of 0.2; a value that is no number is the
 * reference's (203, 2.4). The reference's white and gamma give the reference's mapping, bit for bit. */
#define DVBRIDGE_SDR_MAPPING_CUSTOM 1
struct dvbridge_hdr10_mapping dvbridge_sdr_mapping_custom(float white, float gamma, const float *source_xy);
/* Hades: the values of videoscreen.hadesdvsdrcurve, the curve of Dolby Vision mapped to SDR: 3 automatic (the
 * default: dvbridge_sdr_auto_curve()), 1 BT.2390 with the report's knee (every display before LibreELEC Hades
 * 2.0), 2 BT.2390 with libplacebo's knee, 0 libplacebo's spline, 4 SMPTE ST 2094-10, 5 (since 3.0) libplacebo's
 * spline with the shadows of BT.2390 */
#define DVBRIDGE_SDR_CURVE_SETTING_AUTO 3
#define DVBRIDGE_SDR_CURVE_SETTING_ST2094 4
#define DVBRIDGE_SDR_CURVE_SETTING_SPLINE_SHADOWS 5
/* Hades: the automatic curve of Dolby Vision mapped to an SDR display of this white (cd/m2) and gamma (taken at
 * the nearest step of 0.2, as dvbridge_sdr_mapping_custom() takes it): BT.2390 with libplacebo's knee for the
 * whites that were measured closer with it at that gamma, BT.2390 with the report's knee, as before, for the others.
 * Measured against the studios' own SDR grades of two open test films seen on such a display (their Dolby Vision
 * masters mapped by the bridge's renderer, one picture of every shot, Delta E ITP over every pixel), with the rule
 * that a curve is taken where it is closer on average in each film and no band of brightness of the master is
 * further by 1 or more. Measured at 48 displays: gamma 1.8 to 2.8, whites from 50 to 500 cd/m2 (to 300 at gamma
 * 1.8 and 2.0). Between two whites measured at a gamma, the knee only where both were closer with it; below the
 * dimmest and above the brightest measured, the curve of that one. libplacebo's spline and SMPTE ST 2094-10, measured
 * on the three named displays, were further from the grades: on average at 203 and 300 cd/m2, in the shadows at
 * 100.
 * Since 3.0, the spline with the shadows of BT.2390 (DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS) at 100 cd/m2 and gamma 2.4,
 * the display that SDR is graded for. There it came closer than BT.2390 with libplacebo's knee in each film (20.18 to
 * 16.20 and 20.87 to 12.23, 45 and 72 pictures), and in none of the seven bands of brightness of the master, from below
 * 0.01 cd/m2 to above 1000, was it further; 102 of the 117 pictures came closer, and 8, bright scenes that their studio
 * kept bright, went further by 1 to 9. It came closer to a licensed decoder's own SDR too, in shadows, middle tones and
 * highlights. The spline itself was further than BT.2390 in the shadows of one film, by 8. The films say the same from
 * 75 to 105 cd/m2 at that gamma, where the decoder has nothing to compare with; at 203 cd/m2 it was further. */
static inline enum dvbridge_hdr10_curve dvbridge_sdr_auto_curve(float white, float gamma)
{
    /* the dimmest and the brightest white of libplacebo's knee (none where the first is above the second), for
     * gamma 1.8, 2.0, 2.2, 2.4, 2.6 and 2.8 */
    static const float knee_whites[6][2] = {{0.0f, -1.0f},   {150.0f, 175.0f}, {20.0f, 225.0f},
                                            {20.0f, 350.0f}, {20.0f, 400.0f},  {20.0f, 450.0f}};
    const float x = (gamma - DVBRIDGE_SDR_GAMMA_MIN) / 0.2f + 0.5f;
    const int k = !(x >= 1.0f) ? 0 : x >= 5.0f ? 5 : (int)x;
    if (k == 3 && white > 99.5f && white < 100.5f)
        return DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS;
    return white >= knee_whites[k][0] && white <= knee_whites[k][1] ? DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO
                                                                    : DVBRIDGE_HDR10_CURVE_BT2390;
}
/* Hades: the curve of a picture mapped to SDR (m: of dvbridge_sdr_mapping_for() or _custom(), with its white and
 * gamma) where the setting videoscreen.hadesdvsdrcurve has value: BT.2390 with libplacebo's knee where the tone
 * mapping method of the video is that one (libplacebo_knee), as before; else, for Dolby Vision (dolby_vision),
 * the curve of the setting (DVBRIDGE_SDR_CURVE_SETTING_AUTO, and a value it does not offer:
 * dvbridge_sdr_auto_curve()); for HDR10, HDR10+ and HLG, the mapping's own curve, as before (not measured
 * against a grade). */
static inline enum dvbridge_hdr10_curve dvbridge_sdr_curve_of_setting(int value,
                                                                      const struct dvbridge_hdr10_mapping *m,
                                                                      bool libplacebo_knee, bool dolby_vision)
{
    if (libplacebo_knee)
        return DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO;
    if (!dolby_vision)
        return m->curve;
    return value == 1   ? DVBRIDGE_HDR10_CURVE_BT2390
           : value == 2 ? DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO
           : value == 0 ? DVBRIDGE_HDR10_CURVE_SPLINE
           : value == DVBRIDGE_SDR_CURVE_SETTING_ST2094
               ? DVBRIDGE_HDR10_CURVE_ST2094_10
           : value == DVBRIDGE_SDR_CURVE_SETTING_SPLINE_SHADOWS
               ? DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS
               : dvbridge_sdr_auto_curve(m->peak, m->gamma > 0.0f ? m->gamma : m->gamma22 ? 2.2f : 2.4f);
}
/* Hades: the libplacebo primaries of the signal of an SDR target: those of its gamut, BT.709 (as before), BT.2020 or
 * DCI-P3 with the white of D65; PL_COLOR_PRIM_UNKNOWN for another gamut, or for a target that is not SDR */
enum pl_color_primaries dvbridge_sdr_primaries(const struct dvbridge_hdr10_mapping *m);
/* Hades: the libplacebo transfer of an SDR target's gamma (dvbridge_hdr10_mapping::gamma): BT.1886 for 2.4
 * (and for 0), the pure power of libplacebo for the others; PL_COLOR_TRC_UNKNOWN for a gamma it has none of */
enum pl_color_transfer dvbridge_sdr_transfer(const struct dvbridge_hdr10_mapping *m);
/* The primaries and white (CIE 1931 xy: red, green, blue, white) of a display gamut (Hades: not
 * of DVBRIDGE_HDR10_GAMUT_CUSTOM, which has none of its own: false). */
/* Hades: the gamut that a mapping of DVBRIDGE_HDR10_GAMUT_CUSTOM maps to: its target_xy, with a primary that
 * is outside BT.2020 by at most DVBRIDGE_CUSTOM_SLACK in xy taken onto the nearest point of BT.2020's edge (a
 * Dolby VSVDB gives the primaries in steps of 1/256, which can put one of a display that covers nearly all of
 * BT.2020's red or green just past it: the Sony of 2020 gives red at 0.6797, 0.3203). False for another gamut,
 * a primary farther out, a white outside BT.2020, or primaries that are no gamut. */
#define DVBRIDGE_CUSTOM_SLACK 0.006f
bool dvbridge_hdr10_custom_xy(const struct dvbridge_hdr10_mapping *m, float xy[8]);
/* Hades: the target of Dolby Vision Low-Latency of a display whose Dolby VSVDB gives primaries past BT.2020 by more
 * than DVBRIDGE_CUSTOM_SLACK (the signal is BT.2020 and cannot carry colours past it). What the display shows and the
 * signal carries is the intersection of its triangle and BT.2020's; the mapping takes a triangle, and the one that
 * measured best (dvbridge_ll_gamut_of(), in dvbridge_placebo.c) takes each primary past BT.2020 to the nearest point of
 * its edge (dvbridge_hdr10_xy_onto_bt2020()). What no display can have is refused, as before. given: the primaries
 * of the block (red, green, blue xy); out: the primaries to map to; returns how they were made, and *why (a fixed
 * text, for the log) the way they were made or refused. */
enum dvbridge_ll_gamut {
    DVBRIDGE_LL_GAMUT_AS_GIVEN, /* within BT.2020 and its rounding: as before (dvbridge_hdr10_custom_xy()) */
    DVBRIDGE_LL_GAMUT_EDGE,     /* primaries past BT.2020 taken to the nearest point of its edge */
    DVBRIDGE_LL_GAMUT_REFUSED,  /* no gamut a display can have: refused, as a target past BT.2020 was */
};
#define DVBRIDGE_LL_GAMUT 1
/* ... a primary may be past BT.2020 by up to (issue #25's laser projector: 0.050; Hades' EDID corpus: 0.017) */
#define DVBRIDGE_LL_MAX_PAST 0.075f
/* ... and past the spectral locus by up to (the corpus: 0.017, LG TVs whose red is rounded past it; the block's
 * fields are in steps of 1/256) */
#define DVBRIDGE_LL_LOCUS_SLACK 0.025f
/* ... and the intersection must be at least this part of BT.2020 (BT.709 is 0.53 of it; Hades' EDID corpus: 0.53 at
 * the least) */
#define DVBRIDGE_LL_MIN_AREA 0.40f
enum dvbridge_ll_gamut dvbridge_ll_gamut_of(const float given[6], float out[6], const char **why);
/* Hades: the primaries that the user measured of the display (red, green, blue and white, CIE 1931 xy) taken into the
 * mapping: no colour that it maps goes outside of them. Of an HDR10 target they are its gamut, as the primaries of a
 * Dolby VSVDB are (dvbridge_ll_gamut_of()); of an SDR one, the part of its container that the display shows (nothing
 * changes for a display that shows all of it). The white is only asked to be one, inside the triangle: the picture's stays
 * D65, which the fine adjustment (dvbridge_fine.h) is for. false: they are no gamut that a display can have, the
 * mapping is as it was, and *why says why (a fixed text) */
#define DVBRIDGE_OWN_COLOURS 1
bool dvbridge_hdr10_mapping_set_own(struct dvbridge_hdr10_mapping *m, const float xy[8], const char **why);
/* Hades: how far the point is outside the spectral locus of the CIE 1931 standard observer (0 inside) */
float dvbridge_xy_outside_locus(float x, float y);
/* Hades: the primaries xy (red, green, blue) that are outside BT.2020, each taken onto the nearest point of BT.2020's
 * edge (dvbridge_hdr10_custom_xy() does so within DVBRIDGE_CUSTOM_SLACK); returns how far the farthest moved */
float dvbridge_hdr10_xy_onto_bt2020(float xy[6]);
bool dvbridge_hdr10_gamut_xy(enum dvbridge_hdr10_gamut gamut, float xy[8]);
/* What an HDR10 output is told of a picture mapped to the display (m on): the display's peak as
 * the maximum of the mastering display and as MaxCLL (nothing brighter is sent), the black of the
 * source as dvbridge_hdr10_static() gives it (black is not mapped), MaxFALL not known (the
 * mapping changes the average of each frame, which is not measured). The primaries to send are
 * those of m->gamut (dvbridge_hdr10_gamut_xy()). False where dvbridge_hdr10_static() is, or for a
 * mapping that is off, not valid, or to an SDR output (which is told no HDR metadata). */
bool dvbridge_hdr10_static_mapped(struct dvbridge_hdr10_static *out, const void *metadata,
                                  size_t bytes, const struct dvbridge_hdr10_mapping *m);

/* Output owns its mapping; do not copy it without rebinding repr.dovi.
 * Hades: metadata without extension blocks (no display management) is mapped too: the picture can
 * be reconstructed, and only native output needs those blocks (dvbridge_dv_readable()).
 * A FEL picture (NLQ active) without its paired enhancement layer is refused, unless
 * residual_omitted is given (Hades): it is then mapped with the base-layer reshaping alone and
 * *residual_omitted is set, for a caller that counts such pictures while the decoder
 * resynchronizes the layer. */
bool dvbridge_map_color(struct dvbridge_color *out, const void *metadata,
                       size_t bytes, bool enhancement_layer_paired, bool *residual_omitted);
/* Hades: why dvbridge_map_color() does not map these metadata, a fixed text (the same reason is the
 * same text, for a log that says each once); NULL where it maps them. Not the refusal of a FEL
 * picture without its layer and without residual_omitted. */
const char *dvbridge_map_color_refused(const void *metadata, size_t bytes);
/* Hades: the level 1 of the metadata with the offsets of their level 3 block added where SMPTE ST
 * 2094-10:2021 6.1.9 allows it (struct dvbridge_level1 in dvbridge_core.h). Without a level 3 block, or
 * with one whose sums break 6.1.9, min, max and avg are those of level 1 exactly as libplacebo maps them
 * (pl_map_avdovi_metadata(): code / 4095.0f). false where the metadata do not read or have no level 1. */
#define DVBRIDGE_LEVEL1_EFFECTIVE 1
bool dvbridge_level1_effective(const void *metadata, size_t bytes, struct dvbridge_level1 *out);
/* Hades: the scene of metadata that Hades made itself (dvbridge_set_own_metadata()) kept to the source display, for
 * the mapping of its picture (Low-Latency): level1 is what dvbridge_level1_effective() read of them. Measured from the
 * pixels, or taken from HDR10+, its maximum goes past the mastering display where the picture never did: the chroma of
 * 4:2:0 is shared by four pixels, and at the edge of a saturated light it puts more into a component than the master
 * had (up to 83 codes of 4095 on eight pictures at 3840x2160 of an open test film mastered at 1000 cd/m2, and up to
 * 229 on smaller ones). The curve then made room for that light and darkened all of the picture: mapped to 1000
 * cd/m2, that film came out 5.1 Delta E ITP from its master on average, and with the maximum kept to the mastering
 * display 3.8, as with the studio's own metadata; to 600 cd/m2 it came from 4.0 to 2.4 from the picture that those
 * give. A maximum over twice the mastering display's peak is left as it is: there the content is brighter than its
 * static metadata say, and its lights are kept. The metadata sent in standard output have a bound of their own
 * (dvbridge_dv::own_metadata). false: nothing to keep, and level1 is as it was. */
#define DVBRIDGE_LEVEL1_BOUND 1
bool dvbridge_level1_bound(const void *metadata, size_t bytes, struct dvbridge_level1 *level1);
/* Hades: the trim pass of the metadata of a picture for a display whose peak is `peak` cd/m2
 * (dvbridge_trims.h says which block and why). false: the metadata do not read. true: out->found
 * says
 * whether a block of that target was found (out->blocks: how many level 2 blocks there are, Hades: and level 8
 * ones whose target is known; out->level: the level of the block found),
 * out->active
 * whether it changes the picture (a block of all codes 2048 does not). */
bool dvbridge_trim_select(const void *metadata, size_t bytes, float peak, struct dvbridge_trim *out);
/* Hades: the clip trim of level 8 in the mapping m of a picture to a display, into level1 (the one that
 * dvbridge_level1_effective() filled from the same metadata): clip_code, clip_weight and clip, where the trims of
 * the mapping are on (m->trims) and the metadata are one of the cases that dvbridge_trims.h says are applied; else
 * they are left 0, and the picture is mapped as before, bit for bit. */
void dvbridge_level1_clip(const void *metadata, size_t bytes, const struct dvbridge_hdr10_mapping *m,
                          struct dvbridge_level1 *level1);
/* Hades: the mapping of a picture to a display (to HDR10, to SDR, or Low-Latency) as libplacebo is asked for it:
 * what the source says of itself (source), the target colour space and the parameters of the colour mapping, for the
 * mapping m, with the sizes of its gamut mapping table (size: intensity, chroma, hue) and the level 1 of the picture
 * (or NULL). The renderer maps by it (dvbridge_render.c), and so does dvbridge_sdr_tone_new(). */
void dvbridge_display_mapping(const struct dvbridge_hdr10_mapping *m, const int *size,
                              struct pl_color_space *source, struct pl_color_space *target,
                              struct pl_color_map_params *params,
                              const struct dvbridge_level1 *level1);

/* Hades: the tone mapping of the SDR output (dvbridge_sdr_mapping(): the BT.2390 curve with the knee of ITU-R
 * BT.2408, to the reference white of 203 cd/m2) on the CPU, for a picture that is not drawn: the SDR copy of an HDR
 * screenshot, so that it has the tones of the SDR output and not those of another curve. It is the tone mapping step
 * of libplacebo's colour mapping (pl_shader_color_map_ex()) as it runs there for a picture without dynamic
 * metadata, peak detection or contrast recovery (the renderer asks for none of them): the same curve from the same
 * parameters (dvbridge_display_mapping()), applied as the shader applies it, to the cones (LMS) of the picture and,
 * by the film response, to its brightest channel. The gamut mapping that follows it in the renderer is not done
 * here. Of a picture coded in PQ with BT.2020 primaries: max_luma the peak of its mastering display (cd/m2), max_cll
 * and max_fall its content light levels, 0 where they are not known, and source_xy its mastering primaries (red,
 * green, blue, white; NULL: not known). NULL where it cannot be made. */
struct dvbridge_sdr_tone;
struct dvbridge_sdr_tone *dvbridge_sdr_tone_new(float max_luma, float max_cll, float max_fall, const float *source_xy);
/* Hades: one pixel, its components coded in PQ (0 to 1, BT.2020 primaries), mapped in place: the result is coded the
 * same way, no brighter than the white of the SDR output (DVBRIDGE_SDR_WHITE). */
void dvbridge_sdr_tone_pq(const struct dvbridge_sdr_tone *t, float pq[3]);
void dvbridge_sdr_tone_free(struct dvbridge_sdr_tone *t);

#endif
