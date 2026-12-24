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
#ifndef DVBRIDGE_CORE_H
#define DVBRIDGE_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_context;
struct dvbridge_candidate;
/* Render-thread confined. Destroy all candidates before their owning context. */

struct dvbridge_geometry {
    int source_width, source_height;
    int x, y, width, height;
    /* Hades: the part of the picture that is drawn at x, y, width x height: x0, y0, x1, y1 in its
     * luma samples (zoom, a shift out of the raster, stretching, pixels that are not square). All 0
     * (as a geometry made without it has them): the whole picture at its own shape, as before. A
     * view, even of the whole picture, lets it be drawn at another shape. */
    float view[4];
};
#define DVBRIDGE_GEOMETRY_VIEW 1

/* Hades: whether a geometry has a view */
static inline bool dvbridge_geometry_has_view(const struct dvbridge_geometry *g)
{
    return g->view[0] != 0.0f || g->view[1] != 0.0f || g->view[2] != 0.0f || g->view[3] != 0.0f;
}

/* Hades: the view of a geometry, the whole picture where it has none; and whether it is the whole */
static inline void dvbridge_geometry_view(const struct dvbridge_geometry *g, float v[4])
{
    const bool none = !dvbridge_geometry_has_view(g);
    v[0] = none ? 0.0f : g->view[0];
    v[1] = none ? 0.0f : g->view[1];
    v[2] = none ? (float)g->source_width : g->view[2];
    v[3] = none ? (float)g->source_height : g->view[3];
}

static inline bool dvbridge_geometry_whole(const struct dvbridge_geometry *g)
{
    float v[4];
    dvbridge_geometry_view(g, v);
    return v[0] == 0.0f && v[1] == 0.0f && v[2] == (float)g->source_width &&
           v[3] == (float)g->source_height;
}

struct dvbridge_context *dvbridge_create(void);
void dvbridge_destroy(struct dvbridge_context *context);
/* A new stream: the next frame refreshes the scene and takes the next metadata id (Hades: the id
 * goes on, it does not start at 0 again). Not for a frame that failed or was not presented: such a
 * frame never changed the state (dvbridge_commit()), and the next one carries on from the last
 * presented one. */
void dvbridge_reset(struct dvbridge_context *context);
/* Hades: the duration of a frame of the stream, in the units of the presentation times
 * (microseconds); 0 when not known. A gap of more than 1.5 of it between presented frames
 * refreshes the scene (a frame that was not shown may have started one); without it, a gap of more
 * than 0.1 s does. */
void dvbridge_set_frame_period(struct dvbridge_context *context, double period);
/* Hades: the version of Dolby Vision display management that the display reads, from its Dolby
 * VSVDB: with 2 or 3 the frames prepared from now on carry the content mapping v2.9 part of their
 * metadata only (levels 1, 2, 4 and 5; see dvbridge_dv::cm29_only in dvbridge_metadata.h); with 4
 * or later, or 0 (not known), all of it, as before. */
void dvbridge_set_display_management(struct dvbridge_context *context, unsigned version);
/* Hades (3.0): the raster that is sent, from the next frame on: 3840x2160 (the default) or 1920x1080, the top left part
 * of it (every place, box and margin keeps the coordinates of the 3840x2160 one). The offsets of the level 5 block
 * sent, and those of dvbridge_candidate_reading(), count from the edges of what is sent, and a picture placed outside
 * it is refused. False, and nothing changed, for any other size. */
bool dvbridge_set_raster(struct dvbridge_context *context, int width, int height);
/* Hades: whether the display is sent the trims of the metadata (levels 2 and 8, and 10, the targets
 * of level 8); true until said otherwise. Set before the frames of a stream (a frame prepared before
 * it was made with what held then), and kept by dvbridge_reset(). */
void dvbridge_set_trims(struct dvbridge_context *context, bool send);
/* Hades: whether the frames prepared from now on carry metadata that Hades made itself (HDR10+ sent as Dolby Vision,
 * HDR10 or HLG measured as Dolby Vision), not an RPU of the video: the maximum of their level 1 block is sent at most
 * at the source display's (dvbridge_dv::own_metadata in dvbridge_metadata.h); false until said otherwise. Set for each
 * frame before it is prepared; kept by dvbridge_reset(). */
