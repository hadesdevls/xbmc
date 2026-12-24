/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_TRIMS_H
#define DVBRIDGE_TRIMS_H
/* Hades: the trim pass (level 2, or level 8 of content mapping v4.0) of the metadata of a picture mapped to a
 * display.
 *
 * Sources, all public: ETSI TS 103 572 V1.2.1 (2020-10) 4.3 (what the 12-bit codes of a level 2
 * block
 * mean, its equations (4) to (8)); SMPTE ST 2094-10:2021 (6.2.1 equation (1), 6.2.2 to 6.2.4,
 * 6.3.1,
 * 6.3.2; Annex B.3 equations (8) and (9), informative); SMPTE ST 2094-1:2016 (the introduction: "a
 * receiver of the metadata can use the targeted system display metadata to select the metadata sets
 * that are most applicable to the actual output device").
 *
 *   code (ETSI TS 103 572 (4) to (8))              meaning (SMPTE ST 2094-10)
 *   trim_slope             = (S  - 0.5) * 4096     S  = ToneMappingGain          [0.5, 1.5]  6.2.3
 *   trim_offset            = (O  + 0.5) * 4096     O  = ToneMappingOffset        [-0.5, 0.5] 6.2.2
 *   trim_power             = (P  - 0.5) * 4096     P  = ToneMappingGamma         [0.5, 1.5]  6.2.4
 *   trim_chroma_weight     = (CW + 0.5) * 4096     CW = ChromaCompensationWeight [-0.5, 0.5] 6.3.1
 *   trim_saturation_gain   = (SG + 0.5) * 4096     SG = SaturationGain           [-0.5, 0.5] 6.3.2
 *   all of them 2048 (= 1, 0, 1, 0, 0) when absent: no change.
 *
 * What it does, as a licensed decoder's display management does it (measured: its tone table read back while it
 * mapped test pictures carrying one trim at a time to targets of 100 cd/m2 (SDR), 1000 (HDR10) and 1202 (the
 * Low-Latency of a television); every slope, offset and power of level 2 tried, 0.8 to 1.4 and -0.05 to +0.10, was
 * found again from the table to within 1.3 codes of 12-bit PQ at each target, a table of whole codes): the trim acts
 * on the output of the tone curve in PQ, over the whole range of PQ (0 to 10000 cd/m2 as 0 to 1), with equation (1)
 * of ST 2094-10 6.2.1 and the meanings of TS 103 572:
 *   q' = ( min( max( 0, q * S + O ), 1 ) ) ^ P,   q = PQ(E), E in cd/m2                        (1)
 * so an offset of +0.05 raises black by 205 codes of 12-bit PQ whatever the target. Not in linear light over the
 * target's peak, as SMPTE ST 2094-10 Annex B.3 equation (8) gives it as an example (informative), and not over the PQ
 * of the target's peak: either put the decoder's tables tens to hundreds of codes away. The decoder applies the trim
 * to the intensity of the picture and has a chroma table follow it; this pass applies it to each component of the
 * display's RGB, which is the same on a grey; on colours the intensity came out further from the studio's SDR grade
 * in 26 of 43 scenes (26.98 against 25.91 in Delta E ITP) and 0.05 nearer to the one for 1000 cd/m2, so the
 * components stay.
 *
 * Chroma weight and saturation gain changed none of the decoder's tables at 1000 cd/m2 (an HDR10 output) and its
 * chroma tables at 100 cd/m2 (SDR) and at 1202 (Low-Latency): the pass applies them to an SDR or a Low-Latency
 * output and not to an HDR10 one.
 *
 * Hades: the chroma weight of an SDR output (DVBRIDGE_TRIM_COLOR_IPT) is what the studio's own tool made of it. In
 * the version for 1000 cd/m2 of an open test film (CC BY 4.0: its master, its version and its colourist's trims are
 * all published), pixel by pixel against the master, the intensity of a colour is
 *   I' = I + CW * S,   S = sqrt( P^2 + T^2 )                                                     (10)
 * in IPT (Ebner and Fairchild) with the curve of ST 2084 for its power and 2 % of crosstalk of the cones: the factor of
 * CW * S came out at 0.99 to 1.06 in each of seven shots with a chroma weight of -0.058 to +0.227, the same for every
 * hue, with what is left at 0.0001 of I or less but for one shot (0.0003); P and T do not change with it. On another
 * such film (10) puts the SDR scenes that have a chroma weight at 25.80 from the studio's SDR grade, and (9), which
 * moves nothing where SG is 0, at 31.00 (Delta E ITP on average over seven scenes: six nearer, and one further, a
 * dissolve that any colour trim takes further).
 * (10) comes after (1) and before the saturation gain. What it takes out of the display's gamut comes back toward the
 * grey of its new intensity (three steps in IPT, which keep the hue, and the rest in linear light), and what it takes
 * above the peak is scaled down whole, which keeps its chromaticity; neither has a step.
 *
 * The saturation gain, on both outputs, is that of ST 2094-10 Annex B.3, on the components F in linear light over y3,
 * the target_max_PQ of the block:
 *   G_i = F_i * ( F_i / Y ) ^ SG,  Y = the luminance of F from the primaries                      (9)
 * (Y = 0.22897 R + 0.69174 G + 0.07929 B for DCI-P3 primaries with a D65 white, ST 2094-10 Annex
 * B.3
 * quoting SMPTE EG 432-1; here from the primaries of the display it is mapped to.) The studio's tool multiplies P and
 * T by 1 + SG; on this bridge's picture that came out the same at 1000 cd/m2 and further from the SDR grade in 29 of
 * 43 scenes (25.45 against 24.00), so (9) stays.
 *
 * A Low-Latency output keeps (9) as Annex B.3 writes it, with (1 + CW) * F_i / Y inside the power
 * (DVBRIDGE_TRIM_COLOR_B3): (10) is as true there, but the bridge's curve leaves the mid-tones brighter than the
 * studio's, and a chroma weight that brightens colours adds to that. Of ten scenes at 1000 cd/m2 five came out
 * further with it (24.30 to 30.34 at most) and three nearer (12.47 to 8.26 at most); with the greys of the two
 * pictures made equal, eight came out nearer (7.30 to 6.14 on average).
 *
 * Which block: the standard defines no way to take a trim pass to a display that is not the one it
 * was made for (ST 2094-1 only says that a receiver can select the sets that fit the display best,
 * and that "operational details about use and selection of metadata sets are not part of this
 * document"), so a pass is used only for the display it was made for: the block whose target_max_PQ
 * is the display's peak in 12-bit PQ, to within one code (what the rounding of a peak in cd/m2 to a
 * code is). With no such block the picture is mapped as it was before, bit for bit. Of two level 2 blocks of that one
 * target, the first in the order of the metadata, as the licensed decoder took them (measured in 2.0 at 100, 1000 and
 * 1202 cd/m2, in either order: its tables were those of the first block alone, bit for bit; until 2.0 none); of two
 * either side of the peak, one code each, none (not measured). (The licensed decoder applied a
 * single level 2 block in full while it mapped to 1202 cd/m2 whether the block was for 1202 or for 4000 cd/m2. Of
 * level 8 blocks, measured in 2.0 with blocks for 100, 600, 1000 and 2000 cd/m2, alone and together in several
 * orders, mapped to 100, 1000 and 1202 cd/m2: it took the block for its target whatever the others were; with none
 * for it, a blend of the two nearest either side of its target, linear in 12-bit PQ, with a neutral block at the
 * source's maximum as one of the two where only one side had a block (4000 cd/m2 in those pictures, their level 1
 * maximum too; measured again in 2.0 with the two apart, 4000 and 1000 cd/m2 either way: the source_max_PQ of the
 * metadata, with which their level 6 block moved, and not the level 1 maximum; with the target above the source's
 * maximum, the nearest block under the target in full, that neutral block one of them, and a block at the source's
 * maximum before it); with every block above its target, the lowest in full; the order of
 * blocks of different targets changed nothing. That blend of slope, offset and power, with (1') below on the
 * decoder's own black, gave its tone table to within 1.3 codes of 12-bit PQ (rms) at all three targets. With two
 * series of content mapping v4.0 mastered at 1000 cd/m2, whose one level 8 block is for 100 cd/m2, its tone table at
 * 1202 cd/m2 was the same with the block as without it in each of 8 scenes. The pass keeps to the blocks for the
 * display.) Dolby documents
 * that its own display management and grading tools interpolate trims for targets in between (its
 * UHD Blu-ray authoring guide, and the "Interpolate" function of its grading guide), but does not
 * publish how; no standard defines it. A linear blend of the five codes in PQ, as other builds make
 * it, was measured against the colourist's own blocks of two streams (each block of a target left
 * out and made from its neighbours): worse than no trim on the neutral ramp in 11 of 11 scenes, by up
 * to 588 codes of 12-bit PQ (a blended offset crushes the shadows to black), and the colourist's
 * in-between blocks are no blend of their neighbours; the nearest block is the same as none there. The licensed
 * decoder's blend of two blocks is of that kind. Its blend toward a neutral block at the source's maximum is not
 * measured against a grade: no open film at hand has a grade for a target between its trims and its master.
 * ms_weight is reserved in TS 103 572 (a decoder ignores it; the streams at hand carry 2048 there,
 * not the -1 that its text says).
 *
 * Hades: level 8 (content mapping v4.0). Where no level 2 block is for the display's peak, a level 8 block
 * for it gives the pass instead: its target is the target display that its target_display_index names, from
 * the level 10 block of that index in the same metadata (target_max_PQ, as a level 2 block has it), or else
 * from the target displays that Dolby predefines, of which only those published with their peak are used
 * (dvbridge_trim_l8_preset_nits(): the target displays listed in the Dolby Vision metadata of an open test
 * film under CC BY 4.0, the one measured below: 1, 100 cd/m2; 27, 600; 37 and 38, 2000; 48 and 49, 1000); a block of another
 * index is left out. No standard defines level 8 (ETSI TS 103 572 codes the trims of level 2, not those of level 8),
 * and what Dolby publishes about it does not say how its trims are coded; the licensed decoder, measured as above,
 * reads its slope, offset and power on twice the range of level 2's codes and over the range of the target, from
 * its black b to its peak T in PQ:
 *   S = 1 + (trim_slope - 2048) / 2048,  O = (trim_offset - 2048) / 2048,  P = 1 + (trim_power - 2048) / 2048
 *   u = (q - b) / (T - b),   q' = b + (T - b) * ( max( 0, u * S + O ) ) ^ P                     (1')
 * (to within 1 code at each of the three targets, T the peak it mapped to; in Low-Latency that was not the
 * target_max_PQ of the level 10 block, which the pictures gave as 4000 cd/m2). Here b is the black the picture is
 * mapped to (that of the bridge's mapping: 0) and T the block's target, which is the display's peak to within a
 * code. Its trim_chroma_weight and trim_saturation_gain are read as those of level 2 and drawn where those are (at
 * 100 cd/m2 one of the decoder's chroma tables was the same for a level 8 saturation gain as for a level 2 one of
 * the same code; at 1202 a neutral level 8 block itself changed two words of one, and the two did not agree; the
 * chroma weight's agreed at neither: not verified). The other values of level 8 (ms_weight, target_mid_contrast and
 * the six saturation and six hue vectors) are defined in none of the documents above and are not applied (the
 * decoder, measured in 2.0 with one of them moved at a time in a block for its target: ms_weight 3072 and a
 * saturation or a hue vector moved by 64 changed none of its tables, registers or composer at any of the three
 * targets; a target_mid_contrast moved its tone table about the scene's average in proportion to its code, to within
 * 2 % at codes left out of the fit, but with a shape that five scene averages from 0.1 to 300 cd/m2 did not define,
 * 62 % off at an average of 10 left out). Hades: clip_trim, defined in none of them either, is taken as the decoder
 * was measured to take it in 2.0 (blocks for 100, 1000 and 1202 cd/m2, and one of 100 cd/m2 for the others; scenes
 * of 150 to 4000 cd/m2; codes from 16 to 256 above 2048): it moves the scene's brightest that the tone curve maps
 * from (level 1's maximum, with level 3's offset) up by one 12-bit PQ code for each code above 2048 (1.00 to 1.06 at
 * 1000 and 1202 cd/m2 for scenes of 1500 to 4000), never past 4095, and where that brightest is still at or below
 * the display's peak nothing is mapped, as for any such scene. A block for a lower target than the display's moves
 * it by the share (S - T) / (S - Tb) of its code in PQ, S the peak of the source (source_max_pq), T the display's
 * and Tb the block's target (0.38 at 1000 cd/m2 and 0.33 at 1202 for a block of 100 cd/m2 and a source of 4000;
 * measured 0.375 to 0.40 and 0.31 to 0.35), and not at all from a source no brighter than the display. With
 * several blocks and none for the display's target, the decoder blended the nearest target below and the nearest
 * above, in PQ (two to four blocks for 100, 600, 1000 and 2000 cd/m2, a source of 4000, at 1000 and 1202 cd/m2):
 * (Tu - T) / (Tu - Tb) of the block below and (T - Tb) / (Tu - Tb) of the block above (0.236 and 0.764 for 100 and
 * 2000 at 1000 cd/m2, measured 0.234 to 0.246 and 0.754 to 0.797; 0.575 and 0.425 for 600 and 2000, measured 0.570
 * to 0.598 and 0.422 to 0.445; at 1202, 0.735 and 0.265 for 1000 and 2000, measured 0.750 to 0.781 and 0.266 to
 * 0.277), the farther blocks nothing; with none above, the share (S - T) / (S - Tb) of the nearest below (0.730 for
 * 600 at 1000 cd/m2, measured 0.723 to 0.758; 0.867 for 1000 at 1202, measured 0.883 to 0.922); with none below,
 * the nearest above whole (2000 at 1000 cd/m2: 0.980 to 1.039; for SDR, of blocks for 600 and 1000, that of 600
 * moved the table and that of 1000 nothing). Each share was measured with the other block at 2048; with codes in
 * both blocks the decoder moved the scene by the blend of the two codes (0.99 to 1.06 of it in seven scenes at 1000
 * and 1202 cd/m2, where the larger share alone, or the nearer block alone, gives 30 to 68 codes less). The bridge's
 * curve, moved so, came nearer to the decoder's tables in each of these scenes (at 1000 and 1202 cd/m2 from 30 to
 * 90 codes rms to the 25 to 28 that the two curves differ by without a clip; for SDR from 60 to 136 to 42 to 114)
 * and further in none. A code below 2048 moved the decoder's scene down by the same shares (1.02 to 1.06 of it for
 * the block of the target, 0.34 to 0.44 for one of 100 cd/m2), but the bridge's curve, moved so, went further from
 * the decoder's tables in 15 of 24 scenes (codes of -32 to -256 at 1000 and 1202 cd/m2), as the decoder's curve
 * then comes nearer to the bridge's own: it is not taken. dvbridge_level1_clip() takes it where
 * the trims are drawn (on by default for an HDR display, off for SDR: the decoder's curve to SDR is not the
 * bridge's, and the rule of the block for the target took 5 of 10 scenes of two films further from the decoder's
 * picture there, by 0.5 to 2.5 codes), from the first block for the display's target, or else from the blend; a
 * block whose target is not known, two blocks of the nearest target, a source no brighter than the display or than
 * the block above, and a code below 2048 were not measured or went further, and nothing is taken. Of several
 * level 8
 * blocks for the display's peak (to
 * within the one code), the first in the order of the metadata is taken, whatever primaries its level 10 block or
 * its preset gives, and not the nearest to the peak: what the decoder took (measured in 2.0: of two blocks of one
 * target, indices 20 and 21 with level 10 blocks of DCI-P3, BT.2020 or BT.709 primaries, or the presets 48 and 49 of
 * 1000 cd/m2, P3 and BT.2020, in either order, its tables were those of the first block alone, bit for bit, at 100,
 * 1000 and 1202 cd/m2, including at 1202 a block of custom primaries that were the display's own; and of a block one
 * code under the peak before one at it, the first). Until 2.0 two such blocks gave no pass. Where
 * the metadata are of content mapping v4.0 (they carry a level 254 block), the decoder took no level 2 block (one
 * for the target, with no level 8 block, changed nothing at any of the three targets), and nor does this pass: there
 * only level 8 gives it. Elsewhere a level 2 block for the display goes first.
 *
 * On by default where the picture is mapped to an HDR display, off where it is mapped to SDR
 * (dvbridge_hdr10_mapping_set_trims(); DVBRIDGE_TRIM_PASS_HDR_DEFAULT and _SDR_DEFAULT, for
 * videoscreen.hadesdvtrimpasshdr and videoscreen.hadesdvtrimpass, say why). The curve the trims are drawn on is the
 * bridge's own, not the decoder's (the decoder's
 * keeps the mid-tones darker, the more so the brighter the scene's average), and a trim made for the one does not
 * do the same on the other. Measured against the grades that two studios made of their own films for a target (open
 * test films under CC BY 4.0: their 4000 cd/m2 masters with the Dolby Vision metadata of their colourists, and
 * their versions for 1000 cd/m2 and for SDR at 100 cd/m2; Delta E ITP, BT.2124, on average over the frames), the
 * slope, offset and power in PQ took one film's frames for 1000 cd/m2 from 10.73 to 9.91 on the curve of ST 2094-10
 * Annex B.2 (from 18.70 to 18.18 on BT.2390), and kept the SDR ones within 0.8 of no trim (25.55 to 25.76 and 15.04
 * to 15.21 on ST 2094-10, 33.94 to 33.17 and 27.18 to 27.94 on BT.2390); the same in linear light over the target
 * (Annex B.3), as this pass drew them before, took the first to 55.57. Measured again later over one frame of every
 * shot: with libplacebo's spline, the curve by default for an HDR display since, they take the first film's frames for
 * 1000 cd/m2 from 9.68 to 8.90, the closest of all; at 100 cd/m2 they take the shadows of both films, below 1 cd/m2,
 * further from the SDR grades. A stream with a block for the display's peak says once that it is not applied
 * (trim_off of dvbridge_render_notes).
 *
 * Header-only, no libplacebo or FFmpeg, so that the host tests include it; the metadata are read in
 * dvbridge_placebo.c (dvbridge_trim_select()), the pass is drawn in dvbridge_render.c.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define DVBRIDGE_TRIM_NEUTRAL 2048u

struct dvbridge_trim {
    bool active;          /* a pass to draw (a block was found, and it is not the identity) */
    bool found;           /* a block of this display's target was found */
    unsigned blocks;      /* the level 2 blocks of the metadata (Hades: and the level 8 ones whose target is known) */
    unsigned targets[8];  /* ... the target_max_PQ of the first eight of them, for the log */
    /* Hades: the level of the block found: 2, or 8 (content mapping v4.0) where no level 2 block is for the
     * display (dvbridge_trim_select() says why); 0 where none was found */
    unsigned level;
    unsigned target_pq;   /* 12-bit PQ code of the block's target_max_PQ */
    unsigned code[5];     /* slope, offset, power, chroma weight, saturation gain: as in the block */
    float target_nits;    /* y3: the block's target_max_PQ as luminance */
    float gain, offset, power, chroma, saturation; /* S, O, P, CW, SG */
    /* Hades: the range of PQ (0 to 1) that S, O and P act over: all of it for level 2, (1); from the black of the
     * mapping (0) to the block's target for level 8, (1') */
    float range_lo, range_hi;
};

