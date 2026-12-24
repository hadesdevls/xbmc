/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 *
 * The serializer of the HDR display management (DM) metadata of ETSI GS CCM 001 V1.1.1 (clause 6)
 * for the Dolby Vision tunnel: the dm_metadata() payload of 6.2 and its transport packets of 6.3.
 */
#ifndef MPV_DVBRIDGE_DV_H
#define MPV_DVBRIDGE_DV_H
#include "dvbridge_ipt.h"
#include "dvbridge_limits.h"
#include "dvbridge_gl_pack.h" /* (Hades: dvbridge_brighter_code(); no GL in it) */
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <libavutil/dovi_meta.h>
#include "mpv_dvbridge_cm4.h"
#include <stdio.h>
/* Hades: the display management payload may be up to 512 bytes (ETSI GS CCM 001 6.3.3.3). It goes
 * in packets of 128 bytes, the first carrying 119 of it and every other one 121: five packets for
 * 512 bytes. The transport shaders take the packets as 512 words of four bytes each, the first byte
 * in the high bits (what fits in 128 uvec4 uniforms): room for 16. */
#define DVBRIDGE_DV_MAX_PAYLOAD 512
#define DVBRIDGE_DV_MAX_PACKETS 16
#define DVBRIDGE_DV_PACKET_WORDS (DVBRIDGE_DV_MAX_PACKETS * 32)

/* Hades: how the metadata of a frame was read, where that is not plainly what it says (for the log). */
struct dvbridge_dv_reading {
    /* The level 5 offsets were taken as those of a 3840x2160 master that the decoded picture was
     * cropped or scaled from (dvbridge_dv_margins()): the margins are smaller than the offsets
     * read in the units of the picture (as_given) would make them. */
    bool l5_master;
    /* Hades: the level 5 offsets were read as offsets of the picture where the reading of a 3840x2160 master would
     * have made smaller margins: a measurement of the video's pictures found the band between the two readings black
     * (dvbridge_dv::l5_picture) */
    bool l5_picture;
    unsigned l5[4];       /* the offsets of the level 5 block: left, right, top, bottom */
    unsigned as_given[4]; /* the margins they make as offsets of the picture; 0 when they do not fit it */
    /* Hades: the level 5 offsets were left aside for the video, and why (dvbridge_dv_l5()); NULL when not */
    const char *l5_ignored;
    /* Hades: the metadata have no level 5 block and the picture fills the raster: none is sent
     * (dvbridge_dv_made_area()) */
    bool l5_none;
    /* Hades: the metadata have no level 1 block (l1_none): ETSI GS CCM 001 V1.1.1 6.2.2 infers its values from the
     * source display's; and a level 1 block of those values was written before the level 5 block, which 6.2.2 does
     * not let follow no level 1 or 2 block (l1_made; dvbridge_dv_inferred_l1()) */
    bool l1_none, l1_made;
    /* Hades: the maximum of the level 1 block of Hades' own metadata (dvbridge_dv::own_metadata), above the source
     * display, sent at the source display's: [0] the maximum of the metadata, [1] the one sent (12-bit PQ); 0 0 when
     * nothing was lowered */
    unsigned l1_capped[2];
    /* Extension blocks of a level that CCM 001 reserves, which a display ignores: left out. */
    unsigned skipped, skipped_level;
    /* Hades: blocks of the content mapping v4.0 part of the metadata (levels 3, 8 to 11 and 254),
     * left out for a display of an older display management (dvbridge_dv::cm29_only) */
    unsigned cm40_left_out;
    /* Hades: blocks of the v4.0 part left out because that part cannot be carried in this stream
     * (dvbridge_dv::cm40_dropped) */
    unsigned cm40_dropped;
    /* Hades: blocks of the default v4.0 part added to this frame (dvbridge_dv::cm40_default) */
    unsigned cm40_added;
    /* Hades: the form of the metadata sent where it is not Hades' own (dvbridge_dv::l5_form and the three after it):
     * no level 5 block was sent although the frame had one or its place made one (l5_left_out); the RPU's level 5
     * block was sent as the RPU has it (l5_as_given); the blocks went in the order of their level (level_order); level
     * 254 blocks whose dm_version_index went as 0 (l254_zeroed); a level 3 block of no offsets was added (l3_added) */
    bool l5_left_out, l5_as_given, level_order, l3_added;
    unsigned l254_zeroed;
    /* Hades: the black step (dvbridge_dv::black_step): the level 2 and level 8 blocks whose trim_offset it moved, the
     * offsets it took past 0 or 4095 (clamped), and whether a level 2 block of its own was added; where the frame
     * moved none and got none, why none was added (black_l2_none, a fixed text; NULL otherwise) */
    unsigned black_l2, black_l8, black_clamped;
    bool black_l2_added;
    const char *black_l2_none;
    /* Hades: more brightness (dvbridge_dv::brighter): the blocks of trims of the video left out because the scene is
     * taken up (levels 2, 8 and 10; none counted where the trims are left out anyway), whether its level 3 block was
     * sent with no offsets (folded into the level 1 sent), and why the scene was not taken up (a fixed text; NULL
     * where it was, or where the setting is off or the frame is of the menus) */
    unsigned bright_left_out;
    bool bright_l3;
    const char *bright_none;
    /* Hades: level 2 blocks for a target that a level 2 block before them is for, which ETSI TS 103 572 4.3 does not
     * allow: left out, the first sent (dvbridge_dv_metadata()); how many in this frame */
    unsigned l2_repeated;
};