#define DVBRIDGE_OWN_METADATA 1
void dvbridge_set_own_metadata(struct dvbridge_context *context, bool own);
/* Hades: whether a frame whose RPU has no content mapping v4.0 part is sent with dovi_tool's default one
 * (dvbridge_dv::cm40_default in dvbridge_metadata.h); false until said otherwise. Set and kept as
 * dvbridge_set_trims(). */
void dvbridge_set_cm40_default(struct dvbridge_context *context, bool add);
/* Hades: whether every frame is sent as the first picture of a scene (scene_refresh_flag 1, whatever the RPU
 * says: dvbridge_dv::refresh_all in dvbridge_metadata.h), a comparison on a display; false until said otherwise.
 * Set and kept as dvbridge_set_trims(). */
#define DVBRIDGE_REFRESH_ALL 1
void dvbridge_set_refresh_all(struct dvbridge_context *context, bool all);
/* Hades: the content mapping v4.0 setting (videoscreen.hadesdvcm40): as the RPU has it; the default v4.0 part
 * added to RPUs without one (cm40_default); added automatically, decided once a stream, where the RPU has none and
 * its mastering display is brighter than the display, whose peak is display_peak_pq (a 12-bit PQ level from its
 * Dolby VSVDB; 0 not known: never added); or the content mapping v2.9 part only, as for a display of display
 * management 2 or 3, whatever the display reads (for a display that needs it). Kept as cm40_default is. */
#define DVBRIDGE_CM40_AS_GIVEN 0
#define DVBRIDGE_CM40_ADD 1
#define DVBRIDGE_CM40_AUTO 2
#define DVBRIDGE_CM40_V29_ONLY 3
/* ... and the other automatic choice: added where the first RPU of a stream has no v4.0 part and no level 2 block (no
 * trims of the colourist), whatever the peaks; with either automatic choice, a later RPU with what the choice was made
 * without (a v4.0 part of its own; with this one, also level 2) ends the addition for the rest of the stream */
#define DVBRIDGE_CM40_AUTO_NO_TRIMS 4
/* Hades: the decision of an automatic choice, which is of a video: made (decided), the default part added (on),
 * taken back (revoked), the mastering peak it was made on (source, 12-bit PQ), and the video (as given to
 * dvbridge_set_cm40_video()) */
struct dvbridge_cm40_decision {
    bool decided, on, revoked;
    unsigned source, video;
};
/* Hades: these level 5 offsets of video (dvbridge_cm40_video_of()) are left aside from its next frame on, while they
 * come (dvbridge_dv_ignore_l5_of() in dvbridge_metadata.h); why: a fixed text, for the log; NULL: taken again */
void dvbridge_ignore_l5(struct dvbridge_context *context, unsigned video, const unsigned offsets[4],
                        const char *why);
/* Hades: the level 5 offsets of video (dvbridge_cm40_video_of()) are read as offsets of its picture from its next frame
 * on (on), where they fit it and the reading of a 3840x2160 master would make smaller margins, or as before (off):
 * dvbridge_dv_l5_of_picture() in dvbridge_metadata.h; a measurement decides (dvbridge_l5check.h) */
#define DVBRIDGE_DV_L5_OF_PICTURE 1
void dvbridge_l5_of_picture(struct dvbridge_context *context, unsigned video, bool on);
/* Hades: the bars inside the picture that the level 5 offsets of the candidate's frame made (left, right, top,
 * bottom, in samples of the picture: dvbridge_dv_picture_bars()); false where it was drawn through a view, or where
 * its offsets were left aside. All 0: no bars inside the picture. offsets: its level 5 offsets, as the RPU gives
 * them (0: none). */
bool dvbridge_candidate_picture_bars(const struct dvbridge_candidate *candidate, unsigned bars[4],
                                     unsigned offsets[4]);
/* Hades: the frames prepared from now on are of video (a number that changes with each video) and, with menus, of
 * the menus (which make no decision of an automatic choice and take none back). Where video is not the one of the
 * context's decision, the context takes known (the decision of that video kept by the caller, as when a renderer
 * is made again within a video; NULL: none, the next frame of the video decides). The decision then lasts the
 * video, through dvbridge_reset(). */