/* SMPTE ST 2084 */
static inline double dvbridge_trim_pq_to_nits(double pq)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                 c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double p = pow(pq < 0 ? 0 : pq > 1 ? 1 : pq, 1.0 / m2);
    const double n = p - c1 > 0 ? p - c1 : 0;
    return 10000.0 * pow(n / (c2 - c3 * p), 1.0 / m1);
}
static inline double dvbridge_trim_nits_to_pq(double nits)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                 c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double y = pow((nits < 0 ? 0 : nits > 10000 ? 10000 : nits) / 10000.0, m1);
    return pow((c1 + c2 * y) / (1 + c3 * y), m2);
}
/* the 12-bit code of a luminance, as TS 103 572 (2) to (3) round PQ values */
static inline unsigned dvbridge_trim_pq12(double nits)
{
    return (unsigned)floor(dvbridge_trim_nits_to_pq(nits) * 4095.0 + 0.5);
}

/* Hades: the peak of a target display that Dolby predefines, by its index (target_display_index of a level 8
 * block), as the Dolby Vision metadata of an open test film (CC BY 4.0) list them; 0: not one of those. (The table
 * of dovi_meta, MIT, adds 24 and 25 of 300 cd/m2 and 28 of 600 cd/m2 in BT.2020 without saying where they come
 * from: not used.) */