/* The state of the serializer of one output: the payload of 6.2 and the packets of 6.3 made from it. */
struct dvbridge_dv {
    uint8_t payload[DVBRIDGE_DV_MAX_PAYLOAD], previous[DVBRIDGE_DV_MAX_PAYLOAD];
    /* the bytes of the payload written; those of the payload of the last frame made; the current
     * metadata id (6.3.2: 0 to 15) */
    unsigned size, previous_size, id;
    uint32_t packets[DVBRIDGE_DV_PACKET_WORDS], count;
    uint64_t frames, changes; /* frames made; times the metadata id changed */
    double last_pts;          /* the presentation time of the last frame made */
    /* the picture's size, and its place on the 3840x2160 raster */
    int source_w, source_h, dest_x, dest_y, dest_w, dest_h;
    /* Hades: the part of the picture drawn there (dvbridge_geometry's view), where it is not the whole
     * picture (has_view) */
    bool has_view;
    double view[4];
    bool fel_verified;                /* the caller drew the frame with its enhancement layer's residual */
    unsigned compatibility_omissions; /* kept for the caller; the serializer does not use it */
    /* Hades (3.0): the columns and the rows of the 3840x2160 raster beyond the one that is sent, which is its top left
     * part: 1920 and 1080 for an output of 1920x1080 (dvbridge_set_raster()), else 0. The margins of a frame reach
     * over them; the offsets of a level 5 block count from the edges of what is sent (dvbridge_dv_sent()). Set for
     * each frame from its context. */
    unsigned beyond[2];
    /* Hades: where the payload holds the count of its extension blocks, which follow it (0: no
     * payload yet). Read back by dvbridge_sent_blocks(), for the player information. */
    unsigned blocks_at;
    /* Hades: a new stream starts (dvbridge_dv_restart()): its first frame refreshes the scene and
     * takes the next metadata id, so that the id never goes back. */
    bool restart;
    /* Hades: the duration of a frame of the stream, in the units of the presentation times; 0 when
     * not known (dvbridge_dv_gap_refresh()) */
    double period;
    /* ... and whether each of the last gaps between presented frames was longer than 1.5 of it
     * (bit 0 the last one), and how many of those there are, up to 16 */
    uint16_t gaps_over;
    unsigned gaps_seen;
    /* Hades: the blanking margins of the frame in the 3840x2160 raster (left, right, top, bottom):
     * what the renderer paints black, and what the level 5 block sends where nothing is drawn over
     * the bars (cover: held_until) */
    unsigned margins[4];
    struct dvbridge_dv_reading reading;
    /* Hades: until when (a presentation time) each edge of the active picture (left, right, top,
     * bottom) stays taken out in the level 5 block sent, since something was last drawn over the bars
     * beyond it (cover, DVBRIDGE_DV_COVER_HOLD); 0: not taken out */
    double held_until[4];
    /* Hades: ... and until when, since an edge was last supposed to be drawn over and not measured
     * (cover with DVBRIDGE_DV_COVER_GUESS: a frame presented a frame ahead, whose drawing is not known
     * yet); a measurement of what is drawn (DVBRIDGE_DV_COVER_MEASURED) takes these out at once */
    double guessed_until[4];
    /* Hades: subtitles over the bars (DVBRIDGE_DV_COVER_SUBTITLES), for each edge (left, right, top,
     * bottom): the last presentation time with subtitles drawn over the bar beyond it (sub_last;
     * sub_seen: there was one since the video began or went back), and whether the frame before had
     * them (sub_was); the edges held in the active area sent for subtitles that keep coming
     * (sub_held), and why one was last let go (sub_why, a fixed text; NULL: none was); and whether the
     * renderer's queue was emptied and the frame of that seek has not come yet (sub_seek, dvbridge_seeked()) */
    double sub_last[4];
    bool sub_seen[4], sub_was[4];
    unsigned sub_held;
    /* Hades: how far into the bar beyond each edge the area sent is taken out, in rows or columns of the raster
     * (DVBRIDGE_DV_REACH_ALL: the whole bar). reach_drawn, reach_subs: of what is drawn over the bars and of the
     * subtitles among it in the frame about to be made, given with its cover (dvbridge_candidate_cover_reach()) and
     * used up by it; 0: not given, the whole bar. held_reach: of what was drawn within DVBRIDGE_DV_COVER_HOLD
     * (held_until), the furthest of it; held_low, the furthest of what was drawn since something reached held_reach,
     * which takes its place once nothing has for that long (held_reach_until). guessed_reach: of what was supposed
     * (guessed_until). sub_reach: the furthest of the lines of subtitles that come over the bar, which only grows
     * while they do, so that the area does not change with each line (dvbridge_dv_reach()). */
    unsigned reach_drawn[4], reach_subs[4];
    unsigned held_reach[4], held_low[4], guessed_reach[4], sub_reach[4];
    double held_reach_until[4];
    const char *sub_why;
    bool sub_seek;
    /* Hades: the display reads Dolby Vision display management 2 or 3 (its Dolby VSVDB says so):
     * the frames carry the content mapping v2.9 part of their metadata, levels 1, 2, 4 and 5, and
     * the v4.0 part, levels 3, 8 to 11 and 254, is left out. An RPU carries the two parts as two
     * payloads, the second where a reader of v2.9 does not look (FFmpeg, dovi_rpudec.c:
     * parse_ext_blocks() with ver 1, then 2); ETSI GS CCM 001 V1.1.1, of the time of those
     * displays, defines levels 1, 2 and 5 and has the others reserved. Set for each frame from its
     * context (dvbridge_set_display_management()). */
    bool cm29_only;
    /* Hades: the metadata of the frame are Hades' own, made from what the video has (HDR10+ sent as Dolby Vision,
     * HDR10 or HLG measured as Dolby Vision: dvbridge_hdr10plus.h, dvbridge_measured.h), not an RPU of the video. The
     * maximum of their level 1 block is the brightest of the scene, which may be above the mastering display: HDR10+
     * MaxSCL and a measured picture are of the pixels, which the mastering display does not bound (a 1000 cd/m2 master
     * with end credits measured at 1002 to 1010 cd/m2). Such a block says that the scene goes past the source display
     * (source_max_PQ), which ETSI GS CCM 001 V1.1.1 6.2.2 has as the range the content is in (a missing level 1
     * block is inferred to be that range), and the mapping of some displays fails on it: a red screen in TV-led
     * output. Their maximum is sent at most at the source display's, and not below 2081 (the lowest maximum of a level
     * 1 block that dovi_tool makes, ExtMetadataBlockLevel1::clamp_values_int()), with the average below it as
     * dovi_tool has it (at most the maximum - 1). An RPU of the video goes as it is, as a licensed player sends it.
     * The display maps only what it is sent: with Low-Latency, where Hades maps the picture, the payload is not sent,
     * and the mapping keeps the scene to the source display by a rule of its own (dvbridge_level1_bound()). Set for
     * each frame from its context (dvbridge_set_own_metadata()). */
    bool own_metadata;
    /* Hades: the v4.0 part of the metadata is left out for the rest of the stream, as for a display
     * of display management 2 or 3: a frame of it had a block of that part that cannot be carried
     * (its bytes not kept by the decoder, or a length or a value that dvbridge_cm4_wire() does not
     * take), or a payload that would be over the 512 bytes of CCM 001 with it. Refusing such a
     * frame, as before, took native output away after 24 of them (CDVBridgeGLES::Fail(), the
     * failure policy of the window system), for the whole title. The v2.9 part is what CCM 001
     * defines, and it is never touched: with dovi_tool's most blocks (eight of level 2) it is 256
     * bytes. It stays left out until the stream ends (dvbridge_dv_restart()), so that a display
     * does not switch between the two mappings from scene to scene. cm40_why says why (a fixed
     * text), cm40_level and cm40_length of which block (its level, and its length in the RPU). */
    bool cm40_dropped;
    const char *cm40_why;
    unsigned cm40_level, cm40_length;
    /* Hades: why the last frame could not be made (a fixed text, for the log: DV_REFUSE()); NULL
     * when it was made */
    const char *refused;
    /* Hades: the display is sent no trims (dvbridge_set_trims()): the blocks of levels 2 and 8 are
     * left out, and those of level 10, which only describe the targets of level 8 blocks. Kept from
     * one stream to the next (dvbridge_dv_restart()): it is the display's, not the stream's. */
    bool no_trims;
    /* Hades: cm40_default, a frame whose RPU has no content mapping v4.0 part at all is sent with the one
     * that dovi_tool adds as its "safe" default (add_cmv4_default_metadata, CmV40DmData::default_safe():
     * level 3 with no offsets, level 9 DCI-P3 D65, level 11 cinema with a D65 white point and no
     * reference mode, level 254 of CM v4.0.2; no level 8, no level 10). An expert switch for a test on a
     * display of display management 4 (advancedsettings.xml, video/dvcm40default), off by default: it is
     * no conversion of the v2.9 trims (what the trims of level 8 mean is in none of the public texts searched: ETSI
     * TS 103 572 V1.2.1 codes those of level 2 only, ETSI GS CCM 001 V1.1.1 reserves level 8 (its table 7),
     * dovi_tool and FFmpeg parse its fields without saying what they mean, and libplacebo reads level 1 only;
     * dvbridge_trims.h has what was measured of a licensed decoder), dovi_tool itself calls it unsafe, and what a
     * display does with it is only seen on the display. Not for a
     * display of display management 2 or 3 (cm29_only), nor where the v4.0 part is left out
     * (cm40_dropped); a frame whose payload has no room for it goes out without it. Kept from one stream
     * to the next (dvbridge_dv_restart()), as no_trims. */
    bool cm40_default;
    /* Hades: refresh_all, every frame is sent as the first picture of a scene (scene_refresh_flag 1),
     * whatever its RPU says (dvbridge_set_refresh_all(); advancedsettings.xml, video/dvscenerefreshall).
     * A comparison on a display, off by default. ETSI GS CCM 001 V1.1.1 6.2.2 has the flag say that the
     * picture "is the first picture of a scene": the display starts its mapping again from that frame's
     * metadata, without the filtering over time that it applies between the frames of a scene. A
     * licensed player passes the flag of the RPU, as the serializer does without this switch; with it, a
     * display's mapping follows each frame on its own, and what a display shows then is only seen on it.
     * A repeated frame keeps its flag (1 here as well). Kept from one stream to the next
     * (dvbridge_dv_restart()), as no_trims. */
    bool refresh_all;
    /* Hades: cm40_auto, cm40_default decided once a stream (videoscreen.hadesdvcm40 automatic,
     * dvbridge_set_cm40()): with the first frame that is made, on where its RPU has no v4.0 part and its
     * mastering display (source_max_pq) is brighter than the display (cm40_auto_peak_pq, its peak as a
     * 12-bit PQ level from its Dolby VSVDB; 0 not known: never on). Once a stream, so that the display does
     * not switch between its two mappings within a film. cm40_auto_decided, cm40_auto_on and
     * cm40_auto_source say what was decided, on what. The setting is kept from one stream to the next,
     * the decision is not. */
    bool cm40_auto;
    unsigned cm40_auto_peak_pq;
    bool cm40_auto_decided, cm40_auto_on;
    unsigned cm40_auto_source;
    /* Hades: cm40_auto_no_trims (DVBRIDGE_CM40_AUTO_NO_TRIMS), the other automatic choice: on where the first
     * frame's RPU has no v4.0 part and no trims of the colourist (no level 2 block: ETSI GS CCM 001 V1.1.1 calls
     * level 2 the "Trim Pass"), whatever the peaks. With either choice on, a later frame whose RPU brings what the
     * choice was made without (its own v4.0 part; with this one, also a level 2 block) turns the addition off for the
     * rest of the stream (cm40_auto_revoked): the video goes on as it is, and the display changes its mapping once,
     * not back and forth. */
    bool cm40_auto_no_trims, cm40_auto_revoked;
    /* Hades: the video that the decision above is of (dvbridge_set_cm40_video()): the decision lasts that video,
     * through dvbridge_dv_restart() (each start and end of native output, the start signal), as it is made once a
     * video; a frame of another video makes it anew. cm40_menus: the frames prepared now are of the menus (Dolby
     * Vision for the menus), which make no decision and take back none. */
    unsigned cm40_video;
    bool cm40_menus;
    /* Hades: the level 5 offsets of the video l5_ignored_video (cm40_video when it was decided) are left aside, and
     * why (a fixed text): they cannot describe its pictures (dvbridge_dv_l5()). Kept through dvbridge_dv_restart(),
     * as the decision of the content mapping v4.0 is: it is of the video. */
    bool l5_ignored;
    unsigned l5_ignored_video;
    unsigned l5_ignored_offsets[4]; /* (Hades: the value of the offsets left aside) */
    const char *l5_ignored_why;
    /* Hades: the level 5 offsets of the video l5_picture_video (cm40_video when it was decided) are read as offsets of
     * its picture, as ETSI GS CCM 001 V1.1.1 has them (6.2.2: the active area "in terms of a rectangular region" of the
     * picture), where the reading of a 3840x2160 master (dvbridge_dv_margins()) would make smaller margins: a
     * measurement found the band between the two readings black in the video's pictures, with picture next to it, and
     * never picture across it (dvbridge_l5check.h). What the offsets are counted in is the RPU's, so the decision is of
     * the video, for every value of its offsets, and kept through dvbridge_dv_restart(). */
    bool l5_picture;
    unsigned l5_picture_video;
    /* Hades: the form of the metadata, to compare on a display with what a licensed player sends (dvbridge_set_form();
     * what a licensed core sends was read on an Amlogic player with Dolby's own core, IDK 2.6, in TV-led output, five
     * films, read on 2026-11-24). All 0, the default of the serializer: as Hades sends them. Kept
     * through dvbridge_dv_restart(): they are the user's choice, not the stream's.
     *  - l5_form, the level 5 block (the active area). DVBRIDGE_DV_L5_PLACED, Hades' own: the RPU's offsets on the
     *    3840x2160 raster where the picture is placed (dvbridge_dv_l5()), each edge taken out while something is drawn
     *    over the bars beyond it (cover), and a block of the place where the RPU has none and the player puts bars
     *    around the picture (dvbridge_dv_made_area()). DVBRIDGE_DV_L5_AS_GIVEN: the RPU's block with its four offsets
     *    as the RPU has them, nothing taken out for what is drawn over the bars, and none where the RPU has none (what
     *    CoreELEC sends). DVBRIDGE_DV_L5_NONE: no level 5 block at all, what the licensed core sent in TV-led for an
     *    RPU with an active area of zeros and for one with real bars alike (and the licensed driver of an OPPO
     *    UDP-203 as fandangos read and measured it: oppo-dv-mkv, fix 24). DVBRIDGE_DV_L5_UNMADE: Hades' own, but no
     *    block where the RPU has none, also where the player puts bars around the picture (a 3840x1600 encode): what
     *    the TV's own player and the patched OPPO send for such an RPU; fandangos measured on an LG C1 and a Hisense
     *    that without a level 5 block a TV leaves a positive lift of the level 2 trims aside, and with one applies it
     *    inside the area (CroqueMr/libreelec-CB1#212). The blanking margins of the transport, what the renderer
     *    paints black, are the same with the four.
     *  - level_order: the blocks in the order of their level (1, 2, 3, 4, 5, 8, 9, 10, 11, 254, those of one level
     *    in the RPU's order), as the licensed core sent them, in place of the order of an RPU (the v2.9 part, then the
     *    v4.0 part). ETSI GS CCM 001 V1.1.1 6.2.2 orders levels 1, 2 and 5 only (a level 5 block after at least one
     *    of level 1 or 2, and none of those after the last level 5 block), which both orders keep; the other levels
     *    are reserved there, and a display ignores them wherever they are.
     *  - l254_zero: the dm_version_index of a level 254 block (its second byte) sent as 0. The RPUs and dovi_tool's
     *    default of content mapping v4.0.2 (level254.rs, cmv402_default(): dm_mode 0, dm_version_index 2) have 2; the
     *    licensed core sent 0 in place of 2. What a display reads in it is in none of the public texts searched: ETSI
     *    GS CCM 001 V1.1.1 reserves level 254 (its table 7); dovi_tool (level254.rs), FFmpeg (AVDOVIDmLevel254, a
     *    "DMv2 info block") and MediaInfo (the DMVersion of Dolby's XML metadata) carry the number, not its meaning.
     *  - l3_neutral: a level 3 block of no offsets (2048, 2048, 2048: SMPTE ST 2094-10 offsets of 0) added to the
     *    metadata of an RPU without a content mapping v4.0 part, for a display that reads that part (not cm29_only),
     *    as the licensed core added one to each film of content mapping v2.9 (four of four) for a display of display
     *    management 4, and none to a film of v4.0. Not where the v4.0 part is left out for the stream
     *    (cm40_dropped), nor where the default v4.0 part is added (cm40_default: it has a level 3 block of its own). */
    unsigned l5_form;
    bool level_order, l254_zero, l3_neutral;
    /* Hades: black_step, the black adjustment of standard (TV-led) output (dvbridge_set_black_step(), the setting
     * videoscreen.hadesdvblackstep; issue #37): a step, in codes of 12 bits, added to trim_offset of every level 2
     * block sent and of the video's level 8 block (its second field of 12 bits, bytes 3 and 4 of its form for the
     * display), clamped to 0..4095. Where a frame sends no level 2 block and no level 8 block (none in the video, or
     * the trims or the v4.0 part left out for the display) and has a level 1 block, a level 2 block for the display's
     * peak (cm40_auto_peak_pq, from its Dolby VSVDB) whose trims are all neutral (2048) but this offset: the trims of
     * a target are applied by the display where it is that target, and neutral trims are no trims (fandangos, LG C1
     * and a MediaTek TV: a neutral level 2 block maps as none). The display's peak is the one that the content mapping
     * v4.0 is decided against (dvbridge_set_cm40()): its Dolby VSVDB's, or the one set by hand for it
     * (videoscreen.hadesdvcm40manual, a TV whose block declares a wrong one). None where that peak is not known, where
     * the frame has no level 1 block, where its payload has no room left, or in the frame whose level 8 block is left
     * out after the place of a level 2 block (its v4.0 part found not to be carried: the frames after it get one);
     * reading.black_l2_none says which. A level 8
     * block is never made: it names its target by an index, described by a level 10 block of the same metadata or by
     * the list of target displays that Dolby predefines, and which of them a display takes as its own is in none of the
     * public texts searched (ETSI GS CCM 001 V1.1.1 reserves levels 8 and 10, its table 7; SMPTE ST 2094-1 leaves the
     * selection of metadata sets out, as dvbridge_trims.h quotes); Dolby's list is published only in part, some
     * indices with their peak (dvbridge_trim_l8_preset_nits()).
     * The pixels are not changed. 0: the metadata as before, byte for byte. Kept through dvbridge_dv_restart(): the
     * user's. */
    int black_step;
    /* Hades: brighter, more brightness in standard (TV-led) output (dvbridge_set_brighter(), the setting
     * videoscreen.hadesdvbrighter), a choice that is not the most faithful, DVBRIDGE_DV_BRIGHTER_*: a scene of a video
     * whose brightest is below the display's peak is taken up towards it, its pixels on the curve of "Brighter than
     * mastered" (dvbridge_brighter_code() of dvbridge_gl_pack.h, in every transport) and the level 1 block sent the
     * same values on the same curve (dvbridge_dv_brighter()), so that the display is told the brightest of the picture
     * it is sent. While a scene is taken up the trims of the video (levels 2, 8 and 10) are left out, as no_trims leaves
     * them out: they were made for the scene as mastered; and its level 3 block, whose offsets are folded into the
     * level 1 sent, goes with no offsets. Not in the frames of the menus (cm40_menus). Kept through
     * dvbridge_dv_restart(): the user's. bright: the curve of the frame made last (12-bit PQ: the knee, the scene's
     * brightest, the level 1 maximum sent in its place; 0 0 0 where it was not taken up). DVBRIDGE_DV_BRIGHTER_OFF: the
     * metadata as before, byte for byte. brighter_start, brighter_held: where it starts and how much of its rise it
     * gives (dvbridge_set_brighter_shape(), the shape of dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h), also
     * kept through dvbridge_dv_restart(); 0, 0: the curve as before, byte for byte. */
    unsigned brighter;
    int brighter_start, brighter_held;
    unsigned bright[3];
};
#define DVBRIDGE_DV_BRIGHTER_OFF 0
#define DVBRIDGE_DV_BRIGHTER_HIGHLIGHTS 1
#define DVBRIDGE_DV_BRIGHTER_MIDTONES 2
#define DVBRIDGE_DV_L5_PLACED 0
#define DVBRIDGE_DV_L5_AS_GIVEN 1
#define DVBRIDGE_DV_L5_NONE 2
#define DVBRIDGE_DV_L5_UNMADE 3
/* Hades: how long an edge of the active area sent stays taken out after the last frame that had
 * something drawn over the bars beyond it: 2 s of the video. The lines of subtitles in a bar, and an
 * OSD that is shown again, come and go within it: the area sent changes once when they come and once
 * when they are gone, not with each of them. (In a pause the video time stands still, and so does
 * the area.) */
#define DVBRIDGE_DV_COVER_HOLD (2.0 * DVBRIDGE_PTS_PER_SECOND)
/* Hades: how the edges of cover are known (dvbridge_dv_metadata()). GUESS: they are supposed, for a frame
 * whose drawing over the picture is not measured yet (presented a frame ahead, the CPU does not wait for
 * the GPU): held as long as measured ones are, but only until a measurement comes. MEASURED: they are
 * those of what is drawn now, measured: held as always, and every supposed edge is let go. Neither: as
 * measured, and nothing supposed is let go (the callers before these bits). */
#ifndef DVBRIDGE_DV_COVER_GUESS
#define DVBRIDGE_DV_COVER_GUESS 16u
#define DVBRIDGE_DV_COVER_MEASURED 32u
#endif
/* Hades: subtitles over the bars (issue #40). DVBRIDGE_DV_COVER_SUBTITLES times the edges (1 left, 2
 * right, 4 top, 8 bottom) whose bars the subtitles of the frame are drawn over; DVBRIDGE_DV_SUBTITLES_GONE:
 * the subtitles were turned off, or others chosen, since the frame before. A bar that subtitles come
 * over again within DVBRIDGE_DV_SUBTITLE_HOLD of the last ones over it (a second line, and every one
 * after it) stays in the area sent until none has been drawn over it for that long, the subtitles are
 * turned off or changed, or the video goes back or starts again: a display that lifts the shadows
 * inside the area then lifts the black of that bar once, not with each line (it was: open with each
 * line and closed DVBRIDGE_DV_COVER_HOLD after it). The first line is held as anything drawn is; but after a
 * seek that let a held bar go (the video went back, or, told by dvbridge_seeked(), on past
 * DVBRIDGE_DV_SUBTITLE_HOLD from the last line), the subtitles are still on: the first line within
 * DVBRIDGE_DV_SUBTITLE_HOLD of the seek holds the bar at once, as a second line does. What
 * else is drawn (the OSD, the volume, a notice) comes when the user asks for it, not line after line:
 * held as before, so that the bars are black again 2 s after it. */