void dvbridge_set_cm40_video(struct dvbridge_context *context, unsigned video, bool menus,
                             const struct dvbridge_cm40_decision *known);
/* Hades: the video that a frame is of, for dvbridge_set_cm40_video(): the number that came with its picture (Kodi's
 * VideoPicture::doviVideo, which the decoder takes with the first packet after it was opened or reset, in order with
 * the packets of the stream), or, for a picture without one (0) and for the menus, the video of now. The count of
 * now moves when the next video opens, on another thread than the one that draws: a picture of the video before
 * drawn after that (the last one, drawn again until the renderer is flushed) would otherwise make the decision of
 * the next video with its own RPU, and the next video would not make its own. */
static inline unsigned dvbridge_cm40_video_of(unsigned picture, unsigned now)
{
    return picture ? picture : now;
}
/* Hades: the decision of the context (of its last committed frame); false where none is made */
bool dvbridge_get_cm40_decision(const struct dvbridge_context *context, struct dvbridge_cm40_decision *decision);
void dvbridge_set_cm40(struct dvbridge_context *context, int mode, unsigned display_peak_pq);
/* Hades: the form of the metadata sent, to compare on a display with what a licensed player sends (dvbridge_dv::l5_form
 * and the three after it in dvbridge_metadata.h). l5: the level 5 block, Hades' own (DVBRIDGE_L5_PLACED, the default:
 * the RPU's active area where the picture is placed, edges taken out for what is drawn over the bars, a block of the
 * place where the player adds bars), the same without that made block (DVBRIDGE_L5_UNMADE: none where the RPU has
 * none, as the TV's own player), the RPU's as it is (DVBRIDGE_L5_AS_GIVEN), or none (DVBRIDGE_L5_NONE, as a
 * licensed core sends in TV-led). form: DVBRIDGE_FORM_LEVEL_ORDER, the blocks in the order of their level;
 * DVBRIDGE_FORM_L254_ZERO, level 254 with its dm_version_index 0; DVBRIDGE_FORM_L3_NEUTRAL, a level 3 block of no
 * offsets added to an RPU of content mapping v2.9 for a display that reads v4.0. 0 and 0: as Hades sends them. Set and
 * kept as dvbridge_set_trims(). */
#define DVBRIDGE_FORM 1
#define DVBRIDGE_L5_PLACED 0
#define DVBRIDGE_L5_AS_GIVEN 1
#define DVBRIDGE_L5_NONE 2
#define DVBRIDGE_L5_UNMADE 3
#define DVBRIDGE_FORM_LEVEL_ORDER 1u
#define DVBRIDGE_FORM_L254_ZERO 2u
#define DVBRIDGE_FORM_L3_NEUTRAL 4u
void dvbridge_set_form(struct dvbridge_context *context, int l5, unsigned form);
/* Hades: the black adjustment of standard (TV-led) output (videoscreen.hadesdvblackstep, issue #37): step, in codes
 * of 12 bits, added to trim_offset of every level 2 block and of the video's level 8 block, clamped; a neutral level 2
 * block for the display's peak with it where a frame sends neither (black_step in dvbridge_metadata.h). 0, the
 * default: the metadata as before. Taken within -2048..2047. */
#define DVBRIDGE_BLACK_STEP 1
void dvbridge_set_black_step(struct dvbridge_context *context, int step);
/* Hades: more brightness in standard (TV-led) output (videoscreen.hadesdvbrighter), a choice that is not the most
 * faithful: brighter in dvbridge_metadata.h, the level 1 block of a scene that it takes up and the trims left out.
 * DVBRIDGE_BRIGHTER_OFF, the default: the metadata as before, byte for byte. */
#define DVBRIDGE_BRIGHTER 1
#define DVBRIDGE_BRIGHTER_OFF 0
#define DVBRIDGE_BRIGHTER_HIGHLIGHTS 1 /* from halfway between the scene's average and its brightest, in PQ */
#define DVBRIDGE_BRIGHTER_MIDTONES 2   /* from 10 cd/m2: the mid-tones too */
void dvbridge_set_brighter(struct dvbridge_context *context, int mode);
/* Hades: where more brightness starts and how much of its rise it gives (videoscreen.hadesdvbrighterstart and
 * videoscreen.hadesdvbrighteramount): start in cd/m2 and held, the percent of the rise held back, the shape of
 * dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h, never a curve above the default's. 0, 0, the default: the
 * curve as before, the metadata byte for byte. */