static inline double dvbridge_trim_l8_preset_nits(unsigned index)
{
    switch (index) {
    case 1: return 100.0;   /* 100-nit, Rec. 709, BT.1886 */
    case 27: return 600.0;  /* 600-nit, P3/D65, ST.2084 */
    case 37: return 2000.0; /* 2000-nit, P3/D65, ST.2084 */
    case 38: return 2000.0; /* 2000-nit, Rec. 2020, ST.2084 */
    case 48: return 1000.0; /* 1000-nit, P3/D65, ST.2084 */
    case 49: return 1000.0; /* 1000-nit, Rec. 2020, ST.2084 */
    default: return 0.0;
    }
}

/* The meaning of the codes of one block of level 2 (TS 103 572 (4) to (8) turned round) or 8 (twice the range of
 * slope, offset and power, over the target's range). false: a code over 12 bits, or (level 8) a power of 0. */
static inline bool dvbridge_trim_decode(struct dvbridge_trim *t, unsigned level, unsigned target_pq,
                                        const unsigned code[5])
{
    if (target_pq > 4095 || (level != 2 && level != 8))
        return false;
    for (int i = 0; i < 5; ++i)
        if (code[i] > 4095)
            return false;
    if (level == 8 && code[2] == 0)
        return false;
    t->level = level;
    t->target_pq = target_pq;
    for (int i = 0; i < 5; ++i)
        t->code[i] = code[i];
    t->target_nits = (float)dvbridge_trim_pq_to_nits(target_pq / 4095.0);
    if (level == 8) {
        t->gain = (float)(1.0 + ((double)code[0] - 2048.0) / 2048.0);
        t->offset = (float)(((double)code[1] - 2048.0) / 2048.0);
        t->power = (float)(1.0 + ((double)code[2] - 2048.0) / 2048.0);
        t->range_lo = 0.0f;
        t->range_hi = (float)(target_pq / 4095.0);
    } else {
        t->gain = (float)(code[0] / 4096.0 + 0.5);
        t->offset = (float)(code[1] / 4096.0 - 0.5);
        t->power = (float)(code[2] / 4096.0 + 0.5);
        t->range_lo = 0.0f;
        t->range_hi = 1.0f;
    }
    t->chroma = (float)(code[3] / 4096.0 - 0.5);
    t->saturation = (float)(code[4] / 4096.0 - 0.5);
    t->found = true;
    t->active = false;
    for (int i = 0; i < 5; ++i)
        t->active = t->active || code[i] != DVBRIDGE_TRIM_NEUTRAL;
    if (level == 8 && !(t->range_hi > t->range_lo))
        return false;
    return true;
}