#ifndef DVBRIDGE_DV_COVER_SUBTITLES
#define DVBRIDGE_DV_COVER_SUBTITLES 64u
#define DVBRIDGE_DV_SUBTITLES_GONE 1024u
#endif
#define DVBRIDGE_DV_SUBTITLE_HOLD (30.0 * DVBRIDGE_PTS_PER_SECOND)
/* Hades: after the renderer's queue was emptied (dvbridge_seeked()), the first frame that goes on by this much or
 * more from the one before is the frame of the seek (a frame chosen before the queue was emptied goes on by one
 * frame, some tenths of a second where frames were dropped). Without a seek told, no gap between frames is one: the
 * times of the frames given say nothing of how they were played. */
#define DVBRIDGE_DV_SUBTITLE_JUMP (1.0 * DVBRIDGE_PTS_PER_SECOND)
/* Hades: how far an area taken out over a bar goes (dvbridge_dv_reach()): the whole bar; and the steps it goes in, in
 * rows of the raster, with the rows kept clear between what is drawn and the end of the area. A line of subtitles
 * ends a few rows lower with a letter that descends than without: the steps make them one area. */
#define DV_MAX(a, b) ((a) > (b) ? (a) : (b))
#define DVBRIDGE_DV_REACH_ALL 65535u
#define DVBRIDGE_DV_REACH_STEP 32u
#define DVBRIDGE_DV_REACH_CLEAR 8u
/* Hades: how far the area goes over a bar for something that reaches given rows into it (0: not known, the whole
 * bar): in whole steps, with some rows clear. */
static inline unsigned dvbridge_dv_reach(unsigned given)
{
    if (!given || given >= DVBRIDGE_DV_REACH_ALL - DVBRIDGE_DV_REACH_CLEAR - DVBRIDGE_DV_REACH_STEP)
        return DVBRIDGE_DV_REACH_ALL;
    return (given + DVBRIDGE_DV_REACH_CLEAR + DVBRIDGE_DV_REACH_STEP - 1) / DVBRIDGE_DV_REACH_STEP *
           DVBRIDGE_DV_REACH_STEP;
}
/* Hades: the offset sent for an edge with a bar of v rows whose area is taken out by reach: the rows of the bar
 * beyond it; 0, the whole bar taken in, where less than a step would be left (reach 0: not taken out). */
static inline unsigned dvbridge_dv_reached(unsigned v, unsigned reach)
{
    return !reach ? v : v > reach && v - reach >= DVBRIDGE_DV_REACH_STEP ? v - reach : 0u;
}
/* A check that the enclosing function makes: it returns false when x does not hold. */
#define DV_REQUIRE(x) do { if (!(x)) return false; } while (0)
/* Hades: the same where a frame is refused, saying why in d->refused: a fixed text, which the
 * player writes to kodi.log (it was: no word of which of some thirty checks failed) */
#define DV_REFUSE(x, why) do { if (!(x)) { d->refused = (why); return false; } } while (0)
/* Presentation times reach the serializer in AV_TIME_BASE units (microseconds), as Kodi passes
 * them; the reviewed mpv adapter passed seconds. */
#define DVBRIDGE_PTS_PER_SECOND 1000000.0
/* Hades: the metadata can be read: its header, colour and mapping are where it says, and so are its
 * extension blocks, when it has any. Whether it can be sent to a display natively is the
 * serializer's question (dvbridge_dv_metadata(): it needs its display management blocks). An RPU
 * without extension blocks is still a picture that can be reconstructed, for output as HDR10. */
static inline bool dvbridge_dv_readable(const AVDOVIMetadata *m, size_t bytes)
{
    DV_REQUIRE(m && bytes >= sizeof(*m));
    /* A part of the metadata: after the AVDOVIMetadata itself, whole within the bytes, and aligned
     * for its type. */
#define DV_REGION(field, type)                                                                    \
    DV_REQUIRE(m->field >= sizeof(*m) && m->field <= bytes && bytes - m->field >= sizeof(type) && \
               m->field % _Alignof(type) == 0)
    DV_REGION(header_offset, AVDOVIRpuDataHeader);
    DV_REGION(color_offset, AVDOVIColorMetadata);
    DV_REGION(mapping_offset, AVDOVIDataMapping);
    DV_REQUIRE(m->num_ext_blocks >= 0 && m->num_ext_blocks <= AV_DOVI_MAX_EXT_BLOCKS);
    if (!m->num_ext_blocks)
        return true;
    DV_REGION(ext_block_offset, AVDOVIDmData);
#undef DV_REGION
    DV_REQUIRE(m->ext_block_size >= sizeof(AVDOVIDmData) &&
               m->ext_block_size % _Alignof(AVDOVIDmData) == 0);
    /* every block within the bytes after the first one's offset */
    return (size_t)m->num_ext_blocks <= (bytes - m->ext_block_offset) / m->ext_block_size;
}
/* The geometry describes the final 3840x2160 HDMI raster that the tunnel carries (the picture is
 * scaled and given its bars before the transport), not a source file whose picture was cropped. */
static inline bool dvbridge_dv_geometry_view(struct dvbridge_dv *d, int w, int h,
                              int x, int y, int dw, int dh, const float view[4])
{
    DV_REFUSE(w > 0 && h > 0 && w <= DVBRIDGE_SOURCE_MAX_WIDTH && h <= DVBRIDGE_SOURCE_MAX_HEIGHT,
              "the picture is larger than 4096x2304");
    DV_REFUSE(dw > 0 && dh > 0 && x >= 0 && y >= 0 && x+dw <= 3840 && y+dh <= 2160,
              "the picture is drawn outside the 3840x2160 raster");
    DV_REFUSE(!(x & 1) && !(dw & 1), "the picture is drawn at an odd column or an odd width");
    /* Hades: with a view (the part of the picture drawn: zoom, a shift out of the raster,
     * stretching, pixels that are not square; dvbridge_geometry), that part is drawn at whatever
     * shape it is drawn, and the active area is taken through it on each axis (dvbridge_dv_area()).
     * Without one, the whole picture at its own shape, as before. */
    const bool whole = !view || (view[0] == 0.0f && view[1] == 0.0f && view[2] == (float)w &&
                                 view[3] == (float)h);
    if (view)
        DV_REFUSE(isfinite(view[0]) && isfinite(view[1]) && isfinite(view[2]) &&
                  isfinite(view[3]) && view[0] >= 0.0f && view[1] >= 0.0f &&
                  view[2] <= (float)w && view[3] <= (float)h && view[2] - view[0] >= 1.0f &&
                  view[3] - view[1] >= 1.0f,
                  "the part of the picture drawn is not within the picture");
    else
        DV_REFUSE(fabs((double)dw*h/w - dh) <= 1.01, "the picture is not drawn at its own shape");
    for (int i = 0; i < 4 && !whole; ++i)
        d->view[i] = (double)view[i];
    d->has_view = !whole;
    d->source_w = w;
    d->source_h = h;
    d->dest_x = x;
    d->dest_y = y;
    d->dest_w = dw;
    d->dest_h = dh;
    return true;
}
/* The same for a picture drawn whole, without a view. */
static inline bool dvbridge_dv_geometry(struct dvbridge_dv *d, int w, int h, int x, int y, int dw, int dh)
{
    return dvbridge_dv_geometry_view(d, w, h, x, y, dw, dh, NULL);
}
/* Hades: an edge of the active area, at offset in the picture's samples from its first edge (left
 * or top), on the raster through the view: in [0, size] of the place */
static inline long dvbridge_dv_through_view(double offset, double v0, double v1, int size)
{
    const long at = lround((offset - v0) * size / (v1 - v0));
    return at < 0 ? 0 : at > size ? size : at;
}
/* The level 5 offsets as offsets of the decoded picture, in the 3840x2160 raster: false when they
 * do not leave a picture. */
static inline bool dvbridge_dv_area(struct dvbridge_dv *d, unsigned l, unsigned r, unsigned t,
                                    unsigned b, unsigned v[4])
{
    int w = d->source_w ? d->source_w : 3840, h = d->source_h ? d->source_h : 2160;
    int dw = d->dest_w ? d->dest_w : 3840, dh = d->dest_h ? d->dest_h : 2160;
    /* 6.2.2: the bottom right active pixel (Xsize - 1 - right, Ysize - 1 - bottom) is no smaller
     * than the top left one (left, top) */
    DV_REQUIRE(l < (unsigned)w && r < (unsigned)w - l && t < (unsigned)h && b < (unsigned)h - t);
    /* Hades: through the part of the picture drawn, where it is not all of it: the edges of the
     * active area beyond that part are those of its place */
    if (d->has_view) {
        v[0]=d->dest_x+dvbridge_dv_through_view(l, d->view[0], d->view[2], dw);
        v[1]=3840-d->dest_x-dw+(dw-dvbridge_dv_through_view((double)w-r, d->view[0], d->view[2], dw));
        v[2]=d->dest_y+dvbridge_dv_through_view(t, d->view[1], d->view[3], dh);
        v[3]=2160-d->dest_y-dh+(dh-dvbridge_dv_through_view((double)h-b, d->view[1], d->view[3], dh));
        return v[0] + v[1] < 3840 && v[2] + v[3] < 2160;
    }
    /* the whole picture at its place: each offset scaled from the picture's samples to the place */
    v[0] = d->dest_x + lround((double)l * dw / w);
    v[1] = 3840 - d->dest_x - dw + lround((double)r * dw / w);
    v[2] = d->dest_y + lround((double)t * dh / h);
    v[3] = 2160 - d->dest_y - dh + lround((double)b * dh / h);
    return v[0] + v[1] < 3840 && v[2] + v[3] < 2160;
}
/* Hades: the blanking margins of a frame from its level 5 offsets.
 *
 * The offsets describe the canvas that the RPU was made for. A picture of 3840x2160 is that canvas
 * (taken as such, as before). A smaller one may be that canvas too (an HD stream with an RPU of its
 * own), or a part of a 3840x2160 master: an encode that cropped the bars off, or scaled the master
 * down, or both, and kept its RPU. Its offsets then count bars that the picture no longer has, in
 * pixels of the master: read as offsets of the picture, they paint real rows black (a 3840x1600
 * crop with top and bottom offsets of 280, placed at row 280, would lose 280 rows at each end).
 * Nothing in the metadata says which canvas it is, so both readings are made:
 *  - as offsets of the picture (dvbridge_dv_area());
 *  - as offsets of a 3840x2160 master that the picture fills in width or in height, scaled by
 *    s = min(3840 / w, 2160 / h), so that on the other axis 3840 - s*w (or 2160 - s*h) of the
 *    master was cropped. Where it is not known on which side, each offset is lowered by all of
 *    it: max(0, offset - removed), never by less than the bars were really cropped by. A crop of
 *    exactly the bars (offsets adding up to the part removed) leaves no margin on that axis.
 * Each side gets the smaller margin of the two readings: a wrong reading can only leave a part of
 * the bars unpainted (they are black in the picture all the same, and the display is told of
 * smaller bars), never paint the picture. For a 3840x2160 picture both readings are the same. When
 * the offsets fit only the second reading (more bars than the picture has rows), that one is
 * taken; when they fit neither, the frame is refused as before. Not covered: a picture cropped on
 * both axes from the master; the first reading then holds as before.
 * Hades: the smaller margin is the price of not knowing (an HD stream whose RPU is of its own size,
 * as ETSI GS CCM 001 has it, is sent half of its bars, and zoomed to half of them). Where a
 * measurement of the video's pictures found the band between the two readings black, with picture
 * next to it, and never picture across it (l5_picture, dvbridge_l5check.h), the first reading is
 * taken wherever it fits. A 3840x2160 picture is not concerned: its two readings are one. */
#define DVBRIDGE_DV_L5_NO_PICTURE "the level 5 offsets leave no picture"
static inline bool dvbridge_dv_margins(struct dvbridge_dv *d, unsigned l, unsigned r,
                                       unsigned t, unsigned b, unsigned v[4])
{
    const int w = d->source_w ? d->source_w : 3840, h = d->source_h ? d->source_h : 2160;
    const int dw = d->dest_w ? d->dest_w : 3840, dh = d->dest_h ? d->dest_h : 2160;
    const unsigned offsets[4] = {l, r, t, b};
    unsigned given[4] = {0};
    const bool fits = dvbridge_dv_area(d, l, r, t, b, given);
    if (!fits)
        memset(given, 0, sizeof(given));
    memcpy(d->reading.l5, offsets, sizeof(offsets));
    memcpy(d->reading.as_given, given, sizeof(given));
    d->reading.l5_master = false;
    d->reading.l5_picture = false;
    const char *none = DVBRIDGE_DV_L5_NO_PICTURE;
    if (w == 3840 && h == 2160) {
        DV_REFUSE(fits, none);
        memcpy(v, given, sizeof(given));
        return true;
    }
    const bool master = l < 3840 && r < 3840 - l && t < 2160 && b < 2160 - t;
    DV_REFUSE(fits || master, none);
    /* Hades: offsets of the picture, as measured for its video (l5_picture), where they fit it */
    const bool picture = fits && d->l5_picture && d->l5_picture_video == d->cm40_video;
    unsigned m[4];
    if (master) {
        const double s = fmin(3840.0 / w, 2160.0 / h);
        const double removed[2] = {fmax(0.0, 3840.0 - s * w), fmax(0.0, 2160.0 - s * h)};
        for (int i = 0; i < 4; i++) {
            const double left = fmax(0.0, offsets[i] - removed[i / 2]); /* in the master */
            const double scale = i < 2 ? (double)dw / w : (double)dh / h;
            m[i] = (unsigned)lround(left / s * scale);
            /* Hades: through the part of the picture drawn (see dvbridge_dv_area()) */
            if (d->has_view) {
                const double at = left / s, v0 = d->view[i < 2 ? 0 : 1], v1 = d->view[i < 2 ? 2 : 3];
                const int size = i < 2 ? dw : dh, full = i < 2 ? w : h;
                m[i] = (unsigned)(i % 2 == 0 ? dvbridge_dv_through_view(at, v0, v1, size)
                                             : size - dvbridge_dv_through_view(full - at, v0, v1, size));
            }
        }
        m[0] += d->dest_x;
        m[1] += 3840 - d->dest_x - dw;
        m[2] += d->dest_y;
        m[3] += 2160 - d->dest_y - dh;
        DV_REFUSE(m[0] + m[1] < 3840 && m[2] + m[3] < 2160, none);
    }
    for (int i = 0; i < 4; i++) {
        v[i] = !master || picture ? given[i] : !fits ? m[i] : m[i] < given[i] ? m[i] : given[i];
        d->reading.l5_master |= !fits || v[i] != given[i];
        d->reading.l5_picture |= picture && master && m[i] < given[i];
    }
    return true;
}
/* Hades: the level 5 offsets of video (dvbridge_cm40_video_of()) are read as offsets of its picture from its next frame
 * on (on: l5_picture), or as before (off, where they were so for that video: a measured picture had picture across the
 * band between the two readings) */