#define DVBRIDGE_BRIGHTER_SHAPE 1
void dvbridge_set_brighter_shape(struct dvbridge_context *context, int start, int held);
/* Hades: the curve that more brightness takes the scene of a prepared frame up by, as 12-bit PQ codes: the knee, the
 * scene's brightest and the level 1 maximum sent in its place (dvbridge_brighter_code() of dvbridge_gl_pack.h takes
 * the pixels by it); false, and 0 0 0, where the frame is not taken up */
bool dvbridge_brighter_curve(const struct dvbridge_candidate *candidate, unsigned curve[3]);

/* No state advances until presentation succeeds and commit is called. */
struct dvbridge_candidate *dvbridge_prepare(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed);
/* Hades: the same for a transport: source, the DM header describes the composer's output in the
 * representation of its RPU (the source transport, dvbridge_source.h); else the picture converted
 * to BT.2020, as dvbridge_prepare() */
struct dvbridge_candidate *dvbridge_prepare_transport(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed, int source);
/* Hades: the same, and why (may be NULL): when the frame cannot be made (NULL is returned), why, as
 * a fixed text for the log ("two level 1 blocks", "the level 5 offsets leave no picture"...); else
 * NULL. */
#define DVBRIDGE_PREPARE_WHY 1
struct dvbridge_candidate *dvbridge_prepare_why(
    const struct dvbridge_context *context, const void *metadata, size_t bytes,
    double pts, struct dvbridge_geometry geometry, bool fel_reconstructed, int source,
    const char **why);
void dvbridge_candidate_destroy(struct dvbridge_candidate *candidate);
/* Hades: the candidate made again with the level 5 block taken out to what is drawn over the bars:
 * cover, the edges of the active picture beyond which something is drawn over the picture (1 left,
 * 2 right, 4 top, 8 bottom), whose offsets are sent as 0, and those held from the frames before it
 * (DVBRIDGE_DV_COVER_HOLD); a change of the area sent takes a new metadata id and is not a scene cut
 * (dvbridge_dv_metadata()). 0: as dvbridge_prepare() made it (the edges held, then, only). The
 * blanking margins (dvbridge_active_area()) stay the film's.
 * Hades: with DVBRIDGE_DV_COVER_GUESS the edges of cover are supposed (a frame presented a frame ahead,
 * whose drawing is not measured yet) and held only until a cover with DVBRIDGE_DV_COVER_MEASURED, the
 * edges of what is drawn now, lets them go (dvbridge_dv_metadata()).
 * Hades: DVBRIDGE_DV_COVER_SUBTITLES times the edges that subtitles are drawn over, and
 * DVBRIDGE_DV_SUBTITLES_GONE where the subtitles were turned off or changed: a bar that subtitles keep
 * coming over stays in the area (issue #40, dvbridge_metadata.h). Up to 2047. */
#ifndef DVBRIDGE_DV_COVER_GUESS
#define DVBRIDGE_DV_COVER_GUESS 16u
#define DVBRIDGE_DV_COVER_MEASURED 32u
#endif
#ifndef DVBRIDGE_DV_COVER_SUBTITLES
#define DVBRIDGE_DV_COVER_SUBTITLES 64u
#define DVBRIDGE_DV_SUBTITLES_GONE 1024u
#endif
bool dvbridge_candidate_cover(struct dvbridge_candidate *candidate, unsigned cover);
/* Hades: the same, and how far into the bar beyond each edge (left, right, top, bottom) what is drawn
 * reaches, in pixels of the raster from the picture outwards (0, or NULL for the four: not known, the
 * whole bar): the offset sent leaves the rest of the bar outside the area, in steps of
 * DVBRIDGE_DV_REACH_STEP. drawn: of everything drawn over the picture, for the edges of cover; subs: of
 * the subtitles among it (DVBRIDGE_DV_COVER_SUBTITLES). A bar held for subtitles that keep coming is
 * held at the furthest of their lines, so that the area does not change with each of them. (It was the
 * whole bar: a display that lifts the shadows inside the area lifted the black of the whole bar with
 * one line of text in it.) */