/* The rows of the matrix that takes linear RGB of primaries a (CIE 1931 xy of red, green, blue,
   white) to
 * XYZ, as SMPTE RP 177 derives it; row 1 is the luminance coefficients. false: primaries that are
 * no gamut. */
static inline bool dvbridge_trim_rgb2xyz(const float xy[8], double m[9])
{
    double p[3][3]; /* columns: X, Y, Z of each primary at Y = 1 */
    for (int i = 0; i < 3; ++i) {
        const double x = (double)xy[2 * i], y = (double)xy[2 * i + 1];
        if (!(y > 0))
            return false;
        p[0][i] = x / y;
        p[1][i] = 1.0;
        p[2][i] = (1.0 - x - y) / y;
    }
    const double wx = (double)xy[6], wy = (double)xy[7];
    if (!(wy > 0))
        return false;
    const double w[3] = {wx / wy, 1.0, (1.0 - wx - wy) / wy};
    /* solve p * s = w (Cramer) */
    const double det = p[0][0] * (p[1][1] * p[2][2] - p[1][2] * p[2][1]) -
                       p[0][1] * (p[1][0] * p[2][2] - p[1][2] * p[2][0]) +
                       p[0][2] * (p[1][0] * p[2][1] - p[1][1] * p[2][0]);
    if (!(fabs(det) > 1e-12))
        return false;
    double s[3];
    for (int k = 0; k < 3; ++k) {
        double q[3][3];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                q[r][c] = c == k ? w[r] : p[r][c];
        s[k] = (q[0][0] * (q[1][1] * q[2][2] - q[1][2] * q[2][1]) -
                q[0][1] * (q[1][0] * q[2][2] - q[1][2] * q[2][0]) +
                q[0][2] * (q[1][0] * q[2][1] - q[1][1] * q[2][0])) / det;
    }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m[3 * r + c] = p[r][c] * s[c];
    return true;
}