static inline void dvbridge_dv_l5_of_picture(struct dvbridge_dv *d, unsigned video, bool on)
{
    if (on) {
        d->l5_picture = true;
        d->l5_picture_video = video;
    } else if (d->l5_picture && d->l5_picture_video == video)
        d->l5_picture = false;
}
/* Hades: the level 5 offsets offsets (left, right, top, bottom, as the RPU gives them) of the video that a frame is of
 * (cm40_video) are left aside */
static inline bool dvbridge_dv_l5_ignored(const struct dvbridge_dv *d, const unsigned offsets[4])
{
    return d->l5_ignored && d->l5_ignored_video == d->cm40_video &&
           !memcmp(d->l5_ignored_offsets, offsets, sizeof(d->l5_ignored_offsets));
}
/* Hades: these level 5 offsets of video (dvbridge_cm40_video_of()) are left aside from the next frame on, while they
 * come; why: a fixed text, for the log; NULL: they are taken again (where they are the ones left aside). Where a level 5
 * block describes bars that the picture does not have (the RPU of another framing of the film: an encode cropped on
 * both axes or re-framed from its master, a picture "open matte" with the RPU of the letterboxed one), every way of
 * native output loses those rows of the picture: the transport is black outside the active area (dvbridge_source.h),
 * the converted transport is masked there (mask_active_area()), and the display is told that they are bars. The
 * decision is of one value of the offsets in one video: a frame with other offsets reads its own. The video may be one
 * whose frames come later (a measurement decides after the picture was drawn: dvbridge_l5check.h). */
static inline void dvbridge_dv_ignore_l5_of(struct dvbridge_dv *d, unsigned video, const unsigned offsets[4],
                                            const char *why)
{
    if (!why) {
        if (d->l5_ignored && d->l5_ignored_video == video &&
            !memcmp(d->l5_ignored_offsets, offsets, sizeof(d->l5_ignored_offsets)))
            d->l5_ignored = false;
        return;
    }
    d->l5_ignored = true;
    d->l5_ignored_video = video;
    memcpy(d->l5_ignored_offsets, offsets, sizeof(d->l5_ignored_offsets));
    d->l5_ignored_why = why;
}
/* Hades: the blanking margins of a frame and the level 5 values sent from its level 5 offsets, as
 * dvbridge_dv_margins() reads them; or, where they are left aside for its video (dvbridge_dv_l5_ignored()), from the
 * place of its picture, as for metadata without a level 5 block (dvbridge_dv_made_area()): nothing inside the place is
 * blanked, and the display is told that the active area is the picture. Offsets that fit no reading (more bars than the
 * picture has, as offsets of the picture and as those of a 3840x2160 master) cannot describe the picture: they are
 * left aside. Before, such a frame was refused, and the video left native output. Offsets that fit are not changed
 * here unless a measurement left them aside. */
static inline bool dvbridge_dv_l5(struct dvbridge_dv *d, unsigned l, unsigned r, unsigned t, unsigned b,
                                  unsigned v[4])
{
    d->reading.l5_ignored = NULL;
    const unsigned offsets[4] = {l, r, t, b};
    if (!dvbridge_dv_l5_ignored(d, offsets)) {
        if (dvbridge_dv_margins(d, l, r, t, b, v))
            return true;
        /* (any other refusal stands) */
        if (!d->refused || strcmp(d->refused, DVBRIDGE_DV_L5_NO_PICTURE))
            return false;
        dvbridge_dv_ignore_l5_of(d, d->cm40_video, offsets,
                                 "they fit no reading of the picture: more bars than it has, as offsets of the "
                                 "picture and as those of a 3840x2160 master");
    }
    if (!dvbridge_dv_margins(d, 0, 0, 0, 0, v))
        return false; /* (d->refused says why) */
    memcpy(d->reading.l5, offsets, sizeof(offsets));
    d->reading.l5_master = false;
    d->reading.l5_ignored = d->l5_ignored_why;
    d->refused = NULL;
    return true;
}
/* Hades: the bars inside the picture that the blanking margins of the last frame made (left, right, top, bottom, in
 * samples of the picture: the margins less the place's own, at the picture's scale); false where the picture is drawn
 * through a view (zoom, a shift, stretching), whose bars are not those of the picture. */
static inline bool dvbridge_dv_picture_bars(const struct dvbridge_dv *d, unsigned bars[4])
{
    if (d->has_view || !d->dest_w || !d->dest_h || !d->source_w || !d->source_h)
        return false;
    const long in[4] = {(long)d->margins[0] - d->dest_x, (long)d->margins[1] - (3840 - d->dest_x - d->dest_w),
                        (long)d->margins[2] - d->dest_y, (long)d->margins[3] - (2160 - d->dest_y - d->dest_h)};
    for (int i = 0; i < 4; i++)
        bars[i] = in[i] <= 0 ? 0u
                             : (unsigned)lround((double)in[i] * (i < 2 ? d->source_w : d->source_h) /
                                                (i < 2 ? d->dest_w : d->dest_h));
    return true;
}
/* Whether the enhancement layer of a stream that does not set disable_residual_flag adds nothing to
 * the picture (a MEL, as a profile 7 stream may carry), by libplacebo's criterion: the non-linear
 * inverse quantization (CCM 001 clause 5) of each of the three components is the linear dead zone
 * method, with no offset, a vdr_in_max of 1 (2^coef_log2_denom in the fixed point of the RPU), and no
 * dead zone slope or threshold. */
static inline bool dvbridge_dv_is_mel(const AVDOVIMetadata *m)
{
    if (!m)
        return false;
    const AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    const AVDOVIDataMapping *map = av_dovi_get_mapping(m);
    if (h->disable_residual_flag || h->coef_log2_denom > 32 ||
        map->nlq_method_idc != AV_DOVI_NLQ_LINEAR_DZ)
        return false;
    const uint64_t one = (uint64_t)1 << h->coef_log2_denom;
    for (int c = 0; c < 3; c++) {
        const AVDOVINLQParams *q = &map->nlq[c];
        if (q->nlq_offset || q->vdr_in_max != one || q->linear_deadzone_slope ||
            q->linear_deadzone_threshold)
            return false;
    }
    return true;
}
/* Appends the low 16 bits of v to the payload, the high byte first (6.2.1: _hi before _lo). */
static inline void dvbridge_dv_u16(struct dvbridge_dv *d, unsigned v)
{
    d->payload[d->size++] = (uint8_t)(v >> 8 & 0xFF);
    d->payload[d->size++] = (uint8_t)(v & 0xFF);
}
/* Appends the 32 bits of v, byte 3 (the highest) first (6.2.1: YCCtoRGB_offset, ext_block_length). */
static inline void dvbridge_dv_u32(struct dvbridge_dv *d, unsigned v)
{
    dvbridge_dv_u16(d, v >> 16 & 0xFFFF);
    dvbridge_dv_u16(d, v & 0xFFFF);
}
/* 6.3.4: the CRC32 of the model of ISO/IEC 13818-1 annex A: generator polynomial 0x04C11DB7, the
 * register preset to all ones, each byte entered most significant bit first, no reflection and no
 * final XOR. Over a whole packet whose tail holds the CRC of the rest, the result is 0 (6.4.3). */
static inline uint32_t dvbridge_dv_crc(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint32_t)p[i] << 24;
        for (int k = 0; k < 8; k++)
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    return crc;
}
/* Hades: a new stream (the output was given back, or the renderer starts again): the serializer
 * starts again, but the metadata id goes on from where it was, so that the display, which may
 * still hold metadata of that id, sees a new one. */
static inline void dvbridge_dv_restart(struct dvbridge_dv *d)
{
    const unsigned id = d->id;
    const bool no_trims = d->no_trims, cm40_default = d->cm40_default, cm40_auto = d->cm40_auto,
               cm40_auto_no_trims = d->cm40_auto_no_trims, refresh_all = d->refresh_all;
    const unsigned cm40_auto_peak_pq = d->cm40_auto_peak_pq;
    /* (Hades: the decision of the automatic choice is of the video, not of the stream of native output) */
    const bool cm40_auto_decided = d->cm40_auto_decided, cm40_auto_on = d->cm40_auto_on,
               cm40_auto_revoked = d->cm40_auto_revoked, cm40_menus = d->cm40_menus;
    const unsigned cm40_auto_source = d->cm40_auto_source, cm40_video = d->cm40_video;
    /* (Hades: and the level 5 offsets left aside for a video: dvbridge_dv_l5()) */
    const bool l5_ignored = d->l5_ignored;
    const unsigned l5_ignored_video = d->l5_ignored_video;
    unsigned l5_ignored_offsets[4];
    memcpy(l5_ignored_offsets, d->l5_ignored_offsets, sizeof(l5_ignored_offsets));
    const char *l5_ignored_why = d->l5_ignored_why;
    /* (Hades: and the reading of the offsets measured for a video: dvbridge_dv_l5_of_picture()) */
    const bool l5_picture = d->l5_picture;
    const unsigned l5_picture_video = d->l5_picture_video;
    /* (Hades: and the form of the metadata, which is the user's) */
    const unsigned l5_form = d->l5_form;
    const bool level_order = d->level_order, l254_zero = d->l254_zero, l3_neutral = d->l3_neutral;
    const int black_step = d->black_step;
    const unsigned brighter = d->brighter;
    const int brighter_start = d->brighter_start, brighter_held = d->brighter_held;
    memset(d, 0, sizeof(*d));
    d->brighter = brighter;
    d->brighter_start = brighter_start;
    d->brighter_held = brighter_held;
    d->l5_form = l5_form;
    d->level_order = level_order;
    d->l254_zero = l254_zero;
    d->l3_neutral = l3_neutral;
    d->black_step = black_step;
    d->l5_picture = l5_picture;
    d->l5_picture_video = l5_picture_video;
    d->l5_ignored = l5_ignored;
    d->l5_ignored_video = l5_ignored_video;
    memcpy(d->l5_ignored_offsets, l5_ignored_offsets, sizeof(l5_ignored_offsets));
    d->l5_ignored_why = l5_ignored_why;
    d->cm40_auto_decided = cm40_auto_decided;
    d->cm40_auto_on = cm40_auto_on;
    d->cm40_auto_revoked = cm40_auto_revoked;
    d->cm40_auto_source = cm40_auto_source;
    d->cm40_video = cm40_video;
    d->cm40_menus = cm40_menus;
    d->id = id;
    d->no_trims = no_trims;
    d->refresh_all = refresh_all;
    d->cm40_default = cm40_default;
    d->cm40_auto = cm40_auto;
    d->cm40_auto_no_trims = cm40_auto_no_trims;
    d->cm40_auto_peak_pq = cm40_auto_peak_pq;
    d->restart = true;
}
/* Hades: the extension levels that the serializer knows. ETSI GS CCM 001 V1.1.1 defines 1, 2 and 5
 * (Table 7: 0, 3, 4 and 6 to 255 are reserved there); the others here are those that Dolby Vision
 * RPUs carry as FFmpeg reads them (dovi_rpudec.c): 4 and 6 of content mapping v2.9, 3, 8 to 11 and
 * 254 of v4.0, and 255 (encoder data). A block of any other level is left out: CCM 001 has a
 * display ignore a reserved level ("Blocks using values of ext_block_level that are reserved shall
 * be ignored"), and the serializer does the same instead of refusing the frame. (It said that
 * Table 7 named all of these.) */
static inline bool dvbridge_dv_level_known(unsigned level)
{
    return (level >= 1 && level <= 6) || (level >= 8 && level <= 11) || level == 254 || level == 255;
}
/* Hades: whether a frame that comes the given time after the last presented one refreshes the
 * scene. A frame that was not shown (dropped, or not presented) may have been the first of a
 * scene: its scene_refresh_flag is lost with it, and the display would carry its temporal
 * filtering over the cut. So a gap of more than 1.5 frames refreshes: at 24 frames a second one
 * frame missing is 83 ms, which the earlier rule (more than 0.1 s) let through. The duration of a
 * frame comes from the player (the frame rate of the stream). It is not taken where the gaps do
 * not bear it out: when more than half of the last 16 gaps, this one among them, were longer than
 * 1.5 frames (a frame rate that does not describe the stream, or frames dropped all the time), the
 * earlier rule holds, and so it does without a duration. (So a frame rate that is wrong never
 * refreshes a scene of its own making; the price is the first gap of a stream, which alone is half
 * of what is known: a frame missing there goes by the earlier rule.) The earlier rule holds
 * always as well: a frame rate that is too low cannot take away a refresh that it gave. */