#define DVBRIDGE_COVER_REACH 1
bool dvbridge_candidate_cover_reach(struct dvbridge_candidate *candidate, unsigned cover,
                                    const unsigned drawn[4], const unsigned subs[4]);
/* Hades: the subtitles were turned off or changed (DVBRIDGE_DV_SUBTITLES_GONE): the committed state lets
 * go of every bar held for them at once, whether the frame that says so is shown (committed) or not, so
 * that a frame dropped after its pack does not leave the bar held for 30 s. */
void dvbridge_subtitles_gone(struct dvbridge_context *context);
/* Hades: the renderer's queue was emptied (a seek, a chapter, another stream: Kodi's
 * CRenderManager::DiscardBuffer()), told before the frame of the seek is prepared: the first frame after it that goes
 * back, or on by DVBRIDGE_DV_SUBTITLE_JUMP or more, is the frame of the seek, and a bar held for subtitles that the
 * seek lets go is armed again from it while they stay on (dvbridge_metadata.h). A frame prepared before it was told
 * and committed after it leaves it for the next one (dvbridge_commit()). */
#define DVBRIDGE_SEEKED 1
void dvbridge_seeked(struct dvbridge_context *context);
/* Hades: the edges (1 left, 2 right, 4 top, 8 bottom) that the candidate holds in the area sent for
 * subtitles that keep coming over their bars; why (may be NULL): why one was last let go (a fixed
 * text), NULL where none was */
unsigned dvbridge_candidate_subtitle_held(const struct dvbridge_candidate *candidate, const char **why);
/* Hades: the edges of the active picture (1 left, 2 right, 4 top, 8 bottom) whose bars a rectangle of
 * the 3840x2160 raster reaches into: box, x0, y0, x1, y1 with rows from the raster's top and x1, y1
 * past its last pixel (empty where x1 <= x0 or y1 <= y0); margins, the blanking margins
 * (dvbridge_active_area()). A bar spans the whole raster across, so the rectangle that bounds what is
 * drawn reaches into it exactly where something drawn may. An edge without bars is never one. */
#define DVBRIDGE_COVER_EDGES 1
unsigned dvbridge_cover_edges(const unsigned margins[4], const int box[4]);
/* Hades: how far a rectangle of the raster reaches into the bars above and below the picture, for
 * dvbridge_candidate_cover_reach(); 0 for those it does not reach into, and always for the bars at its
 * sides: text is as wide as each line is, and the area would change with every line. */
void dvbridge_cover_reach(const unsigned margins[4], const int box[4], unsigned reach[4]);
bool dvbridge_commit(struct dvbridge_context *context, const struct dvbridge_candidate *candidate);
/* The transport packets of the candidate: count packets of 128 bytes, as 32 words each, four bytes
 * to a word with the first in the high bits (Hades; it was a byte to a word, which left room for 4
 * packets in the same uniforms and not for the 512 bytes of payload that CCM 001 allows). Room for
 * 16 packets: 512 words. */
const uint32_t *dvbridge_packets(const struct dvbridge_candidate *candidate, unsigned *count);
/* Left, right, top, bottom blanking margins in the final 3840x2160 raster. */
bool dvbridge_active_area(const struct dvbridge_candidate *candidate, unsigned margins[4]);
/* Hades: the extension blocks of the display management metadata that the candidate carries,
 * read back from the payload that the display is sent, for the player information: their levels
 * in the order in which they are sent (the first max of them), and the four values of its level 5
 * block, the active area as left, right, top and bottom offsets on the 3840x2160 raster. Returns
 * how many blocks there are, or -1 when the payload does not read back as it is written.
 * Hades: a payload has at most one level 5 block: none where the metadata have none and the
 * picture fills the raster (dvbridge_dv_made_area() in dvbridge_metadata.h), or where the form of the
 * metadata sends none (dvbridge_set_form()); its four values are then DVBRIDGE_SENT_NO_L5. */
#define DVBRIDGE_SENT_NO_L5 0xFFFFFFFFu
int dvbridge_sent_blocks(const struct dvbridge_candidate *candidate, uint8_t *levels,
                         unsigned max, unsigned l5[4]);