/* 3x3 inverse (row-major); false when singular */
static inline bool dvbridge_trim_inverse(const double a[9], double o[9])
{
    const double c00 = a[4] * a[8] - a[5] * a[7], c01 = a[5] * a[6] - a[3] * a[8], c02 = a[3] * a[7] - a[4] * a[6];
    const double det = a[0] * c00 + a[1] * c01 + a[2] * c02;
    if (!(fabs(det) > 1e-12))
        return false;
    o[0] = c00 / det;
    o[1] = (a[2] * a[7] - a[1] * a[8]) / det;
    o[2] = (a[1] * a[5] - a[2] * a[4]) / det;
    o[3] = c01 / det;
    o[4] = (a[0] * a[8] - a[2] * a[6]) / det;
    o[5] = (a[2] * a[3] - a[0] * a[5]) / det;
    o[6] = c02 / det;
    o[7] = (a[1] * a[6] - a[0] * a[7]) / det;
    o[8] = (a[0] * a[4] - a[1] * a[3]) / det;
    return true;
}
static inline void dvbridge_trim_mul(const double a[9], const double b[9], double o[9])
{
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            o[3 * r + c] = a[3 * r] * b[c] + a[3 * r + 1] * b[3 + c] + a[3 * r + 2] * b[6 + c];
}