static inline bool dvbridge_dv_gap_refresh(struct dvbridge_dv *d, double gap)
{
    const bool known = isfinite(d->period) && d->period >= DVBRIDGE_PTS_PER_SECOND / 240 &&
                       d->period <= DVBRIDGE_PTS_PER_SECOND;
    const bool earlier = gap > 0.1 * DVBRIDGE_PTS_PER_SECOND;
    if (!known)
        return earlier;
    const bool long_gap = gap > 1.5 * d->period;
    d->gaps_over = (uint16_t)(d->gaps_over << 1 | long_gap);
    if (d->gaps_seen < 16)
        d->gaps_seen++;
    unsigned over = 0;
    for (unsigned i = 0; i < d->gaps_seen; i++)
        over += (d->gaps_over >> i) & 1;
    const bool trusted = 2 * over <= d->gaps_seen;
    return earlier || (trusted && long_gap);
}
/* Hades: metadata without a level 1 block are sent (dvbridge_dv_inferred_l1()): for the tests */
#define DVBRIDGE_DV_L1_INFERRED 1
/* Hades: a level 1 block of the values that ETSI GS CCM 001 V1.1.1 6.2.2 gives a picture whose metadata have none:
 * "If min_PQ is not present, it shall be inferred to be equal to the value of source_min_PQ", max_PQ that of
 * source_max_PQ, avg_PQ "(source_min_PQ + source_max_PQ)/2" ("/" an integer division with truncation, clause 4.2).
 * It is written only before a level 5 block that would otherwise follow no level 1 or 2 block, which 6.2.2 does not
 * allow ("An extended display mapping metadata block with ext_block_level equal to 5 shall be preceded by at least
 * one extended display mapping metadata block with ext_block_level equal to 1 or 2"): it says what the absence of the
 * block says, so nothing of what the display makes of the picture changes, and the payload is one that the clause
 * allows. Elsewhere the metadata go out without one, as the RPU has none. (Before, such a frame was refused, and the
 * video went out as HDR10: issue #36, a profile 8.1 stream with a level 5 block and no level 1 block.) */
static inline bool dvbridge_dv_inferred_l1(struct dvbridge_dv *d, const AVDOVIColorMetadata *c, unsigned count_pos)
{
    DV_REFUSE(d->size + 11 <= DVBRIDGE_DV_MAX_PAYLOAD && d->payload[count_pos] + 1u <= AV_DOVI_MAX_EXT_BLOCKS,
              "the content mapping v2.9 part alone is over 512 bytes");
    /* 6.2.1 tables 4 and 5: ext_block_length 6 (6.2.2), ext_block_level 1, then min_PQ, max_PQ, avg_PQ */
    dvbridge_dv_u32(d, 6);
    d->payload[d->size++] = 1;
    dvbridge_dv_u16(d, c->source_min_pq);
    dvbridge_dv_u16(d, c->source_max_pq);
    dvbridge_dv_u16(d, (c->source_min_pq + c->source_max_pq) / 2u);
    d->payload[count_pos]++; /* num_ext_blocks */
    d->reading.l1_made = true;
    return true;
}
/* Hades (3.0): margins of the 3840x2160 raster (left, right, top, bottom) as those of the raster that is sent: ETSI GS
 * CCM 001 V1.1.1 6.2.2 has the level 5 offsets count from the edges of the current picture */
static inline void dvbridge_dv_sent(const struct dvbridge_dv *d, unsigned v[4])
{
    for (int i = 0; i < 2; i++)
        v[2 * i + 1] -= v[2 * i + 1] < d->beyond[i] ? v[2 * i + 1] : d->beyond[i];
}
/* Hades: the level 5 block made for the raster, where the metadata have none: the place of the
 * picture (dvbridge_dv_margins() of no offsets), each edge drawn over beyond taken out over its
 * bar as far as taken says (dvbridge_dv_reached()).
 * Hades: where that place is the whole raster (the four margins 0), no block is made: the metadata
 * go out without a level 5 block, as the RPU has none. A display reads the active area as the whole
 * picture either way (ETSI GS CCM 001 V1.1.1, 6.2.2), but displays do not treat the two alike: with
 * an RPU of a positive lift in its level 2 trims, an LG C1 and a Hisense TV left the lift aside
 * without a level 5 block and applied it with a whole-frame one (measured by fandangos with a
 * colorimeter and the TVs' own captures: the shadows 11.8 to 13.1 times brighter), and the TVs' own
 * players and an OPPO UDP-203 send none. A block of zeros made here described nothing that the RPU
 * did not, and changed the picture. Where the player itself puts bars around the picture (a picture
 * placed in the raster with its own shape), the block is made as before: they are the bars of what
 * is sent. Whether a block is made goes by the place only, not by what is drawn over the bars
 * (taken), so that it does not come and go with subtitles or the OSD. Hades' own metadata (HDR10,
 * HDR10+ and HLG sent as Dolby Vision, the menus) have a level 5 block of their own
 * (dvbridge_profile81_metadata()), sent as before. */
static inline bool dvbridge_dv_made_area(struct dvbridge_dv *d, const unsigned taken[4], unsigned count_pos,
                                         const AVDOVIColorMetadata *infer)
{
    unsigned v[4];
    if (!dvbridge_dv_margins(d, 0, 0, 0, 0, v))
        return false; /* (d->refused says why) */
    memcpy(d->margins, v, sizeof(d->margins));
    dvbridge_dv_sent(d, v);
    if (!v[0] && !v[1] && !v[2] && !v[3]) {
        d->reading.l5_none = true;
        return true;
    }
    /* Hades: a block of the place is Hades' own (l5_form): the RPU has none to send as it is, none is made, or none
     * is sent */
    if (d->l5_form != DVBRIDGE_DV_L5_PLACED) {
        d->reading.l5_left_out = true;
        return true;
    }
    for (int j = 0; j < 4; j++)
        v[j] = dvbridge_dv_reached(v[j], taken[j]); /* Hades: taken out to what is drawn over the bars */
    DV_REFUSE(d->size + 13 <= DVBRIDGE_DV_MAX_PAYLOAD,
              "the content mapping v2.9 part alone is over 512 bytes");
    /* Hades: a level 5 block follows a level 1 or 2 block (6.2.2): one of the inferred values where there is none */
    if (infer && !dvbridge_dv_inferred_l1(d, infer, count_pos))
        return false; /* (d->refused says why) */
    DV_REFUSE(d->size + 13 <= DVBRIDGE_DV_MAX_PAYLOAD,
              "the content mapping v2.9 part alone is over 512 bytes");
    /* 6.2.1 tables 4 and 5: ext_block_length 8 (6.2.2), ext_block_level 5, then the active area
     * offsets: left, right, top, bottom */
    dvbridge_dv_u32(d, 8);
    d->payload[d->size++] = 5;
    for (int j = 0; j < 4; j++)
        dvbridge_dv_u16(d, v[j]);
    d->payload[count_pos]++; /* num_ext_blocks */
    return true;
}
/* Hades: the converted payload of a level 254 block (wire, size bytes: dm_mode, dm_version_index) in the form asked
 * for (l254_zero): its dm_version_index 0. Returns whether it was changed. */
static inline bool dvbridge_dv_l254_form(const struct dvbridge_dv *d, uint8_t *wire, int size)
{
    if (!d->l254_zero || size != 2 || !wire[1])
        return false;
    wire[1] = 0;
    return true;
}
/* Hades: the extension blocks of the payload, whose count is at count_pos and which follow it to its end, put in the
 * order of their level, the blocks of one level in the order they were written (level_order). False where the blocks
 * do not read back as dvbridge_dv_metadata() writes them (not reached), the payload then as it was. */
static inline bool dvbridge_dv_order_by_level(struct dvbridge_dv *d, unsigned count_pos)
{
    const unsigned count = d->payload[count_pos];
    unsigned at[64], length[64], pos = count_pos + 1;
    if (count > 64 || d->size > DVBRIDGE_DV_MAX_PAYLOAD)
        return false;
    for (unsigned i = 0; i < count; i++) {
        if (d->size < pos || d->size - pos < 5)
            return false;
        const uint32_t n = (uint32_t)d->payload[pos] << 24 | (uint32_t)d->payload[pos + 1] << 16 |
                           (uint32_t)d->payload[pos + 2] << 8 | d->payload[pos + 3];
        if (n > d->size - pos - 5)
            return false;
        /* a stable insertion by level: after every block already placed whose level is not greater */
        unsigned k = i;
        for (; k > 0 && d->payload[at[k - 1] + 4] > d->payload[pos + 4]; k--) {
            at[k] = at[k - 1];
            length[k] = length[k - 1];
        }
        at[k] = pos;
        length[k] = 5 + n;
        pos += 5 + n;
    }
    if (pos != d->size)
        return false;
    uint8_t blocks[DVBRIDGE_DV_MAX_PAYLOAD];
    unsigned to = 0;
    for (unsigned i = 0; i < count; i++) {
        memcpy(blocks + to, d->payload + at[i], length[i]);
        to += length[i];
    }
    memcpy(d->payload + count_pos + 1, blocks, to);
    d->reading.level_order = true;
    return true;
}
/* The payload of 6.2 and its packets of 6.3 for the frame being rendered: the metadata are that
 * frame's (not the decoder's newest), and a repeated presentation time (a pause) keeps the same payload.
 * A discontinuity forces scene refresh; no stale RPU across a seek.
 * Hades: source: the transported picture is the output picture of the composer, in the colour
 * representation of the RPU (dvbridge_source.h); else it is reconstructed and converted to BT.2020
 * YCbCr, limited range, 12 bits. The header describes the transported picture (ETSI GS CCM 001
 * V1.1.1, 6.2.2).
 * Hades: cover, the edges of the active picture beyond which something is drawn over the picture
 * (1 left, 2 right, 4 top, 8 bottom: the order of the margins). CCM 001 6.2.2 has the level 5
 * offsets "specify the active area of current picture, in terms of a rectangular region", and the
 * metadata of levels 1 and 2 "shall be applied to the active area": an area that leaves out what is
 * drawn over the bars describes another picture than the one transported, and a display may leave
 * those pixels out of its mapping, or blank them. On each edge drawn over beyond, the bar of that edge
 * is taken into the area as far as what is drawn in it reaches (reach_drawn, given with cover; the
 * whole bar, an offset of 0, where that is not known): the area then holds every pixel of the picture
 * and of what is drawn over it, and the black between the two, as the film's own does; the black
 * beyond stays outside it. (dvbridge_candidate_cover_reach() makes the payload again once that is
 * known.) The blanking margins stay the film's.
 * Hades: an edge stays taken out for DVBRIDGE_DV_COVER_HOLD after the last frame with something
 * drawn over the bars beyond it (held_until), so that the area does not change with every line of
 * subtitles or every frame presented a frame ahead (which takes every edge that has bars). The area
 * still holds every pixel that is drawn over, from the frame it is first drawn on: nothing is late.
 * A change of the area sent takes a new metadata id, as any change of the metadata does (6.3.1:
 * "Each time the metadata of the HDR picture changes in a way that requires transmission of new HDR
 * DM metadata, a metadata_id is incremented"), and is not a scene cut: the flag is the RPU's (6.2.2:
 * scene_refresh_flag says that the picture "is the first picture of a scene"; what is drawn over
 * the bars does not make one, and the content range and trims of levels 1 and 2 stay the scene's).
 * It was: every change of the area refreshed the scene, so every line of subtitles in a bar, the
 * OSD, and every switch of the presentation a frame ahead made the display start its mapping again
 * in the middle of a scene.
 * Hades: no_trims, the trims are left out (levels 2 and 8, and 10, the targets of level 8): for a
 * display whose own mapping does better without them (a projector whose blacks the trims of its
 * target lift). What is left is what an RPU without trims carries: the content range of level 1
 * and the rest, which the display maps from itself. dovi_tool's "safe" CM v4.0 default is such a
 * set as well (levels 3, 9, 11 and 254, without 8 and 10). */
/* Hades: trim_offset with the black step added (dvbridge_dv::black_step), clamped to its 12 bits */
static inline unsigned dvbridge_dv_black(struct dvbridge_dv *d, unsigned offset)
{
    const int v = (int)offset + d->black_step;
    if (v < 0 || v > 4095)
        d->reading.black_clamped++;
    return v < 0 ? 0u : v > 4095 ? 4095u : (unsigned)v;
}
/* Hades: the level 2 block of the black step, for a frame that sends no trims (dvbridge_dv::black_step): the
 * display's peak as its target, every trim neutral but the offset. Not where it would leave no room for the level 5
 * block made where the metadata have none (13 bytes, a block). */
static inline void dvbridge_dv_black_l2(struct dvbridge_dv *d, unsigned count_pos)
{
    const unsigned v[7] = {d->cm40_auto_peak_pq, 2048, dvbridge_dv_black(d, 2048), 2048, 2048, 2048, 2048};
    if (d->size + 5 + 14 + 13 > DVBRIDGE_DV_MAX_PAYLOAD || d->payload[count_pos] + 2u > AV_DOVI_MAX_EXT_BLOCKS)
        return;
    dvbridge_dv_u32(d, 14); /* ext_block_length (6.2.2) */
    d->payload[d->size++] = 2;
    for (unsigned j = 0; j < 7; j++)
        dvbridge_dv_u16(d, v[j]);
    d->payload[count_pos]++;
    d->reading.black_l2_added = true;
}
/* Hades: source: 0 the picture converted to BT.2020, 1 the composer's picture as it is, 2 the
 * composer's picture (YCbCr, or ICtCp with the matrices of its RPU) in IPT-PQ-c2 with the matrices of a
 * licensed core (dvbridge_source_to_ipt(), dvbridge_ipt.h) */
/* Hades: every bar held for subtitles is let go, and the lines over them are counted again from none
 * (subtitles turned off or changed, the video gone back: dvbridge_dv_metadata(), dvbridge_subtitles_gone()) */
static inline void dvbridge_dv_subtitles_let_go(struct dvbridge_dv *d, const char *why)
{
    if (d->sub_held)
        d->sub_why = why;
    memset(d->sub_last, 0, sizeof(d->sub_last));
    memset(d->sub_seen, 0, sizeof(d->sub_seen));
    memset(d->sub_was, 0, sizeof(d->sub_was));
    memset(d->sub_reach, 0, sizeof(d->sub_reach));
    d->sub_held = 0;
}