/* Hades: a level 2 block for a target that one before it is for is left out, the first sent (l2_repeated below);
 * before, the frame was refused */
#define DVBRIDGE_L2_REPEATED 1
/* Hades: how the metadata of the candidate was read, for the log. */
struct dvbridge_reading {
    /* The level 5 offsets were read as those of a 3840x2160 master that the picture was cropped
     * or scaled from: the margins are smaller than as_given, the offsets read in the units of the
     * picture (see dvbridge_dv_margins() in dvbridge_metadata.h) */
    bool l5_master;
    /* Hades: they were read as offsets of the picture, measured for the video, where the other reading made smaller
     * margins (dvbridge_l5_of_picture()) */
    bool l5_picture;
    unsigned l5[4];       /* left, right, top, bottom offsets of the level 5 block (0: none) */
    unsigned as_given[4]; /* ... as offsets of the picture, in the raster; 0 when they do not fit */
    unsigned margins[4];  /* the margins taken */
    /* Hades: the level 5 offsets were left aside for the video, and why (dvbridge_dv_l5() in dvbridge_metadata.h);
     * NULL when they were not */
    const char *l5_ignored;
    /* Hades: the metadata have no level 5 block and the picture fills the raster: the display is sent none
     * (dvbridge_dv_made_area() in dvbridge_metadata.h) */
    bool l5_none;
    /* Hades: the metadata have no level 1 block, and the display takes the source display's range in its place
     * (ETSI GS CCM 001 V1.1.1 6.2.2); l1_made: a block of those values was sent before the level 5 block
     * (dvbridge_dv_inferred_l1() in dvbridge_metadata.h) */
    bool l1_none, l1_made;
    /* Hades: the maximum of the level 1 block of Hades' own metadata ([0]) was sent at the source display's ([1]),
     * 12-bit PQ (dvbridge_set_own_metadata()); 0 0 when nothing was lowered */
    unsigned l1_capped[2];
    /* Extension blocks of reserved levels, left out (a display ignores them): how many, and the
     * level of the first one */
    unsigned skipped, skipped_level;
    /* Blocks of the content mapping v4.0 part of the metadata, left out for a display of display
     * management 2 or 3 (dvbridge_set_display_management()) */
    unsigned cm40_left_out;
    /* Blocks of the v4.0 part left out of this frame because that part cannot be carried in this
     * stream: a block of it could not be converted for the tunnel, or the payload would have been
     * over 512 bytes with it (dvbridge_dv::cm40_dropped in dvbridge_metadata.h). The v4.0 part is
     * then left out until the stream ends; cm40_why says why (a fixed text), cm40_level and
     * cm40_length of which block (its level, and its length in the RPU). */
    unsigned cm40_dropped;
    /* Hades: DVBRIDGE_CM40_AUTO decided to add the default v4.0 part in this stream, and the mastering
     * peak it was decided on (source_max_pq, 12-bit PQ) */
    bool cm40_auto;
    unsigned cm40_auto_source;
    /* Hades: ... and that decision was taken back in this stream (cm40_auto_revoked in dvbridge_metadata.h) */
    bool cm40_auto_revoked;
    const char *cm40_why;
    unsigned cm40_level, cm40_length;
    /* Hades: blocks of the default v4.0 part added to this frame (dvbridge_set_cm40_default()) */
    unsigned cm40_added;
    /* Hades: the form of the metadata (dvbridge_set_form()): no level 5 block sent where the frame had one or its place
     * made one; the RPU's level 5 block sent as it is; the blocks in the order of their level; level 254 blocks sent
     * with dm_version_index 0; a level 3 block of no offsets added */
    bool l5_left_out, l5_as_given, level_order, l3_added;
    unsigned l254_zeroed;
    /* Hades: the black step (dvbridge_set_black_step()), the level 2 and level 8 blocks whose trim_offset it moved,
     * the offsets clamped, and whether a level 2 block of its own was added */
    int black_step;
    unsigned black_l2, black_l8, black_clamped;
    bool black_l2_added;
    /* Hades: where it moved none and added none, why none was added (a fixed text; NULL otherwise) */
    const char *black_l2_none;
    /* Hades: more brightness (dvbridge_set_brighter()): the mode (DVBRIDGE_BRIGHTER_*); the curve that took this
     * frame's scene up (12-bit PQ: the knee, the scene's brightest, the level 1 maximum sent; 0 0 0: not taken up);
     * the blocks of trims of the video left out for it (levels 2, 8 and 10); whether its level 3 block went with no
     * offsets, folded into level 1; and why the scene was not taken up (a fixed text; NULL where it was, or off) */
    int brighter;
    unsigned bright[3], bright_left_out;
    bool bright_l3;
    const char *bright_none;
    /* Hades: level 2 blocks left out of this frame because one before them is for the same target (ETSI TS 103 572
     * 4.3 allows no two): the first of them is sent, as a licensed decoder applies it */
    unsigned l2_repeated;
    unsigned packets;     /* transport packets of the payload */
    bool scene_refresh;   /* the frame refreshes the scene */
    unsigned metadata_id;
};
/* Hades: level 1 with the offsets of level 3 added, as SMPTE ST 2094-10:2021 6.1.6 to 6.1.9 define them:
 * offsets "in the same unit" as the level 1 values (PQ in [0, 1]) "to be added" to them, coded in an RPU
 * as 2048 + 2048 x the offset (dovi_tool's XML import), and the sums have to keep 0 <= min < avg < max <= 1
 * (6.1.9). Where they do not, the level 1 block alone is taken: Dolby's tools write a black shot of content
 * mapping v4.0 as level 1 at the floors of v2.9 with offsets that bring it to 0, 0, 0, which 6.1.9 does not
 * take, and libplacebo would take a maximum of 0 as no metadata at all (and map from the mastering
 * display's peak). Hades: a minimum that its offset takes below 0 is the one exception, taken as 0 with the rest of
 * the block kept, as a licensed decoder takes it (measured, 2.0: a level 3 block whose min offset of -64 took a level
 * 1 minimum of 0 below 0, with an avg offset of +64, gave the decoder's tone table of the avg offset alone, bit for
 * bit, mapping to 100, 1000 and 1202 cd/m2; the min offset alone left it as without level 3; where a minimum of 62
 * stayed above 0 with an offset of -16, the offset moved the decoder's shadows). Until 2.0 the whole block was refused
 * there.
 * Hades: a level 1 block that contradicts itself (its maximum below its average or its minimum; 6.1.3 to 6.1.5 define
 * them of the same pixels) and that no level 3 puts right gives no scene to map: everything above that "maximum" would
 * be cut off at the display's peak. The picture is then mapped from the mastering display's range, as one without
 * level 1 (dvbridge_map_color()).
 * The minimum is read by a mapping to SDR alone (by BT.2390: minimum_map() of dvbridge_placebo.c); for the others
 * (dvbridge_display_mapping()) only whether the block is taken depends on it.
 * Only the mapping of a picture to a display reads this (dvbridge_level1_effective());
 * the metadata sent to a display are the RPU's, untouched. */
struct dvbridge_level1 {
    bool level3;         /* the metadata have a level 3 block */
    bool applied;        /* ... and its offsets are added (the sums keep 6.1.9, the minimum taken as 0 at least) */
    unsigned l1[3];      /* the level 1 block: min, max, avg (codes of 4095) */
    int offset[3];       /* the level 3 block: the min, max and avg offsets in its codes, less 2048 */
    float min, max, avg; /* PQ in [0, 1]: level 1 + level 3 where applied, else level 1 */
    bool bounded;        /* Hades: max and avg are kept to the source display (dvbridge_level1_bound()) */
    /* Hades: the clip trim of level 8 in the mapping to a display (dvbridge_level1_clip(), dvbridge_trims.h):
     * clip_code, the codes of the one or two blocks taken (0 where none); clip_weight, the share of each that the
     * display's target takes; clip, what they add to max (PQ), never past 1. 0 where none: the mapping reads max as
     * before, bit for bit */
    unsigned clip_code[2];
    float clip_weight[2], clip;
};
bool dvbridge_candidate_reading(const struct dvbridge_candidate *candidate,
                                struct dvbridge_reading *reading);

#ifdef __cplusplus
}
#endif
#endif