/* The pass for a signal of linear RGB of the container primaries (xy) shown on a display of its own
 * primaries (xy): the matrix into the display's RGB, the one back, and the luminance coefficients
 * of the
 * display's RGB. false: primaries that give none (or a container that does not hold the display's).
 *  */
struct dvbridge_trim_space {
    double to_display[9], from_display[9], luma[3];
    /* Hades: the display's RGB into the LMS of IPT-PQ (dvbridge_trim_lms()), and back */
    double to_lms[9], from_lms[9];
};

/* Hades: the matrix from linear RGB, whose matrix to XYZ is d, to the LMS that IPT-PQ takes: the cone
 * responses of Hunt, Pointer and Estevez for a D65 white, with 2 % of each of the other two in every
 * one of them; each row over its sum, so that a grey of the display is the same number three times. */
static inline void dvbridge_trim_lms(const double d[9], double m[9])
{
    static const double hpe[9] = {0.4002, 0.7075, -0.0807, -0.2280, 1.1500, 0.0612, 0, 0, 0.9184};
    static const double mix[9] = {0.96, 0.02, 0.02, 0.02, 0.96, 0.02, 0.02, 0.02, 0.96};
    double a[9];
    dvbridge_trim_mul(mix, hpe, a);
    dvbridge_trim_mul(a, d, m);
    for (int r = 0; r < 3; ++r) {
        const double sum = m[3 * r] + m[3 * r + 1] + m[3 * r + 2];
        for (int c = 0; c < 3; ++c)
            m[3 * r + c] /= sum;
    }
}
static inline bool dvbridge_trim_space(const float container_xy[8], const float display_xy[8],
                                       struct dvbridge_trim_space *s)
{
    double c[9], d[9], di[9];
    if (!dvbridge_trim_rgb2xyz(container_xy, c) || !dvbridge_trim_rgb2xyz(display_xy, d) ||
        !dvbridge_trim_inverse(d, di))
        return false;
    dvbridge_trim_mul(di, c, s->to_display);
    dvbridge_trim_inverse(s->to_display, s->from_display);
    dvbridge_trim_lms(d, s->to_lms);
    if (!dvbridge_trim_inverse(s->to_lms, s->from_lms))
        return false;
    s->luma[0] = d[3];
    s->luma[1] = d[4];
    s->luma[2] = d[5];
    return true;
}

/* Hades: how the pass draws chroma weight and saturation gain, by the output (see the top) */
enum dvbridge_trim_color {
    DVBRIDGE_TRIM_COLOR_NONE = 0, /* HDR10: neither */
    DVBRIDGE_TRIM_COLOR_B3 = 1,   /* Low-Latency: both in (9), as Annex B.3 writes it */
    DVBRIDGE_TRIM_COLOR_IPT = 2,  /* SDR: chroma weight as (10), saturation gain as (9) */
};
static inline enum dvbridge_trim_color dvbridge_trim_color_of(float sdr_power, bool low_latency)
{
    return sdr_power > 0.0f ? DVBRIDGE_TRIM_COLOR_IPT
           : low_latency    ? DVBRIDGE_TRIM_COLOR_B3
                            : DVBRIDGE_TRIM_COLOR_NONE;
}

/* Hades: (10) on linear RGB of the display over y3, in place. IPT is LMS' = I + (a sum of P and T), so a
 * move of I alone is the same number added to the three LMS', and a change of saturation alone is
 * their distance to I. */
static inline void dvbridge_trim_chroma_weight(const struct dvbridge_trim_space *s, double y3,
                                               double cw, double f[3])
{
    double k[3];
    for (int r = 0; r < 3; ++r)
        k[r] = dvbridge_trim_nits_to_pq(
            y3 * (s->to_lms[3 * r] * f[0] + s->to_lms[3 * r + 1] * f[1] + s->to_lms[3 * r + 2] * f[2]));
    const double i = 0.4 * k[0] + 0.4 * k[1] + 0.2 * k[2];
    const double p = 4.455 * k[0] - 4.851 * k[1] + 0.396 * k[2];
    const double q = 0.8056 * k[0] + 0.3572 * k[1] - 1.1628 * k[2];
    double i1 = i + cw * sqrt(p * p + q * q), m = 1.0, lo = 0.0;
    i1 = i1 < 0 ? 0 : i1 > 1 ? 1 : i1;
    const double grey = dvbridge_trim_pq_to_nits(i1) / y3;
    for (int n = 0; n < 4; ++n) {
        double l[3];
        for (int r = 0; r < 3; ++r)
            l[r] = dvbridge_trim_pq_to_nits(i1 + m * (k[r] - i)) / y3;
        for (int r = 0; r < 3; ++r)
            f[r] = s->from_lms[3 * r] * l[0] + s->from_lms[3 * r + 1] * l[1] + s->from_lms[3 * r + 2] * l[2];
        lo = f[0] < f[1] ? f[0] : f[1];
        lo = lo < f[2] ? lo : f[2];
        if (!(lo < 0))
            break;
        if (n < 3)
            m *= grey / (grey - lo);
    }
    const double back = lo < 0 ? grey / (grey - lo) : 1.0;
    double hi = 1.0;
    for (int r = 0; r < 3; ++r) {
        f[r] = grey + (f[r] - grey) * back;
        f[r] = f[r] < 0 ? 0 : f[r];
        hi = f[r] > hi ? f[r] : hi;
    }
    for (int r = 0; r < 3; ++r)
        f[r] /= hi;
}