/* Hades: more brightness (dvbridge_dv::brighter): whether the scene of this frame is taken up; where it is, its curve
 * in d->bright (12-bit PQ: the knee K, the scene's brightest S and T, the level 1 maximum sent in place of S) and the
 * level 1 block sent in place of the video's in l1 (min, max, avg: each value of the scene's level 1, its level 3
 * folded in, as dvbridge_brighter_code(value, K, S, T) of dvbridge_gl_pack.h, the curve of its pixels). The curve of
 * "Brighter than mastered" (expand_inverse() of dvbridge_placebo.c), with the display's peak P (cm40_auto_peak_pq):
 *  - the scene's level 1 as the serializer sends it (Hades' own metadata at most the source display, the average
 *    within the minimum and the maximum), with the offsets of its level 3 block added as SMPTE ST 2094-10:2021 6.1.6
 *    to 6.1.9 define them (as dvbridge_level1_effective() reads them), or alone where the sums do not keep
 *    0 <= min < avg < max <= 1;
 *  - T and K as dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h has them with the shape of d->brighter_start
 *    and d->brighter_held (the same definition as an SDR video expanded to HDR under the menus), the mid-tones taken
 *    up too with DVBRIDGE_DV_BRIGHTER_MIDTONES, and T at most the maximum of the source display as the header sends
 *    it (source_max_PQ): the display is never told of a scene brighter than the display it was mastered on.
 * Only a frame of a video (not the menus, cm40_menus) with a level 1 block, with the display's peak known and the
 * scene above where the curve starts (100 cd/m2 by default) and below that peak and that maximum, and only where T is
 * 2 codes or more above S and S 2 or more above K, so that the codes of every transport move
 * (dvbridge_brighter_code_of() takes 2 codes of 12-bit PQ to at least one of any transport); d->reading.bright_none
 * says why not. */
static inline bool dvbridge_dv_brighter(struct dvbridge_dv *d, const AVDOVIMetadata *m, const AVDOVIColorMetadata *c,
                                        unsigned l1[3])
{
    d->bright[0] = d->bright[1] = d->bright[2] = 0u;
    if (d->brighter == DVBRIDGE_DV_BRIGHTER_OFF || d->cm40_menus)
        return false;
    const AVDOVIDmData *b1 = NULL, *b3 = NULL;
    for (int i = 0; i < m->num_ext_blocks; i++) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        if (e->level == 1 && !b1)
            b1 = e;
        if (e->level == 3 && !b3)
            b3 = e;
    }
    if (!d->cm40_auto_peak_pq) {
        d->reading.bright_none = "the display's peak is not known";
        return false;
    }
    if (!b1) {
        d->reading.bright_none = "the frame has no level 1 block";
        return false;
    }
    unsigned mn = b1->l1.min_pq, mx = b1->l1.max_pq, av = b1->l1.avg_pq;
    if (mn > 4095u || mx > 4095u || av > 4095u || mn > mx)
        return false; /* (refused by the serializer) */
    /* (as the level 1 block is sent: Hades' own metadata at most the source display) */
    if (d->own_metadata) {
        const unsigned top = c->source_max_pq < 2081 ? 2081 : c->source_max_pq;
        if (mx > top && mn <= top) {
            mx = top;
            if (av > top - 1)
                av = top - 1;
        }
    }
    if (b3) {
        const double fmn = mn / 4095.0 + ((int)b3->l3.min_pq_offset - 2048) / 2048.0,
                     fmx = mx / 4095.0 + ((int)b3->l3.max_pq_offset - 2048) / 2048.0,
                     fav = av / 4095.0 + ((int)b3->l3.avg_pq_offset - 2048) / 2048.0;
        if (0.0 <= fmn && fmn < fav && fav < fmx && fmx <= 1.0) {
            mn = (unsigned)(4095.0 * fmn + 0.5);
            mx = (unsigned)(4095.0 * fmx + 0.5);
            av = (unsigned)(4095.0 * fav + 0.5);
        }
    }
    if (av < mn)
        av = mn;
    if (av > mx)
        av = mx;
    unsigned knee = 0, top = 0;
    const char *why = dvbridge_brighter_curve_shaped(d->brighter == DVBRIDGE_DV_BRIGHTER_MIDTONES, d->brighter_start,
                                                     d->brighter_held, mx, av, d->cm40_auto_peak_pq, c->source_max_pq,
                                                     &knee, &top);
    if (why) {
        d->reading.bright_none = why;
        return false;
    }
    d->bright[0] = knee;
    d->bright[1] = mx;
    d->bright[2] = top;
    l1[0] = dvbridge_brighter_code(mn, knee, mx, top);
    l1[1] = top;
    l1[2] = dvbridge_brighter_code(av, knee, mx, top);
    return true;
}

static inline bool dvbridge_dv_metadata(struct dvbridge_dv *d, const AVDOVIMetadata *m, double pts,
                                        int source, unsigned cover)
{
    d->refused = NULL;
    DV_REFUSE(m && isfinite(pts), "no metadata, or no time of presentation");
    const AVDOVIColorMetadata *c = av_dovi_get_color(m);
    const AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    DV_REFUSE(c && h, "no header or colour metadata");
    DV_REFUSE(h->disable_residual_flag == 1 || d->fel_verified || dvbridge_dv_is_mel(m),
              "a residual of the enhancement layer (FEL) that the picture was not drawn with");
    DV_REFUSE(c->signal_eotf == 65535,
              "the colour metadata do not have the signal of the tunnel (signal_eotf)");
    DV_REFUSE(c->signal_color_space == 0 || c->signal_color_space == 2,
              "a signal colour space that is neither YCbCr nor ICtCp (signal_color_space)");
    DV_REFUSE(!c->signal_eotf_param0 && !c->signal_eotf_param1 && !c->signal_eotf_param2,
              "parameters of the signal EOTF that are not 0");
    DV_REFUSE(c->source_min_pq <= c->source_max_pq && c->source_max_pq <= 4095,
              "a source display whose minimum is above its maximum, or over 12 bits");
    DV_REFUSE(m->num_ext_blocks > 0 && m->num_ext_blocks <= AV_DOVI_MAX_EXT_BLOCKS,
              "no display management blocks (extension blocks) in the RPU");
    /* the last frame presented again (a pause) */
    bool repeat = d->frames && pts == d->last_pts;
    /* (a gap only counts between two frames of the stream: not into the first one, not for a
     * repeat, not backwards) */
    bool refresh = !d->frames || pts < d->last_pts ||
                   (!repeat && dvbridge_dv_gap_refresh(d, pts - d->last_pts));
    /* Hades: the edges taken out: drawn over in this frame, or held from one before it (a video that
     * goes back, a seek backwards, holds none from before) */
    if (d->frames && pts < d->last_pts) {
        memset(d->held_until, 0, sizeof(d->held_until));
        memset(d->guessed_until, 0, sizeof(d->guessed_until));
    }
    /* Hades: how far into the bars this frame is drawn over (0: the whole bar), used up here */
    unsigned drawn[4], lines[4];
    for (int j = 0; j < 4; j++) {
        drawn[j] = dvbridge_dv_reach(d->reach_drawn[j]);
        lines[j] = dvbridge_dv_reach(d->reach_subs[j]);
        d->reach_drawn[j] = d->reach_subs[j] = 0;
    }
    /* Hades: ... nor any held for subtitles (DVBRIDGE_DV_COVER_SUBTITLES), nor where the subtitles were
     * turned off or changed */
    const bool back = d->frames && pts < d->last_pts;
    /* Hades: ... and a bar held for subtitles that a seek lets go (the video went back, or went on at once past
     * DVBRIDGE_DV_SUBTITLE_HOLD from the last line over it) is armed again from the frame of the seek while the
     * subtitles stay on: the first line over it within DVBRIDGE_DV_SUBTITLE_HOLD of the seek holds it at once,
     * as a second line does (it was: held as anything drawn, let go 2 s after it, and taken out again with the
     * next line: the area sent changed twice more after each seek). A seek into a part without lines lets the
     * bar go at once, as before. The frame of a seek: one that goes back, or the first after the renderer's
     * queue was emptied (dvbridge_seeked()) that goes on by DVBRIDGE_DV_SUBTITLE_JUMP or more; playback with no
     * seek told is never one, however far apart the times of its frames are. */
    const bool seek = d->frames && !repeat &&
                      (back || (d->sub_seek && pts - d->last_pts >= DVBRIDGE_DV_SUBTITLE_JUMP));
    if (seek)
        d->sub_seek = false;
    unsigned rearm = 0;
    if (seek && !(cover & DVBRIDGE_DV_SUBTITLES_GONE))
        for (int j = 0; j < 4; j++)
            if ((d->sub_held >> j & 1) && (back || pts - d->sub_last[j] > DVBRIDGE_DV_SUBTITLE_HOLD))
                rearm |= 1u << j;
    if (back || (cover & DVBRIDGE_DV_SUBTITLES_GONE))
        dvbridge_dv_subtitles_let_go(d, back ? "the video went back"
                                              : "the subtitles were turned off or changed");
    for (int j = 0; j < 4; j++)
        if (rearm >> j & 1) {
            /* (on past the hold: let go here, as the frames below would) */
            if (d->sub_held >> j & 1) {
                d->sub_held &= ~(1u << j);
                d->sub_why = "the video went on past 30 s from the last subtitle";
            }
            d->sub_seen[j] = true;
            d->sub_last[j] = pts;
            d->sub_was[j] = false;
        }
    /* Hades: a measurement of what is drawn over the picture now replaces what was supposed of it
     * (DVBRIDGE_DV_COVER_GUESS): the edges supposed while it was not known are let go at once, and
     * not held for DVBRIDGE_DV_COVER_HOLD as if something had been seen there */
    if (cover & DVBRIDGE_DV_COVER_MEASURED)
        memset(d->guessed_until, 0, sizeof(d->guessed_until));
    /* Hades: how far each bar is taken into the area sent (0: not at all). It was the whole bar of an edge drawn over
     * beyond, so that a display that lifts the shadows inside the area lifted the black of the whole bar with one
     * line of text in it: now to the end of what is drawn in it, and the black after it stays outside. */
    unsigned taken[4] = {0};
    for (int j = 0; j < 4; j++) {
        if (d->held_until[j] <= pts)
            d->held_reach[j] = d->held_low[j] = 0;
        if (d->guessed_until[j] <= pts)
            d->guessed_reach[j] = 0;
        if (cover >> j & 1) {
            if (cover & DVBRIDGE_DV_COVER_GUESS) {
                d->guessed_until[j] = pts + DVBRIDGE_DV_COVER_HOLD;
                d->guessed_reach[j] = DV_MAX(d->guessed_reach[j], drawn[j]);
            } else {
                d->held_until[j] = pts + DVBRIDGE_DV_COVER_HOLD;
                if (drawn[j] >= d->held_reach[j]) {
                    d->held_reach[j] = drawn[j];
                    d->held_reach_until[j] = d->held_until[j];
                    d->held_low[j] = 0;
                } else
                    d->held_low[j] = DV_MAX(d->held_low[j], drawn[j]);
            }
        }
        /* (the OSD gone and the subtitles still there: back to them, DVBRIDGE_DV_COVER_HOLD after it) */
        if (d->held_low[j] && d->held_reach_until[j] <= pts) {
            d->held_reach[j] = d->held_low[j];
            d->held_reach_until[j] = pts + DVBRIDGE_DV_COVER_HOLD;
            d->held_low[j] = 0;
        }
        /* Hades: subtitles over the bar of this edge: a line that comes within DVBRIDGE_DV_SUBTITLE_HOLD of
         * the last one over it holds the edge, until none has come for that long (a pause, a repeat of the
         * frame, changes nothing) */
        if (!repeat) {
            const bool sub = (cover / DVBRIDGE_DV_COVER_SUBTITLES) >> j & 1;
            if (sub) {
                if (!d->sub_was[j] && d->sub_seen[j] &&
                    pts - d->sub_last[j] <= DVBRIDGE_DV_SUBTITLE_HOLD)
                    d->sub_held |= 1u << j;
                /* (the furthest line of those that keep coming: it only grows until they stop) */
                if (!d->sub_seen[j] || pts - d->sub_last[j] > DVBRIDGE_DV_SUBTITLE_HOLD)
                    d->sub_reach[j] = 0;
                d->sub_reach[j] = DV_MAX(d->sub_reach[j], lines[j]);
                d->sub_seen[j] = true;
                d->sub_last[j] = pts;
            }
            d->sub_was[j] = sub;
            if ((d->sub_held >> j & 1) && pts - d->sub_last[j] > DVBRIDGE_DV_SUBTITLE_HOLD) {
                d->sub_held &= ~(1u << j);
                d->sub_why = "no subtitle over it for 30 s";
            }
        }
        if (d->held_until[j] > pts)
            taken[j] = DV_MAX(taken[j], d->held_reach[j]);
        if (d->guessed_until[j] > pts)
            taken[j] = DV_MAX(taken[j], d->guessed_reach[j]);
        if (d->sub_held >> j & 1)
            taken[j] = DV_MAX(taken[j], d->sub_reach[j]);
    }
    d->reading.skipped = d->reading.skipped_level = 0;
    d->reading.l5_ignored = NULL;
    d->reading.l5_none = false;
    d->reading.l1_none = d->reading.l1_made = false;
    d->reading.l1_capped[0] = d->reading.l1_capped[1] = 0;
    d->reading.cm40_left_out = d->reading.cm40_dropped = d->reading.cm40_added = 0;
    d->reading.l5_left_out = d->reading.l5_as_given = d->reading.level_order = d->reading.l3_added = false;
    d->reading.l254_zeroed = 0;
    d->reading.black_l2 = d->reading.black_l8 = d->reading.black_clamped = 0;
    d->reading.black_l2_added = false;
    d->reading.black_l2_none = NULL;
    d->reading.bright_left_out = 0;
    d->reading.bright_l3 = false;
    d->reading.bright_none = NULL;
    d->reading.l2_repeated = 0;
    /* 6.2.1 table 3: dm_metadata() */
    d->size = 0;
    d->payload[d->size++] = 0; /* reserved_0x00_8bits */
    /* scene_refresh_flag (6.2.2): the last frame's for a repeat, 1 where the scene is refreshed
     * (Hades: and in every frame with refresh_all), else the RPU's */
    d->payload[d->size++] =
        (uint8_t)(repeat ? d->previous[1] : refresh || d->refresh_all ? 1 : c->scene_refresh_flag);
    int matrix[] = {9574,0,13802,9574,-1540,-5348,9574,17610,0};
    int lms[] = {7222,8771,390,2654,12430,1300,0,422,15962};
    unsigned offsets[] = {16777216, 134217728, 134217728}, depth = 12, space = 0;
    if (source) {
        /* Hades: the picture is the composer's output (5.4): YCCtoRGB, its offsets and RGBtoLMS
         * as the RPU codes them (13, 28 and 14 fractional bits), signal_bit_depth =
         * hdr_bit_depth, signal_color_space = the colour representation of the output picture
         * (table 6: 0 YCbCr, 2 ICtCp), which is that of the RPU (5.2.3: the representation of
         * the base layer). The reserved bytes stay as the clause has them. */
        const AVDOVIRpuDataHeader *hd = av_dovi_get_header(m);
        DV_REFUSE(hd->vdr_bit_depth == 12,
                  "the composer's picture is not of 12 bits (vdr_bit_depth)");
        for (int i = 0; i < 9; i++) {
            DV_REFUSE(c->ycc_to_rgb_matrix[i].den == 8192 && c->rgb_to_lms_matrix[i].den == 16384,
                      "YCCtoRGB or RGBtoLMS not in the fractional bits of the RPU (13 and 14)");
            DV_REFUSE(c->ycc_to_rgb_matrix[i].num >= -32768 &&
                      c->ycc_to_rgb_matrix[i].num <= 32767 &&
                      c->rgb_to_lms_matrix[i].num >= -32768 && c->rgb_to_lms_matrix[i].num <= 32767,
                      "a coefficient of YCCtoRGB or RGBtoLMS over 16 bits");
            matrix[i] = c->ycc_to_rgb_matrix[i].num;
            lms[i] = c->rgb_to_lms_matrix[i].num;
        }
        for (int i = 0; i < 3; i++) {
            DV_REFUSE(c->ycc_to_rgb_offset[i].den == (1 << 28) && c->ycc_to_rgb_offset[i].num >= 0,
                      "an offset of YCCtoRGB negative, or not in 28 fractional bits");
            offsets[i] = (unsigned)c->ycc_to_rgb_offset[i].num;
        }
        depth = hd->vdr_bit_depth;
        space = c->signal_color_space;
        if (source == 2) {
            /* Hades: the IPT tunnel: a picture in YCbCr whose RGBtoLMS is that of BT.2020, or one in
             * IPT-PQ-c2 with the matrices of its RPU (profile 5), sent in IPT-PQ-c2 with the matrices
             * that a licensed core sends (dvbridge_ipt.h) and signal_color_space 2 */
            static const int ycc_ipt[9] = DVBRIDGE_IPT_YCC, lms_ipt[9] = DVBRIDGE_IPT_LMS,
                             lms_2020[9] = DVBRIDGE_LMS_2020;
            static const unsigned off_ipt[3] = DVBRIDGE_IPT_OFFSETS;
            bool ycc2020 = space == 0;
            for (int i = 0; i < 9; i++)
                ycc2020 = ycc2020 && lms[i] == lms_2020[i];
            DV_REFUSE(ycc2020 || space == 2, "the IPT tunnel for a picture that is neither YCbCr with "
                                             "the RGBtoLMS of BT.2020 nor ICtCp");
            for (int i = 0; i < 9; i++) {
                matrix[i] = ycc_ipt[i];
                lms[i] = lms_ipt[i];
            }
            for (int i = 0; i < 3; i++)
                offsets[i] = off_ipt[i];
            space = 2;
        }
    }
    for (int i = 0; i < 9; i++) dvbridge_dv_u16(d, (uint16_t)matrix[i]); /* YCCtoRGB_coef[c][i] */
    for (int i = 0; i < 3; i++) dvbridge_dv_u32(d, offsets[i]);
    for (int i = 0; i < 9; i++) dvbridge_dv_u16(d, (uint16_t)lms[i]);
    dvbridge_dv_u16(d, 65535); dvbridge_dv_u32(d, 0); dvbridge_dv_u32(d, 0); /* 2 x 0xFF, 8 x 0x00 */
    d->payload[d->size++] = depth; d->payload[d->size++] = space;
    d->payload[d->size++] = 1; /* reserved_0x01_8bits */
    d->payload[d->size++] = 1; /* reserved_0x01_8bits */
    dvbridge_dv_u16(d, c->source_min_pq); /* source_min_PQ */
    dvbridge_dv_u16(d, c->source_max_pq); /* source_max_PQ */
    dvbridge_dv_u16(d, 42);               /* reserved_0x00_8bits, reserved_0x2a_8bits */
    unsigned count_pos = d->size++;       /* num_ext_blocks: counted as the blocks are written */
    d->payload[count_pos] = 0;
    d->blocks_at = count_pos;
    unsigned l1 = 0, area = 0, targets[AV_DOVI_MAX_EXT_BLOCKS], ntargets = 0;
    /* Hades: level 1 and 2 blocks written so far: a level 5 block follows at least one (6.2.2) */
    unsigned l12 = 0;
    /* Hades: where the v4.0 part begins in the payload, and how many of its blocks are written, to
     * take it out again when one of its blocks cannot be carried (cm40_dropped). The blocks are in
     * the order of their rank: every block of the v2.9 part comes before the v4.0 part. */
    unsigned v40_size = 0, v40_count = 0, v40_written = 0;
    bool v40_begun = false;
    /* the extension blocks in the order they are written, and their ranks */
    const AVDOVIDmData *ordered[AV_DOVI_MAX_EXT_BLOCKS];
    unsigned order[AV_DOVI_MAX_EXT_BLOCKS];
    bool rpu_v40 = false; /* (Hades: the RPU has a block of the v4.0 part, cm40_default) */
    bool rpu_l2 = false;  /* (Hades: ... and one of level 2, the trims of v2.9: cm40_auto_no_trims) */
    bool rpu_l8 = false;  /* (Hades: ... and one of level 8, the trims of v4.0: black_step) */
    for (int i = 0; i < m->num_ext_blocks; i++) {
        const AVDOVIDmData *e = av_dovi_get_ext(m, i);
        unsigned rank = e->level;
        if(e->level==3 || (e->level>=8 && e->level<=11) || e->level==254){rank+=256;rpu_v40=true;}
        if(e->level==2) rpu_l2=true;
        if(e->level==8) rpu_l8=true;
        /* a stable insertion by rank: after every block already placed whose rank is not greater */
        int k = i;
        for (; k > 0 && order[k - 1] > rank; k--) {
            order[k] = order[k - 1];
            ordered[k] = ordered[k - 1];
        }
        order[k] = rank;
        ordered[k] = e;
    }
    /* Hades: the black step (black_step) on a frame that sends no trims: a level 2 block of its own, after the
     * level 1 block and before every block of a higher level (the level 5 block among them, 6.2.2) */
    /* Hades: more brightness (brighter): whether the scene of this frame is taken up, its curve and the level 1 block
     * sent in place of the video's; while it is, the trims of the video are left out, as no_trims leaves them out */
    unsigned bright_l1[3] = {0u, 0u, 0u};
    const bool raised = dvbridge_dv_brighter(d, m, c, bright_l1);
    const bool trims_out = d->no_trims || raised;
    const bool l8_sent = rpu_l8 && !d->cm29_only && !trims_out && !d->cm40_dropped;
    bool black_l2 = d->black_step && (!rpu_l2 || trims_out) && !l8_sent && d->cm40_auto_peak_pq;
    for (int i = 0; i < m->num_ext_blocks; i++) {
        const AVDOVIDmData *e = ordered[i];
        unsigned v[7] = {0}, n = 0; /* the values of a block of level 1, 2 or 5, and how many */
        if (black_l2 && order[i] > 2 && l1 == 1 && !area) {
            dvbridge_dv_black_l2(d, count_pos);
            black_l2 = false;
        }
        /* Hades: the level 5 block made for the raster, where the metadata have none, goes where an
         * RPU's own goes: at the end of the v2.9 part, before the first block of the v4.0 part. (It
         * went after the v4.0 part, an order that no RPU has.) */
        if (!area && order[i] >= 256) {
            DV_REFUSE(l1 <= 1, "two level 1 blocks");
            if (!dvbridge_dv_made_area(d, taken, count_pos, l12 ? NULL : c))
                return false; /* (d->refused says why) */
            area++;
        }
        if (!dvbridge_dv_level_known(e->level)) {
            if (!d->reading.skipped++)
                d->reading.skipped_level = e->level;
            continue;
        }
        if (trims_out && (e->level == 2 || e->level == 8 || e->level == 10)) {
            /* Hades: (and none while more brightness takes the scene up: they were made for it as mastered) */
            if (!d->no_trims && (e->level == 2 || (!d->cm29_only && !d->cm40_dropped)))
                d->reading.bright_left_out++;
            continue; /* Hades: the display is sent no trims */
        }
        switch (e->level) {
        case 1: /* 6.2.1 table 5: content range */
            DV_REFUSE(!area, "a level 1 block after the level 5 one"); l1++; l12++; n = 3;
            v[0] = e->l1.min_pq; v[1] = e->l1.max_pq; v[2] = e->l1.avg_pq;
            DV_REFUSE(v[0] <= v[1], "a level 1 block whose minimum is above its maximum");
            /* Hades: Hades' own metadata, at most the source display (dvbridge_dv::own_metadata) */
            if (d->own_metadata) {
                const unsigned top = c->source_max_pq < 2081 ? 2081 : c->source_max_pq;
                if (v[1] > top && v[0] <= top) {
                    d->reading.l1_capped[0] = v[1];
                    d->reading.l1_capped[1] = top;
                    v[1] = top;
                    if (v[2] > top - 1)
                        v[2] = top - 1;
                }
            }
            /* An average outside [min, max] is an encoder inconsistency: send it clamped
             * instead of refusing every frame of the shot. */
            if (v[2] < v[0]) v[2] = v[0];
            if (v[2] > v[1]) v[2] = v[1];
            /* Hades: more brightness (brighter): the scene's level 1 as its pixels are sent, its level 3 folded in */
            if (raised)
                memcpy(v, bright_l1, sizeof(bright_l1));
            break;
        case 2: { /* trim pass */
            DV_REFUSE(!area, "a level 2 block after the level 5 one");
            /* Hades: a second level 2 block of one target ("those blocks shall have no duplicated target_max_PQ",
             * ETSI TS 103 572 4.3): left out, and the first sent, as a licensed decoder applies the first of them
             * alone (measured in 2.0 at 100, 1000 and 1202 cd/m2, in either order: dvbridge_trims.h). The frame was
             * refused, and two seconds of such frames ended native output for the video. */
            bool repeated = false;
            for (unsigned j = 0; j < ntargets; j++)
                repeated = repeated || targets[j] == e->l2.target_max_pq;
            if (repeated) {
                d->reading.l2_repeated++;
                continue;
            }
            l12++; n = 7;
            v[0] = e->l2.target_max_pq;
            v[1] = e->l2.trim_slope;
            v[2] = e->l2.trim_offset;
            /* Hades: the black step (black_step) */
            if (d->black_step && v[2] <= 4095) {
                v[2] = dvbridge_dv_black(d, v[2]);
                d->reading.black_l2++;
            }
            v[3] = e->l2.trim_power;
            v[4] = e->l2.trim_chroma_weight;
            v[5] = e->l2.trim_saturation_gain;
            v[6] = (uint16_t)e->l2.ms_weight; /* 6.2.2: all bits 1 (-1) when unspecified */
            targets[ntargets++] = v[0];
            break;
        }
        case 5: /* active area */
            area++; n = 4;
            DV_REFUSE(area == 1, "two level 5 blocks");
            DV_REFUSE(l1 <= 1, "two level 1 blocks");
            if (!dvbridge_dv_l5(d, e->l5.left_offset, e->l5.right_offset, e->l5.top_offset,
                                e->l5.bottom_offset, v))
                return false; /* (d->refused says why) */
            memcpy(d->margins, v, sizeof(d->margins));
            dvbridge_dv_sent(d, v);
            for (int j = 0; j < 4; j++)
                v[j] = dvbridge_dv_reached(v[j], taken[j]); /* Hades: taken out to what is drawn over the bars */
            /* Hades: the form of the level 5 block (l5_form): none, or the RPU's as it is (the margins stay those
             * above) */
            if (d->l5_form == DVBRIDGE_DV_L5_NONE) {
                d->reading.l5_left_out = true;
                continue;
            }
            /* (Hades: not at 1920x1080, where the offsets of a master of 3840x2160 would describe bars twice as deep) */
            if (d->l5_form == DVBRIDGE_DV_L5_AS_GIVEN && !d->beyond[0]) {
                v[0] = e->l5.left_offset;
                v[1] = e->l5.right_offset;
                v[2] = e->l5.top_offset;
                v[3] = e->l5.bottom_offset;
                d->reading.l5_as_given = true;
            }
            /* Hades: a level 5 block follows a level 1 or 2 block (6.2.2): one of the inferred values where the
             * metadata have neither before it (no level 1 block, and no level 2 block or the trims left out) */
            if (!l12 && !dvbridge_dv_inferred_l1(d, c, count_pos))
                return false; /* (d->refused says why) */
            break;
        /* level 4 (content mapping v2.9) and levels 3, 8 to 11 and 254 (v4.0): their bytes in the
         * RPU, converted for the tunnel by dvbridge_cm4_wire()
         * Hades: level 4 goes as the RPU has it, and stays so. A licensed core (Dolby's IDK 2.6 on an Amlogic
         * player, read on 2026-11-24) computes the level 4 block it sends rather than copying
         * it, by a rule that is not understood: the RPU's two fields (anchor_pq, anchor_power) were sent as they are
         * in a profile 5 title and in Top Gun: Maverick (seven places); the second sent as 0 in a profile 7 film
         * (0430 01cc -> 0430 0000); the first changed and the second 0 in Blade Runner 2049, profile 8.1, whose RPU
         * changes level 4 in every frame and whose sent block held one value across shots (066e 0132 -> 0608 0000,
         * 01b0..01c4 -> 0108 0000, 03e4 0256 -> 0308 0000, 02fb 027b -> 0208 0000); and the second always 019c in
         * John Wick 4 and Dune: Part Two whatever the RPU had (0214 020f -> 0214 019c, 052201b4 -> 0522 019c,
         * 020b 014d -> 020b 019c, and 0040, 019e, 0055, 010c, 01f2). Level 4 serves the global dimming of displays
         * with a backlight; what it changes on an OLED is not known. Nothing here imitates a rule that is not
         * known. */
        case 4: case 3: case 8: case 9: case 10: case 11: case 254: {
            /* Hades: the v4.0 part, for a display that does not read it (level 4 is of v2.9) */
            const bool v40 = e->level != 4;
            if (v40 && d->cm29_only) {
                d->reading.cm40_left_out++;
                continue;
            }
            /* ... and for the rest of a stream where that part cannot be carried */
            if (v40 && d->cm40_dropped) {
                d->reading.cm40_dropped++;
                continue;
            }
            if (v40 && !v40_begun) {
                v40_begun = true;
                v40_size = d->size;
                v40_count = d->payload[count_pos];
            }
            uint8_t wire[32]; /* the payload of the block as it goes to the display */
            /* Hades: more brightness (brighter): the level 3 block of a scene taken up, whose offsets are folded
             * into the level 1 sent, goes with none (2048, 2048, 2048, as cm40_default's) */
            static const uint8_t l3_none[5] = {0x80, 0x08, 0x00, 0x80, 0x00};
            const bool l3_folded = raised && e->level == 3;
            const bool kept = l3_folded || e->dvbridge_raw_magic == 0x41424456;
            const int size = l3_folded ? dvbridge_cm4_wire(3, l3_none, 5, wire)
                             : kept    ? dvbridge_cm4_wire(e->level, e->dvbridge_original_bytes,
                                                           e->dvbridge_original_length, wire)
                                       : -1;
            /* (the level 5 block made for the raster, where the metadata have none, comes after
             * level 4: its room is kept. Before the v4.0 part it is made already.) */
            const unsigned room = DVBRIDGE_DV_MAX_PAYLOAD - (area ? 0 : 13);
            const unsigned blocks = AV_DOVI_MAX_EXT_BLOCKS - (area ? 0 : 1);
            const char *why =
                !kept ? "its bytes were not kept by the decoder (a block of more than 32 bytes)"
                : size < 0 ? "a length or a value that the conversion to the tunnel does not take"
                : d->size + 5 + (unsigned)size > room
                    ? "the payload would be over 512 bytes with it"
                : d->payload[count_pos] + 1u > blocks ? "the payload would have more than 32 blocks"
                : NULL;
            /* (level 4 is of the v2.9 part, which is never left out) */
            DV_REFUSE(!why || v40,
                      !kept ? "a level 4 block whose bytes were not kept by the decoder"
                      : size < 0 ? "a level 4 block of a length other than 3"
                                 : "a payload over 512 bytes, or of more than 32 blocks");
            if (why) {
                /* Hades: the v4.0 part is taken out of the payload again, and left out from here
                 * on (cm40_dropped) */
                d->size = v40_size;
                d->payload[count_pos] = v40_count;
                d->reading.cm40_dropped += v40_written + 1;
                d->cm40_dropped = true;
                d->cm40_why = why;
                d->cm40_level = e->level;
                d->cm40_length = e->dvbridge_original_length;
                continue;
            }
            /* Hades: level 254 with its dm_version_index 0 (l254_zero) */
            if (e->level == 254 && dvbridge_dv_l254_form(d, wire, size))
                d->reading.l254_zeroed++;
            /* Hades: the black step (black_step) on trim_offset of level 8: bytes 3 and 4 of its form for the
             * display (target_display_index, then trim_slope and trim_offset, two bytes each) */
            if (e->level == 8 && d->black_step && size >= 5) {
                const unsigned o = dvbridge_dv_black(d, (unsigned)wire[3] << 8 | wire[4]);
                wire[3] = (uint8_t)(o >> 8);
                wire[4] = (uint8_t)(o & 255u);
                d->reading.black_l8++;
            }
            dvbridge_dv_u32(d, (unsigned)size); /* ext_block_length (6.2.1 table 4) */
            d->payload[d->size++] = e->level;   /* ext_block_level */
            memcpy(d->payload + d->size, wire, (size_t)size);
            d->size += (unsigned)size;
            d->payload[count_pos]++;
            if (v40)
                v40_written++;
            if (l3_folded)
                d->reading.bright_l3 = true;
            continue;
        }
        case 6: continue; /* level 6 is the static HDR10 metadata: not sent in the tunnel */
        case 255: continue; /* Encoder debug data (FFmpeg parses it), not display metadata. */
        default: /* (not reached: the levels above are all the known ones) */
            DV_REFUSE(false, "an extension block of a level that the serializer does not know");
        }
        for (unsigned j = 0; j < n; j++)
            DV_REFUSE(v[j] <= 4095 || (e->level == 2 && j == 6 && v[j] == 65535),
                      e->level == 1   ? "a value of the level 1 block over 12 bits"
                      : e->level == 2 ? "a value of a level 2 block over 12 bits"
                                      : "an offset of the level 5 block over 12 bits");
        DV_REFUSE(d->size + 5 + n * 2 <= DVBRIDGE_DV_MAX_PAYLOAD,
                  "the content mapping v2.9 part alone is over 512 bytes");
        dvbridge_dv_u32(d, n * 2);        /* ext_block_length: 6, 14 or 8 (6.2.2) */
        d->payload[d->size++] = e->level; /* ext_block_level */
        for (unsigned j = 0; j < n; j++)
            dvbridge_dv_u16(d, v[j]);
        d->payload[count_pos]++;
    }
    DV_REFUSE(l1 <= 1, "two level 1 blocks");
    d->reading.l1_none = !l1;
    if (black_l2 && l1 == 1 && !area)
        dvbridge_dv_black_l2(d, count_pos);
    /* Hades: a black step that moved nothing and added nothing: why (kodi.log says it) */
    if (d->black_step && !d->reading.black_l2_added && !d->reading.black_l2 && !d->reading.black_l8)
        d->reading.black_l2_none =
            !d->cm40_auto_peak_pq ? "the display's peak is not known"
            : l1 != 1             ? "the frame has no level 1 block for it to follow"
            : l8_sent && d->reading.cm40_dropped
                ? "the video's level 8 block was left out of this frame after the place of a level 2 block (its "
                  "content mapping v4.0 part cannot be carried; the frames after it get one)"
                : "the frame's metadata have no room left for it";
    if (!area && !dvbridge_dv_made_area(d, taken, count_pos, l12 ? NULL : c))
        return false; /* (d->refused says why) */
    /* Hades: the default v4.0 part (cm40_default), after the v2.9 part as an RPU has it, converted for
     * the tunnel as the blocks of an RPU are (dvbridge_cm4_wire() of their bytes in the RPU) */
    if (d->cm40_auto && !d->cm40_auto_decided && !d->cm40_menus) {
        /* (Hades: once a stream, with its first frame made) */
        d->cm40_auto_decided = true;
        d->cm40_auto_source = c->source_max_pq;
        d->cm40_auto_on = !rpu_v40 && (d->cm40_auto_no_trims ? !rpu_l2
                                                             : d->cm40_auto_peak_pq &&
                                                                   c->source_max_pq > d->cm40_auto_peak_pq);
    } else if (d->cm40_auto && d->cm40_auto_on && !d->cm40_menus &&
               (rpu_v40 || (d->cm40_auto_no_trims && rpu_l2))) {
        /* (Hades: what the choice was made without has come: off for the rest of the stream) */
        d->cm40_auto_on = false;
        d->cm40_auto_revoked = true;
    }
    if ((d->cm40_default || (d->cm40_auto && d->cm40_auto_on)) && !rpu_v40 && !d->cm29_only &&
        !d->cm40_dropped) {
        static const struct {
            uint8_t level, length, raw[5];
        } defaults[] = {
            {3, 5, {0x80, 0x08, 0x00, 0x80, 0x00}}, /* offsets 2048, 2048, 2048: none */
            {9, 1, {0}},                            /* source primaries: DCI-P3 D65 */
            {11, 4, {1, 0, 0, 0}},                  /* cinema, white point D65, no reference mode */
            {254, 2, {0, 2}},                       /* dm_mode 0, dm_version_index 2 */
        };
        const unsigned size0 = d->size, count0 = d->payload[count_pos];
        bool fits = true;
        for (unsigned k = 0; fits && k < sizeof(defaults) / sizeof(defaults[0]); k++) {
            uint8_t wire[32];
            const int n = dvbridge_cm4_wire(defaults[k].level, defaults[k].raw, defaults[k].length, wire);
            fits = n >= 0 && d->size + 5 + (unsigned)n <= DVBRIDGE_DV_MAX_PAYLOAD &&
                   d->payload[count_pos] + 1u <= AV_DOVI_MAX_EXT_BLOCKS;
            if (fits && defaults[k].level == 254 && dvbridge_dv_l254_form(d, wire, n))
                d->reading.l254_zeroed++;
            if (fits) {
                dvbridge_dv_u32(d, (uint32_t)n);
                d->payload[d->size++] = defaults[k].level;
                memcpy(d->payload + d->size, wire, (size_t)n);
                d->size += (unsigned)n;
                d->payload[count_pos]++;
            }
        }
        if (fits) {
            d->reading.cm40_added = sizeof(defaults) / sizeof(defaults[0]);
        } else {
            d->size = size0;
            d->payload[count_pos] = count0;
            d->reading.l254_zeroed = 0;
        }
    }
    /* Hades: a level 3 block of no offsets for an RPU of content mapping v2.9 (l3_neutral), after its blocks as
     * level 3 is in an RPU (the order of the levels, where asked, comes after) */
    if (d->l3_neutral && !rpu_v40 && !d->cm29_only && !d->cm40_dropped && !d->reading.cm40_added) {
        static const uint8_t neutral[5] = {0x80, 0x08, 0x00, 0x80, 0x00}; /* 2048, 2048, 2048 */
        uint8_t wire[32];
        const int n = dvbridge_cm4_wire(3, neutral, sizeof(neutral), wire);
        if (n == 6 && d->size + 5 + (unsigned)n <= DVBRIDGE_DV_MAX_PAYLOAD &&
            d->payload[count_pos] + 1u <= AV_DOVI_MAX_EXT_BLOCKS) {
            dvbridge_dv_u32(d, (uint32_t)n);
            d->payload[d->size++] = 3;
            memcpy(d->payload + d->size, wire, (size_t)n);
            d->size += (unsigned)n;
            d->payload[count_pos]++;
            d->reading.l3_added = true;
        }
    }
    /* Hades: the blocks in the order of their level (level_order) */
    if (d->level_order)
        DV_REFUSE(dvbridge_dv_order_by_level(d, count_pos),
                  "the blocks of the payload do not read back as they were written");
    DV_REFUSE(d->size<=DVBRIDGE_DV_MAX_PAYLOAD && d->payload[count_pos]<=AV_DOVI_MAX_EXT_BLOCKS,
              "a payload over 512 bytes, or of more than 32 blocks");
    /* 6.3.1: a metadata id is incremented each time the metadata change */
    if (d->frames && (d->size != d->previous_size || memcmp(d->payload, d->previous, d->size) != 0)) {
        d->id = (d->id + 1) % 16;
        d->changes++;
    } else if (!d->frames && d->restart) {
        d->id = (d->id + 1) & 15; d->changes++;
    }
    d->restart = false;
    memcpy(d->previous, d->payload, d->size);
    d->previous_size = d->size;
    /* 6.3.1, 6.3.3: the first packet carries 119 bytes of the payload, every other one 121 */
    d->count = d->size <= 119 ? 1 : 1 + (d->size - 119 + 120) / 121;
    DV_REFUSE(d->count <= DVBRIDGE_DV_MAX_PACKETS, "more transport packets than there is room for");
    memset(d->packets, 0, sizeof(d->packets));
    for (unsigned i = 0; i < d->count; i++) {
        uint8_t p[128] = {0};
        /* 6.3.2: packet_type in bits 7 and 6 (0b00 a single packet; 0b01 the first, 0b10 one
         * between, 0b11 the last), metadata_type, metadata_version and no_md 0; then the affected
         * and the current metadata id, the same (the metadata of this picture); then reserved and
         * EOS, 0 */
        const unsigned type = d->count == 1 ? 0 : i == 0 ? 1 : i + 1 == d->count ? 3 : 2;
        p[0] = (uint8_t)(type << 6);
        p[1] = (uint8_t)((d->id & 15) << 4 | (d->id & 15));
        /* 6.3.3: the first packet's body starts with metadata_length (hi, lo) and carries 119
         * bytes of the payload, every other one 121; the trailing bytes are 0 */
        unsigned at = 3, room = 121, from = 0;
        if (i == 0) {
            p[3] = (uint8_t)(d->size >> 8);
            p[4] = (uint8_t)(d->size & 0xFF);
            at = 5;
            room = 119;
        } else {
            from = 119 + (i - 1) * 121;
        }
        const unsigned left = d->size > from ? d->size - from : 0;
        memcpy(p + at, d->payload + from, left < room ? left : room);
        /* 6.3.4: the CRC32 of the first 992 bits (124 bytes), CRC32[31:24] first */
        const uint32_t crc = dvbridge_dv_crc(p, 124);
        p[124] = (uint8_t)(crc >> 24);
        p[125] = (uint8_t)(crc >> 16 & 0xFF);
        p[126] = (uint8_t)(crc >> 8 & 0xFF);
        p[127] = (uint8_t)(crc & 0xFF);
        DV_REFUSE(!dvbridge_dv_crc(p, 128), "a transport packet whose CRC does not check");
        /* Hades: four bytes to a word, the first in the high bits: the bits of a packet then run
         * from the highest bit of its first word down (see pack_gles300.frag) */
        for (unsigned j = 0; j < 32; j++)
            d->packets[i*32+j] = (uint32_t)p[4*j] << 24 | (uint32_t)p[4*j+1] << 16 |
                                 (uint32_t)p[4*j+2] << 8 | p[4*j+3];
    }
    d->last_pts = pts;
    d->frames++;
    return true;
}

#endif /* MPV_DVBRIDGE_DV_H */