/* The pass on a pixel in linear light, normalised so that 1 is the target's peak (E / y3), in the RGB of the
 * display (s): S, O and P on the PQ of each component (E in cd/m2), (1) or (1'), then chroma weight and
 * saturation gain as the output takes them (color). Double precision: the reference the GLSL of the
 * renderer is tested against. */
static inline void dvbridge_trim_apply(const struct dvbridge_trim *t, const struct dvbridge_trim_space *s,
                                       enum dvbridge_trim_color color, const double in[3], double out[3])
{
    const double y3 = (double)t->target_nits, lo = (double)t->range_lo, w = (double)t->range_hi - lo;
    double f[3];
    for (int i = 0; i < 3; ++i) {
        const double q = dvbridge_trim_nits_to_pq(in[i] * y3);
        double v = (q - lo) / w * (double)t->gain + (double)t->offset;
        v = v < 0 ? 0 : v > (1.0 - lo) / w ? (1.0 - lo) / w : v;
        f[i] = dvbridge_trim_pq_to_nits(lo + w * pow(v, (double)t->power)) / y3;
    }
    if (color == DVBRIDGE_TRIM_COLOR_IPT && t->chroma != 0.0f)
        dvbridge_trim_chroma_weight(s, y3, (double)t->chroma, f);
    const double w9 = color == DVBRIDGE_TRIM_COLOR_B3 ? 1.0 + (double)t->chroma : 1.0;
    const double y = s->luma[0] * f[0] + s->luma[1] * f[1] + s->luma[2] * f[2];
    for (int i = 0; i < 3; ++i)
        /* a component or a luminance of 0 stays 0: (0/0)^SG and 0^-SG are not numbers a pixel has
            */
        out[i] = color != DVBRIDGE_TRIM_COLOR_NONE && f[i] > 0 && y > 0
                     ? f[i] * pow(w9 * f[i] / y, (double)t->saturation)
                     : f[i];
}

/* GLSL of the pass, as a body of a libplacebo custom shader over the signal in color.rgb (encoded: PQ, or for an SDR
 * output the power law of its EOTF). Variables, all dynamic (dvbridge_trim_variables_of()): vec4 dvbridge_trim_a =
 * (S, O, P, 1 / y3 with y3 in cd/m2), vec4 dvbridge_trim_b = (CW, SG, the power of an SDR output's EOTF or 0 for PQ,
 * the enum dvbridge_trim_color of the output), vec2 dvbridge_trim_c = the range of PQ that S, O and P act over
 * (range_lo, range_hi), vec3 dvbridge_trim_luma, and the rows of the matrices, vec3 dvbridge_trim_to0..2 (the
 * container's linear RGB into the display's), dvbridge_trim_from0..2 (back), dvbridge_trim_lms0..2 (the display's
 * linear RGB into the LMS of IPT-PQ) and dvbridge_trim_rgb0..2 (back). CW and SG act on an SDR or a Low-Latency
 * output, not on an HDR10 one. The way back from a moved L'M'S' is written as its change from the one that came
 * (c4 = c2 - c1 * c3): through PQ and back whole, the 32 bits of the GPU lose up to 4e-4 of the peak, which a dark
 * component beside two bright ones shows as tens of 12-bit codes. The pixel comes out held within [0, 1] (the peak
 * of the display: what a gain or a saturation gain can push above it is clipped there, as the display clamp that
 * follows does for everything else); a component is taken to PQ within PQ's range, 0 to 10000 cd/m2, as
 * dvbridge_trim_nits_to_pq() takes it. */
#define DVBRIDGE_TRIM_VARIABLES 16
#define DVBRIDGE_TRIM_GLSL \
    "{\n" \
    "    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n" \
    "    bool pq = dvbridge_trim_b.z == 0.0;\n" \
    "    vec3 s = clamp(color.rgb, 0.0, 1.0);\n" \
    "    vec3 lin;\n" \
    "    if (pq) {\n" \
    "        vec3 p = pow(s, vec3(1.0 / m2));\n" \
    "        lin = pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1)) * (10000.0 * dvbridge_trim_a.w);\n" \
    "    } else {\n" \
    "        lin = pow(s, vec3(dvbridge_trim_b.z));\n" \
    "    }\n" \
    "    vec3 e = vec3(dot(dvbridge_trim_to0, lin), dot(dvbridge_trim_to1, lin), dot(dvbridge_trim_to2, lin));\n" \
    "    vec3 y1 = pow(clamp(e * (1.0 / (10000.0 * dvbridge_trim_a.w)), 0.0, 1.0), vec3(m1));\n" \
    "    vec3 q = pow((c1 + c2 * y1) / (1.0 + c3 * y1), vec3(m2));\n" \
    "    float lo = dvbridge_trim_c.x, w = dvbridge_trim_c.y - dvbridge_trim_c.x;\n" \
    "    vec3 u = clamp((q - lo) / w * dvbridge_trim_a.x + dvbridge_trim_a.y, 0.0, (1.0 - lo) / w);\n" \
    "    q = clamp(lo + w * pow(u, vec3(dvbridge_trim_a.z)), 0.0, 1.0);\n" \
    "    vec3 p2 = pow(q, vec3(1.0 / m2));\n" \
    "    vec3 f = pow(max(p2 - c1, 0.0) / (c2 - c3 * p2), vec3(1.0 / m1)) * (10000.0 * dvbridge_trim_a.w);\n" \
    "    bool ipt = dvbridge_trim_b.w > 1.5;\n" \
    "    if (ipt && dvbridge_trim_b.x != 0.0) {\n" \
    "        const float c4 = 3.22998046875;\n" \
    "        float nits = 1.0 / (10000.0 * dvbridge_trim_a.w);\n" \
    "        vec3 l = vec3(dot(dvbridge_trim_lms0, f), dot(dvbridge_trim_lms1, f), dot(dvbridge_trim_lms2, f));\n" \
    "        vec3 yl = pow(clamp(l * nits, 0.0, 1.0), vec3(m1)), num = c1 + c2 * yl;\n" \
    "        vec3 k = pow(num / (1.0 + c3 * yl), vec3(m2));\n" \
    "        float i0 = dot(vec3(0.4, 0.4, 0.2), k);\n" \
    "        vec3 d = k - i0;\n" \
    "        vec2 pt = vec2(dot(vec3(4.455, -4.851, 0.396), d), dot(vec3(0.8056, 0.3572, -1.1628), d));\n" \
    "        float i1 = clamp(i0 + dvbridge_trim_b.x * length(pt), 0.0, 1.0);\n" \
    "        float p3 = pow(i1, 1.0 / m2);\n" \
    "        float grey = pow(max(p3 - c1, 0.0) / (c2 - c3 * p3), 1.0 / m1) / nits;\n" \
    "        float low = 0.0, m = 1.0;\n" \
    "        for (int n = 0; n < 4; n++) {\n" \
    "            vec3 x = log(max(1.0 + (i1 - i0 + (m - 1.0) * d) / k, 1e-6)) / m2;\n" \
    "            x *= num * (1.0 + x * (0.5 + x * (1.0 / 6.0 + x / 24.0)));\n" \
    "            l = pow(max(yl * c4 + x, 0.0) / (c4 - c3 * x), vec3(1.0 / m1)) / nits;\n" \
    "            f = vec3(dot(dvbridge_trim_rgb0, l), dot(dvbridge_trim_rgb1, l), dot(dvbridge_trim_rgb2, l));\n" \
    "            low = min(f.r, min(f.g, f.b));\n" \
    "            if (low >= 0.0)\n" \
    "                break;\n" \
    "            if (n < 3)\n" \
    "                m *= grey / (grey - low);\n" \
    "        }\n" \
    "        if (low < 0.0)\n" \
    "            f = grey + (f - grey) * (grey / (grey - low));\n" \
    "        f = max(f, 0.0);\n" \
    "        f /= max(1.0, max(f.r, max(f.g, f.b)));\n" \
    "    }\n" \
    "    float y = dot(dvbridge_trim_luma, f);\n" \
    "    float w9 = ipt ? 1.0 : 1.0 + dvbridge_trim_b.x;\n" \
    "    vec3 g = f;\n" \
    "    if (dvbridge_trim_b.w > 0.0 && y > 0.0)\n" \
    "        g = mix(f, f * pow(w9 * f / y, vec3(dvbridge_trim_b.y)), greaterThan(f, vec3(0.0)));\n" \
    "    lin = clamp(vec3(dot(dvbridge_trim_from0, g), dot(dvbridge_trim_from1, g), dot(dvbridge_trim_from2, g)), 0.0, 1.0);\n" \
    "    if (pq) {\n" \
    "        vec3 y2 = pow(lin * (1.0 / (10000.0 * dvbridge_trim_a.w)), vec3(m1));\n" \
    "        color.rgb = pow((c1 + c2 * y2) / (1.0 + c3 * y2), vec3(m2));\n" \
    "    } else {\n" \
    "        color.rgb = pow(lin, vec3(1.0 / dvbridge_trim_b.z));\n" \
    "    }\n" \
    "}\n"

/* Hades: the variables of DVBRIDGE_TRIM_GLSL for a block (t), the display's space (s) and the output (sdr_power: the
 * power of an SDR output's EOTF, 0 for PQ; low_latency: a Low-Latency output), as the renderer gives them to the
 * shader and the tests to theirs. Chroma weight and saturation gain act on an SDR or a Low-Latency output, not on an
 * HDR10 one: where the licensed decoder measured above changed its chroma tables for them. */
struct dvbridge_trim_variables {
    float a[4], b[4], c[2], luma[3], to[9], from[9], lms[9], rgb[9]; /* the matrices by rows */
};
static inline void dvbridge_trim_variables_of(const struct dvbridge_trim *t, const struct dvbridge_trim_space *s,
                                              float sdr_power, bool low_latency,
                                              struct dvbridge_trim_variables *v)
{
    v->a[0] = t->gain;
    v->a[1] = t->offset;
    v->a[2] = t->power;
    v->a[3] = 1.0f / t->target_nits;
    v->b[0] = t->chroma;
    v->b[1] = t->saturation;
    v->b[2] = sdr_power;
    v->b[3] = (float)dvbridge_trim_color_of(sdr_power, low_latency);
    v->c[0] = t->range_lo;
    v->c[1] = t->range_hi;
    for (int i = 0; i < 3; ++i)
        v->luma[i] = (float)s->luma[i];
    for (int i = 0; i < 9; ++i) {
        v->to[i] = (float)s->to_display[i];
        v->from[i] = (float)s->from_display[i];
        v->lms[i] = (float)s->to_lms[i];
        v->rgb[i] = (float)s->from_lms[i];
    }
}

#endif
