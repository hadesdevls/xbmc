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
/* Reconstruct video at full precision, then pack the HDMI transport with frame-matched metadata. */
#include "dvbridge_render.h"
#include "dvbridge_gl_pack.h"
#include "dvbridge_lut.h"
#include "dvbridge_placebo.h"
#include "dvbridge_source.h"
#include "dvbridge_upscale.h"
#include <libavutil/dovi_meta.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/opengl.h>
#include <GLES3/gl31.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Hades: what dvbridge_render_take_notes() reports, once each in a stream */
enum {
    NOTE_L5_MASTER = 1,
    NOTE_LEVEL_SKIPPED = 2,
    NOTE_BL_DEPTH = 4,
    NOTE_EL_DEPTH = 8,
    NOTE_PAIRS_MISSED = 16,
    NOTE_CM40_DROPPED = 32,
    NOTE_LEVEL3 = 64,
    NOTE_LEVEL3_REFUSED = 128,
    NOTE_CM40_ADDED = 256,
    NOTE_L5_IGNORED = 512,
    NOTE_TRIM = 1024,
    NOTE_TRIM_IDENTITY = 2048,
    NOTE_TRIM_NONE = 4096,
    NOTE_TRIM_FAILED = 8192,
    NOTE_HDR10PLUS_CURVE = 16384,
    NOTE_HDR10PLUS_STATISTICS = 32768,
    NOTE_HDR10PLUS_LL_FAILED = 65536,
    NOTE_TRIM_OFF = 131072,
    NOTE_L5_NONE = 262144,
    NOTE_L1_NONE = 524288,
    NOTE_L1_CAPPED = 1048576,
    NOTE_CLIP = 2097152,
};

/* Hades: the bridge's own passes that are timed (dvbridge_render_time_passes()), each with a few
 * queries in flight, read when they have come back (as libplacebo does with its own) */
enum { TIMER_ROWS, TIMER_PICTURE, TIMER_PACK_SOURCE, TIMER_PACK_CONVERTED, TIMER_PACK_LL_GUI,
       TIMER_PACK_STD_GUI, PASS_TIMERS };
static const char *const TIMER_NAMES[PASS_TIMERS] = {
    "bridge: 4:2:2 rows (source transport)",
    "bridge: picture drawn over (source transport)",
    "bridge: packing (source transport)",
    "bridge: packing (converted transport)",
    "bridge: packing with GUI (Low-Latency)",
    "bridge: packing with GUI (converted transport)"};
#define TIMER_QUERIES 8
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
struct pass_timer {
    GLuint q[TIMER_QUERIES];
    unsigned begun, read; /* queries begun and read, counted from the first */
    bool made, open;
};

/* Each GPU can have one speculative fill and one replacement. Renderers
 * with the same request share the calculation. The worker only uses
 * copied values, never a renderer or a GPU. An address identifies the
 * scheduling slot, not the contents of a table. */
struct gamut_job {
    struct gamut_job *next;
    uintptr_t device;
    unsigned readers;
    enum { GAMUT_WAITING, GAMUT_FILLING, GAMUT_NEEDED, GAMUT_READY, GAMUT_SKIPPED } state;
    struct pl_gamut_table table;
    struct pl_fmt_t fmt;
    void *data;
    double make_ms;
};

struct gamut_ahead {
    struct gamut_job *job;
    double asked_at;
};

/* Hades: everything that a render of render() draws from (reuse_key_of()): the GL textures of the
 * planes of the picture and of its layer, with their offsets and depth, the times of both, the size
 * of the metadata (whose bytes are compared apart), the place and the part of the picture drawn,
 * the target of the direct way, and every setting of the renderer that render() reads to make the
 * composed planes, their rows, the codes of the IPT tunnel or the converted picture. Made whole with
 * memset, so that two keys of the same values compare equal byte for byte. */
struct reuse_key {
    double pts, el_pts;
    unsigned textures[8];
    float shifts[16];
    int planes, el_planes;
    struct pl_bit_encoding bits, el_bits;
    int comps[8];
    int mapping[8][4];
    struct dvbridge_geometry geometry;
    unsigned margins[4]; /* the active area of the prepared metadata (render() fills it in) */
    size_t bytes;
    uintptr_t target;
    int step, base_transfer, gui_level, gamut_asked;
    bool el_known, flip, early, legacy, mmr, identity_off, all_rows, ipt_wanted, source_wanted,
        compute, ipt_compute, serializer, tunnel, low_latency, ll_pattern, ll_curve_failed,
        trim_failed, lut_failed, lut_half, gamut_fine_failed;
    uintptr_t lut;
    uint64_t lut_signature;
    struct dvbridge_hdr10_mapping ll_mapping;
    struct dvbridge_plain_hdr10plus ll_hdr10plus;
    /* Hades: HDR over the tunnel (render_hdr10()): the view, the size of the output, the mapping to the
     * display and the upscaler (the picture of a plain one is compared as its metadata) */
    struct dvbridge_view view;
    int out_w, out_h;
    struct dvbridge_hdr10_mapping hdr10_mapping;
    uintptr_t upscaler;
    /* Hades: the black lifted (dvbridge_render_set_black_lift()) */
    unsigned black_lift;
    /* Hades: more brightness, its shape and the display's peak that its curve is made with
     * (dvbridge_render_set_brighter(), dvbridge_render_set_brighter_shape()) */
    int brighter, brighter_start, brighter_held;
    unsigned display_peak;
    /* Hades: the edges of the chroma cleaned (dvbridge_render_set_chroma_edges()) */
    bool chroma_edges;
    /* Hades: (3.0) dvbridge_render_set_smaller() */
    bool smaller;
};

/* Hades: what a picture of dvbridge_render_hdr10() or dvbridge_render_plain() was drawn from, as a texture of hdr10
 * keeps it (dvbridge_render_set_picture()): the key of render_hdr10() over the tunnel (struct reuse_key: the GL
 * textures, the times, the place, the size of the output, the mapping, the upscaler and every setting of the
 * renderer that it reads), the picture as the caller names it, the form it is kept in (the 10-bit codes or floats)
 * and whether the upscaler failed. Made whole with memset, as struct reuse_key. */
struct hdr10_held {
    struct reuse_key key;
    uint64_t picture;
    bool codes, upscale_failed, headroom;
    /* (dvbridge_render_hdr10_form(); 0 where it is not in that form) */
    bool formed, flip;
    struct dvbridge_gl_copy_form form;
};

/* Hades: what the last render left that a render of the same picture takes (dvbridge_render_reused()):
 * nothing; the composed planes with their rows and the codes of the IPT tunnel (the source
 * transport); or the converted picture (rgb) */
enum { REUSE_NONE, REUSE_SOURCE, REUSE_CONVERTED, REUSE_TUNNEL };

/* Hades: the most textures that the upscaler's shaders draw into for a picture of the source transport
 * (up_get_tex(): each pass a texture of its own, kept until the next picture, as libplacebo's renderer gives
 * them); a shader that asks for more fails, and the picture is scaled without them */
#define UP_TEXTURES 64

struct dvbridge_renderer {
    /* Hades: the rectangle of the raster that something is drawn in, for a pack with DVBRIDGE_COVER_BOX,
     * and whether it is supposed (dvbridge_render_set_cover_box()) */
    int cover_box[4];
    bool cover_supposed;
    /* Hades: the rectangle of the raster that the subtitles of the frame are drawn in, where they are
     * (sub_has), and which subtitles are on (sub_stream; sub_gone: others than at the pack before,
     * until a pack has told the state, dvbridge_subtitles_gone()), for the pack
     * (dvbridge_render_set_subtitles()) */
    int sub_box[4];
    bool sub_has, sub_stream_known, sub_gone;
    unsigned sub_stream;
    pl_gpu gpu;
    pl_renderer renderer;
    pl_tex rgb;
    /* Hades: the picture for output as HDR10 (dvbridge_render_hdr10()), in one of two textures:
     * hdr10[hdr10_shown] holds the last picture that was drawn whole, when hdr10_whole, and a
     * picture is drawn into the other one, which takes its place once it is drawn whole. One whose
     * render fails halfway (libplacebo drew into its texture and then said that something failed)
     * leaves the one before it as it was, to be shown again. The second texture is made once there
     * is a whole picture to keep; where the GPU does not give it, the picture is drawn into the one
     * there is, as before, and one that fails halfway leaves no whole picture. hdr10_ready: the
     * last call drew its picture. */
    pl_tex hdr10[2];
    int hdr10_shown;
    struct dvbridge_picture_info picture_info[2];
    /* Hades: what the last picture that was mapped to a display was mapped from (dvbridge_render_curve()) */
    struct mapped_from {
        bool set, leveled, plain, trims;
        struct dvbridge_hdr10_mapping mapping;
        struct pl_color_space source;
        struct dvbridge_level1 level1;
        struct dvbridge_plain picture; /* its HDR10+ metadata and its scene; of a plain picture, all of it */
    } from;
    bool hdr10_ready, hdr10_whole;
    /* Hades: the pictures are kept as 10-bit codes (dvbridge_render_hdr10_store()) */
    bool hdr10_codes;
    /* Hades: ... or in the form of the framebuffer that they go to (dvbridge_render_hdr10_form()) */
    bool formed, form_flip;
    struct dvbridge_gl_copy_form form;
    /* Hades: the framebuffer that the next of those pictures is drawn into at once (dvbridge_render_set_direct();
     * NULL: into a texture), and whether the last one was, with what it was drawn with; the thresholds of the dither,
     * the GL texture of that name wrapped */
    pl_tex direct;
    bool direct_drawn;
    struct dvbridge_picture_info direct_info;
    pl_tex noise;
    unsigned noise_name;
    /* Hades: what each texture of hdr10 holds (dvbridge_render_set_picture()): hdr10_holds[i], the whole picture
     * drawn from hdr10_held[i] and the hdr10_held_bytes[i] bytes of its metadata (or the colour of a plain picture)
     * in hdr10_held_meta[i]; picture, the one that the next render draws, as the caller names it (0: none) */
    uint64_t picture;
    uint64_t tunnel_picture; /* the caller's identity of the last HDR tunnel picture */
    bool hdr10_holds[2];
    bool hdr10_held_ccm[2]; /* The result belongs to the texture, not its lookup key. */
    struct hdr10_held hdr10_held[2];
    void *hdr10_held_meta[2];
    size_t hdr10_held_bytes[2];
    /* Hades: its mapping to the display (dvbridge_render_hdr10_mapping()); off when calloc'd */
    struct dvbridge_hdr10_mapping hdr10_mapping;
    /* Hades: HDR over the tunnel (dvbridge_render_set_tunnel()): the pictures of
       dvbridge_render_hdr10() and
     * dvbridge_render_plain() are drawn into the 3840x2160 picture of the transport (rgb), as they
     * are (or as
     * mapped), and packed with no metadata; tunnel_frame: the last of them was drawn whole and is
     * that frame */
    bool tunnel, tunnel_frame;
    /* Hades (3.0): the target that the picture of now is drawn and packed into at once, and its rows
     * (dvbridge_render_plain_packed()); NULL: drawn into rgb */
    pl_tex tunnel_into;
    bool tunnel_flip;
    /* Hades: the black lifted in the pixels of standard output (dvbridge_render_set_black_lift()) */
    unsigned black_lift;
    /* Hades: more brightness and its shape (dvbridge_render_set_brighter(), dvbridge_render_set_brighter_shape()) and
     * the display's peak (dvbridge_render_set_cm40()), the serializer's, kept here for the reuse key */
    int brighter, brighter_start, brighter_held;
    unsigned display_peak;
    /* Hades: the metadata are Hades' own (dvbridge_render_set_own_metadata()), for the mapping (level1_noted()) */
    bool own_metadata;
    struct dvbridge_context *context;
    struct dvbridge_candidate *pending;
    /* Hades: why the metadata of the last render could not be mapped or sent (dvbridge_render_refused()) */
    const char *refused;
    /* Hades: why the last render drew no picture where its metadata were not what refused it, a fixed text
     * (dvbridge_render_not_drawn()) */
    const char *not_drawn;
    bool ready;
    bool packed, fragment_quad;
    bool residual_omitted; /* Hades: last prepared FEL picture drawn without its residual */
    /* Hades: the last render drew the residual of the enhancement layer: the layer was paired
     * with the picture and the mapping of its metadata reconstructs residuals (NLQ active) */
    bool residual_drawn;
    /* Hades: the area outside the active picture was written before the reconstruction in the
     * last render (see skip_inactive_area()). That is left out while it is turned off
     * (dvbridge_render_allow_early_mask()), and by the packed render [1] or the other one [0]
     * once it has failed with it and not without it in two frames in a row. */
    bool early_mask, early_off, early_unusable[2];
    bool brighter_drawn; /* a frame packed by libplacebo's shader had the curve of more brightness (active_mask) */
    /* Hades: the decoder's planes taken as the composer's where its mapping is the identity
     * (identity_planes()): turned off by dvbridge_render_allow_identity_planes(); the last picture
     * prepared took them */
    bool identity_off, identity_taken;
    unsigned char early_failures[2];
    int step; /* Hades: dvbridge_render_set_step() */
    /* Hades: the picture of the transport (rgb) holds black outside the place of clean_place: a
     * picture placed there was drawn into it since it was cleared, and nothing else was (see
     * dvbridge_render_texture_drawn()). A picture at that place again does not clear it. */
    bool rgb_clean;
    int clean_place[4];
    /* Hades: what was noted of this stream (NOTE_*): reported (noted) and not yet taken (fresh) */
    unsigned noted, fresh;
    struct dvbridge_render_notes notes;
    /* Hades: the picture is composed by libplacebo's own reshaping, not as ETSI GS CCM 001 composes it
     * (dvbridge_render_use_ccm_composer()) */
    bool legacy_composer;
    /* Hades: the MMR of the chroma with a table per axis (dvbridge_render_use_mmr_table()) */
    bool mmr_table, mmr_integers;
    /* Hades: the transfer of the base layer (dvbridge_render_set_base_transfer(), DVBRIDGE_BASE_*); the
     * last render of a picture whose base layer is not in PQ was not composed (base_refused: its
     * transfer, else DVBRIDGE_BASE_PQ) */
    int base_transfer, base_refused;
    /* Hades: how the last render composed its picture (dvbridge_render_composed()) */
    int composed;
    /* Hades: the transport state that the candidates are prepared from: that of another renderer
     * during dvbridge_render_reference(), else NULL (this renderer's own context) */
    const struct dvbridge_context *serializer;
    /* Hades: the transport (dvbridge_render_use_source_transport()). With the source transport the
     * composer of libplacebo writes the composed planes into planes[] (luma, chroma at 4:2:0), and
     * the packer of dvbridge_source.c makes the transport of them. source: the last picture goes
     * out so; source_why: why it does not while it is asked for. */
    bool source_wanted, source;
    const char *source_why;
    /* Hades: the last picture prepared is scaled, and goes out in the source transport at level 0 of
     * the step-down; from level 1 on it goes out converted (dvbridge_render_step_levels()) */
    bool scaled_source;
    pl_tex planes[2];
    /* Hades: the luma of the composer of CCM 001 is drawn in a pass of its own, not in the shader that reads it:
     * a render with it there failed on this GPU, and one without it drew (render_image()) */
    bool luma_apart;
    /* Hades: the luma of the last picture of the source transport is made by the pass that packs it (own_luma()):
     * from the composer's codes (own_codes), or, scaled, from its columns */
    enum { LUMA_DRAWN, LUMA_CODES, LUMA_ROWS } own_luma;
    struct dvbridge_source_codes own_codes;
    struct dvbridge_source_packer *source_packer;
    struct dvbridge_source_params source_params;
    /* Hades: the IPT tunnel (dvbridge_render_use_ipt()): asked for, the last picture went out so, and
     * the parameters of that transport (dvbridge_source_ipt_setup()) */
    bool ipt_wanted, ipt;
    struct dvbridge_source_params ipt_params;
    /* Hades: the luma that the packer takes for the last picture of the source transport, and the
     * size it takes it at: the composed luma at the picture's own size, or the packer's luma of a
     * picture that is scaled (dvbridge_source_scale()) at the size it is drawn at */
    unsigned pack_luma;
    int pack_w, pack_h;
    int pack_x, pack_y; /* (3.0) where its first sample falls (own_size()) */
    /* Hades: the level of the conversion under the GUI that the last frame packed was drawn at
     * (dvbridge_render_gui_drawn()) */
    int gui_drawn;
    /* Hades: the level of the conversion under the GUI asked for (dvbridge_render_gui_level()); the
     * last picture prepared is one whose frames with GUI elements go out converted at level 1
     * (gui_converts(): gui_convertible), and it went out so (gui_converted) */
    int gui_level;
    bool gui_convertible, gui_converted;
    /* the reference of a check of the bytes: the packer makes every chroma row and column, also
     * those that the transport does not read (dvbridge_render_reference()) */
    bool all_rows;
    struct dvbridge_geometry geometry; /* of the last picture prepared */
    /* Hades (3.0): the raster of the output is 1920x1080 (dvbridge_render_set_raster()) */
    bool raster_1080;
    bool smaller; /* Hades (3.0): dvbridge_render_set_smaller() */
    /* Hades: the target that wraps the window (dvbridge_render_set_window()), or NULL */
    pl_tex window;
    /* Hades: what will be drawn over the next composed picture (dvbridge_render_set_drawn()), and
     * the key of its composite (dvbridge_render_set_drawn_key()) */
    unsigned drawn_gui;
    int drawn_w, drawn_h;
    uint64_t drawn_key;
    /* Hades: the GUI white for the GUI read in place by the packer, for the next frame
     * (dvbridge_render_set_gui_in_place()); 0: not asked. Hades: and its tone curve */
    float inplace_peak, inplace_gamma;
    /* Hades: Low-Latency: the picture prepared last takes Kodi's GUI composited by the packer of
     * the converted transport as it packs (dvbridge_gl_pack_no_metadata_gui()), from this GUI
     * texture, with this white and tone curve; 0: the caller composites the GUI over the picture */
    unsigned ll_gui;
    float ll_gui_peak, ll_gui_gamma;
    /* Hades: standard Dolby Vision: the GUI white and tone curve asked for the next frame
     * (dvbridge_render_set_gui_in_place_standard(); 0: not asked); and the picture prepared last takes
     * Kodi's GUI composited by the packer of the converted transport as it packs it with its metadata
     * (dvbridge_gl_pack_gui()), from this GUI texture, with this white and tone curve; 0: the caller
     * composites the GUI over the picture */
    float std_inplace_peak, std_inplace_gamma;
    unsigned std_gui;
    float std_gui_peak, std_gui_gamma;
    /* Hades: Dolby Vision Low-Latency (dvbridge_render_set_low_latency()): the picture mapped to
     * ll_mapping, packed without metadata; ll_pattern, the test pattern in its place */
    bool low_latency, ll_pattern;
    struct dvbridge_hdr10_mapping ll_mapping;
    /* Hades: HDR10+ sent as Dolby Vision in Low-Latency (dvbridge_render_set_hdr10plus()): the HDR10+ metadata of
     * the pictures drawn now (present false: none); the render in hand maps its picture by their tone curve
     * (ll_curve_tried), the last render drew its picture so (ll_curve_drawn), and a render with it failed on this
     * GPU, so the pictures of the rest of the stream are mapped without it (ll_curve_failed; ll_curve_retry()) */
    struct dvbridge_plain_hdr10plus ll_hdr10plus;
    bool ll_curve_tried, ll_curve_drawn, ll_curve_failed;
    /* ... and the last render drew a picture without the curve it has, because of ll_curve_failed */
    bool ll_curve_held;
    /* Hades: an HDR10+ tone curve given to libplacebo (map_hdr10plus(), here and for HDR10): the render in hand gives
     * it one (curve_given), and makes the stream's note of it (curve_noted); a pass of libplacebo's last render
     * mapped by it (curve_mapped, pass_info(): libplacebo maps nothing that the display holds); the last render drew
     * its picture with a curve that mapped nothing (curve_fits: dvbridge_render_hdr10plus_fits()) */
    bool curve_given, curve_noted, curve_mapped, curve_fits;
    /* Hades: the trim pass (dvbridge_trims.h): the render in hand has one (trim_tried); one could
       not be drawn on
     * this GPU, and pictures are mapped without it from here on (trim_failed; trim_retry()) */
    bool trim_tried, trim_failed;
    /* Hades: the table of the gamut mapping (dvbridge_render_set_gamut_table()): asked for, whether the
     * finer one failed, and what the last render that mapped a picture took (gamut_last) */
    int gamut_asked;
    bool gamut_fine_failed, gamut_mapped;
    struct dvbridge_gamut_table gamut_last;
    /* Hades: the GPU time of each pass (dvbridge_render_time_passes()): passtime while it is on; the
     * bridge's own passes timed where the GL has the timer queries (gl_timers) */
    struct dvbridge_passtime *passtime;
    bool gl_timers;
    /* (the frames from now on are timed: dvbridge_render_sample_passes()) */
    bool passtime_now;
    struct pass_timer timers[PASS_TIMERS];
    /* Hades: the gamut mapping table for a display, prepared on a worker shared by renderers
     * on the same device (gamut_ahead_start()): the one asked for (ahead), how
     * libplacebo takes it (gamut_source), the table libplacebo holds (gamut_held,
     * gamut_held_bytes: its signature and size; 0, none or not known), how the last one it took
     * was made (gamut_made), and whether the one made ahead was for another mapping (gamut_other).
     * gamut_ahead_off: none is made ahead (dvbridge_render_use_gamut_ahead()). */
    struct gamut_ahead ahead;
    struct pl_gamut_table_source gamut_source;
    uint64_t gamut_held;
    size_t gamut_held_bytes;
    struct dvbridge_gamut_made gamut_made;
    bool gamut_other, gamut_ahead_off;
    /* Hades: the upscaler of the pictures of dvbridge_render_hdr10() and dvbridge_render_plain()
     * (dvbridge_render_set_upscaler(); NULL: none), and whether the last of them was drawn with it */
    const struct dvbridge_upscaler *upscaler;
    bool upscaled;
    /* ... a render with it failed on this GPU (libplacebo turned one of its shaders off): the pictures are drawn
     * without it until another one is set (upscale_retry()) */
    bool upscale_tried, upscale_failed;
    /* Hades: ... or a picture of Dolby Vision drawn with it was not composed by the composer of ETSI GS CCM 001, so
     * that its shaders read the luma of the base layer: that render is not shown, and the pictures are drawn without
     * it until another one is set (upscale_retry(), dvbridge_render_upscaler_uncomposed()) */
    bool upscale_uncomposed;
    /* Hades: the upscaler's shaders on a picture of Dolby Vision in the source transport (source_upscale()):
     * libplacebo's log for a dispatch of their own, that dispatch, the format and the textures they draw into
     * (up_get_tex()) and how many of those the picture in hand took; and whether the picture that a render of the
     * same picture takes again (REUSE_SOURCE) was drawn with them */
    pl_log log;
    pl_dispatch up_dispatch;
    pl_fmt up_fmt;
    pl_tex up_tex[UP_TEXTURES];
    int up_used;
    bool reuse_upscaled;
    /* Hades: the 3D LUT of the display (dvbridge_render_set_lut(); NULL: none), the GPU object of its table, the
     * render in hand applies it (lut_tried), the last picture drawn had it (lut_applied), and a render with it
     * failed on this GPU: the pictures are drawn without it until another one is set (lut_failed; lut_retry()) */
    struct dvbridge_lut_chain lut; /* Hades: with what else goes in its place (dvbridge_render_set_luts()) */
    uint64_t lut_signature;
    struct dvbridge_lut_chain_state lut_state;
    bool lut_tried, lut_applied, lut_failed;
    bool lut_half; /* the left half of the picture without it (dvbridge_render_set_lut_half()) */
    /* Hades: what an SDR or HLG picture has above white and below black (dvbridge_render_set_headroom()): put beside a
     * picture that libplacebo scales, as the last one was found to be; and this one is drawn again, found otherwise */
    bool headroom, headroom_beside, headroom_again;
    /* Hades: the edges of the chroma cleaned (dvbridge_render_set_chroma_edges()), and the filter that does it */
    bool chroma_edges;
    struct pl_filter_config chroma_filter;
    /* Hades: a render that draws the picture of the render before it again, the same way (a pause
     * with the OSD or a menu over it, a picture shown for more than one refresh with subtitles),
     * takes what that render made instead of making it again: the same inputs give the same bytes.
     * reuse_kind: what the last render left (REUSE_*), drawn from reuse_key and the reuse_bytes of
     * metadata in reuse_meta (of reuse_meta_size); reuse_luma, reuse_w, reuse_h: the luma that its
     * transport took and its size (render_source()). rgb_drawn: the caller drew into rgb since the
     * last render (the GUI composited over a converted picture, dvbridge_render_texture_drawn()):
     * the converted picture is then taken from rgb_kept, a copy of it made by the first render
     * that drew it again (rgb_kept_valid: it holds the picture of reuse_key). reused: the last
     * render took it. reuse_off: dvbridge_render_allow_reuse() */
    struct reuse_key reuse_key;
    void *reuse_meta;
    size_t reuse_meta_size;
    int reuse_kind;
    unsigned reuse_luma;
    int reuse_w, reuse_h;
    bool rgb_drawn;
    pl_tex rgb_kept;
    bool rgb_kept_valid;
    bool transport; /* (it has rgb, or makes it again where that was let go: rgb_here()) */
    bool reused, reuse_off;
    bool reuse_ccm; /* (the converted render that left it composed as ETSI GS CCM 001 does) */
    /* Hades: a picture made larger after it is mapped, from step-down level 1 on (mapped_first()): the picture at its
     * own size, whether the last picture is one of those, and that it failed on this GPU */
    pl_tex small;
    bool enlarges, small_failed;
};

/* Hades: the alpha of the picture of the composed way, that Kodi draws over: its blend functions
 * leave 2 - a where they draw with an opacity a (a + dst (1 - a)), so 2 stays where nothing is drawn
 * and goes below it wherever something is (dvbridge_source.h, dvbridge_source_cover()). The packers
 * take the colour; what captures read of it is clamped to 1. */
#define PICTURE_ALPHA "2.0"

/* Hades: the trim pass of a picture mapped to a display (dvbridge_trims.h): what the shader of the
   pass takes. */
struct trim_pass {
    bool on, called;
    struct dvbridge_trim trim;
    struct dvbridge_trim_variables v; /* the variables of DVBRIDGE_TRIM_GLSL */
};

struct active_mask {
    float rect[4];
    bool called, failed;
    const uint32_t *packets;
    uint32_t count, flip;
    /* Hades: packed: the black lifted (dvbridge_render_set_black_lift(); 0: not), and the curve of more brightness
     * as luma codes (brighter_codes(); 0 0 0: none) */
    uint32_t lift;
    unsigned bright[3];
    bool brighter; /* the curve has been asked for: its steps are in the shader */
    bool early_mask, early_called;
    /* Hades: Low-Latency (mask_low_latency()): the display's peak in PQ, and the test pattern; and the display's
     * black as a share of that peak in PQ (0: none, the black of the source kept) */
    bool low_latency;
    /* Hades: ... and that picture packed as it is drawn, the direct way: pack_active_area() after that hook, which
     * has written what is outside the active picture; and a picture that fills the raster packed the same way */
    bool packed, whole;
    float peak;
    uint32_t pattern;
    float black;
    /* Hades: Low-Latency: the 3D LUT of the display after that (NULL: none), the GPU object of its table, and
     * whether it was put in the shader (dvbridge_render_set_lut()) */
    const struct dvbridge_lut_chain *lut;
    struct dvbridge_lut_chain_state *lut_state;
    bool lut_called;
};

/*
 * The area outside the active picture is written at the start of the shader,
 * which a return then leaves, so that those pixels are not reconstructed only
 * to be overwritten afterwards.
 *
 * Packed, they get black with the metadata bit of the pixel: luma code 256 and
 * chroma code 2048, whose bits have even parity (chroma bits 11..1 hold one
 * set bit, luma bits 11..0 one more), so the scrambled bit is the bit as it is
 * (ETSI GS CCM 001 6.4.2). That is what pack_active_area() makes of a pair of
 * black pixels. A pair that the edge of the active area divides is left to
 * pack_active_area(), where its two pixels exchange values. Not packed, the
 * area gets black.
 *
 * The packed form is the "Opt1" idea of CroqueMr's Dolby Vision fork of
 * LibreELEC (commit d5976b3338), written again here.
 *
 * The packet words and their count are uniforms of this shader for both hooks,
 * declared here and only once (pack_active_area() declares them when this hook
 * is not used). Bit b of packet k is bit 31 - b % 32 of word 32k + b / 32
 * (6.4.1: byte b / 8 of the packet, most significant bit first).
 *
 * Hades: what does not change while a film plays, the orientation of the
 * framebuffer (DVBRIDGE_ROW: the row of the raster) and the options that are off
 * in both hooks, is not in the shader: no pixel asks for it.
 */
#define ROW         "#define DVBRIDGE_ROW gl_FragCoord.y\n"
#define ROW_FLIPPED "#define DVBRIDGE_ROW (2160.0 - gl_FragCoord.y)\n"

static struct pl_hook_res skip_inactive_area(struct active_mask *mask, const struct pl_hook_params *p, bool packed)
{
    mask->early_called = true;

    /* The shader's variables, in this order; only the first when not packed. */
    const struct pl_shader_var vars[4] = {
        /* The active picture on the raster: x0, y0, x1, y1. */
        { .var = pl_var_vec4("early_area"), .data = mask->rect, .dynamic = true },
        /* The 512 packet words (16 packets of 32), as uvec4 dv_words[128]. */
        {
            .var = {
                .name = "dv_words",
                .type = PL_VAR_UINT,
                .dim_v = 4,
                .dim_m = 1,
                .dim_a = 128,
            },
            .data = mask->packets,
            .dynamic = true,
        },
        /* The number of packets. */
        { .var = pl_var_uint("dv_count"), .data = &mask->count, .dynamic = true },
        /* Hades: more brightness, its curve in luma codes (0 0 0: none); the bars are black, which it leaves. */
        {
            .var = {.name = "dv_bright", .type = PL_VAR_UINT, .dim_v = 3, .dim_m = 1, .dim_a = 1},
            .data = mask->bright,
            .dynamic = true,
        },
    };

    static const char body_packed[] =
        "{\n"
        /* The raster position, as in pack_gles300.frag. */
        "    ivec2 sk_pos = ivec2(gl_FragCoord.x, DVBRIDGE_ROW);\n"
        /* The even column of the pixel's 4:2:2 pair. */
        "    int sk_even = sk_pos.x & ~1;\n"
        /*
         * The whole pair outside the active area horizontally (its odd pixel
         * left of x0, or its even pixel at x1 or right of it), or the row
         * outside it.
         */
        "    if (float(sk_even + 1) < early_area.x || float(sk_even) >= early_area.z ||\n"
        "        float(sk_pos.y) < early_area.y || float(sk_pos.y) >= early_area.w) {\n"
        /*
         * The metadata bit of the pixel: pixel i = 3840 row + column carries
         * bit i % 3072 % 1024 of packet i / 3072 when i < 3072 count
         * (6.4.1, 6.4.3 three copies, 6.4.4 several packets); 0 otherwise.
         */
        "        uint sk_i = uint(sk_pos.y) * 3840u + uint(sk_pos.x);\n"
        /*
         * Scrambled with the parity of luma and chroma it is itself (6.4.2):
         * the one set bit of luma 256 cancels that of chroma 2048. Hades:
         * with the black lifted too, which leaves black, and so the bars, as
         * they are (dvbridge_black_lift_code()).
         */
        "        uint sk_bit = 0u;\n"
        "        if (sk_i < 3072u * dv_count) {\n"
        "            uint sk_b = sk_i % 3072u % 1024u;\n"
        "            uint sk_w = sk_i / 3072u * 32u + sk_b / 32u;\n"
        "            sk_bit = (dv_words[sk_w / 4u][sk_w % 4u] >> (31u - sk_b % 32u)) & 1u;\n"
        "        }\n"
        /*
         * The transport of black: luma code 256 (0x100), chroma code 2048
         * (0x800) with the bit in its least significant bit. Bytes as HDMI
         * YCbCr 4:2:2 12-bit: red = chroma bits 11..4 = 128, green = luma
         * bits 11..4 = 16, blue = chroma bits 3..0 above luma bits 3..0 =
         * bit * 16.
         */
        "        return vec4(128.0, 16.0, float(sk_bit << 4u), 255.0) / 255.0;\n"
        "    }\n"
        "}\n";

    static const char body_plain[] =
        /* Outside the active area, in the framebuffer's own coordinates: black. */
        "if (gl_FragCoord.x < early_area.x || gl_FragCoord.x >= early_area.z ||\n"
        "    gl_FragCoord.y < early_area.y || gl_FragCoord.y >= early_area.w)\n"
        "    return vec4(0.0, 0.0, 0.0, " PICTURE_ALPHA ");\n";

    const struct pl_custom_shader shader = {
        /* Another hook and the renderer look for the first two names. */
        .prelude = mask->flip ? "#define DVBRIDGE_BARS_WRITTEN 1\n#define PL_ACTIVE_ROWS_TARGET 1\n" ROW_FLIPPED
                              : "#define DVBRIDGE_BARS_WRITTEN 1\n#define PL_ACTIVE_ROWS_TARGET 1\n" ROW,
        .description = packed ? "DV transport: inactive area" : "DV: inactive area",
        .body = packed ? body_packed : body_plain,
        .input = PL_SHADER_SIG_COLOR,
        .output = PL_SHADER_SIG_COLOR,
        .variables = vars,
        .num_variables = packed ? 4 : 1,
    };

    mask->failed = pl_shader_is_compute(p->sh) || !pl_shader_custom(p->sh, &shader);
    return (struct pl_hook_res) { .failed = mask->failed, .output = PL_HOOK_SIG_NONE };
}

/* Hades: the return of skip_inactive_area() has to leave the shader that writes the target. In
 * a shader before that one it would hand its value on as if it were picture. The two hooks
 * cannot tell by the shader they are given, because libplacebo hands the same object out again
 * after a pass. So the first hook defines a name, and the second one adds a line that only
 * compiles where that name is defined: in any other shader the render fails, and is made again
 * without the first hook (render_bars_first()). */
static bool bars_written_in_this_shader(const struct active_mask *mask,
                                        const struct pl_hook_params *p)
{
    static const struct pl_custom_shader check = {
        .prelude="#ifndef DVBRIDGE_BARS_WRITTEN\n"
                 "#error dvbridge bars written in another shader\n"
                 "#endif\n",
        .input=PL_SHADER_SIG_COLOR, .output=PL_SHADER_SIG_COLOR};
    return !mask->early_mask || (mask->early_called && pl_shader_custom(p->sh, &check));
}

/*
 * The arithmetic of pack_gles300.frag in the renderer's output pass: the
 * transport is written by the pass that renders the picture, a quad swap
 * taking the place of the fetch of the even pixel of each pair.
 */
static struct pl_hook_res mask_low_latency(struct active_mask *mask, const struct pl_hook_params *p);

#define QUAD_EXTENSIONS \
    "#extension GL_KHR_shader_subgroup_basic : enable\n#extension GL_KHR_shader_subgroup_quad : enable\n"

static struct pl_hook_res pack_active_area(void *priv, const struct pl_hook_params *p)
{
    struct active_mask *mask = priv;

    if (p->stage == PL_HOOK_NATIVE)
        return skip_inactive_area(mask, p, true);

    mask->called = true;
    /* Hades: a Low-Latency picture: its last steps first, those of the composed way, then packed as the packer
     * packs it, without metadata (no packets) */
    if (mask->low_latency) {
        const struct pl_hook_res drawn = mask_low_latency(mask, p);
        if (drawn.failed)
            return drawn;
    }

    /*
     * (a) When skip_inactive_area() ran in this shader, the packet words and
     * their count are those that it declared here when it wrote the
     * bars (bars_written_in_this_shader() makes sure of that), not uploaded a
     * second time: then only the active area is declared.
     */
    const struct pl_shader_var vars[5] = {
        /* The active picture on the raster: x0, y0, x1, y1. */
        { .var = pl_var_vec4("active_area"), .data = mask->rect, .dynamic = true },
        /* The 512 packet words (16 packets of 32), as uvec4 dv_words[128]. */
        {
            .var = {
                .name = "dv_words",
                .type = PL_VAR_UINT,
                .dim_v = 4,
                .dim_m = 1,
                .dim_a = 128,
            },
            .data = mask->packets,
            .dynamic = true,
        },
        /* The number of packets. */
        { .var = pl_var_uint("dv_count"), .data = &mask->count, .dynamic = true },
        /* Hades: the black lifted, in luma codes (0: not). */
        { .var = pl_var_uint("dv_lift"), .data = &mask->lift, .dynamic = true },
        /* Hades: more brightness, its curve in luma codes (0 0 0: none). */
        {
            .var = {.name = "dv_bright", .type = PL_VAR_UINT, .dim_v = 3, .dim_m = 1, .dim_a = 1},
            .data = mask->bright,
            .dynamic = true,
        },
    };

    /* The raster position, as in pack_gles300.frag. */
    static const char start[] =
        "{\n"
        "    ivec2 pk_pos = ivec2(gl_FragCoord.x, DVBRIDGE_ROW);\n";
    /* Outside the active area: black, which then goes through the same steps. Hades: not asked where the picture
     * fills the raster or the hook before this one has written it; and where the bars were written at the start of
     * the shader, only of the columns: a pair that the edge divides (skip_inactive_area()). */
    static const char outside[] =
        "    if (float(pk_pos.x) < active_area.x || float(pk_pos.x) >= active_area.z ||\n"
        "        float(pk_pos.y) < active_area.y || float(pk_pos.y) >= active_area.w)\n"
        "        color = vec4(0.0, 0.0, 0.0, 1.0);\n";
    static const char outside_columns[] =
        "    if (float(pk_pos.x) < active_area.x || float(pk_pos.x) >= active_area.z)\n"
        "        color = vec4(0.0, 0.0, 0.0, 1.0);\n";
    static const char luma[] =
        /* Step 1: the pixel's colour, clamped to [0, 1]. */
        "    vec3 pk_rgb = clamp(color.rgb, 0.0, 1.0);\n"
        /*
         * E, the clamped colour of the even pixel of the pair: on an odd
         * column, the value the horizontal neighbour in the 2x2 quad sends;
         * on an even column, the pixel's own. Every invocation takes part in
         * the swap, which is outside any branch.
         */
        "    vec3 pk_e = subgroupQuadSwapHorizontal(pk_rgb);\n"
        "    bool pk_odd = (pk_pos.x & 1) != 0;\n"
        "    if (!pk_odd)\n"
        "        pk_e = pk_rgb;\n"
        /* Step 2: the luma, BT.2020 non-constant luminance (Kr, Kg, Kb). */
        "    float pk_y = dot(pk_rgb, vec3(.2627, .6780, .0593));\n"
        /* Step 3: the luma code, BT.2100 narrow range at 12 bits: Round(3504 Y + 256). */
        "    uint pk_luma = uint(floor(256.0 + 3504.0 * pk_y + .5));\n";
    static const char brighter[] =
        /*
         * Hades: before step 3a, more brightness (dv_bright, none by default),
         * before the black is lifted and before the metadata bit: the codes of
         * dvbridge_brighter_code() (dvbridge_gl_pack.h), as pack_gles300.frag
         * makes them.
         */
        "    if (dv_bright.z > dv_bright.y && dv_bright.y > dv_bright.x && pk_luma > dv_bright.x) {\n"
        "        if (pk_luma >= dv_bright.y) {\n"
        "            pk_luma = max(pk_luma, dv_bright.z);\n"
        "        } else {\n"
        "            uint pk_d = dv_bright.y - dv_bright.x;\n"
        "            uint pk_u = pk_luma - dv_bright.x;\n"
        "            uint pk_q = 16u * pk_u * (dv_bright.z - dv_bright.y) / pk_d;\n"
        "            pk_luma += (pk_q * pk_u + 8u * pk_d) / (16u * pk_d);\n"
        "        }\n"
        "    }\n";
    static const char lifted[] =
        /*
         * Hades: step 3a, the black lifted (dv_lift, 0 by default), before the
         * metadata bit: the codes of dvbridge_black_lift_code() (dvbridge_gl_pack.h)
         * with black at 256, as pack_gles300.frag makes them.
         */
        "    if (dv_lift != 0u && pk_luma > 256u) {\n"
        "        uint pk_d = pk_luma - 256u;\n"
        "        uint pk_span = 4u * dv_lift;\n"
        "        uint pk_r = pk_span - min(pk_d, pk_span);\n"
        "        uint pk_up = (pk_r * pk_r + 8u * dv_lift) / (16u * dv_lift);\n"
        "        pk_luma += pk_d < 4u ? (pk_up * pk_d + 2u) / 4u : pk_up;\n"
        "    }\n";
    static const char chroma[] =
        /*
         * Step 4: the chroma of the pair from E and its luma YE, BT.2020
         * Cb = (B - Y) / 1.8814 and Cr = (R - Y) / 1.4746, BT.2100 narrow
         * range at 12 bits: Round(3584 C + 2048), the product before the
         * division. Cb on an even column, Cr on an odd one (6.4.1).
         */
        "    float pk_ye = dot(pk_e, vec3(.2627, .6780, .0593));\n"
        "    float pk_v = pk_odd ? 2048.0 + 3584.0 * (pk_e.r - pk_ye) / 1.4746\n"
        "                        : 2048.0 + 3584.0 * (pk_e.b - pk_ye) / 1.8814;\n"
        "    uint pk_chroma = uint(floor(pk_v + .5));\n";
    static const char metadata[] =
        /*
         * Step 5: pixel i = 3840 row + column carries bit i % 3072 % 1024 of
         * packet i / 3072 when i < 3072 count (6.4.1, 6.4.3 three copies,
         * 6.4.4 several packets); bit b of packet k is bit 31 - b % 32 of
         * word 32k + b / 32. Hades: 16 packets, the most there are, end in
         * row 12, and a picture without any (count 0) has none of this.
         */
        "    uint pk_i = uint(pk_pos.y) * 3840u + uint(pk_pos.x);\n"
        "    if (pk_pos.y < 13 && pk_i < 3072u * dv_count) {\n"
        "        uint pk_b = pk_i % 3072u % 1024u;\n"
        "        uint pk_w = pk_i / 3072u * 32u + pk_b / 32u;\n"
        "        uint pk_bit = (dv_words[pk_w / 4u][pk_w % 4u] >> (31u - pk_b % 32u)) & 1u;\n"
        /*
         * 6.4.2 scrambling: the bit XOR the parity of chroma bits 11..1 XOR
         * the parity of the luma bits 11..0 of the same pixel (table 14). The
         * parity of the XOR of the two fields is the XOR of their parities;
         * the shifts fold the 12 bits into bit 0.
         */
        "        uint pk_s = ((pk_chroma >> 1u) & 0x7FFu) ^ (pk_luma & 0xFFFu);\n"
        "        pk_s ^= pk_s >> 8u;\n"
        "        pk_s ^= pk_s >> 4u;\n"
        "        pk_s ^= pk_s >> 2u;\n"
        "        pk_s ^= pk_s >> 1u;\n"
        "        pk_chroma = (pk_chroma & ~1u) | (pk_bit ^ (pk_s & 1u));\n"
        "    }\n";
    static const char bytes[] =
        /*
         * Step 6: HDMI YCbCr 4:2:2 12-bit, TMDS channels 0, 1, 2 the blue,
         * green and red components: red = chroma bits 11..4, green = luma
         * bits 11..4, blue = chroma bits 3..0 above luma bits 3..0.
         */
        "    uint pk_red = (pk_chroma >> 4u) & 0xFFu;\n"
        "    uint pk_green = (pk_luma >> 4u) & 0xFFu;\n"
        "    uint pk_blue = ((pk_chroma & 0xFu) << 4u) | (pk_luma & 0xFu);\n"
        "    color = vec4(float(pk_red), float(pk_green), float(pk_blue), 255.0) / 255.0;\n"
        "}\n";
    char body[sizeof start + sizeof outside + sizeof luma + sizeof brighter + sizeof lifted + sizeof chroma +
              sizeof metadata + sizeof bytes];
    snprintf(body, sizeof body, "%s%s%s%s%s%s%s%s", start,
             mask->whole ? "" : mask->early_mask ? outside_columns : outside, luma, mask->brighter ? brighter : "",
             mask->lift ? lifted : "", chroma, mask->count ? metadata : "", bytes);

    const struct pl_custom_shader shader = {
        /*
         * (b) The extensions are "enable", not "require": libplacebo writes the
         * prelude into every stage of the program, and a driver may have
         * subgroups in fragment shaders only (Mesa's zink reports that).
         * "require" would then fail the vertex shader, and with it the whole
         * direct way, on a GPU that could draw it. Where the fragment shader
         * does not have them, the swap is not declared and the shader does not
         * compile: the frame is then drawn the other way.
         */
        .prelude = mask->flip ? QUAD_EXTENSIONS ROW_FLIPPED : QUAD_EXTENSIONS ROW,
        .description = "DV transport: packing",
        .body = body,
        .input = PL_SHADER_SIG_COLOR,
        .output = PL_SHADER_SIG_COLOR,
        .variables = vars,
        .num_variables = mask->early_mask ? 1 : 5,
    };

    mask->failed = mask->failed ||
                   p->stage != PL_HOOK_OUTPUT ||
                   pl_shader_is_compute(p->sh) ||
                   !bars_written_in_this_shader(mask, p) ||
                   !pl_shader_custom(p->sh, &shader);
    return (struct pl_hook_res) { .failed = mask->failed, .output = PL_HOOK_SIG_NONE };
}

/* Hades: the variables of DVBRIDGE_TRIM_GLSL (DVBRIDGE_TRIM_VARIABLES of them) */
static void trim_variables(struct trim_pass *t, struct pl_shader_var *v)
{
    v[0] = (struct pl_shader_var){.var = pl_var_vec4("dvbridge_trim_a"), .data = t->v.a, .dynamic = true};
    v[1] = (struct pl_shader_var){.var = pl_var_vec4("dvbridge_trim_b"), .data = t->v.b, .dynamic = true};
    v[2] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_luma"), .data = t->v.luma, .dynamic = true};
    v[3] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_to0"), .data = &t->v.to[0], .dynamic = true};
    v[4] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_to1"), .data = &t->v.to[3], .dynamic = true};
    v[5] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_to2"), .data = &t->v.to[6], .dynamic = true};
    v[6] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_from0"), .data = &t->v.from[0], .dynamic = true};
    v[7] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_from1"), .data = &t->v.from[3], .dynamic = true};
    v[8] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_from2"), .data = &t->v.from[6], .dynamic = true};
    v[9] = (struct pl_shader_var){.var = pl_var_vec2("dvbridge_trim_c"), .data = t->v.c, .dynamic = true};
    v[10] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_lms0"), .data = &t->v.lms[0], .dynamic = true};
    v[11] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_lms1"), .data = &t->v.lms[3], .dynamic = true};
    v[12] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_lms2"), .data = &t->v.lms[6], .dynamic = true};
    v[13] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_rgb0"), .data = &t->v.rgb[0], .dynamic = true};
    v[14] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_rgb1"), .data = &t->v.rgb[3], .dynamic = true};
    v[15] = (struct pl_shader_var){.var = pl_var_vec3("dvbridge_trim_rgb2"), .data = &t->v.rgb[6], .dynamic = true};
}

/* Hades: the test pattern of Low-Latency (dvbridge_render_set_ll_pattern()), in the converted
 * transport's own terms: PQ R'G'B' in BT.2020 that it packs as BT.2020 YCbCr of the narrow range at
 * 12 bits (Y = 256 + 3504 Y', C = 2048 + 3584 (B' or R' - Y') / 1.8814 or 1.4746). The staircases are
 * given by their codes: a grey of luma code n is n - 256 over 3504 in all three channels; a chroma
 * code next to luma code 1536 is that luma with the one difference of its channel. The bars are the
 * BT.709 primaries and their mixes at 100 cd/m2, taken to BT.2020 by the matrix of ITU-R BT.2087. */
static const char ll_pattern_header[] =
    "float dvbridge_pq(float nits) {\n"
    "    float y = pow(clamp(nits / 10000.0, 0.0, 1.0), 0.1593017578125);\n"
    "    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);\n"
    "}\n"
    "vec3 dvbridge_ll_pattern(vec2 at, float peak) {\n"
    "    int x = int(at.x), y = int(at.y);\n"
    "    if (y < 540) {\n"
    "        int bar = x / 480;\n"
    "        vec3 c = vec3(bar == 0 || bar == 1 || bar == 4 || bar == 5 ? 100.0 : 0.0,\n"
    "                      bar <= 3 ? 100.0 : 0.0,\n"
    "                      bar == 0 || bar == 2 || bar == 4 || bar == 6 ? 100.0 : 0.0);\n"
    "        vec3 l = vec3(dot(vec3(0.627404, 0.329283, 0.043313), c),\n"
    "                      dot(vec3(0.069097, 0.919540, 0.011362), c),\n"
    "                      dot(vec3(0.016391, 0.088013, 0.895595), c));\n"
    "        return vec3(dvbridge_pq(l.r), dvbridge_pq(l.g), dvbridge_pq(l.b));\n"
    "    }\n"
    "    if (y < 1080)\n"
    "        return vec3(peak * float(x) / 3839.0);\n"
    "    if (y < 1620)\n"
    "        return vec3(float(768 + x / 15) / 3504.0);\n"
    "    float y0 = 1280.0 / 3504.0, r = y0, b = y0;\n"
    "    if (x < 1920)\n"
    "        r = y0 + float(x / 15 - 128) * 1.4746 / 3584.0;\n"
    "    else\n"
    "        b = y0 + float((x - 1920) / 15) * 1.8814 / 3584.0;\n"
    "    return vec3(r, (y0 - 0.2627 * r - 0.0593 * b) / 0.6780, b);\n"
    "}\n";

/* Hades: the black level lift of the EETF of ITU-R BT.2390 (5.4.1: E3 = E2 + b (1 - E2)^4, b the display's
 * minimum on the scale of the range) on each of R', G' and B' of the mapped picture, in PQ over [0, the peak],
 * where the mapping has the display's black: of a picture of Low-Latency (mask_low_latency()) and of one that goes
 * out as HDR10 (clamp_to_display()), after libplacebo's mapping and not as its target's black (that turns its tone
 * mapping on for a scene that fits the display, and changes saturated highlights: mask_low_latency()). The black of
 * the source goes to the display's black, what is above it rises less the brighter it is, the peak stays.
 * The slope at black is 1 - 4 b: with b above a quarter of the range (a display of 60 cd/m2 whose black is 0.5, both
 * set by hand) the curve went down there, and a dark grey came out darker than black. The power is then 1 / b, as
 * libplacebo's bt2390() takes it, with which the slope starts at 0; up to a quarter, the same bytes as before. */
#define DISPLAY_BLACK_LIFT                                                                 \
    "{\n"                                                                                  \
    "    vec3 e = clamp(color.rgb / dvbridge_peak, 0.0, 1.0);\n"                           \
    "    vec3 f = 1.0 - e;\n"                                                              \
    "    vec3 rise = dvbridge_black > 0.25 ? dvbridge_black * pow(f, vec3(1.0 / dvbridge_black))\n" \
    "                                      : dvbridge_black * f * f * f * f;\n"             \
    "    color.rgb = (e + rise) * dvbridge_peak;\n"                                        \
    "}\n"

/* Hades: the output hook of a Low-Latency render (dvbridge_render_set_low_latency()): the area outside
 * the active picture black, as mask_active_area() writes it; the test pattern in place of the picture
 * where it is asked for; and nothing above the peak of the display (in PQ), as the picture that goes out
 * as HDR10 mapped to a display is held (clamp_to_display()). A hook of its own, with its own
 * signatures: the shader of the other renders does not change.
 * Where the mapping has the display's black (dvbridge_hdr10_mapping::black), the black level lift of the
 * EETF of ITU-R BT.2390 (5.4.1: E3 = E2 + b (1 - E2)^4, b the display's minimum on the scale of the
 * range) on each of R', G' and B' of the mapped picture, in PQ over [0, the peak]: the black of the
 * source goes to the display's black, what is above it rises less the brighter it is, and the peak
 * stays (at a quarter of the peak in PQ the lift is a third of b; at the peak, 0); inside the active
 * picture (and over the test pattern), the bars staying at code 0 as they do where they are written at
 * the start of the shader and leave it before this hook (the bars written first: on the software bridge
 * every pixel of the bars of four pictures stays at 0, and the black pixels inside the picture rise). It
 * is applied here,
 * after libplacebo's mapping, not as its target's black: that turns its whole tone mapping on for a
 * scene that fits the display, which with a black of 0.0005 cd/m2 changed saturated highlights (a
 * magenta of R' and B' 2979, G' 36 of 4095 came out with G' 2255: measured on the software bridge).
 * Without a black the stage is as before.
 * Hades: DVBRIDGE_LL_AT is the pixel on the raster, its first row at the top: gl_FragCoord in the picture of the
 * composed way, and in a target written directly the rows of a window, the last one first. */
static struct pl_hook_res mask_low_latency(struct active_mask *mask, const struct pl_hook_params *p)
{
    struct pl_shader_var vars[] = {
        {.var = pl_var_vec4("dvbridge_active"), .data = mask->rect, .dynamic = true},
        {.var = pl_var_float("dvbridge_peak"), .data = &mask->peak, .dynamic = true},
        {.var = pl_var_float("dvbridge_black"), .data = &mask->black, .dynamic = true}};
    /* Hades: whether a pixel is outside the active picture: known at the start of the shader where the bars are
     * written there, but for a pair that the edge divides when it is packed (skip_inactive_area()) */
    const char *bar = !mask->early_mask ? "dvbridge_at.x < dvbridge_active.x || dvbridge_at.x >= dvbridge_active.z || "
                                          "dvbridge_at.y < dvbridge_active.y || dvbridge_at.y >= dvbridge_active.w"
                      : mask->packed    ? "dvbridge_at.x < dvbridge_active.x || dvbridge_at.x >= dvbridge_active.z"
                                        : NULL;
    /* Hades: the steps that are on, no other: the pattern and the lift are not asked for at a pixel while they are
     * off */
    const bool pattern = mask->pattern != 0u, lift = mask->black > 0.0f;
    char body[2048];
    snprintf(body, sizeof body, "vec2 dvbridge_at = DVBRIDGE_LL_AT;\nbool dvbridge_bar = %s;\n%s%s%s%s%s",
             bar ? bar : "false", bar ? "if(dvbridge_bar) color = vec4(0.0, 0.0, 0.0, 1.0);\n" : "",
             pattern ? "color.rgb = dvbridge_ll_pattern(dvbridge_at, dvbridge_peak);\n" : "",
             lift && !pattern && bar ? "if(!dvbridge_bar)\n" : "", lift ? DISPLAY_BLACK_LIFT : "",
             "color = vec4(min(clamp(color.rgb, 0.0, 1.0), vec3(dvbridge_peak)), " PICTURE_ALPHA ");");
    struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .prelude = mask->packed && mask->flip
                       ? "#define DVBRIDGE_LL_AT vec2(gl_FragCoord.x, 2160.0 - gl_FragCoord.y)\n"
                       : "#define DVBRIDGE_LL_AT gl_FragCoord.xy\n",
        .header = pattern ? ll_pattern_header : NULL,
        .body = body,
        .variables = vars, .num_variables = 3,
        .description = "DV Low-Latency picture within the display's peak"};
    mask->failed = mask->failed || p->stage != PL_HOOK_OUTPUT ||
                   !bars_written_in_this_shader(mask, p) || !pl_shader_custom(p->sh, &shader);
    /* Hades: the 3D LUT of the display (dvbridge_render_set_lut()), the last step of the colour, over the picture
     * and the test pattern; the bars stay at code 0, as they stay where they are written at the start of the shader
     * (skip_inactive_area()) and as the lift of the black leaves them: a LUT that maps black elsewhere does not light
     * them. Without a LUT the shader is the one before. */
    if (!mask->failed && mask->lut) {
        if (bar && !pattern)
            snprintf(body, sizeof body, "vec2 dvbridge_at = DVBRIDGE_LL_AT;\nif(%s) color.rgb = vec3(0.0);", bar);
        else
            body[0] = '\0';
        const struct pl_custom_shader bars = {
            .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR, .body = body,
            .description = "DV Low-Latency bars after the 3D LUT"};
        mask->lut_called =
            dvbridge_lut_chain_shader(p->gpu, p->sh, mask->lut, mask->lut_state) &&
            (!body[0] || pl_shader_custom(p->sh, &bars));
        mask->failed = !mask->lut_called;
    }
    return (struct pl_hook_res){.failed = mask->failed, .output = PL_HOOK_SIG_NONE};
}

static struct pl_hook_res mask_active_area(void *priv, const struct pl_hook_params *p)
{
    struct active_mask *mask = priv;
    if (p->stage == PL_HOOK_NATIVE)
        return skip_inactive_area(mask, p, false);
    mask->called = true;
    if (mask->low_latency)
        return mask_low_latency(mask, p);
    struct pl_shader_var variable = {
        .var = pl_var_vec4("dvbridge_active"), .data = mask->rect, .dynamic = true};
    /* Hades: the picture is stored within [0, 1], the range the transport packs. libplacebo
     * clamped what it wrote into this floating-point texture; from its commit 99e80abd00 on it
     * only clamps fixed-point targets. Nothing changes the picture between this hook and that
     * clamp (one plane, no dithering), so the texture holds the same values with either. */
    /* (Hades: written at the start of the shader where the bars are first: nothing to ask here) */
    struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .body = mask->early_mask
                    ? "color = vec4(clamp(color.rgb, 0.0, 1.0), " PICTURE_ALPHA ");"
                    : "if(gl_FragCoord.x < dvbridge_active.x || gl_FragCoord.x >= dvbridge_active.z || "
                      "gl_FragCoord.y < dvbridge_active.y || gl_FragCoord.y >= dvbridge_active.w) "
                      "color = vec4(0.0, 0.0, 0.0, 1.0);\n"
                      "color = vec4(clamp(color.rgb, 0.0, 1.0), " PICTURE_ALPHA ");",
        .variables = &variable, .num_variables = 1,
        .description = "DV active picture blanking before target overlays"};
    mask->failed = mask->failed || p->stage != PL_HOOK_OUTPUT ||
                   !bars_written_in_this_shader(mask, p) || !pl_shader_custom(p->sh, &shader);
    return (struct pl_hook_res){.failed = mask->failed, .output = PL_HOOK_SIG_NONE};
}

static struct dvbridge_renderer *create_renderer(pl_gpu gpu, pl_log log, bool transport, bool plain);
static void map_to_display(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                           struct pl_color_space *source, struct pl_color_space *target,
                           struct pl_color_map_params *params,
                           const struct dvbridge_level1 *level1);
static void map_hdr10plus(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                          struct pl_color_space *source, struct pl_color_map_params *params,
                          const struct dvbridge_plain_hdr10plus *h, bool low_latency);
static bool ll_curve_usable(struct dvbridge_renderer *r);
static bool ll_curve_retry(struct dvbridge_renderer *r, bool ok);
static void ll_curve_kept(struct dvbridge_renderer *r, bool ok);
static const struct dvbridge_level1 *level1_noted(struct dvbridge_renderer *r,
                                                  const struct dvbridge_hdr10_mapping *m, const void *metadata,
                                                  size_t bytes, struct dvbridge_level1 *level1);
static bool trim_prepare(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                         const void *metadata, size_t bytes, struct trim_pass *t);
static struct pl_hook_res trim_hook_run(void *priv, const struct pl_hook_params *p);
static bool fine_gamut_table(const struct dvbridge_renderer *r, bool ll);
static bool gamut_table_retry(struct dvbridge_renderer *r, bool fine, bool ok);
static bool trim_retry(struct dvbridge_renderer *r, bool ok);
static void trim_kept(struct dvbridge_renderer *r, bool ok);
static bool lut_retry(struct dvbridge_renderer *r, bool ok);
static void reuse_forget(struct dvbridge_renderer *r);
static void lut_kept(struct dvbridge_renderer *r, bool ok);
static void gamut_table_kept(struct dvbridge_renderer *r, bool ok);
static double now_ms(void);
static bool gamut_ahead_start(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m);
static void gamut_ahead_forget(struct dvbridge_renderer *r);
static bool gamut_take(void *priv, uint64_t signature, void *data, size_t bytes);
static void gamut_made_here(void *priv, uint64_t signature, const void *data, size_t bytes,
                            double ms);

struct dvbridge_renderer *dvbridge_renderer_create(pl_gpu gpu, pl_log log)
{
    return create_renderer(gpu, log, true, false);
}

struct dvbridge_renderer *dvbridge_renderer_create_plain(pl_gpu gpu, pl_log log)
{
    return create_renderer(gpu, log, true, true);
}

struct dvbridge_renderer *dvbridge_renderer_create_hdr10(pl_gpu gpu, pl_log log)
{
    return create_renderer(gpu, log, false, false);
}

/* Hades: the picture that the frames with something over them are drawn into, made again where it was let go
 * (dvbridge_render_let_go()); false where the GPU has no memory for it */
static bool rgb_here(struct dvbridge_renderer *r)
{
    if (!r->rgb && r->transport) {
        pl_fmt fmt = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 4, 32, 32, PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
        if (fmt)
            r->rgb = pl_tex_create(r->gpu, pl_tex_params(.w = 3840, .h = 2160, .format = fmt,
                .sampleable = true, .renderable = true, .blit_dst = true, .blit_src = true));
    }
    return r->rgb != NULL;
}

size_t dvbridge_render_let_go(struct dvbridge_renderer *r, bool all)
{
    /* (the frame of now is in it) */
    if (!r || (r->ready && !r->packed))
        return 0;
    size_t bytes = 0;
    pl_tex *const spare[] = {&r->rgb_kept, all ? &r->rgb : NULL};
    for (int i = 0; i < 2; ++i) {
        if (!spare[i] || !*spare[i])
            continue;
        const struct pl_tex_params *p = &(*spare[i])->params;
        bytes += (size_t)p->w * p->h * p->format->texel_size;
        pl_tex_destroy(r->gpu, spare[i]);
    }
    if (bytes) {
        r->rgb_kept_valid = r->rgb_clean = false;
        reuse_forget(r);
    }
    return bytes;
}

static struct dvbridge_renderer *create_renderer(pl_gpu gpu, pl_log log, bool transport, bool plain)
{
    if (!gpu)
        return NULL;
    struct dvbridge_renderer *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->gpu = gpu;
    r->log = log;
    /* Hades: the gamut mapping table that libplacebo needs, taken from the one made ahead */
    r->gamut_source = (struct pl_gamut_table_source){
        .take = gamut_take, .made = gamut_made_here, .priv = r};
    // Query just the operation used here. libplacebo's global subgroup flag
    // requires arithmetic/clustered features that this fragment hook never uses.
    pl_opengl gl = pl_opengl_get(gpu);
    if (gl && pl_opengl_has_ext(gl, "GL_KHR_shader_subgroup")) {
        GLint size=0, stages=0, features=0;
        glGetIntegerv(0x9532, &size);
        glGetIntegerv(0x9533, &stages);
        glGetIntegerv(0x9534, &features);
        r->fragment_quad = size >= 4 && size <= 128 && !(size & (size-1)) &&
                           (stages & GL_FRAGMENT_SHADER_BIT) && (features & 0x81) == 0x81;
    }
    r->renderer = pl_renderer_create(log, gpu);
    r->context = dvbridge_create();
    pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_FLOAT, 4, 32, 32,
                             PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
    r->transport = transport;
    if (!r->renderer || !r->context || !fmt || (transport && !rgb_here(r))) {
        dvbridge_renderer_destroy(r);
        return NULL;
    }
    /* Hades: the packer of the source transport; without it the pictures go out converted. plain: its
     * pass 4 without quad operations (dvbridge_source_packer_create_plain()) */
    if (transport)
        r->source_packer = plain ? dvbridge_source_packer_create_plain() : dvbridge_source_packer_create();
    return r;
}

/* Hades: what libplacebo keeps of the last frames is not flushed here: the bridge keeps nothing in it
 * (no frame mixer, no single frame cached, no peak detection), and the flush also clears the notes of
 * the composer of CCM 001 (libplacebo-9930: why a picture is not composed so, said once), which then
 * came back to the log after every frame that was not presented. A new stream flushes it
 * (dvbridge_renderer_reset()). */
void dvbridge_renderer_recover(struct dvbridge_renderer *r)
{
    if (!r)
        return;
    dvbridge_candidate_destroy(r->pending);
    r->pending = NULL;
    r->ready = false;
    r->packed = false;
    r->hdr10_ready = false;
    r->tunnel_frame = false;
    r->ll_gui = 0;
    r->std_gui = 0;
    /* Hades: nothing of the render before is taken by the next one (render()) */
    r->reuse_kind = REUSE_NONE;
    r->rgb_kept_valid = false;
    r->reused = false;
    if (r->renderer)
        pl_renderer_reset_errors(r->renderer, NULL);
}

void dvbridge_renderer_reset(struct dvbridge_renderer *r)
{
    if (!r)
        return;
    dvbridge_renderer_recover(r);
    /* Hades: (and the copy of a converted picture, made again where a picture is drawn again) */
    pl_tex_destroy(r->gpu, &r->rgb_kept);
    pl_tex_destroy(r->gpu, &r->small);
    r->enlarges = false;
    /* (and nothing that a texture of hdr10 holds is taken in a new stream) */
    r->hdr10_holds[0] = r->hdr10_holds[1] = false;
    if (r->renderer)
        pl_renderer_flush_cache(r->renderer);
    dvbridge_reset(r->context);
    r->noted = r->fresh = 0;
    r->trim_failed = false;
    /* Hades: (a new stream: no HDR10+ metadata until they are given, and the curve is tried again) */
    r->ll_hdr10plus = (struct dvbridge_plain_hdr10plus){0};
    r->ll_curve_failed = false;
    r->from.set = false;
}

void dvbridge_render_set_frame_period(struct dvbridge_renderer *r, double period)
{
    if (r)
        dvbridge_set_frame_period(r->context, period);
}

void dvbridge_render_set_display_management(struct dvbridge_renderer *r, unsigned version)
{
    if (r)
        dvbridge_set_display_management(r->context, version);
}

void dvbridge_render_texture_drawn(struct dvbridge_renderer *r)
{
    if (r) {
        r->rgb_clean = false;
        /* Hades: (and the converted picture in it is no longer the one its render made) */
        r->rgb_drawn = true;
    }
}

bool dvbridge_render_take_notes(struct dvbridge_renderer *r, struct dvbridge_render_notes *notes)
{
    if (!r || !notes || !r->fresh)
        return false;
    *notes = r->notes;
    notes->l5_master = r->fresh & NOTE_L5_MASTER;
    notes->l5_ignored = r->fresh & NOTE_L5_IGNORED;
    notes->l5_none = r->fresh & NOTE_L5_NONE;
    notes->l1_none = r->fresh & NOTE_L1_NONE;
    notes->l1_capped = r->fresh & NOTE_L1_CAPPED;
    notes->clip_used = r->fresh & NOTE_CLIP;
    notes->level_skipped = r->fresh & NOTE_LEVEL_SKIPPED;
    notes->bl_depth = r->fresh & NOTE_BL_DEPTH;
    notes->el_depth = r->fresh & NOTE_EL_DEPTH;
    notes->pairs_missed = r->fresh & NOTE_PAIRS_MISSED;
    notes->cm40_dropped = r->fresh & NOTE_CM40_DROPPED;
    notes->level3_added = r->fresh & NOTE_LEVEL3;
    notes->level3_refused = r->fresh & NOTE_LEVEL3_REFUSED;
    notes->cm40_added = r->fresh & NOTE_CM40_ADDED;
    notes->trim_used = r->fresh & NOTE_TRIM;
    notes->trim_identity = r->fresh & NOTE_TRIM_IDENTITY;
    notes->trim_none = r->fresh & NOTE_TRIM_NONE;
    notes->trim_failed = r->fresh & NOTE_TRIM_FAILED;
    notes->trim_off = r->fresh & NOTE_TRIM_OFF;
    notes->hdr10plus_curve = r->fresh & NOTE_HDR10PLUS_CURVE;
    notes->hdr10plus_statistics = r->fresh & NOTE_HDR10PLUS_STATISTICS;
    notes->hdr10plus_ll_failed = r->fresh & NOTE_HDR10PLUS_LL_FAILED;
    r->fresh = 0;
    return true;
}

const char *dvbridge_render_refused(const struct dvbridge_renderer *r)
{
    return r ? r->refused : NULL;
}

const char *dvbridge_render_not_drawn(const struct dvbridge_renderer *r)
{
    return r ? r->not_drawn : NULL;
}

/* Hades: something new of the stream, for dvbridge_render_take_notes(); once each in a stream */
static bool note(struct dvbridge_renderer *r, unsigned what)
{
    if (r->noted & what)
        return false;
    r->noted |= what;
    r->fresh |= what;
    return true;
}

void dvbridge_renderer_destroy(struct dvbridge_renderer *r)
{
    if (!r)
        return;
    /* Release this request without waiting for the worker. */
    gamut_ahead_forget(r);
    dvbridge_candidate_destroy(r->pending);
    dvbridge_destroy(r->context);
    dvbridge_source_packer_destroy(r->source_packer);
    pl_tex_destroy(r->gpu, &r->planes[0]);
    pl_tex_destroy(r->gpu, &r->planes[1]);
    pl_tex_destroy(r->gpu, &r->hdr10[0]);
    pl_tex_destroy(r->gpu, &r->hdr10[1]);
    pl_tex_destroy(r->gpu, &r->noise);
    pl_tex_destroy(r->gpu, &r->small);
    pl_tex_destroy(r->gpu, &r->rgb);
    pl_tex_destroy(r->gpu, &r->rgb_kept);
    /* (Hades: what the upscaler's shaders drew into, and their dispatch) */
    for (int i = 0; i < UP_TEXTURES; ++i)
        pl_tex_destroy(r->gpu, &r->up_tex[i]);
    pl_dispatch_destroy(&r->up_dispatch);
    free(r->reuse_meta);
    free(r->hdr10_held_meta[0]);
    free(r->hdr10_held_meta[1]);
    dvbridge_lut_chain_state_destroy(r->gpu, &r->lut_state);
    pl_renderer_destroy(&r->renderer);
    for (int i = 0; i < PASS_TIMERS; ++i)
        if (r->timers[i].made)
            glDeleteQueries(TIMER_QUERIES, r->timers[i].q);
    free(r->passtime);
    free(r);
}

/* GL state around a render. libplacebo's raster passes set their own viewport and scissor
 * rectangle (for the output pass, the picture area) and leave them, and turn the scissor test and
 * blending off. Kodi's GUI, drawn and composited after the video, relies on its own viewport,
 * scissor rectangle and scissor test: without them the GUI is not clipped, or is clipped to the
 * picture area of a letterboxed film. The render itself starts without blending, dithering, tests
 * or write masks, and the caller's state is restored after it.
 * Hades: all of the state that dvbridge_gl_state keeps (program, vertex array, buffer,
 * framebuffers, blending, the textures and samplers of the first 16 units, and the above), as for
 * the picture that goes out as HDR10: only part of it was put back. And no sampler object stays
 * bound on those units during the render: libplacebo sets the filtering and wrapping of a texture
 * on the texture itself, and a sampler object that a caller left bound on a unit overrides that
 * (one with its default filtering, which asks for mipmaps, makes the texture incomplete: it reads
 * as black). */
static const GLenum saved_caps[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST,
    GL_DITHER, GL_CULL_FACE, GL_RASTERIZER_DISCARD, GL_SAMPLE_ALPHA_TO_COVERAGE,
    GL_SAMPLE_COVERAGE};
#define SAVED_CAPS (sizeof(saved_caps) / sizeof(*saved_caps))

static void save_gl_state(struct dvbridge_gl_state *s)
{
    dvbridge_gl_state_save(s);
    for (unsigned i = 0; i < SAVED_CAPS; ++i)
        glDisable(saved_caps[i]);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    for (unsigned unit = 0; unit < DVBRIDGE_GL_STATE_UNITS; ++unit)
        glBindSampler(unit, 0);
}

static void restore_gl_state(const struct dvbridge_gl_state *s)
{
    dvbridge_gl_state_restore(s);
}

/* Hades: the place of a picture in the raster, as rgb_clean keeps it */
static bool same_place(const int place[4], struct dvbridge_geometry g)
{
    return place[0] == g.x && place[1] == g.y && place[2] == g.width && place[3] == g.height;
}

/* Hades: the colour mapping of a picture by its metadata (dvbridge_map_color()), with the bit
 * depth of its imported layers checked against the one the metadata gives for them. The reshaping
 * takes its pivots and coefficients in codes of that depth, and libplacebo reads the samples at the
 * depth of the planes: where they differ, the picture would be reconstructed from samples of
 * another scale. A base layer of another depth refuses the frame. An enhancement layer of another
 * depth, whose residual would be added, is left out as one that is missing is: the residual is
 * omitted (and counted), instead of added at the wrong scale. Each is noted once in a stream.
 * *paired: in, the enhancement layer is the picture's own; out, it is used. */
static bool map_layers(struct dvbridge_renderer *r, struct dvbridge_color *mapped,
                       const struct pl_frame *source, const void *metadata, size_t bytes,
                       bool *paired)
{
    if (!dvbridge_map_color(mapped, metadata, bytes, *paired, &r->residual_omitted))
        return false;
    /* (dvbridge_map_color() has checked that the header can be read) */
    const AVDOVIRpuDataHeader *h = av_dovi_get_header((const AVDOVIMetadata *)metadata);
    if (source->repr.bits.color_depth != h->bl_bit_depth) {
        if (note(r, NOTE_BL_DEPTH)) {
            r->notes.bl_bits = source->repr.bits.color_depth;
            r->notes.rpu_bl_bits = h->bl_bit_depth;
        }
        return false;
    }
    const struct pl_frame *el = source->enhancement_layer;
    if (*paired && mapped->dovi.nlq_active && el->repr.bits.color_depth != h->el_bit_depth) {
        if (note(r, NOTE_EL_DEPTH)) {
            r->notes.el_bits = el->repr.bits.color_depth;
            r->notes.rpu_el_bits = h->el_bit_depth;
        }
        *paired = false;
        return dvbridge_map_color(mapped, metadata, bytes, false, &r->residual_omitted);
    }
    return true;
}

/* Hades: the filters of a step-down level (dvbridge_render_set_step()), of both composers: libplacebo
 * takes those of the one that composes the picture (the composer of ETSI GS CCM 001 composes by the
 * reshaping a picture that the clause does not cover).
 * The reshaping: the upscalers of the planes, bilinear, not libplacebo's bicubic (measured, bicubic
 * is further from the faithful picture). The chroma of the base layer is scaled up with
 * plane_upscaler, and the planes of the enhancement layer would take that one too: until their own
 * level comes they get the faithful one of their own (libplacebo-9920).
 * The composer of the clause, which resamples the enhancement layer with the integer filters of
 * annex B.3 and not with those upscalers (libplacebo-9940): level 1, the luma of that layer between
 * columns from two samples; 2, also between rows, and its chroma between columns; 3, also the
 * composed planes scaled up bilinearly, in place of plane_upscaler, which the reshaping's level 1
 * sets and which they would take otherwise. */
static void step_down(struct pl_render_params *params, int level)
{
    if (level < 1)
        return;
    const struct pl_filter_config *faithful =
        params->plane_upscaler ? params->plane_upscaler : params->upscaler;
    params->plane_upscaler = &pl_filter_bilinear;
    params->el_chroma_upscaler = level >= 2 ? &pl_filter_bilinear : faithful;
    params->el_luma_upscaler = level >= 3 ? &pl_filter_bilinear : faithful;
    params->dovi_ccm_el_linear = PL_DOVI_CCM_EL_LUMA_COLUMNS;
    if (level >= 2)
        params->dovi_ccm_el_linear |= PL_DOVI_CCM_EL_LUMA_ROWS | PL_DOVI_CCM_EL_CHROMA_COLUMNS;
    params->dovi_ccm_plane_upscaler = level >= 3 ? &pl_filter_bilinear : faithful;
}

static enum pl_color_transfer base_transfer(const struct dvbridge_renderer *r);

/* Hades: the parameters that every render of a picture here starts from: libplacebo's defaults without
 * what would make a picture depend on the frames before it or add to it (peak detection, dithering, the
 * frame mixer, the cache of a single frame) and without a border (PL_CLEAR_SKIP: each render writes the
 * area around its picture itself, where it has to); the composer of ETSI GS CCM 001 as the renderer
 * has it, with the transfer of the base layer and the MMR table; whether it composed the picture, into
 * *composed; and the filters of the step-down level (step_down()). Each render adds its own. */
static struct pl_render_params base_params(const struct dvbridge_renderer *r, bool *composed, int level)
{
    struct pl_render_params params = pl_render_default_params;
    params.peak_detect_params = NULL;
    params.dither_params = NULL;
    params.frame_mixer = NULL;
    params.skip_caching_single_frame = true;
    params.border = PL_CLEAR_SKIP;
    params.dovi_ccm = !r->legacy_composer;
    params.dovi_ccm_bl_transfer = base_transfer(r);
#ifdef PL_DOVI_CCM_MMR_TABLE
    params.dovi_ccm_mmr_table = r->mmr_table;
#if PL_DOVI_CCM_MMR_TABLE >= 2
    params.dovi_ccm_mmr_ints = r->mmr_integers;
#endif
#endif
    params.dovi_ccm_composed = composed;
    step_down(&params, level);
    return params;
}

/* Hades: the chroma of an enhancement layer on the chroma grid of the base layer. ETSI GS CCM 001
 * composes the two layers sample by sample at the resolution and in the chroma format of the base
 * layer: each plane of the enhancement layer is resampled onto the base layer's plane of the same
 * kind (annex B, the reference: co-sited horizontally, centred vertically, the layer siting that
 * libplacebo gives the luma of a smaller layer), so a chroma sample of the layer adds to the base
 * layer's chroma sample at that place, wherever the base layer's chroma is. The layer's own chroma
 * location does not enter. libplacebo samples the layer's planes from the layer's luma grid
 * (sample_el()), and places them by the offset of each plane: this is the offset of its chroma
 * planes that puts them there. Both layers 4:2:0, the layer 1 or 2 times smaller; anything else is
 * left as it was imported. */
static void align_layer_chroma(const struct pl_frame *image, struct pl_frame *el)
{
    pl_tex bl_ref = image->planes[0].texture, el_ref = el->planes[0].texture;
    const struct pl_plane *bl_chroma = NULL;
    for (int i = 1; i < image->num_planes; ++i) {
        pl_tex t = image->planes[i].texture;
        if (2 * t->params.w == bl_ref->params.w && 2 * t->params.h == bl_ref->params.h)
            bl_chroma = &image->planes[i];
    }
    const float kx = (float) bl_ref->params.w / el_ref->params.w;
    const float ky = (float) bl_ref->params.h / el_ref->params.h;
    if (!bl_chroma || (kx != 1 && kx != 2) || (ky != 1 && ky != 2))
        return;
    /* where sample_el() puts the layer's luma: half a sample of the base layer to the left of a
     * centred one horizontally when the layer is smaller, centred vertically */
    const float layer_x = kx > 1 ? -0.5f : 0.0f;
    for (int i = 1; i < el->num_planes; ++i) {
        struct pl_plane *plane = &el->planes[i];
        pl_tex t = plane->texture;
        if (2 * t->params.w != el_ref->params.w || 2 * t->params.h != el_ref->params.h)
            continue;
        /* chroma sample m of the layer lands on the base layer's chroma sample kx * m
         * horizontally and between ky * q and ky * q + ky - 1 vertically; solved for the offset
         * that sample_el() turns into that place */
        plane->shift_x = (1.0f + bl_chroma->shift_x - kx - layer_x) / kx;
        plane->shift_y = bl_chroma->shift_y / ky;
    }
}

/* Hades: the picture as libplacebo is given it, the same for every render: the source's planes with the
 * colour that the metadata map them to (mapped, which takes the bit depth and alpha of the planes), no ICC
 * profile or LUT of its own, and its enhancement layer, copied into *layer with its chroma on the base layer's
 * chroma grid (align_layer_chroma()) */
static struct pl_frame frame_for_render(const struct pl_frame *source, struct dvbridge_color *mapped,
                                        struct pl_frame *layer)
{
    struct pl_frame image = *source;
    if (source->enhancement_layer) {
        *layer = *source->enhancement_layer;
        align_layer_chroma(source, layer);
        image.enhancement_layer = layer;
    }
    mapped->repr.bits = source->repr.bits;
    mapped->repr.alpha = source->repr.alpha;
    image.repr = mapped->repr;
    image.color = mapped->color;
    image.profile = (struct pl_icc_profile){0};
    image.icc = NULL;
    image.lut = NULL;
    return image;
}

/* Hades: what the reading of the metadata of the candidate noted (dvbridge_render_take_notes()) */
static void note_reading(struct dvbridge_renderer *r)
{
    struct dvbridge_reading reading;
    if (dvbridge_candidate_reading(r->pending, &reading)) {
        bool fresh = false;
        if (reading.l5_master)
            fresh = note(r, NOTE_L5_MASTER) || fresh;
        if (reading.l5_ignored)
            fresh = note(r, NOTE_L5_IGNORED) || fresh;
        if (reading.l5_none)
            fresh = note(r, NOTE_L5_NONE) || fresh;
        if (reading.l1_none)
            fresh = note(r, NOTE_L1_NONE) || fresh;
        if (reading.l1_capped[0])
            fresh = note(r, NOTE_L1_CAPPED) || fresh;
        if (reading.skipped)
            fresh = note(r, NOTE_LEVEL_SKIPPED) || fresh;
        if (reading.cm40_dropped)
            fresh = note(r, NOTE_CM40_DROPPED) || fresh;
        if (reading.cm40_added)
            fresh = note(r, NOTE_CM40_ADDED) || fresh;
        if (fresh)
            r->notes.reading = reading;
    }
}

/* Hades: the shift of the chroma planes of a picture (libplacebo's, in luma samples) */
static bool chroma_shift(const struct pl_frame *f, float *sx, float *sy)
{
    for (int p = 0; p < f->num_planes; ++p)
        for (int c = 0; c < f->planes[p].components; ++c)
            if (f->planes[p].component_mapping[c] == PL_CHANNEL_CB) {
                *sx = f->planes[p].shift_x;
                *sy = f->planes[p].shift_y;
                return true;
            }
    return false;
}

/* Hades: the transfer of the base layer for libplacebo (pl_render_params.dovi_ccm_bl_transfer) */
static enum pl_color_transfer base_transfer(const struct dvbridge_renderer *r)
{
    return r->base_transfer == DVBRIDGE_BASE_SDR   ? PL_COLOR_TRC_BT_1886
           : r->base_transfer == DVBRIDGE_BASE_HLG ? PL_COLOR_TRC_HLG
                                                   : PL_COLOR_TRC_UNKNOWN;
}

/* Hades (3.0): whether every pixel of the place of a picture is one of its samples: the whole of it at its own size, or a
 * part of it sample by sample (a film moved into the shape of the user's screen, whose bars fall outside the raster), its
 * even columns on even ones (the chroma of 4:2:2; a whole one that is not is refused as before, picture_fits() of
 * dvbridge_source.c). Where the first sample of the picture falls then into at, off the raster where that part does not
 * begin with it; the place itself otherwise */
static bool own_size(struct dvbridge_geometry g, int at[2])
{
    float v[4];
    dvbridge_geometry_view(&g, v);
    at[0] = g.x;
    at[1] = g.y;
    for (int i = 0; i < 4; ++i)
        if (!(v[i] >= 0.0f && v[i] <= 4096.0f) || v[i] != rintf(v[i]))
            return false;
    if (v[2] - v[0] != (float)g.width || v[3] - v[1] != (float)g.height ||
        (((g.x - (int)v[0]) & 1) && !dvbridge_geometry_whole(&g)))
        return false;
    at[0] -= (int)v[0];
    at[1] -= (int)v[1];
    return true;
}

/* Hades: a picture drawn at another size than its own */
static bool scaled(struct dvbridge_geometry g)
{
    int at[2];
    return !own_size(g, at);
}

/* Hades: the view of a geometry for the packer: NULL for the whole picture */
static const float *view_of(const struct dvbridge_geometry *g, float v[4])
{
    dvbridge_geometry_view(g, v);
    return dvbridge_geometry_whole(g) ? NULL : v;
}

/* Hades (3.0): the raster of the output (dvbridge_render_set_raster()) */
static int raster_w(const struct dvbridge_renderer *r) { return r->raster_1080 ? 1920 : 3840; }
static int raster_h(const struct dvbridge_renderer *r) { return r->raster_1080 ? 1080 : 2160; }

/* Hades: whether a picture goes out in the source transport: it is asked for, the composer of
 * CCM 001 composes the picture (libplacebo may still decline it, see render()), the picture is
 * drawn at its own size or scaled up (Hades: in the composer's representation,
 * dvbridge_source_scale()), and dvbridge_source_setup() covers its metadata. Sets source_why where it
 * is asked for and is not. */
static bool source_possible(struct dvbridge_renderer *r, const struct pl_frame *source,
                            const void *metadata, size_t bytes, struct dvbridge_geometry g)
{
    r->source_why = NULL;
    if (!r->source_wanted)
        return false;
    float sx = 0.0f, sy = 0.0f, v[4];
    if (r->raster_1080)
        r->source_why = "the output is 1920x1080, which takes the converted transport alone";
    /* Hades: the composer of the source transport takes its picture to be in ST 2084 */
    else if (r->base_transfer == DVBRIDGE_BASE_HLG_TO_PQ)
        r->source_why = "the base layer is HLG, drawn converted to ST 2084 (HLG sent as Dolby Vision)";
    else if (!r->source_packer)
        r->source_why = "the packer of the transport could not be made on this GPU";
    else if (r->legacy_composer)
        r->source_why = "the composer of ETSI GS CCM 001 is turned off";
    else if (scaled(g) && !dvbridge_source_can_scale(r->source_packer))
        r->source_why = "the passes that scale a picture could not be made on this GPU";
    else if (scaled(g) && !dvbridge_source_scale_covers(g.source_width, g.source_height,
                                                         view_of(&g, v), g.width, g.height,
                                                         &r->source_why))
        ; /* (source_why says why) */
    else if (!chroma_shift(source, &sx, &sy))
        r->source_why = "the picture has no chroma plane";
    else {
        const bool ok =
            dvbridge_source_setup(&r->source_params, metadata, bytes, sx, sy, &r->source_why);
        /* Hades: a scaled picture costs more in the source transport than converted, as earlier
         * builds sent it: that is its step down, from level 1 on */
        r->scaled_source = ok && scaled(g);
        if (r->scaled_source && r->step >= 1) {
            r->source_why = "a picture scaled to the screen goes out converted at fidelity step-down "
                            "levels 1 to 3";
            return false;
        }
        return ok;
    }
    return false;
}

/* Hades: a frame with GUI elements over a picture that the source transport carries in YCbCr
 * (affine decoding: profiles 7 and 8, and HDR10 and HDR10+ sent as Dolby Vision), at its own size,
 * without the residual of an enhancement layer drawn and not in the IPT tunnel, goes out converted
 * at level 1 of the conversion under the GUI (dvbridge_render_gui_level()). Those frames cost more
 * in the source transport than converted: the picture that the GUI is drawn over (pass 3), the
 * composite into it and the conversion back of what is drawn over (pass 4), where the converted
 * transport packs the picture that the GUI is composited into anyway. Measured on Mesa's software
 * OpenGL ES (llvmpipe; zink on lavapipe) at 3840x2160 with Kodi's composite under its scissor: a
 * single layer with a band of GUI over 14 % of the raster 91.0 ms a frame in the source transport,
 * 72.9 converted (zink 107.7 and 88.5), with a panel over half of it 124.6 and 82.5 (147.5 and
 * 98.4); without GUI elements 53.5 in the source transport and 69.2 converted, which is why only
 * the frames with GUI elements go so. Hades: with the decoder's planes taken as the composer's
 * (identity_planes()) those HDR10+ frames cost less in the source transport: the band 71.9 ms
 * against 73.4 converted (nothing saved, and the caller's measured level leaves it: CDVGuiLevel's
 * NO_GAIN), the panel 105.1 against 83.1, without GUI elements 35.1; a profile 7 picture drawn
 * without its layer (its mapping is not the identity) 83.0 against 68.3 with the band. What it changes, on ten pictures of an HDR10+ stream against
 * the decoded picture: the luma of 99.95 % of the pixels the same, 0.045 % one code of 4095 apart,
 * 0.0015 % more (36 at most, colours that BT.2020 RGB clamps), and the chroma of the rows it is
 * sited on the same but in 49 of 41 million samples (3 codes at most); the rows between them
 * interpolated by libplacebo's upscaler instead of DVBRIDGE_SOURCE_LANCZOS. Level 0, the default,
 * and frames drawn directly (no GUI elements) are as before. A picture with the residual of an
 * enhancement layer steps the frames with GUI elements down the levels of its ladder instead
 * (dvbridge_render_step_levels()), and a picture of profile 5 has the levels of its conversion
 * (dvbridge_source_gui_level()). */
static bool gui_converts(struct dvbridge_renderer *r, bool packed)
{
    r->gui_convertible = r->source_packer && !r->scaled_source && r->source_params.affine &&
                         !r->residual_drawn && !r->ipt_wanted;
    r->gui_converted = r->gui_convertible && !packed && r->gui_level >= 1;
    if (r->gui_converted)
        r->source_why = "a frame with GUI elements over a picture without an enhancement residual "
                        "goes out converted at level 1 of the conversion under the GUI (those frames "
                        "did not keep up)";
    return r->gui_converted;
}

/* Hades: our textures for the composed planes, of the sizes of the picture's planes and in the
 * formats that libplacebo's composer picks (pl_render_params.dovi_ccm_planes). Hades: or, where
 * the GPU renders to them, in 16-bit normalized ones (R16, RG16: EXT_texture_norm16 on OpenGL ES),
 * which the source transport may take (it only composes, dovi_ccm_only): the composer's 12-bit
 * codes are stored in them within 1/16 of a code, and every reader of the packer takes a code as
 * floor(value * 4096 + 0.5): the same codes from half the bytes (for a 4K picture 24.9 MB
 * written, and read by the packer, where it was 49.8: 33.2 of luma and 16.6 of chroma in 32-bit
 * floats). */
static bool source_planes(struct dvbridge_renderer *r, const struct pl_frame *source)
{
    pl_tex luma = NULL;
    for (int p = 0; p < source->num_planes && !luma; ++p)
        for (int c = 0; c < source->planes[p].components; ++c)
            if (source->planes[p].component_mapping[c] == PL_CHANNEL_Y)
                luma = source->planes[p].texture;
    pl_fmt f1 = NULL, f2 = NULL;
#ifdef PL_DOVI_CCM_PLANES_UNORM16
    f1 = pl_find_fmt(r->gpu, PL_FMT_UNORM, 1, 16, 16,
                     PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
    f2 = pl_find_fmt(r->gpu, PL_FMT_UNORM, 2, 16, 16,
                     PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
    if (!f1 || !f2 || f1->component_depth[0] != 16 || f2->component_depth[0] != 16 ||
        f2->component_depth[1] != 16)
        f1 = f2 = NULL;
#endif
    if (!f1) {
        f1 = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 1, 32, 32,
                         PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
        f2 = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 2, 32, 32, PL_FMT_CAP_SAMPLEABLE |
                         PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_LINEAR);
        if (!f2)
            f2 = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 2, 32, 32,
                             PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
    }
    if (!luma || !f1 || !f2 ||
        !pl_tex_recreate(r->gpu, &r->planes[0], pl_tex_params(.w = luma->params.w,
            .h = luma->params.h, .format = f1, .sampleable = true, .renderable = true)) ||
        !pl_tex_recreate(r->gpu, &r->planes[1], pl_tex_params(.w = (luma->params.w + 1) / 2,
            .h = (luma->params.h + 1) / 2, .format = f2, .sampleable = true, .renderable = true))) {
        r->source_why = "no textures for the composed planes";
        return false;
    }
    return true;
}

/* Hades: whether a pass of libplacebo mapped the picture by the tone curve of HDR10+: one of its steps is the tone
 * mapping by pl_tone_map_st2094_40 ("st2094-40 tone map (in -> out)"), which pl_shader_color_map_ex() describes only
 * where it maps (not where pl_tone_map_params_noop() finds nothing to map: the source's brightest within the
 * display's peak and the same black). It is libplacebo's own decision, read as it made it, not one made again here
 * from its rules. */
static bool curve_step(pl_shader_info shader)
{
    static const char what[] = " tone map";
    const char *name = pl_tone_map_st2094_40.name;
    const size_t n = strlen(name);
    for (int i = 0; shader && i < shader->num_steps; ++i) {
        const char *step = shader->steps[i];
        if (step && !strncmp(step, name, n) && !strncmp(step + n, what, sizeof(what) - 1))
            return true;
    }
    return false;
}

/* Hades: libplacebo's times of a pass, after each of its runs (pl_render_params.info_callback); and, where the render
 * gives it an HDR10+ tone curve, whether the pass mapped by it (curve_step()) */
static void pass_info(void *priv, const struct pl_render_info *info)
{
    struct dvbridge_renderer *r = priv;
    const struct pl_dispatch_info *d = info ? info->pass : NULL;
    if (r->passtime && d)
        dvbridge_passtime_ring(r->passtime, d->signature, d->shader ? d->shader->description : NULL,
                               d->samples, d->num_samples, d->num_total);
    if (r->curve_given && d && !r->curve_mapped)
        r->curve_mapped = curve_step(d->shader);
}

/* Hades: the passes of a render timed, while the passes are; and read for the HDR10+ tone curve, where the render
 * gives libplacebo one (pass_info()). Nothing set otherwise. Called just before each pl_render_image(). */
static void time_render(struct dvbridge_renderer *r, struct pl_render_params *params)
{
    r->curve_mapped = false;
    if (r->passtime || r->curve_given) {
        params->info_callback = pass_info;
        params->info_priv = r;
    }
}

/* Hades: a render whose picture is drawn on by libplacebo (converted, Low-Latency, HDR10, SDR) with the luma of the
 * composer of CCM 001 made in the shader that reads it (pl_render_params.dovi_ccm_luma_in_reader, libplacebo-9989):
 * the pass that wrote it, over the whole picture into 32-bit floats, and its texture are not made; the same values,
 * so the same picture. Where a render with it fails on this GPU and one without it draws, it is not asked for again
 * (luma_apart). */
static bool render_image(struct dvbridge_renderer *r, const struct pl_frame *image, const struct pl_frame *target,
                         struct pl_render_params *params)
{
#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
    params->dovi_ccm_luma_in_reader = !r->luma_apart && params->dovi_ccm;
#endif
    time_render(r, params);
    if (pl_render_image(r->renderer, image, target, params))
        return true;
#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
    if (!params->dovi_ccm_luma_in_reader)
        return false;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    params->dovi_ccm_luma_in_reader = false;
    time_render(r, params);
    r->luma_apart = pl_render_image(r->renderer, image, target, params);
    return r->luma_apart;
#else
    return false;
#endif
}

/* Hades: a pass of the bridge's own begins and ends: its time is read on a later frame, never waited
 * for. A query whose time has not come back by the time its place is needed again is dropped. */
static void timer_begin(struct dvbridge_renderer *r, int which)
{
    struct pass_timer *t = &r->timers[which];
    if (!r->passtime || !r->gl_timers || !r->passtime_now || t->open)
        return;
    if (!t->made) {
        glGenQueries(TIMER_QUERIES, t->q);
        t->made = true;
    }
    if (t->begun - t->read >= TIMER_QUERIES)
        t->read++;
    glBeginQuery(GL_TIME_ELAPSED_EXT, t->q[t->begun % TIMER_QUERIES]);
    t->open = true;
}

static void timer_end(struct dvbridge_renderer *r, int which)
{
    struct pass_timer *t = &r->timers[which];
    if (!t->open)
        return;
    glEndQuery(GL_TIME_ELAPSED_EXT);
    t->open = false;
    t->begun++;
    /* (the query just ended is left for the next time: its result cannot have come back yet, and
     * asking for it costs time for nothing) */
    while (t->read + 1 < t->begun) {
        const GLuint q = t->q[t->read % TIMER_QUERIES];
        GLuint available = 0, ns = 0;
        glGetQueryObjectuiv(q, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            break;
        glGetQueryObjectuiv(q, GL_QUERY_RESULT, &ns);
        t->read++;
        if (r->passtime)
            dvbridge_passtime_add(r->passtime, 0x4456425000000000ULL | (unsigned)which, TIMER_NAMES[which],
                                  ns);
    }
}

/* Hades: the parameters of the transport of the last picture of the source transport: those of the
 * IPT tunnel, or the composer's */
static const struct dvbridge_source_params *transport_params(const struct dvbridge_renderer *r)
{
    return r->ipt ? &r->ipt_params : &r->source_params;
}

/* Hades: the transport of the composed planes (and of the picture drawn over, layer) into a framebuffer */
/* Hades: more brightness (dvbridge_render_set_brighter()): the curve of the frame prepared (dvbridge_brighter_curve(),
 * 12-bit PQ) as luma codes of a transport whose code of black is black and that has scale codes from black to PQ 1
 * (dvbridge_brighter_code_of()); 0 0 0, none, where the frame is not taken up, and in Low-Latency, whose picture is
 * mapped to the display */
static void brighter_codes(const struct dvbridge_renderer *r, unsigned black, double scale, unsigned codes[3])
{
    unsigned pq[3];
    codes[0] = codes[1] = codes[2] = 0u;
    if (r->low_latency || !dvbridge_brighter_curve(r->pending, pq))
        return;
    for (int i = 0; i < 3; ++i)
        codes[i] = dvbridge_brighter_code_of(pq[i], black, scale);
}

static bool source_pack(struct dvbridge_renderer *r, unsigned layer, unsigned framebuffer, bool flip)
{
    unsigned count = 0, margins[4];
    const uint32_t *packets = dvbridge_packets(r->pending, &count);
    if (!packets || !dvbridge_active_area(r->pending, margins))
        return false;
    /* (Hades: the luma of the picture at the size it is packed at, render_source()) */
    const unsigned luma = r->pack_luma;
    if (luma)
        timer_begin(r, TIMER_PACK_SOURCE);
    /* Hades: the black lifted (dvbridge_render_set_black_lift()), in standard output only */
    dvbridge_source_black_lift(r->source_packer, r->low_latency ? 0u : r->black_lift);
    /* Hades: more brightness (dvbridge_render_set_brighter()), as codes of the representation it is packed in */
    {
        const struct dvbridge_source_params *tp = transport_params(r);
        unsigned bright[3] = {0u, 0u, 0u};
        if (tp && tp->ycc_forward[0] > 0.0f) {
            const unsigned black = tp->black[0] > 0 ? (unsigned)tp->black[0] : 0u;
            brighter_codes(r, black, 4096.0 / (double)tp->ycc_forward[0], bright);
        }
        dvbridge_source_brighter(r->source_packer, bright);
    }
    /* Hades: (or made by that pass: render_source()) */
    const bool packed =
        luma && (r->own_luma ? !layer && dvbridge_source_pack_own(
                                             r->source_packer, transport_params(r),
                                             r->own_luma == LUMA_CODES ? &r->own_codes : NULL, r->pack_w, r->pack_h,
                                             r->pack_x, r->pack_y, margins, framebuffer, packets, count, flip)
                             : dvbridge_source_pack(r->source_packer, transport_params(r), luma,
                                                    r->pack_w, r->pack_h, r->pack_x,
                                                    r->pack_y, layer, margins, framebuffer,
                                                    packets, count, flip));
    timer_end(r, TIMER_PACK_SOURCE);
    /* Hades: the pixels drawn over a profile 5 picture converted by the transport itself */
    if (packed && dvbridge_source_pairs_missed(r->source_packer))
        note(r, NOTE_PAIRS_MISSED);
    /* Hades: the level pass 8 drew this frame at (dvbridge_render_gui_drawn()) */
    r->gui_drawn = packed ? dvbridge_source_gui_drawn(r->source_packer) : 0;
    return packed;
}

/* Hades: whether the composer's planes of a picture are its base layer's own codes, times 4: its RPU
 * maps each component of a 10-bit base layer to the 12 bits of the composer with the identity (one
 * piece over 0 to 1023, a polynomial of order 1 with no offset and a slope of 1, coefficients in
 * integers), reconstructs no residual and has no enhancement layer with it: HDR10 and HDR10+ sent
 * as Dolby Vision (dvbridge_profile81_metadata()) and profile 8.1 streams made from HDR10 as
 * dovi_tool makes them. Clause 5.4 of ETSI GS CCM 001 then composes s / 2^10 to the same value at
 * 12 bits, which the composer writes and the packer reads back as 4 s (the host test of HDR10+ sent
 * as Dolby Vision compares the transport with the decoded picture sample for sample). The planes
 * are those of the decoder, P010 (the 10 bits at the top of 16-bit unsigned normalized textures):
 * every reader of the packer takes a code as floor(value * 4096 + 0.5), and (s << 6) / 65535 * 4096
 * is 4 s + 4 s / 65535, less than 1/16 of a code above it, for every s up to 1023: the same codes.
 * Then the composer's pass, which reads the planes and writes ours of the same size (24.9 MB at
 * 3840x2160), is not made. Not for the reference of a check of the bytes (all_rows), which composes
 * as before, so that the check compares the two; not for a scaled picture, the IPT tunnel, a base
 * layer that is not PQ, or planes of another layout. Turned off by
 * dvbridge_render_allow_identity_planes(). */
static bool identity_planes(const struct dvbridge_renderer *r, const struct pl_frame *source,
                            const void *metadata, size_t bytes, struct dvbridge_geometry g)
{
    if (r->identity_off || r->all_rows || r->ipt_wanted || scaled(g) || source->enhancement_layer ||
        r->residual_drawn || r->base_transfer != DVBRIDGE_BASE_PQ || !metadata ||
        bytes < sizeof(AVDOVIMetadata))
        return false;
    if (source->num_planes != 2 || source->repr.bits.sample_depth != 16 ||
        source->repr.bits.color_depth != 10 || source->repr.bits.bit_shift != 6)
        return false;
    for (int p = 0; p < 2; ++p) {
        const struct pl_plane *plane = &source->planes[p];
        const pl_tex t = plane->texture;
        const int w = p ? (g.source_width + 1) / 2 : g.source_width;
        const int h = p ? (g.source_height + 1) / 2 : g.source_height;
        if (!t || !t->params.format || t->params.format->type != PL_FMT_UNORM ||
            t->params.format->num_components != p + 1 || t->params.format->component_depth[0] != 16 ||
            plane->components != p + 1 || plane->component_mapping[0] != (p ? 1 : 0) ||
            (p && plane->component_mapping[1] != 2) || t->params.w != w || t->params.h != h)
            return false;
    }
    const AVDOVIMetadata *m = metadata;
    const AVDOVIRpuDataHeader *head = av_dovi_get_header(m);
    const AVDOVIDataMapping *map = av_dovi_get_mapping(m);
    if (head->coef_data_type != 0 || head->coef_log2_denom > 30 || head->bl_bit_depth != 10 ||
        head->vdr_bit_depth != 12 || map->mapping_color_space != 0 ||
        map->mapping_chroma_format_idc != 0 ||
        (map->nlq_method_idc != AV_DOVI_NLQ_NONE && !head->disable_residual_flag))
        return false;
    for (int c = 0; c < 3; ++c) {
        const AVDOVIReshapingCurve *curve = &map->curves[c];
        if (curve->num_pivots != 2 || curve->pivots[0] != 0 || curve->pivots[1] != 1023 ||
            curve->mapping_idc[0] != AV_DOVI_MAPPING_POLYNOMIAL || curve->poly_order[0] != 1 ||
            curve->poly_coef[0][0] != 0 || curve->poly_coef[0][1] != (1 << head->coef_log2_denom))
            return false;
    }
    return true;
}

/* Hades: the key of a render of render() (struct reuse_key), but its margins, which render() takes
 * from the metadata it prepares. false where a texture of the picture is not a GL one: then nothing
 * of the render before is taken. */
static bool reuse_key_of(const struct dvbridge_renderer *r, const struct pl_frame *source,
                         size_t bytes, double pts, double el_pts, struct dvbridge_geometry geometry,
                         pl_tex packed, bool flip, bool early, struct reuse_key *k)
{
    memset(k, 0, sizeof(*k));
    const struct pl_frame *frames[2] = {source, source->enhancement_layer};
    for (int f = 0; f < 2; ++f) {
        const struct pl_frame *fr = frames[f];
        if (!fr)
            continue;
        if (f) {
            k->el_planes = fr->num_planes;
            k->el_bits = fr->repr.bits;
        } else {
            k->planes = fr->num_planes;
            k->bits = fr->repr.bits;
        }
        for (int p = 0; p < fr->num_planes && p < 4; ++p) {
            const struct pl_plane *plane = &fr->planes[p];
            const int i = 4 * f + p;
            k->textures[i] = pl_opengl_unwrap(r->gpu, plane->texture, NULL, NULL, NULL);
            if (!k->textures[i])
                return false;
            k->shifts[2 * i] = plane->shift_x;
            k->shifts[2 * i + 1] = plane->shift_y;
            k->comps[i] = plane->components;
            for (int c = 0; c < 4; ++c)
                k->mapping[i][c] = plane->component_mapping[c];
        }
    }
    k->pts = pts;
    k->el_known = isfinite(el_pts);
    k->el_pts = k->el_known ? el_pts : 0.0;
    k->geometry = geometry;
    k->bytes = bytes;
    k->target = (uintptr_t)packed;
    k->flip = flip;
    k->early = early;
    k->step = r->step;
    k->black_lift = r->black_lift;
    k->brighter = r->brighter;
    k->brighter_start = r->brighter_start;
    k->brighter_held = r->brighter_held;
    k->display_peak = r->display_peak;
    k->chroma_edges = r->chroma_edges;
    k->smaller = r->smaller;
    k->base_transfer = r->base_transfer;
    k->gui_level = r->gui_level;
    k->gamut_asked = r->gamut_asked;
    k->legacy = r->legacy_composer;
    k->mmr = r->mmr_table;
    k->identity_off = r->identity_off;
    k->all_rows = r->all_rows;
    k->ipt_wanted = r->ipt_wanted;
    k->source_wanted = r->source_wanted;
    k->compute = dvbridge_source_compute_rows_usable(r->source_packer);
    k->ipt_compute = dvbridge_source_ipt_compute_usable(r->source_packer);
    k->serializer = r->serializer != NULL;
    k->tunnel = r->tunnel;
    k->low_latency = r->low_latency;
    k->ll_pattern = r->ll_pattern;
    k->ll_curve_failed = r->ll_curve_failed;
    k->trim_failed = r->trim_failed;
    k->lut_failed = r->lut_failed;
    k->lut_half = !dvbridge_lut_chain_empty(&r->lut) && r->lut_half;
    k->gamut_fine_failed = r->gamut_fine_failed;
    k->lut = (uintptr_t)r->lut.part[DVBRIDGE_LUT_PART_FILE];
    k->lut_signature = dvbridge_lut_chain_signature(&r->lut);
    k->ll_mapping = r->ll_mapping;
    k->ll_hdr10plus = r->ll_hdr10plus;
    /* Hades: and the upscaler that draws a picture of Dolby Vision (none where it failed) */
    k->upscaler = r->upscale_failed || r->upscale_uncomposed ? 0 : (uintptr_t)r->upscaler;
    return true;
}

/* Hades: what the render before left (left, REUSE_*) is of the picture that this render draws, the
 * same way: the same key (its margins filled in) and the same bytes of metadata */
static bool reuse_same(const struct dvbridge_renderer *r, int left, int kind,
                       const struct reuse_key *key, const void *metadata, size_t bytes)
{
    return left == kind && key && r->reuse_meta && r->reuse_meta_size == bytes && metadata &&
           !memcmp(key, &r->reuse_key, sizeof(*key)) && !memcmp(metadata, r->reuse_meta, bytes);
}

/* Hades: this render left kind (REUSE_*) for the next one, from key and the metadata (nothing where
 * they cannot be kept) */
static void reuse_leave(struct dvbridge_renderer *r, int kind, const struct reuse_key *key,
                        const void *metadata, size_t bytes)
{
    r->reuse_kind = REUSE_NONE;
    if (!key || !metadata || !bytes)
        return;
    if (r->reuse_meta_size != bytes) {
        void *m = realloc(r->reuse_meta, bytes);
        if (!m)
            return;
        r->reuse_meta = m;
        r->reuse_meta_size = bytes;
    }
    memcpy(r->reuse_meta, metadata, bytes);
    r->reuse_key = *key;
    r->reuse_kind = kind;
}

/* Hades: nothing of the last render is taken by the next one (another kind of render drew into what
 * it left) */
static void reuse_forget(struct dvbridge_renderer *r)
{
    r->reuse_kind = REUSE_NONE;
    r->rgb_kept_valid = false;
    r->reused = false;
}

/* Hades: the upscaler of a picture of Dolby Vision that goes out natively (dvbridge_render_set_upscaler()): one
 * that, measured, takes its pictures no further from the original than the bridge's own scaling
 * (dvbridge_upscale_for_dolby_vision()), not after its shaders failed on this GPU or read a luma that was not
 * composed, and never for HLG sent as Dolby Vision (a single layer that nothing composes) */
static bool dv_upscaler_on(const struct dvbridge_renderer *r)
{
    const struct dvbridge_upscaler *up = r->upscaler;
    return up && up->method != DVBRIDGE_UPSCALE_OFF && up->num_hooks > 0 && !r->upscale_failed &&
           !r->upscale_uncomposed && dvbridge_upscale_for_dolby_vision(up->method) &&
           r->base_transfer != DVBRIDGE_BASE_HLG_TO_PQ;
}

/* Hades: a texture for the upscaler's shaders in the source transport (pl_hook_params.get_tex): RGBA of 32-bit
 * floats, as libplacebo's renderer gives its hooks where its passes are of 32 bits (render(): min_fbo_precision),
 * each request one of its own until the next picture, made again only where its size changes */
static pl_tex up_get_tex(void *priv, int width, int height)
{
    struct dvbridge_renderer *r = priv;
    if (!r->up_fmt || width < 1 || height < 1 || width > 16384 || height > 16384 || r->up_used >= UP_TEXTURES)
        return NULL;
    pl_tex *t = &r->up_tex[r->up_used];
    if (!pl_tex_recreate(r->gpu, t,
                         pl_tex_params(.w = width, .h = height, .format = r->up_fmt, .sampleable = true,
                                       .renderable = true,
                                       .storable = (r->up_fmt->caps & PL_FMT_CAP_STORABLE) != 0)))
        return NULL;
    r->up_used++;
    return *t;
}

/* Hades: the upscaler's shaders on the composed luma of a picture of the source transport that is scaled, as
 * libplacebo's renderer runs them on a plane (PL_HOOK_LUMA_INPUT: the texture of the plane, the part of it that is
 * drawn, the place it is drawn at; each shader takes what the one before drew), with a dispatch of the bridge's
 * own: in the composer's representation, before anything else. view: the part of the picture shown (NULL: all of
 * it, as view_of() gives it for the packer). *drawn: the luma they drew and the part of it that
 * is the picture, for dvbridge_source_scale_from(); *ran false: none drew (their conditions: the picture is not
 * drawn large enough for them), and the picture is scaled as before. False: one failed, a shader hooks another
 * stage, or what they drew is not a luma that the packer takes. */
static bool source_upscale(struct dvbridge_renderer *r, pl_tex luma, const struct pl_frame *image,
                           const struct dvbridge_geometry *g, const float view[4],
                           struct dvbridge_source_luma *drawn, bool *ran)
{
    *ran = false;
    const struct dvbridge_upscaler *up = r->upscaler;
    if (!dv_upscaler_on(r) || !luma || !luma->params.format)
        return true;
    float whole[4];
    if (!view) {
        dvbridge_geometry_view(g, whole);
        view = whole;
    }
    for (int i = 0; i < up->num_hooks; ++i)
        if (!up->hooks[i] || up->hooks[i]->stages != PL_HOOK_LUMA_INPUT || up->hooks[i]->input != PL_HOOK_SIG_TEX)
            return false;
    if (!r->up_fmt) {
        r->up_fmt = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 4, 32, 32,
                                PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_LINEAR);
        if (!r->up_fmt)
            r->up_fmt = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 4, 32, 32,
                                    PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
        if (!r->up_fmt)
            return false;
    }
    if (!r->up_dispatch && !(r->up_dispatch = pl_dispatch_create(r->log, r->gpu)))
        return false;
    pl_dispatch_reset_frame(r->up_dispatch);
    r->up_used = 0;
    for (int i = 0; i < up->num_hooks; ++i)
        if (up->hooks[i]->reset)
            up->hooks[i]->reset(up->hooks[i]->priv);
    /* (the composed luma as it is held: code / 2^bits, read as it is, HOOKED_mul 1) */
    const int depth = luma->params.format->component_depth[0];
    struct pl_color_repr repr = image->repr;
    repr.bits = (struct pl_bit_encoding){.sample_depth = depth, .color_depth = depth};
    struct pl_color_space color = image->color;
    pl_tex tex = luma;
    pl_rect2df rect = {view[0], view[1], view[2], view[3]};
    int comps = 1;
    for (int i = 0; i < up->num_hooks; ++i) {
        const struct pl_hook *h = up->hooks[i];
        const struct pl_hook_params params = {
            .gpu = r->gpu,
            .dispatch = r->up_dispatch,
            .get_tex = up_get_tex,
            .priv = r,
            .stage = PL_HOOK_LUMA_INPUT,
            .tex = tex,
            .rect = rect,
            .repr = repr,
            .color = color,
            .components = comps,
            .orig_repr = &image->repr,
            .orig_color = &image->color,
            .src_rect = {view[0], view[1], view[2], view[3]},
            .dst_rect = {g->x, g->y, g->x + g->width, g->y + g->height},
        };
        const struct pl_hook_res res = h->hook(h->priv, &params);
        if (res.failed)
            return false;
        if (res.output == PL_HOOK_SIG_NONE)
            continue;
        if (res.output != PL_HOOK_SIG_TEX || !res.tex)
            return false;
        tex = res.tex;
        rect = res.rect;
        repr = res.repr;
        color = res.color;
        comps = res.components;
        *ran = true;
    }
    if (!*ran)
        return true;
    drawn->texture = pl_opengl_unwrap(r->gpu, tex, NULL, NULL, NULL);
    drawn->width = tex->params.w;
    drawn->height = tex->params.h;
    drawn->rect[0] = rect.x0;
    drawn->rect[1] = rect.y0;
    drawn->rect[2] = rect.x1;
    drawn->rect[3] = rect.y1;
    return drawn->texture && dvbridge_source_drawn_luma_fits(drawn, g->width, g->height);
}

/* Hades: how the luma of a picture packed directly is made (the direct way draws nothing over it, and nothing reads
 * it after): by the pass that packs it, from the composer's codes, or for a picture that is scaled from its columns
 * (dvbridge_source_pack_own()); drawn in a pass of its own where that pass cannot make it (planes that are not one
 * component of 16 bits; an enhancement layer that is not half the size; the IPT tunnel, whose pass 9 reads it), for
 * the reference of a check of the bytes (all_rows), which compares the two, and where nothing is drawn for it anyway
 * (the decoder's planes taken as the composer's). */
static int own_luma(const struct dvbridge_renderer *r, const struct pl_frame *source, struct dvbridge_geometry g)
{
    if (r->all_rows || r->ipt || r->identity_taken || !dvbridge_source_can_own_luma(r->source_packer))
        return LUMA_DRAWN;
    if (scaled(g))
        return LUMA_ROWS;
#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
    const pl_tex y = source->planes[0].texture;
    const struct pl_frame *el = r->residual_drawn ? source->enhancement_layer : NULL;
    const pl_tex e = el ? el->planes[0].texture : NULL;
    if (y->params.format->num_components != 1 || source->planes[0].component_mapping[0] != PL_CHANNEL_Y ||
        (el && 2 * e->params.w != y->params.w))
        return LUMA_DRAWN;
    return LUMA_CODES;
#else
    (void)source;
    return LUMA_DRAWN;
#endif
}

#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
/* ... from what libplacebo's composer says it makes it from; false where it drew it */
static bool own_codes_of(struct dvbridge_renderer *r, const struct pl_dovi_ccm_luma *from)
{
    /* (the enhancement layer as the composer holds it, four samples to a texel; a layer of the base layer's size, or
     * one of more bits than half floats hold: the composer draws the luma) */
    if (!from->base || from->base_comp || from->depth != 12 ||
        (from->layer_read != PL_DOVI_CCM_LAYER_NONE && from->layer_read != PL_DOVI_CCM_LAYER_TEXELS))
        return false;
    r->own_codes = (struct dvbridge_source_codes){
        .base = pl_opengl_unwrap(r->gpu, from->base, NULL, NULL, NULL),
        .table = pl_opengl_unwrap(r->gpu, from->table, NULL, NULL, NULL),
        .layer = from->layer ? pl_opengl_unwrap(r->gpu, from->layer, NULL, NULL, NULL) : 0,
        .base_scale = from->base_scale,
        .base_max = from->base_max,
    };
    return r->own_codes.base && r->own_codes.table && (!from->layer || r->own_codes.layer);
}
#endif

/* Hades: the source transport (dvbridge_source.h). libplacebo composes the planes into ours and
 * draws nothing else (pl_render_params.dovi_ccm_only: no scaling of the chroma to 4:4:4, no
 * decoding, nothing written to the target), with the filters of the step-down level (step_down():
 * of the ladder of the composer of the clause, levels 1 and 2 change the resampling of the
 * enhancement layer; level 3 scales up nothing here). Then the packer makes the rows of 4:2:2
 * chroma and, with a target, the transport into it (the direct way), or, without one, the picture
 * that Kodi draws over into rgb (the composed way). active_rows: the rows of the bars may be left
 * out. *composed: libplacebo composed the picture as the clause does. */
static bool render_source(struct dvbridge_renderer *r, const struct pl_frame *source,
                          const void *metadata, size_t bytes, double pts,
                          struct dvbridge_geometry geometry, struct dvbridge_color mapped,
                          pl_tex target, bool flip, bool active_rows, bool *composed,
                          struct reuse_key *key, int left)
{
    *composed = false;
    const char *why = NULL;
    /* Hades: in IPT-PQ-c2 where it is asked for (every picture of the source transport: YCbCr of
     * profiles 7 and 8, and IPT of profile 5 in the matrices of the tunnel), the passes were made, and the fidelity step-down is below level 3, which
     * sends the composer's YCbCr (dvbridge_render_step_levels()) */
    r->ipt = r->ipt_wanted && r->step < 3 && dvbridge_source_can_ipt(r->source_packer) &&
             dvbridge_source_ipt_setup(&r->ipt_params, &r->source_params);
    r->pending = dvbridge_prepare_why(r->serializer ? r->serializer : r->context, metadata,
                                      bytes, pts, geometry,
                                      r->residual_drawn || r->residual_omitted, r->ipt ? 2 : 1,
                                      &why);
    if (!r->pending) {
        /* Hades: the frame then goes out converted, where its metadata take that (the log says why
         * it does not go out in the source transport) */
        r->source_why = why;
        return false;
    }
    note_reading(r);
    unsigned margins[4];
    if (!dvbridge_active_area(r->pending, margins))
        return false;
    struct pl_frame layer;
    const struct pl_frame image = frame_for_render(source, &mapped, &layer);
    struct pl_frame frame = {
        .num_planes = 1,
        .planes = {{.texture = target ? target : r->rgb, .components = 4,
                    .component_mapping = {0, 1, 2, 3}}},
        .repr = pl_color_repr_rgb,
        .color = mapped.color,
        .crop = {geometry.x, geometry.y, geometry.x + geometry.width, geometry.y + geometry.height},
    };
    struct pl_render_params params = base_params(r, composed, r->step);
    params.dovi_ccm = true;
    params.dovi_ccm_only = true;
    params.dovi_ccm_planes[0] = r->planes[0];
    params.dovi_ccm_planes[1] = r->planes[1];
    /* the rows of the bars are not composed: the packer writes them black without reading them,
     * and its filter reads at most 6 chroma rows beyond the active ones, which the composer
     * composes (dvbridge_source.h) */
    /* (Hades, 3.0: also of one that was moved, by its own rows: libplacebo leaves rows out only where a row of the
     * picture is a row of the target, into which nothing is drawn here, so it is told the place at which it comes) */
    int at[2];
    if (active_rows && own_size(geometry, at) && geometry.source_width == 3840 &&
        geometry.source_height == 2160 && (margins[2] || margins[3])) {
        frame.crop = (pl_rect2df){0, 0, 3840, 2160};
        params.active_rows[0] = (int)margins[2] - at[1];
        params.active_rows[1] = 2160 - (int)margins[3] - at[1];
        r->early_mask = true;
    }
    /* Hades: the decoder's planes where they are the composer's (identity_planes()) */
    r->identity_taken = identity_planes(r, source, metadata, bytes, geometry);
    /* Hades: the picture that the render before composed, the same way (a pause with the OSD over
     * it, a picture drawn again for another refresh): its composed planes, their rows of 4:2:2 and
     * the codes of the IPT tunnel are as it left them (the GUI is composited into rgb, which pass 3
     * makes again below), so they are not made again: the same inputs, the same bytes */
    if (key)
        memcpy(key->margins, margins, sizeof(key->margins));
    const bool reuse = reuse_same(r, left, REUSE_SOURCE, key, metadata, bytes);
    /* Hades: the direct way packs a picture that nothing else reads: its luma is made by that pass, not drawn for it
     * in a pass over the whole picture (own_luma()) */
    r->own_luma = target && !reuse ? own_luma(r, source, geometry) : LUMA_DRAWN;
#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
    struct pl_dovi_ccm_luma from = {0};
    if (r->own_luma == LUMA_CODES)
        params.dovi_ccm_luma = &from;
#endif
    bool ok;
    if (reuse) {
        *composed = true;
        if (r->identity_taken)
            r->early_mask = false;
        ok = true;
    } else if (r->identity_taken) {
        /* (no rows are left out: the decoder's planes hold every row) */
        *composed = true;
        r->early_mask = false;
        ok = true;
    } else {
        time_render(r, &params);
        ok = pl_render_image(r->renderer, &image, &frame, &params) && *composed;
    }
    /* Hades: a base layer in BT.1886 is composed as clause 5.5 says or not at all, and one in HLG as
     * one in ST 2084 where its RPU declares that, or not at all (base_transfer()) */
    r->base_refused = r->base_transfer && !*composed ? r->base_transfer : DVBRIDGE_BASE_PQ;
    r->composed = ok ? DVBRIDGE_COMPOSED_CCM : DVBRIDGE_COMPOSED_NONE;
    struct pl_render_errors errors = pl_renderer_get_errors(r->renderer);
    ok = ok && !errors.errors && !errors.num_disabled_hooks;
    const pl_tex composed_planes[2] = {r->identity_taken ? source->planes[0].texture : r->planes[0],
                                       r->identity_taken ? source->planes[1].texture : r->planes[1]};
    const unsigned composed_luma =
        ok ? pl_opengl_unwrap(r->gpu, composed_planes[0], NULL, NULL, NULL) : 0;
    const unsigned chroma = ok ? pl_opengl_unwrap(r->gpu, composed_planes[1], NULL, NULL, NULL) : 0;
    r->pack_luma = 0;
    r->pack_w = geometry.source_width;
    r->pack_h = geometry.source_height;
    own_size(geometry, at);
    r->pack_x = at[0];
    r->pack_y = at[1];
#if defined(PL_DOVI_CCM_LUMA_READ) && PL_DOVI_CCM_LUMA_READ >= 2
    /* Hades: (the composer drew the luma itself where that is not a look-up of codes: a base layer in BT.1886) */
    if (r->own_luma == LUMA_CODES && !(ok && own_codes_of(r, &from)))
        r->own_luma = LUMA_DRAWN;
#endif
    if (composed_luma && chroma && !reuse)
        timer_begin(r, TIMER_ROWS);
    /* Hades: a picture that is scaled is scaled here, in the composer's representation: its luma
     * at the size it is drawn at, and its rows of 4:2:2 chroma at that size, every one of them */
    unsigned luma = composed_luma;
    float view[4];
    if (reuse) {
        /* (the luma that the transport took, at the size it took it: render before) */
        luma = r->reuse_luma;
        r->pack_w = r->reuse_w;
        r->pack_h = r->reuse_h;
        r->upscaled = r->reuse_upscaled;
        ok = ok && luma;
    } else if (composed_luma && chroma && scaled(geometry)) {
        /* Hades: with the upscaler's shaders on the composed luma where they draw it (source_upscale()), the
         * packer scales the luma from what they drew. A failure of theirs, or a luma that the packer does not
         * take, is never the picture's: it is scaled from the composed luma as before, in the same frame, and
         * the upscaler is off until another one is set (dvbridge_render_upscaler_failed()). */
        const float *v = view_of(&geometry, view);
        struct dvbridge_source_luma drawn;
        bool ran = false;
        if (!source_upscale(r, composed_planes[0], &image, &geometry, v, &drawn, &ran)) {
            r->upscale_failed = true;
            ran = false;
            dvbridge_gl_drain_errors();
        }
        dvbridge_source_leave_luma(r->source_packer, r->own_luma == LUMA_ROWS);
        ok = dvbridge_source_scale_from(r->source_packer, &r->source_params, composed_luma, chroma,
                                        geometry.source_width, geometry.source_height, v,
                                        geometry.width, geometry.height, geometry.x, geometry.y,
                                        margins, ran ? &drawn : NULL, &luma);
        if (!ok && ran) {
            r->upscale_failed = true;
            ran = false;
            dvbridge_gl_drain_errors();
            dvbridge_source_leave_luma(r->source_packer, r->own_luma == LUMA_ROWS);
            ok = dvbridge_source_scale(r->source_packer, &r->source_params, composed_luma, chroma,
                                       geometry.source_width, geometry.source_height, v,
                                       geometry.width, geometry.height, geometry.x, geometry.y,
                                       margins, &luma);
        }
        r->upscaled = ok && ran;
        r->pack_w = geometry.width;
        r->pack_h = geometry.height;
    } else
        ok = composed_luma && chroma &&
             dvbridge_source_rows(r->source_packer, &r->source_params, chroma,
                                  geometry.source_width, geometry.source_height, r->pack_x,
                                  r->pack_y, margins, r->all_rows);
    /* Hades: the codes of the IPT tunnel (pass 9 of dvbridge_source.c), timed with the rows */
    if (ok && r->ipt && !reuse) {
        unsigned ipt_luma = 0;
        ok = dvbridge_source_to_ipt(r->source_packer, &r->source_params, luma, r->pack_w,
                                    r->pack_h, r->pack_x, r->pack_y, margins, &ipt_luma);
        luma = ipt_luma;
        if (!ok)
            r->source_why = "the codes of the IPT tunnel could not be made";
    }
    timer_end(r, TIMER_ROWS);
    if (ok) {
        r->pack_luma = luma;
        r->reuse_luma = luma;
        r->reuse_upscaled = r->upscaled;
        r->reuse_w = r->pack_w;
        r->reuse_h = r->pack_h;
    }
    r->reused = ok && reuse;
    unsigned fbo = 0;
    if (ok && target) {
        /* the framebuffer of the target. Hades: the window, the default framebuffer that Kodi wraps
         * (dvbridge_render_set_window()), is framebuffer 0, and not a texture: pl_opengl_unwrap()
         * refuses a wrapped framebuffer, and said so in the log at every frame drawn this way (its
         * first 64 messages and one in 1000 after them, which then took those of every other
         * failure of libplacebo with them). A texture has the framebuffer that libplacebo made
         * with it; one without either is not packed into. */
        if (target != r->window)
            ok = pl_opengl_unwrap(r->gpu, target, NULL, NULL, &fbo) && fbo;
        ok = ok && source_pack(r, 0, fbo, flip);
    } else if (ok) {
        pl_opengl_unwrap(r->gpu, r->rgb, NULL, NULL, &fbo);
        /* Hades: in the tiles that what will be drawn over it may reach, where the caller said what
         * that is (dvbridge_render_set_drawn()) */
        dvbridge_source_drawn(r->source_packer, r->drawn_gui, r->drawn_w, r->drawn_h);
        /* Hades: the GUI read in place by the packer where it is asked (then without the GUI
         * cache, which reads the picture with the GUI composited over it) */
        const float inplace = r->drawn_gui ? r->inplace_peak : 0.0f;
        dvbridge_source_gui_in_place(r->source_packer, inplace, r->inplace_gamma);
        /* (Hades: and the key of its composite, for the GUI cache) */
        dvbridge_source_drawn_key(r->source_packer,
                                  r->drawn_gui && inplace <= 0.0f ? r->drawn_key : 0);
        if (fbo)
            timer_begin(r, TIMER_PICTURE);
        ok = fbo && dvbridge_source_picture(r->source_packer, transport_params(r), r->pack_luma,
                                            r->pack_w, r->pack_h, r->pack_x, r->pack_y,
                                            margins, fbo);
        timer_end(r, TIMER_PICTURE);
        /* it writes the whole raster, and outside the place of the picture the alpha is 2: not
         * the black that a converted picture at that place leaves */
        r->rgb_clean = false;
        r->rgb_drawn = true;
    }
    if (!ok && !r->source_why)
        r->source_why = !*composed ? "the picture was not composed as ETSI GS CCM 001 composes it"
                        : target   ? "the composed picture could not be packed"
                                   : "the picture that Kodi draws over could not be made";
    return ok;
}

/* Hades: why a render drew no picture where its metadata were not what refused it (dvbridge_render_not_drawn()),
 * fixed texts: the same reason is the same text, for a log that says each once in a stream. The checks of the
 * layers of render() and render_hdr10(), the base layer of another depth than its RPU gives (also a note of its
 * own), libplacebo, and the target and OpenGL of the direct way. */
static const char WHY_PICTURE[] = "the picture has no time, no planes or more than four, is rotated or is cropped";
static const char WHY_PLANE[] = "a plane of the picture has no texture";
static const char WHY_LAYER[] = "the enhancement layer has no planes or more than four, is rotated, has a layer of "
                                "its own or a plane without texture";
static const char WHY_BL_DEPTH[] = "the base layer is not of the bit depth that its RPU gives";
static const char WHY_PLACEBO[] = "libplacebo could not draw the picture (pl_render_image() failed; libplacebo "
                                  "logs its own errors)";
static const char WHY_PLACEBO_ERRORS[] = "libplacebo drew the picture with an error, or with a pass that it had "
                                         "turned off (libplacebo logs its own errors)";
static const char WHY_DIRECT_TARGET[] = "the direct way has no picture or target, its target is not a renderable "
                                        "3840x2160 one of four 8-bit components, or the picture has overlays";
static const char WHY_DIRECT_GL[] = "OpenGL raised an error while the picture was drawn directly into the output";

/* Hades: HLG sent as Dolby Vision (DVBRIDGE_BASE_HLG_TO_PQ): the picture is the planes of an HLG
   video
 * (BT.2020, the matrix for non-constant luminance, limited range: the stream is made so only where
 * it is)
 * and libplacebo draws it to BT.2020 in ST 2084 as the display of DVBRIDGE_HLG_NOMINAL_PEAK shows
 * it: the
 * same peak on both sides, so that nothing is tone mapped, and the primaries are the same. Its RPU
 * (profile
 * 8.1) describes the picture that comes out, which is in ST 2084. */
static void hlg_to_pq(struct pl_frame *image, struct pl_frame *target)
{
    image->color = (struct pl_color_space){
        .primaries = PL_COLOR_PRIM_BT_2020,
        .transfer = PL_COLOR_TRC_HLG,
        .hdr = {.max_luma = DVBRIDGE_HLG_NOMINAL_PEAK},
    };
    image->repr.sys = PL_COLOR_SYSTEM_BT_2020_NC;
    image->repr.levels = PL_COLOR_LEVELS_LIMITED;
    image->repr.dovi = NULL;
    target->color = (struct pl_color_space){
        .primaries = PL_COLOR_PRIM_BT_2020,
        .transfer = PL_COLOR_TRC_PQ,
        .hdr = {.max_luma = DVBRIDGE_HLG_NOMINAL_PEAK},
    };
}

/* Hades: the GUI of the frame drawn now is to be composited by the packer of the converted
 * transport as it packs, where that frame goes out converted (dvbridge_render_rgb() decides it for
 * the picture it drew): asked for with Low-Latency (dvbridge_render_set_gui_in_place()) or with
 * standard Dolby Vision (dvbridge_render_set_gui_in_place_standard()), with a white and a tone curve
 * that the packing takes; for standard Dolby Vision, only where the level 5 block can be measured
 * from the GUI texture as from the picture with the GUI composited into it
 * (dvbridge_source_can_cover_gui()), or where nothing measures it (no packer of the source transport:
 * every edge with bars, as without it). Nothing is drawn into the picture for that GUI. */
static bool gui_by_packer(const struct dvbridge_renderer *r)
{
    /* (at 1920x1080 the GUI goes over the picture first: what it draws over the bars is measured from its texture on
     * the raster of 3840x2160 only) */
    if (!r->drawn_gui || r->raster_1080)
        return false;
    if (r->low_latency)
        return dvbridge_gl_pack_gui_curve(r->inplace_peak, r->inplace_gamma);
    return dvbridge_gl_pack_gui_curve(r->std_inplace_peak, r->std_inplace_gamma) &&
           (!r->source_packer || dvbridge_source_can_cover_gui(r->source_packer));
}

static bool render(struct dvbridge_renderer *r, const struct pl_frame *source,
                        const void *metadata, size_t bytes, double pts, double el_pts,
                        struct dvbridge_geometry geometry, pl_tex packed, bool flip,
                        bool early)
{
    if (!r)
        return false;
    r->ready = false;
    r->tunnel_frame = false;
    r->refused = NULL;
    r->not_drawn = NULL;
    r->early_mask = false;
    r->residual_omitted = false;
    r->residual_drawn = false;
    r->composed = DVBRIDGE_COMPOSED_NONE;
    r->packed = packed != NULL;
    r->gui_drawn = 0;
    r->ll_gui = 0; /* (Hades: set by dvbridge_render_rgb() for the picture it draws) */
    r->std_gui = 0; /* (Hades: and so is this) */
    r->ll_curve_drawn = r->ll_curve_held = false; /* (Hades: dvbridge_render_hdr10plus_curve()) */
    r->curve_given = r->curve_noted = r->curve_fits = false; /* (Hades: dvbridge_render_hdr10plus_fits()) */
    r->upscaled = r->upscale_tried = false; /* (Hades: dvbridge_render_upscaled()) */
    dvbridge_candidate_destroy(r->pending);
    r->pending = NULL;
    /* Hades: the picture that a composed render of the source transport made in the tiles of what
     * was drawn over it is another frame's */
    dvbridge_source_forget(r->source_packer);
    /* Hades: what the render before left (struct reuse_key): taken where this one draws the same
     * picture the same way, and left again only by a render that succeeds */
    const int left = r->reuse_kind;
    r->reuse_kind = REUSE_NONE;
    r->reused = false;
    if (!packed && !rgb_here(r)) {
        r->not_drawn = "the GPU has no memory for the picture that is drawn over";
        return false;
    }
    if (!source || !isfinite(pts) || source->num_planes < 1 || source->num_planes > 4 || source->rotation ||
        source->crop.x0 != 0 || source->crop.y0 != 0 ||
        source->crop.x1 != geometry.source_width || source->crop.y1 != geometry.source_height) {
        r->not_drawn = WHY_PICTURE;
        return false;
    }
    for (int p = 0; p < source->num_planes; ++p)
        if (!source->planes[p].texture) {
            r->not_drawn = WHY_PLANE;
            return false;
        }
    const struct pl_frame *el = source->enhancement_layer;
    if (el) {
        if (el->num_planes < 1 || el->num_planes > 4 || el->rotation || el->enhancement_layer) {
            r->not_drawn = WHY_LAYER;
            return false;
        }
        for (int p = 0; p < el->num_planes; ++p)
            if (!el->planes[p].texture) {
                r->not_drawn = WHY_LAYER;
                return false;
            }
    }
    /* (Hades: only for a frame with something drawn over it, the GUI or subtitles (the caller said
     * so: dvbridge_render_set_drawn()). A frame with nothing over it that draws the same picture
     * again is kept on the screen by the caller, and where it is not, it is drawn whole as before:
     * the caller measures the time of such frames as that of a picture) */
    struct reuse_key key_store;
    struct reuse_key *key = !r->reuse_off && r->drawn_gui &&
                                    reuse_key_of(r, source, bytes, pts, el_pts, geometry, packed,
                                                 flip, early, &key_store)
                                ? &key_store
                                : NULL;
    bool paired = source->enhancement_layer && isfinite(el_pts) && fabs(pts - el_pts) < 0.00001;
    /* Hades: HLG sent as Dolby Vision is a single layer: one with an enhancement layer is not drawn
        */
    if (r->base_transfer == DVBRIDGE_BASE_HLG_TO_PQ && el) {
        r->not_drawn = "a picture of HLG sent as Dolby Vision came with an enhancement layer";
        return false;
    }
    struct dvbridge_color mapped;
    if (!map_layers(r, &mapped, source, metadata, bytes, &paired)) {
        /* Hades: why, for the log (a base layer of another depth is also a note of its own) */
        r->refused = dvbridge_map_color_refused(metadata, bytes);
        if (!r->refused)
            r->not_drawn = WHY_BL_DEPTH;
        return false;
    }
    r->residual_drawn = paired && mapped.dovi.nlq_active;
    /* Hades: the transport of this picture: the source transport (the composer's picture), where that
     * covers the picture (render_source()); else converted to BT.2020, below (always so for
     * Low-Latency: the picture is the one mapped to the display) */
    r->geometry = geometry;
    r->source = false;
    r->scaled_source = false;
    r->enlarges = false;
    r->gui_convertible = false;
    r->gui_converted = false;
    if (!r->low_latency && source_possible(r, source, metadata, bytes, geometry) &&
        !gui_converts(r, packed) && source_planes(r, source)) {
        bool composed = false;
        bool drawn = render_source(r, source, metadata, bytes, pts, geometry, mapped, packed, flip, early,
                                   &composed, key, left);
        /* Hades: the pass that makes its own luma failed on this GPU: again with the luma drawn, as every frame from
         * now on */
        if (!drawn && r->own_luma != LUMA_DRAWN && !dvbridge_source_can_own_luma(r->source_packer)) {
            dvbridge_candidate_destroy(r->pending);
            r->pending = NULL;
            dvbridge_gl_drain_errors();
            drawn = render_source(r, source, metadata, bytes, pts, geometry, mapped, packed, flip, early, &composed,
                                  key, left);
        }
        if (drawn) {
            r->source = true;
            r->ready = true;
            reuse_leave(r, REUSE_SOURCE, key, metadata, bytes);
            return true;
        }
        r->reused = false;
        /* converted then, as without the source transport: what that composition left goes, but
         * a failure of the composer, which stays until a reset as libplacebo has it (the converted
         * picture is then composed by its reshaping) */
        dvbridge_candidate_destroy(r->pending);
        r->pending = NULL;
        r->early_mask = false;
        struct pl_render_errors errors = pl_renderer_get_errors(r->renderer);
        errors.errors &= ~PL_RENDER_ERR_DOVI_COMPOSER;
        pl_renderer_reset_errors(r->renderer, &errors);
        dvbridge_gl_drain_errors();
    }
    /* the converted transport's direct way packs a whole raster with quad operations */
    if (packed && (!r->fragment_quad || geometry.x || geometry.y || geometry.width != 3840 ||
                   geometry.height != 2160)) {
        r->not_drawn = "the direct way of the converted transport needs quad operations of the GPU and a picture "
                       "that fills the raster";
        return false;
    }
    /* The composition is settled: the residual is reconstructed, or deliberately omitted
     * while the decoder resynchronizes the enhancement layer (counted by the caller). */
    r->pending = dvbridge_prepare_why(r->serializer ? r->serializer : r->context, metadata,
                                      bytes, pts, geometry,
                                      r->residual_drawn || r->residual_omitted, false,
                                      &r->refused);
    if (!r->pending) {
        if (!r->refused)
            r->not_drawn = "the metadata to send could not be made, for no reason that the serializer gave";
        return false;
    }
    note_reading(r);
    struct pl_frame layer;
    struct pl_frame image = frame_for_render(source, &mapped, &layer);
    /* Hades: the part of the picture drawn, where it is not all of it (zoom, a shift out of the
     * raster, stretching: libplacebo scales that part to the place) */
    if (!dvbridge_geometry_whole(&geometry)) {
        float v[4];
        dvbridge_geometry_view(&geometry, v);
        image.crop = (pl_rect2df){v[0], v[1], v[2], v[3]};
    }
    struct pl_frame target = {
        .num_planes = 1,
        .planes = {{.texture = packed ? packed : r->rgb, .flipped = packed && flip,
                    .components = 4, .component_mapping = {0, 1, 2, 3}}},
        .repr = pl_color_repr_rgb,
        .color = mapped.color,
        .crop = {geometry.x, geometry.y, geometry.x + geometry.width, geometry.y + geometry.height},
    };
    /* Hades: HLG sent as Dolby Vision */
    if (r->base_transfer == DVBRIDGE_BASE_HLG_TO_PQ)
        hlg_to_pq(&image, &target);
    // Own exact PQ-zero borders below (base_params(): PL_CLEAR_SKIP). Do not translate an sRGB clear
    // color through the output transfer function or clear a full-raster frame twice.
    bool ccm_composed = false;
    struct pl_render_params params = base_params(r, &ccm_composed, r->step);
    params.min_fbo_precision = 32;
    /* Hades (3.0): a film made smaller for the shape of the user's screen (dvbridge_render_set_smaller()) */
    if (r->smaller)
        params.downscaler = &pl_filter_catmull_rom;
    unsigned margins[4];
    if (!dvbridge_active_area(r->pending, margins)) {
        r->not_drawn = "the active area of the prepared metadata could not be read";
        return false;
    }
    struct active_mask mask = {.rect = {margins[0], margins[2],
                                       3840 - margins[1], 2160 - margins[3]}};
    mask.flip = flip;
    mask.packets = dvbridge_packets(r->pending, &mask.count);
    /* Hades: Low-Latency sends no metadata (dvbridge_render_pack()): no pixel carries a bit of them */
    mask.packed = packed != NULL;
    if (r->low_latency)
        mask.count = 0;
    mask.whole = r->low_latency;
    /* Hades: the black lifted, in the transport of standard output only */
    mask.lift = packed && !r->low_latency ? r->black_lift : 0u;
    /* Hades: more brightness, in the transport of standard output only (ITU-R BT.2100 narrow range: black 256, 3504
     * codes to PQ 1) */
    if (packed)
        brighter_codes(r, 256u, 3504.0, mask.bright);
    r->brighter_drawn = r->brighter_drawn || mask.bright[2];
    mask.brighter = r->brighter_drawn;
    /* Hades: Low-Latency: mapped to the display (as dvbridge_render_hdr10() maps a picture with the
     * same mapping) and within its peak; the test pattern covers the raster, bars too */
    struct pl_color_map_params ll_color;
    struct trim_pass trim = {0};
    if (r->low_latency) {
        struct dvbridge_level1 level1;
        /* Hades: an HLG picture (HLG sent as Dolby Vision) is mapped by the same path, from HLG:
           libplacebo
         * shows it as BT.2100 says an HLG picture is shown on a display of the peak of the target
         * (the system
         * gamma of the OOTF follows that peak, libplacebo's pl_color_space_infer_map()), so nothing
         * is
         * tone mapped and the display's peak is where HLG signal 1.0 lands. The level 1 of the
         * metadata,
         * measured for the display of 1000 cd/m2, is not used to guide a mapping that has nothing
         * to map. */
        const bool leveled = r->base_transfer != DVBRIDGE_BASE_HLG_TO_PQ &&
                             level1_noted(r, &r->ll_mapping, metadata, bytes, &level1);
        const struct pl_color_space unmapped = image.color;
        map_to_display(r, &r->ll_mapping, &image.color, &target.color, &ll_color, leveled ? &level1 : NULL);
        /* Hades: HDR10+ sent as Dolby Vision: a picture whose HDR10+ metadata carry a tone curve that can be used
         * is mapped by it, as an HDR10+ picture adapted to the display is (dvbridge_render_set_hdr10plus()); its
         * level 1, made from the same metadata, is then not what the curve maps from. Anything else as before. */
        const bool curve = ll_curve_usable(r);
        r->ll_curve_tried = curve && !r->ll_curve_failed;
        r->ll_curve_held = curve && r->ll_curve_failed;
        r->from = (struct mapped_from){.set = true, .leveled = leveled, .mapping = r->ll_mapping, .source = unmapped,
                                       .picture = {.hlg = unmapped.transfer == PL_COLOR_TRC_HLG}};
        if (leveled)
            r->from.level1 = level1;
        if (r->ll_curve_tried)
            r->from.picture.hdr10plus = r->ll_hdr10plus;
        if (r->ll_curve_tried)
            map_hdr10plus(r, &r->ll_mapping, &image.color, &ll_color, &r->ll_hdr10plus, true);
        dvbridge_shape_apply(&r->ll_mapping.shape, &image.color, &target.color, &ll_color);
        params.color_map_params = &ll_color;
        mask.low_latency = true;
        mask.peak = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, r->ll_mapping.peak);
        /* (the display's black on the scale of [0, its peak] in PQ, mask_low_latency()) */
        mask.black = r->ll_mapping.black > 0.0f
                         ? pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, r->ll_mapping.black) / mask.peak
                         : 0.0f;
        mask.pattern = r->ll_pattern;
        r->from.trims = trim_prepare(r, &r->ll_mapping, metadata, bytes, &trim);
    }
    /* Hades: the 3D LUT of the display (dvbridge_render_set_lut()): Low-Latency only, the picture that is mapped
     * to the display; never the pictures that the display maps itself (the tunnel of Dolby Vision is bit-exact),
     * and not after a render with it failed on this GPU (lut_retry()) */
    r->lut_tried = mask.low_latency && !dvbridge_lut_chain_empty(&r->lut) && !r->lut_failed;
    mask.lut = r->lut_tried ? &r->lut : NULL;
    mask.lut_state = &r->lut_state;
    r->lut_state.split = r->lut_half ? (float)geometry.x + 0.5f * (float)geometry.width : 0.0f;
    /* Only a picture that is not scaled is one shader from its planes to the target. */
    mask.early_mask = early && !mask.pattern && dvbridge_geometry_whole(&geometry) &&
                      geometry.source_width == 3840 && geometry.source_height == 2160 &&
                      !geometry.x && !geometry.y &&
                      geometry.width == 3840 && geometry.height == 2160 &&
                      (margins[0] || margins[1] || margins[2] || margins[3]);
    /* Hades: with the bars written first, the samplers of the planes leave their rows out as
     * well (libplacebo-9912): the chroma planes and the planes of the enhancement layer are
     * scaled up in two passes each, a quarter of which is rows of the bars in a 2.39:1 film.
     * The first of those passes draws to a texture of its own, where the early return of
     * skip_inactive_area() does not reach. Nothing reads those rows: the second pass takes
     * each row from the same row, and the rows of the bars are written by that return. The
     * sampler that is part of this shader only compiles where PL_ACTIVE_ROWS_TARGET is
     * defined, which skip_inactive_area() does: if libplacebo drew a plane in another pass,
     * the render fails and is made again without any of this (render_bars_first()). */
    if (mask.early_mask) {
        params.active_rows[0] = (int)margins[2];
        params.active_rows[1] = 2160 - (int)margins[3];
    }
    /* libplacebo disables a hook that failed by its signature: each form has its own. */
    const struct pl_hook hook = {
        .stages = PL_HOOK_OUTPUT | (mask.early_mask ? PL_HOOK_NATIVE : 0),
        .input = PL_HOOK_SIG_COLOR,
        .priv = &mask, .hook = packed ? pack_active_area : mask_active_area,
        .signature = packed && mask.lut           ? (mask.early_mask ? 0x445642524c4c0032ULL : 0x445642524c4c0031ULL)
                     : packed && mask.low_latency ? (mask.early_mask ? 0x445642524c4c0022ULL : 0x445642524c4c0021ULL)
                     : packed          ? (mask.early_mask ? 0x4456425246555302ULL : 0x4456425246555301ULL)
                     : mask.lut         ? (mask.early_mask ? 0x445642524c4c0012ULL : 0x445642524c4c0011ULL)
                     : mask.low_latency ? (mask.early_mask ? 0x445642524c4c0002ULL : 0x445642524c4c0001ULL)
                                       : (mask.early_mask ? 0x445642524c350002ULL : 0x445642524c350001ULL)};
    /* Hades: a Low-Latency render's trim pass (dvbridge_trims.h) is a hook of its own before the
       one above, which
     * then blanks the bars, writes the test pattern, lifts the black and holds the peak over it
     * (the pass is
     * neither over the bars nor under the pattern). The same hook as the HDR10 render's. */
    const struct pl_hook trim_hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &trim, .hook = trim_hook_run,
        .signature = 0x4456424844525431ULL};
    const struct pl_hook *hooks[] = {&trim_hook, &hook};
    params.hooks = trim.on ? hooks : hooks + 1;
    params.num_hooks = trim.on ? 2 : 1;
    /* Hades: the upscaler's shaders (dv_upscaler_on()) for a picture of Dolby Vision that goes out converted
     * (Low-Latency, a frame converted for the GUI or by the step-down), after the bridge's own hooks, as
     * dvbridge_render_hdr10() takes them: only with the composer of ETSI GS CCM 001, which composes the luma
     * before the stage where they read it (upscale_hook_test.c), never with libplacebo's reshaping
     * (legacy_composer); a picture that the composer did not compose is not shown, and is drawn again without
     * them (below, and upscale_retry()) */
    const struct pl_hook *with_upscaler[2 + DVBRIDGE_UPSCALE_HOOKS];
    if (dv_upscaler_on(r) && !r->legacy_composer) {
        for (int i = 0; i < params.num_hooks; ++i)
            with_upscaler[i] = params.hooks[i];
        for (int i = 0; i < r->upscaler->num_hooks; ++i)
            with_upscaler[params.num_hooks + i] = r->upscaler->hooks[i];
        params.hooks = with_upscaler;
        params.num_hooks += r->upscaler->num_hooks;
        r->upscale_tried = true;
    }
    /* The area outside the place of a picture that does not fill the raster is black: libplacebo
     * writes the place alone (PL_CLEAR_SKIP), all of it, every frame. Hades: so the texture is
     * cleared only when what is outside is not known to be black: a new texture, a picture at
     * another place or one that filled the raster, a render that failed, or drawing into the
     * texture by the caller (the GUI and the subtitles: dvbridge_render_texture_drawn()). It was
     * cleared for every frame, 132 MB written for each. */
    const bool whole = !geometry.x && !geometry.y && geometry.width == 3840 && geometry.height == 2160;
    /* Hades: the converted picture of the render before, where this one draws the same picture the
     * same way (a pause with the OSD over it, a picture drawn again for another refresh): rgb as that
     * render left it, where nothing was drawn into it since; else the copy of it that the first render
     * of the same picture again kept (rgb_kept), where the caller composited the GUI into it. The
     * same inputs, the same bytes: it is not drawn again. Hades: a GUI that the packer composites as
     * it packs (gui_by_packer()) is not drawn into rgb: a frame under it takes rgb itself. */
    if (key)
        memcpy(key->margins, margins, sizeof(key->margins));
    const bool repeat = !packed && reuse_same(r, left, REUSE_CONVERTED, key, metadata, bytes);
    bool rendered = false, reused = false;
    if (repeat && !r->rgb_drawn) {
        reused = rendered = true;
    } else if (repeat && r->rgb_kept && r->rgb_kept_valid) {
        dvbridge_gl_drain_errors();
        pl_tex_blit(r->gpu, pl_tex_blit_params(.src = r->rgb_kept, .dst = r->rgb));
        reused = rendered = glGetError() == GL_NO_ERROR;
        /* (as the render left it: black around a picture that does not fill the raster) */
        r->rgb_clean = reused && !whole;
        memcpy(r->clean_place, (int[4]){geometry.x, geometry.y, geometry.width, geometry.height},
               sizeof(r->clean_place));
    }
    if (reused) {
        /* (what the hooks of that render found, which it succeeded with) */
        mask.called = true;
        mask.early_called = mask.early_mask;
        mask.lut_called = mask.lut != NULL;
        trim.called = trim.on;
        ccm_composed = r->reuse_ccm;
    } else {
        if (!packed && !whole && (!r->rgb_clean || !same_place(r->clean_place, geometry))) {
            pl_tex_clear(r->gpu, r->rgb, (float[4]){0, 0, 0, 2});
            r->rgb_clean = true;
            r->clean_place[0] = geometry.x;
            r->clean_place[1] = geometry.y;
            r->clean_place[2] = geometry.width;
            r->clean_place[3] = geometry.height;
        }
        rendered = render_image(r, &image, &target, &params);
    }
    /* Hades: a picture drawn with the upscaler's shaders that the composer of CCM 001 did not compose (libplacebo's
     * reshaping composed it after they read the luma of its base layer): not shown, and drawn again without them */
    const bool uncomposed = r->upscale_tried && rendered && !reused && !ccm_composed;
    if (uncomposed)
        r->upscale_uncomposed = true;
    r->ready = rendered && !uncomposed && mask.called && !mask.failed && (!trim.on || trim.called) &&
               (!mask.lut || mask.lut_called);
    /* An EL sampling failure can otherwise return a successfully rendered BL-only frame. A composer of
     * ETSI GS CCM 001 that failed on this GPU is not one: libplacebo composed the picture by its own
     * reshaping, as with it turned off, and said so in the log. */
    struct pl_render_errors errors = pl_renderer_get_errors(r->renderer);
    const bool clean = !(errors.errors & ~PL_RENDER_ERR_DOVI_COMPOSER) && !errors.num_disabled_hooks;
    if (!rendered)
        r->not_drawn = WHY_PLACEBO;
    else if (uncomposed)
        r->not_drawn = "the composer of ETSI GS CCM 001 did not compose it, so the upscaler's shaders read the luma "
                       "of its base layer";
    else if (!mask.called || mask.failed)
        r->not_drawn = "the pass that writes the area outside the active picture did not run, or failed";
    else if (!clean)
        r->not_drawn = WHY_PLACEBO_ERRORS;
    r->ready = r->ready && clean;
    r->upscaled = r->upscale_tried && r->ready;
    r->ll_curve_drawn = r->ready && mask.low_latency && r->ll_curve_tried;
    /* Hades: ... with a curve that mapped nothing, because the display holds the scene (pass_info(); a picture drawn
     * again the same way, reused, is as its render found it), as the note of the stream's first says too */
    r->curve_fits = r->ready && r->curve_given && !r->curve_mapped;
    if (r->curve_noted)
        r->notes.hdr10plus_fits = r->curve_fits;
    r->lut_applied = r->ready && mask.lut;
    /* (Hades: a picture over HLG whose RPU declares PQ may be drawn by libplacebo's reshaping.) What
     * the render composed, and why a base layer that is not in PQ was not composed, are of the render
     * as its errors leave it, as render_hdr10() has them: a render that they fail composed nothing. */
    r->base_refused = r->base_transfer && r->base_transfer != DVBRIDGE_BASE_HLG_TO_PQ && !ccm_composed &&
                              !r->ready
                          ? r->base_transfer
                          : DVBRIDGE_BASE_PQ;
    r->composed = !r->ready      ? DVBRIDGE_COMPOSED_NONE
                  : ccm_composed ? DVBRIDGE_COMPOSED_CCM
                                 : DVBRIDGE_COMPOSED_RESHAPING;
    r->early_mask = mask.early_mask;
    if (!packed && (whole || !r->ready))
        r->rgb_clean = false;
    if (!r->ready) {
        dvbridge_candidate_destroy(r->pending);
        r->pending = NULL;
    }
    /* Hades: what this render leaves for the next one (above). The first render of a picture drawn
     * again, into which the caller had drawn, keeps a copy of what it drew (132 MB at 3840x2160, made
     * once, until the stream ends: dvbridge_renderer_reset()); a picture of another key leaves no copy
     * of it. Where the copy cannot be made, such a picture is drawn again each time, as before.
     * Hades: not where the packer composites the GUI of this frame (gui_by_packer()): nothing is drawn
     * into rgb for it, so the frames that draw it again under that GUI take rgb itself, and a copy
     * would be 132 MB kept and copied for nothing. (Where something else is drawn into it, PQ
     * subtitles that give the composite back to the caller, the picture is drawn again, as where the
     * copy cannot be made.) */
    if (r->ready && !packed) {
        if (repeat && !reused && !gui_by_packer(r)) {
            if (!r->rgb_kept)
                r->rgb_kept = pl_tex_create(r->gpu, pl_tex_params(.w = r->rgb->params.w,
                    .h = r->rgb->params.h, .format = r->rgb->params.format, .sampleable = true,
                    .renderable = true, .blit_src = true, .blit_dst = true));
            r->rgb_kept_valid = false;
            if (r->rgb_kept) {
                dvbridge_gl_drain_errors();
                pl_tex_blit(r->gpu, pl_tex_blit_params(.src = r->rgb, .dst = r->rgb_kept));
                r->rgb_kept_valid = glGetError() == GL_NO_ERROR;
            }
        } else if (!repeat) {
            r->rgb_kept_valid = false;
        }
        r->rgb_drawn = false;
        r->reuse_ccm = ccm_composed;
        r->reused = reused;
        reuse_leave(r, REUSE_CONVERTED, key, metadata, bytes);
    }
    return r->ready;
}

static bool upscale_retry(struct dvbridge_renderer *r, bool ok);

/* Hades: a render that wrote the bars first (skip_inactive_area()) and failed is made again
 * without that. When the second one succeeds, the first hook was what failed; after two such
 * frames in a row this kind of render no longer uses it (a single one may have had a cause
 * that the second render did not meet again). In a row: with no frame between them whose
 * render succeeded with the hook; a frame whose render did not use it (a picture without
 * bars) counts neither way. When the second one fails as well, the reason is another one and
 * nothing is concluded. libplacebo keeps a failed hook disabled until its errors are reset,
 * and the first render may have left GL errors. The second one writes the whole target
 * again. */
static bool render_bars_first(struct dvbridge_renderer *r, const struct pl_frame *source,
                              const void *metadata, size_t bytes, double pts, double el_pts,
                              struct dvbridge_geometry geometry, pl_tex packed, bool flip)
{
    if (!r)
        return false;
    const int kind = packed != NULL;
    bool ok = render(r, source, metadata, bytes, pts, el_pts, geometry, packed, flip,
                     !r->early_off && !r->early_unusable[kind]);
    if (ok && r->early_mask)
        r->early_failures[kind] = 0;
    if (ok || !r->early_mask)
        return ok;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    ok = render(r, source, metadata, bytes, pts, el_pts, geometry, packed, flip, false);
    if (ok && ++r->early_failures[kind] >= 2)
        r->early_unusable[kind] = true;
    return ok;
}

bool dvbridge_render_rgb(struct dvbridge_renderer *r, const struct pl_frame *source,
                        const void *metadata, size_t bytes, double pts, double el_pts,
                        struct dvbridge_geometry geometry)
{
    /* Hades: errors left by earlier, unrelated GL work are not ours, as in
     * dvbridge_render_packed(): the first GL object that libplacebo makes fails on one. */
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    const bool fine = r && fine_gamut_table(r, true);
    if (r) {
        r->trim_tried = false;
        r->ll_curve_tried = false;
        r->lut_tried = false;
    }
    bool ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
    /* Hades: without the upscaler's shaders where a render with them failed, or did not compose the picture
     * (first: a failure of theirs is then not taken for one of the passes below) */
    if (r && upscale_retry(r, ok))
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
    /* Hades: with the standard gamut table where the finer one could not be made */
    if (r && gamut_table_retry(r, fine, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
        gamut_table_kept(r, ok);
    }
    /* Hades: without the trim pass where it could not be drawn */
    if (r && trim_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
        trim_kept(r, ok);
    }
    /* Hades: without the HDR10+ tone curve where it could not be drawn (Low-Latency) */
    if (r && ll_curve_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
        ll_curve_kept(r, ok);
    }
    /* Hades: without the 3D LUT where it could not be drawn (Low-Latency; said: dvbridge_render_lut_failed()) */
    if (r && lut_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, NULL, false);
        lut_kept(r, ok);
    }
    /* (a picture drawn without the curve it has, because this GPU does not draw it: noted once in a stream, also
     * where that was found while the ways of drawing were made ready, whose notes are not kept) */
    if (r && ok && r->ll_curve_held)
        note(r, NOTE_HDR10PLUS_LL_FAILED);
    restore_gl_state(&state);
    /* Hades: Low-Latency: Kodi's GUI composited by the packer as it packs, where it is asked for
     * this frame (dvbridge_render_set_gui_in_place(): the caller asks only where its packer can,
     * and where its composite converts exactly) and its white and tone curve are ones that packing
     * takes. The picture is drawn whole whatever is drawn over it (Low-Latency has no tiles), so
     * nothing of it changes; the caller then does not composite the GUI
     * (dvbridge_render_gui_in_place()). */
    if (r) {
        r->ll_gui = ok && r->low_latency && !r->source && r->drawn_gui &&
                            dvbridge_gl_pack_gui_curve(r->inplace_peak, r->inplace_gamma)
                        ? r->drawn_gui
                        : 0;
        r->ll_gui_peak = r->inplace_peak;
        r->ll_gui_gamma = r->inplace_gamma;
    }
    /* Hades: standard Dolby Vision, a frame that goes out converted (the packer of the source
     * transport composites the GUI itself where that is asked: dvbridge_render_set_gui_in_place()):
     * Kodi's GUI composited by the packer of the converted transport as it packs the frame with its
     * metadata, where it is asked for this frame (dvbridge_render_set_gui_in_place_standard(): the
     * caller asks only where its packer can, and where its composite converts exactly) and
     * gui_by_packer() takes it. The picture is drawn whole as always and nothing is drawn into it;
     * the caller then does not composite the GUI (dvbridge_render_gui_in_place()). */
    if (r) {
        r->std_gui = ok && !r->low_latency && !r->source && r->pending && gui_by_packer(r)
                         ? r->drawn_gui
                         : 0;
        r->std_gui_peak = r->std_inplace_peak;
        r->std_gui_gamma = r->std_inplace_gamma;
    }
    /* Hades: what was to be drawn over this frame (dvbridge_render_set_drawn()) is this frame's */
    if (r) {
        r->drawn_gui = 0;
        r->inplace_peak = 0.0f;
        r->std_inplace_peak = 0.0f;
    }
    return ok;
}

/* A target that the transport can be written into as it is: 3840x2160, renderable, of four channels of 8 bits */
static bool direct_target(pl_tex target)
{
    if (!target || target->params.w != 3840 || target->params.h != 2160 || !target->params.renderable ||
        target->params.format->type != PL_FMT_UNORM || target->params.format->num_components != 4)
        return false;
    for (int c = 0; c < 4; ++c)
        if (target->params.format->component_depth[c] != 8)
            return false;
    return true;
}

bool dvbridge_render_packed(struct dvbridge_renderer *r, const struct pl_frame *source,
                           const void *metadata, size_t bytes, double pts, double el_pts,
                           struct dvbridge_geometry geometry, pl_tex target, bool flip)
{
    if (r) {
        r->ready = false;
        r->refused = NULL;
        r->not_drawn = NULL;
        /* (Hades: nothing is drawn over a frame drawn directly; a frame that is composed after
         * this one was refused is told again) */
        r->drawn_gui = 0;
        r->inplace_peak = 0.0f;
        r->ll_gui = 0;
        r->std_inplace_peak = 0.0f;
        r->std_gui = 0;
    }
    /* (Hades: the converted transport's direct way also needs quad operations and a picture that
     * fills the raster, which render() checks: the source transport packs a picture drawn at its own
     * size anywhere, without them) */
    if (!r || !source || !direct_target(target) ||
        source->num_overlays || (source->enhancement_layer && source->enhancement_layer->num_overlays)) {
        if (r)
            r->not_drawn = WHY_DIRECT_TARGET;
        return false;
    }
    // Transport bytes must not inherit GUI blending, dithering or write masks (saved_gl_state).
    // Errors left by earlier, unrelated GL work are not ours: clear them, so that the check
    // after rendering sees only what this pass raised (bounded: one flag per error kind).
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    const bool fine = fine_gamut_table(r, true);
    r->trim_tried = false;
    r->ll_curve_tried = false;
    r->lut_tried = false;
    bool ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
    /* Hades: without the upscaler's shaders where a render with them failed, or did not compose the picture */
    if (upscale_retry(r, ok))
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
    /* Hades: with the standard gamut table where the finer one could not be made */
    if (gamut_table_retry(r, fine, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
        gamut_table_kept(r, ok);
    }
    /* Hades: without the trim pass where it could not be drawn */
    if (trim_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
        trim_kept(r, ok);
    }
    /* Hades: Low-Latency: without the HDR10+ tone curve, and then without the 3D LUT, where they could not be drawn,
     * as dvbridge_render_rgb() */
    if (ll_curve_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
        ll_curve_kept(r, ok);
    }
    if (lut_retry(r, ok)) {
        ok = render_bars_first(r, source, metadata, bytes, pts, el_pts, geometry, target, flip);
        lut_kept(r, ok);
    }
    if (ok && r->ll_curve_held)
        note(r, NOTE_HDR10PLUS_LL_FAILED);
    const bool gl_clean = glGetError() == GL_NO_ERROR;
    if (ok && !gl_clean)
        r->not_drawn = WHY_DIRECT_GL;
    ok = gl_clean && ok;
    restore_gl_state(&state);
    r->ready = ok && glGetError() == GL_NO_ERROR;
    if (ok && !r->ready)
        r->not_drawn = WHY_DIRECT_GL;
    return r->ready;
}

/* Hades: the picture stays within [0, 1]: a floating-point target does not clamp what is
 * written to it. */
/* Hades: a picture kept as 10-bit codes (dvbridge_render_hdr10_store()) is quantized at the end of
 * the output hook as the copy does it (COPY_FRAGMENT, dvbridge_gl_pack.c): the level nearest the
 * value, written 1/256 of a step above it so that a texture that rounds and one that cuts off store
 * that level; the copy reads it back and writes the same level. The same arithmetic, on a uniform
 * as there. */
#define QUANTIZE_CODES "color.rgb = (floor(color.rgb * dvbridge_levels + 0.5) + 0.00390625) / dvbridge_levels;\n"

/* Hades: a picture in the form of the framebuffer (dvbridge_render_hdr10_form(), dvbridge_render_set_direct()), the last
 * step of its output hook: its values as the copy of a texture writes them there (DVBRIDGE_GL_COPY_FORM_GLSL, on
 * uniforms as in COPY_FRAGMENT) */
struct form_write {
    struct dvbridge_gl_copy_form form;
    pl_tex noise; /* (NULL: rounded) */
};

static bool write_form(struct form_write *d, const struct pl_hook_params *p)
{
    const struct pl_shader_var vars[] = {
        {.var = pl_var_float("dvbridge_form_levels"), .data = &d->form.levels, .dynamic = true},
        {.var = pl_var_int("dvbridge_form_limited"), .data = &d->form.range, .dynamic = true}};
    const struct pl_shader_desc noise = {
        .desc = {.name = "dvbridge_noise", .type = PL_DESC_SAMPLED_TEX},
        .binding = {.object = d->noise, .sample_mode = PL_TEX_SAMPLE_NEAREST}};
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .header = DVBRIDGE_GL_COPY_FORM_GLSL,
        .body = d->noise ? "color = vec4(dvbridge_copy_form(clamp(color.rgb, 0.0, 1.0), dvbridge_form_levels,\n"
                           "    dvbridge_form_limited, texelFetch(dvbridge_noise, ivec2(gl_FragCoord.xy) & 63, 0).r), 1.0);"
                         : "color = vec4(dvbridge_copy_form(clamp(color.rgb, 0.0, 1.0), dvbridge_form_levels,\n"
                           "    dvbridge_form_limited, 0.5), 1.0);",
        .variables = vars, .num_variables = 2,
        .descriptors = &noise, .num_descriptors = d->noise ? 1 : 0,
        .description = "DV picture as the levels of the window"};
    return pl_shader_custom(p->sh, &shader);
}

/* Hades: what an SDR or HLG picture has above its white and below its black, for an output of limited range
 * (dvbridge_render_set_headroom()). All that is done to a plain picture is made for a signal within [0, 1] (libplacebo's
 * scaling in sigmoidal light, the conversion of the primaries, the 3D LUT): that signal goes through it as before, bit
 * for bit, and what is outside is put beside it at the end. Where libplacebo does not scale the picture, all of it is one
 * program, which keeps the signal as it was in a variable; where it does, it is read again from the picture before the
 * scaling (tex, which libplacebo keeps until the end of the frame), between its samples as they lie. An upscaler's
 * shaders go over white and under black by themselves beside the edges of a picture that has neither: what they drew is
 * taken no further than the four samples of its luma around that place (luma, the plane before them). */
struct headroom {
    bool beside; /* read again from tex; or kept in a variable */
    bool scaled; /* found so while it is drawn */
    struct dvbridge_view view;
    pl_tex tex, luma;
    pl_rect2df rect, luma_rect;
    float luma_of[2];  /* from a sample of the plane to the luma: scale and offset */
    float weights[3];  /* of red, green and blue in the luma */
    float at[4], luma_at[4]; /* from the pixels of the output, or the samples of tex, to samples: scale and offset */
};
#define HEADROOM_RANGE "vec3(-64.0 / 876.0), vec3(959.0 / 876.0)" /* DVBRIDGE_HEADROOM_LOW, DVBRIDGE_HEADROOM_HIGH */

/* the luma of the picture before the upscaler's shaders, on the scale of the decoded signal (black 0, white 1) */
static struct pl_hook_res headroom_luma(void *priv, const struct pl_hook_params *p)
{
    struct headroom *h = priv;
    struct pl_color_repr repr = p->repr;
    const float scale = pl_color_repr_normalize(&repr);
    const int bits = repr.bits.color_depth ? repr.bits.color_depth : 8;
    const float most = (float)((1u << bits) - 1), unit = (float)(1u << bits) / 256.0f;
    const bool limited = pl_color_levels_guess(&repr) == PL_COLOR_LEVELS_LIMITED;
    h->luma = p->tex;
    h->luma_rect = p->rect;
    h->luma_of[0] = limited ? scale * most / (219.0f * unit) : scale;
    h->luma_of[1] = limited ? -16.0f / 219.0f : 0.0f;
    return (struct pl_hook_res){.output = PL_HOOK_SIG_NONE};
}

/* one sample (c, of a weight of part, at that place of the luma) of what is outside [0, 1], added to beyond */
#define HEADROOM_OVER \
    "vec3 over = c - clamp(c, 0.0, 1.0);\n"
#define HEADROOM_OVER_LUMA \
    "vec3 over = vec3(0.0);\n" \
    "if (c != clamp(c, 0.0, 1.0)) {\n" \
    "    ivec2 from = ivec2(floor(at)), last = textureSize(dvbridge_luma, 0) - 1;\n" \
    "    float low = 9.0, high = -9.0;\n" \
    "    for (int k = 0; k < 4; ++k) {\n" \
    "        float v = texelFetch(dvbridge_luma, clamp(from + ivec2(k & 1, k >> 1), ivec2(0), last), 0).r;\n" \
    "        v = v * dvbridge_luma_of.x + dvbridge_luma_of.y;\n" \
    "        low = min(low, v);\n" \
    "        high = max(high, v);\n" \
    "    }\n" \
    "    float y = dot(c, dvbridge_luma_weights);\n" \
    "    over = max(min(c, c + (high - y)) - 1.0, 0.0) + min(max(c, c + (low - y)), 0.0);\n" \
    "}\n"
#define HEADROOM_KEPT(over) \
    "vec3 c = dvbridge_beyond_kept;\n" \
    "vec2 at = gl_FragCoord.xy * dvbridge_luma_at.xy + dvbridge_luma_at.zw;\n" \
    over \
    "color.rgb = clamp(color.rgb + over, " HEADROOM_RANGE ");\n"
#define HEADROOM_BESIDE(over) \
    "vec2 beyond_at = gl_FragCoord.xy * dvbridge_beyond_at.xy + dvbridge_beyond_at.zw;\n" \
    "ivec2 beyond_from = ivec2(floor(beyond_at)), beyond_last = textureSize(dvbridge_beyond, 0) - 1;\n" \
    "vec2 beyond_part = beyond_at - floor(beyond_at);\n" \
    "for (int j = 0; j < 2; ++j)\n" \
    "    for (int i = 0; i < 2; ++i) {\n" \
    "        ivec2 q = clamp(beyond_from + ivec2(i, j), ivec2(0), beyond_last);\n" \
    "        vec3 c = texelFetch(dvbridge_beyond, q, 0).rgb;\n" \
    "        vec2 at = (vec2(q) + 0.5) * dvbridge_luma_at.xy + dvbridge_luma_at.zw;\n" \
             over \
    "        color.rgb += over * (i == 0 ? 1.0 - beyond_part.x : beyond_part.x) *\n" \
    "                     (j == 0 ? 1.0 - beyond_part.y : beyond_part.y);\n" \
    "    }\n" \
    "color.rgb = clamp(color.rgb, " HEADROOM_RANGE ");\n"

/* at: from the places of a picture whose part from is drawn at (x, y, w, h), to its samples */
static void headroom_places(float at[4], pl_rect2df from, float x, float y, float w, float h)
{
    at[0] = pl_rect_w(from) / w;
    at[1] = pl_rect_h(from) / h;
    at[2] = from.x0 - x * at[0] - 0.5f;
    at[3] = from.y0 - y * at[1] - 0.5f;
}

static bool put_beside(struct headroom *h, const struct pl_hook_params *p)
{
    /* (not the way of this picture: it is drawn again) */
    if (h->scaled != h->beside)
        return true;
    if (h->beside && !h->tex)
        return false;
    const struct dvbridge_view *v = &h->view;
    if (h->beside)
        headroom_places(h->at, h->rect, v->dst_x, v->dst_y, v->dst_width, v->dst_height);
    if (h->luma && h->beside)
        headroom_places(h->luma_at, h->luma_rect, h->rect.x0, h->rect.y0, pl_rect_w(h->rect), pl_rect_h(h->rect));
    else if (h->luma)
        headroom_places(h->luma_at, h->luma_rect, v->dst_x, v->dst_y, v->dst_width, v->dst_height);
    const struct pl_shader_var vars[] = {
        {.var = pl_var_vec4("dvbridge_luma_at"), .data = h->luma_at, .dynamic = true},
        {.var = pl_var_vec2("dvbridge_luma_of"), .data = h->luma_of, .dynamic = true},
        {.var = pl_var_vec3("dvbridge_luma_weights"), .data = h->weights, .dynamic = true},
        {.var = pl_var_vec4("dvbridge_beyond_at"), .data = h->at, .dynamic = true}};
    struct pl_shader_desc textures[2];
    int count = 0;
    if (h->beside)
        textures[count++] = (struct pl_shader_desc){
            .desc = {.name = "dvbridge_beyond", .type = PL_DESC_SAMPLED_TEX},
            .binding = {.object = h->tex, .sample_mode = PL_TEX_SAMPLE_NEAREST}};
    if (h->luma)
        textures[count++] = (struct pl_shader_desc){
            .desc = {.name = "dvbridge_luma", .type = PL_DESC_SAMPLED_TEX},
            .binding = {.object = h->luma, .sample_mode = PL_TEX_SAMPLE_NEAREST}};
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .body = h->beside ? (h->luma ? HEADROOM_BESIDE(HEADROOM_OVER_LUMA) : HEADROOM_BESIDE(HEADROOM_OVER))
                          : (h->luma ? HEADROOM_KEPT(HEADROOM_OVER_LUMA) : HEADROOM_KEPT(HEADROOM_OVER)),
        .variables = vars, .num_variables = 4, .descriptors = textures, .num_descriptors = count,
        .description = "what a plain picture has above white and below black, beside it"};
    return pl_shader_custom(p->sh, &shader);
}

struct picture_clamp {
    bool called;
    struct headroom *headroom; /* Hades: kept, for an output of limited range (NULL: not) */
    struct form_write *form; /* Hades: written in the form of the framebuffer (NULL: as values or codes) */
    bool codes;   /* quantized to the codes of 10 bits */
    float levels; /* 1023 */
    /* Hades: the 3D LUT of the display (dvbridge_render_set_lut(); NULL: none) and the GPU object of its table */
    const struct dvbridge_lut_chain *lut;
    struct dvbridge_lut_chain_state *lut_state;
};

/* Hades: the 3D LUT of the display after the shader of a hook that held the picture within its range (and the
 * display's peak), and then the quantization to 10-bit codes where the picture is kept so: the LUT is the last step
 * of the colour, on the signal before it is quantized once. The variable of the levels is that of the shader before
 * it (one shader, its names declared once). */
static bool lut_then_codes(const struct pl_hook_params *p, const struct dvbridge_lut_chain *lut,
                           struct dvbridge_lut_chain_state *state, bool codes)
{
    static const struct pl_custom_shader quantize = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR, .body = QUANTIZE_CODES,
        .description = "the picture after the 3D LUT, as 10-bit codes"};
    return dvbridge_lut_chain_shader(p->gpu, p->sh, lut, state) && (!codes || pl_shader_custom(p->sh, &quantize));
}

static struct pl_hook_res clamp_picture(void *priv, const struct pl_hook_params *p)
{
    struct picture_clamp *c = priv;
    struct pl_shader_var var = {.var = pl_var_float("dvbridge_levels"), .data = &c->levels,
                                .dynamic = true};
    /* Hades: with the 3D LUT, the codes are made after it (lut_then_codes()) */
    const bool codes_here = c->codes && !c->lut;
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .body = codes_here ? "color = clamp(color, 0.0, 1.0);\n" QUANTIZE_CODES
                           : "color = clamp(color, 0.0, 1.0);",
        .variables = &var, .num_variables = c->codes ? 1 : 0,
        .description = c->codes ? "DV picture within the range of an HDR10 output, as 10-bit codes"
                                : "DV picture within the range of an HDR10 output"};
    c->called = p->stage == PL_HOOK_OUTPUT && pl_shader_custom(p->sh, &shader) &&
                (!c->lut || lut_then_codes(p, c->lut, c->lut_state, c->codes)) &&
                (!c->headroom || put_beside(c->headroom, p)) &&
                (!c->form || write_form(c->form, p));
    return (struct pl_hook_res){.failed = !c->called, .output = PL_HOOK_SIG_NONE};
}

/* Hades: the same, and no channel above the peak of the display that the picture is mapped to
 * (dvbridge_render_hdr10_mapping()): what the output is told (dvbridge_hdr10_static_mapped()).
 * The curve maps the brightest of the scene as its level 1 metadata gives it to that peak; what is
 * brighter than the metadata says, or a scene that fits and has a few pixels above it, would
 * otherwise go out above it, and the display would clip it. */
struct display_clamp {
    bool called;
    struct form_write *form; /* Hades: written in the form of the framebuffer (clamp_picture()) */
    float peak; /* in PQ */
    bool codes; /* Hades: quantized to the codes of 10 bits (clamp_picture()) */
    float levels;
    /* Hades: the display's black as a share of its peak in PQ (dvbridge_hdr10_mapping::black); 0: none, and the
     * shader is the one before, its text and its variables */
    float black;
    /* Hades: the 3D LUT of the display after that (NULL: none; lut_then_codes()) */
    const struct dvbridge_lut_chain *lut;
    struct dvbridge_lut_chain_state *lut_state;
};

static struct pl_hook_res clamp_to_display(void *priv, const struct pl_hook_params *p)
{
    struct display_clamp *c = priv;
    struct pl_shader_var vars[] = {
        {.var = pl_var_float("dvbridge_peak"), .data = &c->peak, .dynamic = true},
        {.var = pl_var_float("dvbridge_levels"), .data = &c->levels, .dynamic = true},
        {.var = pl_var_float("dvbridge_black"), .data = &c->black, .dynamic = true}};
    const bool black = c->black > 0.0f;
    /* (Hades: with a black, its variable follows the levels where they are there, else the peak) */
    if (black && !c->codes)
        vars[1] = vars[2];
    /* Hades: with the 3D LUT, the codes are made after it (lut_then_codes()) */
    const bool codes_here = c->codes && !c->lut;
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .body = black ? (codes_here ? "color = clamp(color, 0.0, 1.0);\n" DISPLAY_BLACK_LIFT
                                      "color.rgb = min(color.rgb, vec3(dvbridge_peak));\n" QUANTIZE_CODES
                                    : "color = clamp(color, 0.0, 1.0);\n" DISPLAY_BLACK_LIFT
                                      "color.rgb = min(color.rgb, vec3(dvbridge_peak));")
              : codes_here ? "color = clamp(color, 0.0, 1.0);\n"
                             "color.rgb = min(color.rgb, vec3(dvbridge_peak));\n" QUANTIZE_CODES
                           : "color = clamp(color, 0.0, 1.0);\n"
                             "color.rgb = min(color.rgb, vec3(dvbridge_peak));",
        .variables = vars, .num_variables = (c->codes ? 2 : 1) + (black ? 1 : 0),
        .description = black ? (c->codes ? "DV picture within the peak of the display it is mapped to, its "
                                           "black lifted to the display's, as 10-bit codes"
                                         : "DV picture within the peak of the display it is mapped to, its "
                                           "black lifted to the display's")
                     : c->codes ? "DV picture within the peak of the display it is mapped to, as "
                                  "10-bit codes"
                                : "DV picture within the peak of the display it is mapped to"};
    c->called = p->stage == PL_HOOK_OUTPUT && pl_shader_custom(p->sh, &shader) &&
                (!c->lut || lut_then_codes(p, c->lut, c->lut_state, c->codes)) &&
                (!c->form || write_form(c->form, p));
    return (struct pl_hook_res){.failed = !c->called, .output = PL_HOOK_SIG_NONE};
}

/* Hades: the trim pass (dvbridge_trims.h) of a picture mapped to a display, as a hook of its own on
   the output of
 * the render, before the clamp to the display's peak. */
static struct pl_hook_res trim_hook_run(void *priv, const struct pl_hook_params *p)
{
    struct trim_pass *t = priv;
    struct pl_shader_var vars[DVBRIDGE_TRIM_VARIABLES];
    trim_variables(t, vars);
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .body = DVBRIDGE_TRIM_GLSL,
        .variables = vars, .num_variables = DVBRIDGE_TRIM_VARIABLES,
        .description = "DV trim pass (level 2 or 8) of the display's target"};
    t->called = p->stage == PL_HOOK_OUTPUT && pl_shader_custom(p->sh, &shader);
    return (struct pl_hook_res){.failed = !t->called, .output = PL_HOOK_SIG_NONE};
}

static bool view_fits(struct dvbridge_view view, const struct pl_frame *source, int width,
                      int height)
{
    return view.dst_width > 0 && view.dst_height > 0 && view.dst_x >= 0 && view.dst_y >= 0 &&
           view.dst_x <= width - view.dst_width && view.dst_y <= height - view.dst_height &&
           isfinite(view.src_x0) && isfinite(view.src_y0) && isfinite(view.src_x1) &&
           isfinite(view.src_y1) && view.src_x1 - view.src_x0 >= 1 &&
           view.src_y1 - view.src_y0 >= 1 && view.src_x0 >= source->crop.x0 &&
           view.src_y0 >= source->crop.y0 && view.src_x1 <= source->crop.x1 &&
           view.src_y1 <= source->crop.y1;
}

bool dvbridge_render_hdr10_mapping(struct dvbridge_renderer *r,
                                   const struct dvbridge_hdr10_mapping *mapping)
{
    if (!r)
        return false;
    const bool valid = !mapping || dvbridge_hdr10_mapping_valid(mapping);
    if (mapping && valid)
        r->hdr10_mapping = *mapping;
    else
        r->hdr10_mapping = (struct dvbridge_hdr10_mapping){0};
    /* Hades: its gamut mapping table, made ahead while nothing waits for it */
    if (r->hdr10_mapping.enabled)
        gamut_ahead_start(r, &r->hdr10_mapping);
    else if (!r->low_latency)
        gamut_ahead_forget(r);
    return valid;
}

/* Hades: the colour spaces and the parameters of a picture mapped to the display (a valid mapping
 * that is on). The source keeps what dvbridge_map_color() gave it, the level 1 metadata among it,
 * which libplacebo takes as the brightest and the average of the scene (PL_HDR_METADATA_CIE_Y);
 * where the stream says it, the gamut of its mastering display is added. The target is the same
 * signal, BT.2020 with PQ, of a display of the given peak and gamut. Black is not adapted: with a
 * black level on either side, libplacebo would map the black of the source to that of the target,
 * and its gamut table, which starts at the target's black, lifts anything darker to it (the
 * pixels below the mastering display's black of the test stream went from 0.00002 to 0.005
 * cd/m2). The display's black is not known, and the picture's black is to go out as mastered:
 * both sides are given PQ black (PL_COLOR_HDR_BLACK, "infinite contrast"). The rest is
 * libplacebo's defaults: no measurement of the picture (the renderer is given none), no inverse
 * tone mapping, no expansion of the gamut.
 * Hades: to an SDR output (DVBRIDGE_HDR10_TARGET_SDR) the target is the signal of every SDR
 * picture there instead: BT.709, the BT.1886 EOTF with its white at the peak, black at zero
 * (the same "infinite contrast": BT.1886 is then a pure 2.4 power). The same curve and gamut
 * mapping take the picture into it.
 * Hades: or the same SDR signal in the wider container that the output tells the display, BT.2020 or DCI-P3
 * (D65) (dvbridge_sdr_primaries()): the display's gamut is then that whole container, and the gamut mapping takes
 * the picture into it, not into BT.709 and then into the container (which would keep every colour within BT.709).
 * BT.709 draws what it drew, to the bit. */
/* Hades: the sizes of the gamut mapping table (map_to_display()): the standard one, and the finer one
 * (dvbridge_render_set_gamut_table()), finer in intensity and in chroma, not in hue. Measured on Mesa's
 * software OpenGL ES against a table of 384x256x1024 entries (at 99.9 % of the pixels within 0.05 and
 * 0.08 Delta E ITP of the mapping computed exactly, on plain HDR10 and HLG charts), in ten mappings that
 * read the table (four pictures of a profile 7 FEL stream to SDR, three of profile 5 to a projector of
 * 150 cd/m2 and one to SDR, the two charts to SDR): 99.9 % of the pixels within 0.08 to 0.30 of it
 * instead of 0.52 to 0.95, the largest error 0.14 to 0.55 instead of 0.61 to 1.27. Of the same memory,
 * a table finer in hue as well (192x128x1024) is farther: 0.13 to 0.40, and 0.23 to 0.55; half of it
 * (192x128x512) is as far as that one. Finer in hue does not help (512 entries are enough), less hue
 * does harm (192x128x256: farther than 192x128x512 in seven of the ten), finer in intensity alone
 * (192x64x512) leaves it about as far as the standard one. Libplacebo's tricubic lookup is farther from
 * the exact mapping than the trilinear one (it smooths the folds of the mapping: 1.08 instead of 0.67
 * at 99.9 % on the PQ chart), and a tetrahedral one has larger errors at the edges (largest 1.59 instead
 * of 1.27). The finer table is 192 MiB (the standard one 24 MiB), and takes 310 ms to make on the 32
 * threads of the build machine (44 ms), 5.2 s on one of them (0.6 s), once for a video. */
static const int GAMUT_STANDARD[3] = {96, 64, 512};
static const int GAMUT_FINE[3] = {256, 192, 512};

/* Hades: the format libplacebo keeps the gamut mapping table in (libplacebo-9950, gamut_lut_fmt():
 * the first of these that the GPU filters linearly), and its bytes a texel; NULL without any of
 * them: libplacebo then maps the gamut by saturation, with no table */
static const char *gamut_table_format(pl_gpu gpu, unsigned *texel)
{
    static const struct {
        enum pl_fmt_type type;
        int depth;
        const char *name;
    } formats[] = {{PL_FMT_UNORM, 16, "rgba16"}, {PL_FMT_FLOAT, 32, "rgba32f"},
                   {PL_FMT_FLOAT, 16, "rgba16f"}};
    for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); ++i) {
        pl_fmt fmt = pl_find_fmt(gpu, formats[i].type, 4, formats[i].depth, formats[i].depth,
                                 PL_FMT_CAP_LINEAR);
        if (fmt) {
            *texel = (unsigned)fmt->texel_size;
            return formats[i].name;
        }
    }
    *texel = 0;
    return NULL;
}

/* Hades: the table that the next mapping takes, noted as the last one taken */
static const int *gamut_table_size(struct dvbridge_renderer *r)
{
    const bool fine = r->gamut_asked == DVBRIDGE_GAMUT_TABLE_FINE && !r->gamut_fine_failed;
    const int *size = fine ? GAMUT_FINE : GAMUT_STANDARD;
    unsigned texel = 0;
    r->gamut_last = (struct dvbridge_gamut_table){
        .asked = r->gamut_asked,
        .used = fine ? DVBRIDGE_GAMUT_TABLE_FINE : DVBRIDGE_GAMUT_TABLE_STANDARD,
        .fine_failed = r->gamut_fine_failed,
        .size = {size[0], size[1], size[2]},
        .format = gamut_table_format(r->gpu, &texel),
    };
    r->gamut_last.bytes = r->gamut_last.format ? (unsigned long long)size[0] * size[1] * size[2] * texel : 0;
    r->gamut_mapped = true;
    return size;
}

/* Hades: level 1 with level 3 for the mapping m of a picture to a display (dvbridge_level1_effective()),
 * and the offsets noted for the log, once each in a stream: of the first picture whose offsets are
 * added, and of the first whose offsets 6.1.9 refuses. NULL where the metadata have no level 1.
 * Hades: ... with the clip trim of level 8 that the mapping takes (dvbridge_level1_clip()), noted for the first
 * picture that has one.
 * Hades: metadata that Hades made: the scene kept to the source display (dvbridge_level1_bound()). */
static const struct dvbridge_level1 *level1_noted(struct dvbridge_renderer *r,
                                                  const struct dvbridge_hdr10_mapping *m, const void *metadata,
                                                  size_t bytes, struct dvbridge_level1 *level1)
{
    if (!dvbridge_level1_effective(metadata, bytes, level1))
        return NULL;
    if (level1->level3 && level1->applied && note(r, NOTE_LEVEL3))
        r->notes.level3 = *level1;
    else if (level1->level3 && !level1->applied && note(r, NOTE_LEVEL3_REFUSED))
        r->notes.level3_not_used = *level1;
    if (r->own_metadata)
        dvbridge_level1_bound(metadata, bytes, level1);
    dvbridge_level1_clip(metadata, bytes, m, level1);
    if (level1->clip != 0.0f && note(r, NOTE_CLIP)) {
        r->notes.clip = *level1;
        r->notes.clip_peak = m->peak;
    }
    return level1;
}

static void map_to_display(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                           struct pl_color_space *source, struct pl_color_space *target,
                           struct pl_color_map_params *params,
                           const struct dvbridge_level1 *level1)
{
    dvbridge_display_mapping(m, gamut_table_size(r), source, target, params, level1);
    /* Hades: the gamut mapping table made ahead, where it is the one this mapping needs (the same
     * table, byte for byte: libplacebo makes it otherwise, as before) */
    params->gamut_table_source = &r->gamut_source;
}

/* Hades: the gamut mapping table of a mapping to a display (to HDR10, to SDR, or Low-Latency)
 * made ahead, on a thread of its own, from when the mapping is set: for the first picture that
 * maps, libplacebo made it while that picture waited, on the thread that draws (the standard
 * table, 0.64 s of one core of the build machine; 49 ms on its 32 threads, 106 ms on 8, 174 ms on
 * 4, which libplacebo spreads it over), under the busy dialog at the start of a video (issue #3).
 * The mapping is set when the renderer is configured for the video and when its native output
 * begins, some frames of the GUI before the first picture; the table libplacebo then asks for is
 * taken from here (gamut_take()), or, where it is not the same (its signature and size), made by
 * libplacebo as before (gamut_made_here()). The pictures mapped are BT.2020 (Dolby Vision
 * reconstructed, HDR10, HLG) with the gamut of the mastering display that the mapping has, or
 * none: what else their colour has (their brightness, PQ or HLG) the gamut mapping does not read
 * (pl_color_map_gamut_table()). Not made where libplacebo holds that table already (an earlier
 * video of the same mapping), nor where the mapping needs none. */
/* The lock covers the list, states and references. Table generation,
 * waiting for a result and copying it never hold the lock. A running
 * worker owns its job even after the last renderer stops using it. */
static pthread_mutex_t gamut_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gamut_done = PTHREAD_COND_INITIALIZER;
static struct gamut_job *gamut_jobs;

/* Unmap a large buffer only after releasing the shared lock. */
static void *gamut_collect_locked(struct gamut_job *job)
{
    if (job->readers || job->state == GAMUT_FILLING || job->state == GAMUT_NEEDED)
        return NULL;
    struct gamut_job **p = &gamut_jobs;
    while (*p != job)
        p = &(*p)->next;
    *p = job->next;
    void *data = job->data;
    free(job);
    return data;
}

static void *gamut_drop_locked(struct gamut_ahead *a)
{
    struct gamut_job *job = a->job;
    *a = (struct gamut_ahead){0};
    --job->readers;
    return gamut_collect_locked(job);
}

static void gamut_ahead_forget(struct dvbridge_renderer *r)
{
    if (r->ahead.job) {
        pthread_mutex_lock(&gamut_lock);
        void *data = gamut_drop_locked(&r->ahead);
        pthread_mutex_unlock(&gamut_lock);
        free(data);
    }
}

/* A superseded request never gets a texture-sized allocation. Only
 * the speculative worker can pick up another pending request. */
static struct gamut_job *gamut_fill(struct gamut_job *job, bool worker)
{
    const double start = now_ms();
    void *data = malloc(job->table.bytes);
    if (data)
        pl_gamut_table_fill(data, &job->table);
    const double elapsed = now_ms() - start;

    pthread_mutex_lock(&gamut_lock);
    struct gamut_job *next = worker ? gamut_jobs : NULL;
    while (next && (next->device != job->device || next->state != GAMUT_WAITING))
        next = next->next;
    if (next)
        next->state = GAMUT_FILLING;
    job->make_ms = elapsed;
    job->data = data;
    job->state = data ? GAMUT_READY : GAMUT_SKIPPED;
    void *discard = gamut_collect_locked(job);
    pthread_cond_broadcast(&gamut_done);
    pthread_mutex_unlock(&gamut_lock);
    free(discard);
    return next;
}

static void *gamut_ahead_run(void *arg)
{
    struct gamut_job *job = arg;
    while (job)
        job = gamut_fill(job, true);
    return NULL;
}

static bool gamut_launch(struct gamut_job *job)
{
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return false;
    pthread_t thread;
    const bool started = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0 &&
                         pthread_create(&thread, &attr, gamut_ahead_run, job) == 0;
    pthread_attr_destroy(&attr);
    return started;
}

/* The lookup key used by the shader excludes the grid dimensions. When
 * combining requests, check those and the format as well as the byte count. */
static bool gamut_same(const struct gamut_job *job, const struct pl_gamut_table *table)
{
    return job->state != GAMUT_SKIPPED && job->table.signature == table->signature &&
           job->table.bytes == table->bytes && job->fmt.type == table->fmt->type &&
           job->fmt.component_depth[0] == table->fmt->component_depth[0] &&
           pl_gamut_map_params_equal(&job->table.params, &table->params);
}

static struct gamut_job *gamut_request_locked(uintptr_t device, const struct pl_gamut_table *table)
{
    bool busy = false;
    struct gamut_job *waiting = NULL;
    for (struct gamut_job *p = gamut_jobs; p; p = p->next) {
        if (p->device != device)
            continue;
        if (gamut_same(p, table)) {
            ++p->readers;
            return p;
        }
        busy |= p->state == GAMUT_FILLING;
        if (p->state == GAMUT_WAITING)
            waiting = p;
    }
    struct gamut_job *job = calloc(1, sizeof(*job));
    if (!job)
        return NULL;
    job->device = device;
    job->readers = 1;
    job->fmt = *table->fmt;
    job->table = *table;
    job->table.fmt = &job->fmt;
    job->state = busy ? GAMUT_WAITING : GAMUT_FILLING;
    if (!busy && !gamut_launch(job)) {
        free(job);
        return NULL;
    }
    if (waiting)
        waiting->state = GAMUT_SKIPPED;
    job->next = gamut_jobs;
    gamut_jobs = job;
    return job;
}

static bool gamut_ahead_start(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m)
{
    if (r->gamut_ahead_off || !m->enabled || !dvbridge_hdr10_mapping_valid(m)) {
        gamut_ahead_forget(r);
        return false;
    }
    struct pl_color_space source = {.primaries = PL_COLOR_PRIM_BT_2020,
                                     .transfer = PL_COLOR_TRC_PQ};
    struct pl_color_space target;
    struct pl_color_map_params params;
    const bool fine = r->gamut_asked == DVBRIDGE_GAMUT_TABLE_FINE && !r->gamut_fine_failed;
    dvbridge_display_mapping(m, fine ? GAMUT_FINE : GAMUT_STANDARD, &source, &target, &params, NULL);
    struct pl_gamut_table table;
    if (!pl_color_map_gamut_table(r->gpu, &params, source, target, &table) ||
        (table.signature == r->gamut_held && table.bytes == r->gamut_held_bytes)) {
        gamut_ahead_forget(r);
        return false;
    }
    struct gamut_ahead *a = &r->ahead;
    void *discard = NULL;
    pthread_mutex_lock(&gamut_lock);
    if (!a->job || !gamut_same(a->job, &table)) {
        if (a->job)
            discard = gamut_drop_locked(a);
        a->asked_at = now_ms();
        a->job = gamut_request_locked((uintptr_t)r->gpu, &table);
    }
    pthread_mutex_unlock(&gamut_lock);
    free(discard);
    return a->job != NULL;
}

/* Hades: libplacebo asks for the table it needs (pl_gamut_table_source::take) */
static bool gamut_take(void *priv, uint64_t signature, void *data, size_t bytes)
{
    struct dvbridge_renderer *r = priv;
    struct gamut_ahead *a = &r->ahead;
    r->gamut_held = signature;
    r->gamut_held_bytes = bytes;
    r->gamut_other =
        a->job && (a->job->table.signature != signature || a->job->table.bytes != bytes);
    if (!a->job || r->gamut_other) {
        gamut_ahead_forget(r);
        return false;
    }
    const double needed = now_ms();
    pthread_mutex_lock(&gamut_lock);
    /* A single reader can let the shader fill its own buffer directly.
     * For a shared request, do the work once here instead of waiting
     * behind an unrelated fill. This reader keeps the job alive. */
    const bool needed_here = a->job->state == GAMUT_WAITING && a->job->readers > 1;
    if (needed_here) {
        a->job->state = GAMUT_NEEDED;
        pthread_mutex_unlock(&gamut_lock);
        gamut_fill(a->job, false);
        pthread_mutex_lock(&gamut_lock);
    }
    while (a->job->state == GAMUT_FILLING || a->job->state == GAMUT_NEEDED)
        pthread_cond_wait(&gamut_done, &gamut_lock);
    const bool ready = a->job->state == GAMUT_READY;
    void *discard = ready ? NULL : gamut_drop_locked(a);
    pthread_mutex_unlock(&gamut_lock);
    if (!ready) {
        free(discard);
        return false;
    }
    const double got = now_ms();
    memcpy(data, a->job->data, bytes);
    r->gamut_made = (struct dvbridge_gamut_made){.serial = r->gamut_made.serial + 1,
                                                 .ahead = !needed_here,
                                                 .make_ms = a->job->make_ms,
                                                 .lead_ms = needed - a->asked_at,
                                                 .wait_ms = got - needed};
    gamut_ahead_forget(r);
    return true;
}

/* Hades: libplacebo made the table it needed itself (pl_gamut_table_source::made) */
static void gamut_made_here(void *priv, uint64_t signature, const void *data, size_t bytes,
                            double ms)
{
    (void)signature;
    (void)data;
    (void)bytes;
    struct dvbridge_renderer *r = priv;
    r->gamut_made = (struct dvbridge_gamut_made){
        .serial = r->gamut_made.serial + 1, .ahead_other = r->gamut_other, .make_ms = ms};
    /* (one made ahead for another mapping is let go of, without a wait) */
    gamut_ahead_forget(r);
}

void dvbridge_render_use_gamut_ahead(struct dvbridge_renderer *r, bool use)
{
    if (!r)
        return;
    r->gamut_ahead_off = !use;
    if (!use)
        gamut_ahead_forget(r);
}

bool dvbridge_render_gamut_made(const struct dvbridge_renderer *r, struct dvbridge_gamut_made *made)
{
    if (!r || !made || !r->gamut_made.serial)
        return false;
    *made = r->gamut_made;
    return true;
}

/* Hades: the mapping of a plain picture (map_to_display(), already made) guided by its HDR10+ metadata
 * (dvbridge_plain::hdr10plus; dvbridge_hdr10plus_map.h says what this does and why). libplacebo is given the
 * statistics as HDR10+ dynamic metadata and told to map by them (PL_HDR_METADATA_HDR10PLUS): it takes the
 * scene's brightest as the brightest of the three MaxSCL (pl_shader_color_map_ex(): the tone curve covers the
 * channel values, not only their luminance) and the average from the average of maxRGB; the static HDR10
 * metadata are no longer what the curve maps from (the gamut of the mastering display still bounds the
 * colours). With a tone curve, the curve of the mapping is the picture's own (pl_tone_map_st2094_40, its
 * Bezier curve given as the reference OOTF); without one, the curve of the mapping (BT.2390 or the spline) from
 * that brightest. Nothing changes for a picture without them: the same parameters as before, bit for bit. The
 * table of the curve (in PQ, libplacebo's: 1024 entries for the picture's own curve, below, else 256) is made
 * again only where the metadata change, once a scene, not for each frame (pl_tone_map_params_equal()); the gamut
 * table does not depend on them. Hades: the same for a picture of Dolby Vision Low-Latency made from its HDR10+
 * metadata (low_latency: the notes say so), where the caller asks for it (one with a tone curve that can be used:
 * ll_curve_usable()); the source is then the picture that its identity mapping reconstructs, BT.2020 PQ. r NULL: no
 * picture is drawn with it, and there is nothing to note (dvbridge_render_curve()). */
static void map_hdr10plus(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                          struct pl_color_space *source, struct pl_color_map_params *params,
                          const struct dvbridge_plain_hdr10plus *h, bool low_latency)
{
    if (!h || !h->present)
        return;
    /* The brightest is given in all three components. libplacebo takes the range of the curve as the luminance
     * of the three (CIE Y) before it raises it to the highest of them, and caps the peak of the output by the
     * former (pl_tone_map_params_infer(), pl_shader_color_map_ex()): a display brighter than that luminance was
     * mapped to it. Measured on the software bridge with MaxSCL 1783, 1689.5 and 1425.2 cd/m2 on a display of
     * 1783: its peak came out at 1698 (the luminance of the three), every picture 5 % darker, where nothing is
     * to be mapped; a saturated scene (MaxSCL 1000, 200, 100: 404) would have gone out at less than half of a
     * display of 1000 that holds it. The highest of the three is what ST 2094-40 B.3 normalizes by, and what
     * libplacebo's curve is applied to (the maxRGB of each pixel); the average of maxRGB is then the average of
     * that same measure. */
    float brightest = h->scene_max[0];
    for (int i = 1; i < 3; ++i)
        brightest = h->scene_max[i] > brightest ? h->scene_max[i] : brightest;
    for (int i = 0; i < 3; ++i)
        source->hdr.scene_max[i] = brightest;
    source->hdr.scene_avg = h->scene_avg;
    params->metadata = PL_HDR_METADATA_HDR10PLUS;
    const bool curve = h->curve && h->anchors >= 1 && h->anchors <= DVBRIDGE_HDR10PLUS_ANCHORS_MAX;
    /* Hades: (whether libplacebo maps by it is read from its passes: pass_info()) */
    if (r)
        r->curve_given = r->curve_given || curve;
    if (curve) {
        source->hdr.ootf = (struct pl_hdr_bezier){
            .target_luma = h->target, .knee_x = h->knee_x, .knee_y = h->knee_y,
            .num_anchors = (uint8_t)h->anchors};
        for (unsigned i = 0; i < h->anchors; ++i)
            source->hdr.ootf.anchors[i] = h->anchor[i];
        params->tone_mapping_function = &pl_tone_map_st2094_40;
        /* (Hades: nor taken up, brighter than mastered: dvbridge_hdr10_mapping::expand is for the curve of the
         * mapping) */
        params->inverse_tone_mapping = false;
        /* the table of the curve at 1024 entries instead of 256: a Bezier curve with a knee is not one that 256
         * entries interpolated linearly in PQ follow closely. Measured on the software bridge against the curve
         * of ST 2094-40 computed exactly (a neutral ramp of every 10-bit code, 21 curves and displays): at
         * most 0.10 to 2.55 codes of 12-bit PQ with 256 (the largest at a knee point), 0.04 to 0.56 with 1024;
         * the mean 0.01 to 0.02 either way. The table is made once a scene; a frame costs the same. */
        params->lut_size = 1024;
    }
    if (r && note(r, curve ? NOTE_HDR10PLUS_CURVE : NOTE_HDR10PLUS_STATISTICS)) {
        r->notes.hdr10plus = *h;
        r->notes.hdr10plus.curve = curve;
        r->notes.hdr10plus_peak = m->peak;
        r->notes.hdr10plus_sdr = m->target == DVBRIDGE_HDR10_TARGET_SDR;
        r->notes.hdr10plus_ll = low_latency;
        /* (Hades: whether the curve mapped that picture: after its render, render() and render_hdr10()) */
        r->notes.hdr10plus_fits = false;
        r->curve_noted = curve;
    }
}

/* Hades: a range of a value of the HDR10+ metadata that the mapping takes */
static bool value_within(float v, float lo, float hi)
{
    return isfinite(v) && v >= lo && v <= hi;
}

/* Hades: the mapping of a plain PQ picture (map_to_display(), already made, with its parameters in params) guided
 * by its own scene as measured (dvbridge_plain::scene, dvbridge_scene_map.h): libplacebo is given the brightest of
 * the scene as the CIE Y metadata it maps by, as dvbridge_display_mapping() gives it the level 1 of a Dolby Vision
 * picture shown as HDR10, instead of the static metadata of the whole film (the gamut of its mastering display
 * still bounds the colours). The mapping asks for any metadata (PL_HDR_METADATA_ANY, dvbridge_display_mapping()),
 * and libplacebo takes the CIE Y pair over the static values wherever both are above 0
 * (pl_color_space_nominal_luma_ex()). The average of the pair is where libplacebo puts the knee of a source without
 * one (st2094_pick_knee(): knee_default of the way from the black it takes for the curve to its brightest; the
 * source's black is libplacebo's sentinel of infinite contrast, dvbridge_display_mapping(), which the curve takes as
 * 0), so that each curve maps the scene as it maps a film whose peak is the scene's brightest: BT.2390 does not read
 * it, and the spline has the knee it has for such a film (but for a scene darker than the display, where libplacebo
 * first raises such a film's peak to the display's, pl_tone_map_params_infer(), and the curve no longer
 * compresses). Measured against the master over the measurements of two films on an SDR output, the spline given
 * the scene's average instead (its knee there) moved the middle tones of each scene further from the master than
 * the static metadata do (by up to a third: 36.1 Delta E ITP against 27.0, on neutral values) and pumped within
 * shots; given this knee, it is nearer than with them (26.9; 21.0 against 21.9), as BT.2390 is.
 * A scene held at the static peak (dvbridge_plain::scene.at_peak) is mapped by the static metadata themselves,
 * byte for byte as without the setting: given as CIE Y, the peak was the scene map's ST 2084 in double precision
 * where libplacebo converts the static peak in single (2.3e-6 of PQ apart), and up to two values in five of a
 * picture differed from those of the static metadata, by up to 0.03 Delta E ITP. A scene that does not hold
 * (outside (0, 1], or no brighter than the source's black, where libplacebo would set both aside and map from the
 * peak of PQ) is not taken: the picture is mapped by its static metadata, as before, bit for bit. The tone curve's
 * table is made again only where the brightest changes (pl_tone_map_params_equal()), at a cut or as a light comes in
 * (dvbridge_scene_map.c); the gamut table does not depend on it. Without dynamic_target (libplacebo-9943): the
 * curve maps to the display's peak. */
static void map_scene(struct pl_color_space *source, const struct dvbridge_plain *p,
                      const struct pl_color_map_params *params)
{
    const float knee = params->tone_constants.knee_default;
    if (!p->scene.present || p->scene.at_peak || !value_within(p->scene.max_pq, 0.0f, 1.0f) ||
        !(p->scene.max_pq > 0.0f) || !(knee > 0.0f) || !(knee < 1.0f) ||
        !(p->scene.max_pq > pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, source->hdr.min_luma)))
        return;
    source->hdr.max_pq_y = p->scene.max_pq;
    source->hdr.avg_pq_y = knee * p->scene.max_pq;
}

/* Hades: the trades of a plain PQ picture's mapping that the user asked for (dvbridge_hdr10_mapping::brightness and
 * highlight_detail), none of them the most faithful; where nothing sets them, nothing is changed (as before, bit for
 * bit):
 * - DVBRIDGE_HDR10_BRIGHTNESS_HIGHLIGHTS: libplacebo's dynamic target (libplacebo-9943), which lowers the whole of a
 *   scene whose average comes near the display's peak, for room for its highlights, by the average of the scene:
 *   that of HDR10+ (map_hdr10plus()), or that of the scene measured (dvbridge_plain::scene). A picture with neither
 *   is mapped as without it (libplacebo would take the CIE Y average of map_scene(), which is a knee, not an
 *   average);
 * - the brighter ones: the whole picture raised by a gain of a third, two thirds or a whole stop, the curve into
 *   the display's peak divided by it (libplacebo-9100), nothing above that peak and the black kept;
 * - highlight_detail: libplacebo's contrast recovery at that strength, which it applies only where the curve
 *   compresses the picture. */
static void map_trades(const struct dvbridge_hdr10_mapping *m, const struct dvbridge_plain *p,
                       struct pl_color_space *source, struct pl_color_map_params *params)
{
    static const float gains[] = {1.0f, 1.0f, 1.2599210f, 1.5874011f, 2.0f};
    if (m->brightness == DVBRIDGE_HDR10_BRIGHTNESS_HIGHLIGHTS) {
        if (!(source->hdr.scene_avg > 0.0f) && p->scene.present && value_within(p->scene.avg_pq, 0.0f, 1.0f) &&
            p->scene.avg_pq > 0.0f)
            source->hdr.scene_avg = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, p->scene.avg_pq);
        params->dynamic_target = source->hdr.scene_avg > 0.0f;
    } else if (m->brightness > DVBRIDGE_HDR10_BRIGHTNESS_HIGHLIGHTS && m->brightness <= DVBRIDGE_HDR10_BRIGHTNESS_STOP) {
        params->target_gain = gains[m->brightness];
    }
    if (m->highlight_detail > 0.0f && m->highlight_detail <= DVBRIDGE_HDR10_DETAIL_MAX)
        params->contrast_recovery = m->highlight_detail;
}

bool dvbridge_render_curve(const struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *mapping,
                           float of_peak, const float *film, float *shown, int count, struct dvbridge_curve *told)
{
    if (!r || !r->from.set || !film || !shown || count < 1)
        return false;
    const struct mapped_from *from = &r->from;
    const struct dvbridge_hdr10_mapping *m = mapping ? mapping : &from->mapping;
    if (!m->enabled || !dvbridge_hdr10_mapping_valid(m))
        return false;
    /* the same steps as render_hdr10() and, for Low-Latency, render() */
    struct pl_color_space source = from->source, target;
    struct pl_color_map_params params;
    struct dvbridge_plain picture = from->picture;
    const bool as_film = of_peak > 0.0f && !picture.hlg;
    if (as_film) {
        source.hdr = (struct pl_hdr_metadata){.min_luma = source.hdr.min_luma, .max_luma = of_peak,
                                              .prim = source.hdr.prim};
        picture.hdr10plus.present = false;
        picture.scene.present = false;
    }
    dvbridge_display_mapping(m, GAMUT_STANDARD, &source, &target, &params,
                             from->leveled && !as_film ? &from->level1 : NULL);
    if (!picture.hlg) {
        map_hdr10plus(NULL, m, &source, &params, &picture.hdr10plus, false);
        if (from->plain && !picture.hdr10plus.present)
            map_scene(&source, &picture, &params);
        if (from->plain)
            map_trades(m, &picture, &source, &params);
    }
    const bool sdr = m->target == DVBRIDGE_HDR10_TARGET_SDR;
    const float black = sdr ? 0.0f : m->black;
    float brightest = 0.0f, film_peak = 0.0f;
    if (!dvbridge_shape_curve(&m->shape, &source, &target, &params, black, film, shown, count, &brightest, &film_peak))
        return false;
    if (told)
        *told = (struct dvbridge_curve){
            .peak = m->peak, .black = black, .sdr = sdr, .hlg = picture.hlg, .brightest = brightest,
            .film_peak = film_peak, .trims = from->trims,
            .scene = (from->leveled && !as_film) || picture.hdr10plus.present ||
                     (from->plain && picture.scene.present && !picture.scene.at_peak),
            .own_curve = params.tone_mapping_function == &pl_tone_map_st2094_40};
    return true;
}

void dvbridge_render_set_upscaler(struct dvbridge_renderer *r, const struct dvbridge_upscaler *u)
{
    if (!r)
        return;
    if (u != r->upscaler) {
        r->upscale_failed = false;
        r->upscale_uncomposed = false;
    }
    r->upscaler = u;
    r->upscaled = false;
    /* (Hades: none: what its shaders drew into in the source transport is not kept) */
    if (!u)
        for (int i = 0; i < UP_TEXTURES; ++i)
            pl_tex_destroy(r->gpu, &r->up_tex[i]);
    /* (Hades: the key of a picture that a texture of hdr10 holds names the upscaler by its address, and the caller
     * may load another one into the same: nothing drawn before is taken, dvbridge_render_set_picture()) */
    r->hdr10_holds[0] = r->hdr10_holds[1] = false;
    /* (Hades, 2.0: and so does the key of what the render before left for the next frame with something drawn over
     * it, which takes the luma as the upscaler drew it: an upscaler handed over while a video plays, with the OSD over
     * a pause, draws that picture again with it, reuse_same()) */
    r->reuse_kind = REUSE_NONE;
}

bool dvbridge_render_upscaled(const struct dvbridge_renderer *r)
{
    return r && r->upscaled;
}

const struct dvbridge_picture_info *dvbridge_render_picture_info(const struct dvbridge_renderer *r)
{
    if (r && r->direct_drawn)
        return &r->direct_info;
    return r && r->hdr10_whole ? &r->picture_info[r->hdr10_shown] : NULL;
}

bool dvbridge_render_upscaler_failed(const struct dvbridge_renderer *r)
{
    return r && r->upscale_failed;
}

bool dvbridge_render_upscaler_uncomposed(const struct dvbridge_renderer *r)
{
    return r && r->upscale_uncomposed;
}

/* Hades: after a render with the upscaler's shaders that failed: whether to make it again without them (they are
 * noted as failed until another upscaler is set, and the errors that libplacebo keeps reset). The caller makes it
 * again; where that draws, the shaders were why. A picture is never lost to a shader that this GPU cannot draw. */
static bool upscale_retry(struct dvbridge_renderer *r, bool ok)
{
    if (ok || !r->upscale_tried)
        return false;
    r->upscale_failed = true;
    r->upscale_tried = false;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    return true;
}

void dvbridge_render_set_hdr10plus(struct dvbridge_renderer *r, const struct dvbridge_plain_hdr10plus *h)
{
    if (!r)
        return;
    r->ll_hdr10plus = (struct dvbridge_plain_hdr10plus){0};
    if (!h || !h->present)
        return;
    /* what dvbridge_hdr10plus_plain() gives: the statistics in cd/m2, of a brightest above 0 and an average above
     * 0; a curve for a display of 1 to 10000 cd/m2, its knee point and anchors in [0, 1] (fail closed: anything
     * else counts as no metadata) */
    bool holds = value_within(h->scene_avg, 0.0f, 10000.0f) && h->scene_avg > 0.0f;
    float brightest = 0.0f;
    for (int i = 0; i < 3; ++i) {
        holds = holds && value_within(h->scene_max[i], 0.0f, 10000.0f);
        brightest = holds && h->scene_max[i] > brightest ? h->scene_max[i] : brightest;
    }
    holds = holds && brightest > 0.0f;
    if (holds && h->curve) {
        holds = value_within(h->target, 1.0f, 10000.0f) && value_within(h->knee_x, 0.0f, 1.0f) &&
                value_within(h->knee_y, 0.0f, 1.0f) && h->anchors >= 1 && h->anchors <= DVBRIDGE_HDR10PLUS_ANCHORS_MAX;
        for (unsigned i = 0; holds && i < h->anchors; ++i)
            holds = value_within(h->anchor[i], 0.0f, 1.0f);
    }
    if (holds)
        r->ll_hdr10plus = *h;
}

bool dvbridge_render_hdr10plus_curve(const struct dvbridge_renderer *r)
{
    return r && r->ll_curve_drawn;
}

bool dvbridge_render_hdr10plus_fits(const struct dvbridge_renderer *r)
{
    return r && r->curve_fits;
}

/* Hades: the picture of the render in hand (Low-Latency) is to be mapped by the tone curve of its HDR10+ metadata
 * (dvbridge_render_set_hdr10plus()): there is one that can be used, of a picture in PQ (not HLG sent as Dolby
 * Vision). The test pattern takes the place of the picture: nothing to map. Where this GPU was found not to draw
 * it (ll_curve_failed), the picture is mapped without it (render()). */
static bool ll_curve_usable(struct dvbridge_renderer *r)
{
    const struct dvbridge_plain_hdr10plus *h = &r->ll_hdr10plus;
    return r->low_latency && !r->ll_pattern && r->base_transfer == DVBRIDGE_BASE_PQ && h->present && h->curve &&
           h->anchors >= 1 && h->anchors <= DVBRIDGE_HDR10PLUS_ANCHORS_MAX;
}

/* Hades: after a render with the HDR10+ tone curve (Low-Latency) that failed: whether to make it again without it
 * (the curve is noted as failed, and the errors that libplacebo keeps reset). The caller makes it again; where that
 * draws, the curve was why, and the pictures of the rest of the stream are mapped without it (the note is made by
 * the render that draws a picture without the curve it has: dvbridge_render_rgb()); where it fails as well, it was
 * not, and the curve is tried again with the next picture (ll_curve_kept()). */
static bool ll_curve_retry(struct dvbridge_renderer *r, bool ok)
{
    if (ok || !r->ll_curve_tried)
        return false;
    r->ll_curve_failed = true;
    r->ll_curve_tried = false;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    return true;
}

static void ll_curve_kept(struct dvbridge_renderer *r, bool ok)
{
    if (!ok)
        r->ll_curve_failed = false;
}

/* Hades: the trim pass of the metadata of a picture mapped to a display
   (dvbridge_hdr10_mapping::trims): the pass
 * to draw, or false: none (the picture is mapped as before, bit for bit). The log notes (once each
 * in a stream):
 * a pass drawn; a block of the display's target that changes nothing; level 2 blocks and none for
 * the peak; with the pass off (dvbridge_hdr10_mapping::trims_off), a block for the peak that would
 * change the picture and is not applied, and why (trim_off). */
static bool trim_prepare(struct dvbridge_renderer *r, const struct dvbridge_hdr10_mapping *m,
                         const void *metadata, size_t bytes, struct trim_pass *t)
{
    *t = (struct trim_pass){0};
    if (!m->trims) {
        /* (the block is looked for only until it has been said, once in a stream; the picture is
           not touched) */
        if (m->trims_off != DVBRIDGE_TRIMS_OFF_UNSAID && metadata && !(r->noted & NOTE_TRIM_OFF) &&
            dvbridge_trim_select(metadata, bytes, m->peak, &t->trim) && t->trim.found &&
            t->trim.active && note(r, NOTE_TRIM_OFF)) {
            r->notes.trim = t->trim;
            r->notes.trim_peak = m->peak;
            r->notes.trim_off_why = m->trims_off;
        }
        *t = (struct trim_pass){0};
        return false;
    }
    if (r->trim_failed || !metadata || !dvbridge_trim_select(metadata, bytes, m->peak, &t->trim) ||
        !t->trim.blocks)
        return false;
    if (!t->trim.found) {
        if (note(r, NOTE_TRIM_NONE)) {
            r->notes.trim = t->trim;
            r->notes.trim_peak = m->peak;
        }
        return false;
    }
    if (!t->trim.active) {
        if (note(r, NOTE_TRIM_IDENTITY)) {
            r->notes.trim = t->trim;
            r->notes.trim_peak = m->peak;
        }
        return false;
    }
    /* The container is BT.2020 for an HDR10 output and BT.709 for an SDR one (Hades: or the wider one of an SDR
       output, BT.2020 or DCI-P3, which is then the display's gamut too); the display's own primaries are
     * inside it (what the gamut mapping wrote). Where they cannot be had, no pass. */
    const bool sdr = m->target == DVBRIDGE_HDR10_TARGET_SDR;
    float display[8], container[8];
    struct dvbridge_trim_space space;
    if (!(m->gamut == DVBRIDGE_HDR10_GAMUT_CUSTOM ? dvbridge_hdr10_custom_xy(m, display)
                                                  : dvbridge_hdr10_gamut_xy(m->gamut, display)) ||
        !dvbridge_hdr10_gamut_xy(sdr ? m->gamut : DVBRIDGE_HDR10_GAMUT_BT2020, container) ||
        !dvbridge_trim_space(container, display, &space))
        return false;
    /* (chroma weight and saturation gain on an SDR or a Low-Latency output: dvbridge_trim_variables_of()) */
    dvbridge_trim_variables_of(&t->trim, &space, sdr ? (m->gamma != 0.0f ? m->gamma : m->gamma22 ? 2.2f : 2.4f) : 0.0f,
                               m == &r->ll_mapping, &t->v);
    t->on = true;
    r->trim_tried = true;
    if (note(r, NOTE_TRIM)) {
        r->notes.trim = t->trim;
        r->notes.trim_peak = m->peak;
    }
    return true;
}

/* Hades: the render about to be made maps a picture with the finer gamut table: Low-Latency (ll) or
 * a mapping of the picture for output as HDR10 */
static bool fine_gamut_table(const struct dvbridge_renderer *r, bool ll)
{
    return r->gamut_asked == DVBRIDGE_GAMUT_TABLE_FINE && !r->gamut_fine_failed &&
           (ll ? r->low_latency : r->hdr10_mapping.enabled);
}

/* Hades: after a render with the finer gamut table that failed: whether to make it again with the
 * standard one (the finer one is noted as failed, and the errors that libplacebo keeps reset). The
 * caller makes it again; if that fails as well, the table was not why (gamut_table_kept()). */
static bool gamut_table_retry(struct dvbridge_renderer *r, bool fine, bool ok)
{
    if (ok || !fine)
        return false;
    r->gamut_fine_failed = true;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    return true;
}

static void gamut_table_kept(struct dvbridge_renderer *r, bool ok)
{
    if (!ok)
        r->gamut_fine_failed = false;
}

/* Hades: after a render with a trim pass that failed: whether to make it again without the pass
   (the pass is noted
 * as failed, for the rest of the stream, and the errors that libplacebo keeps reset). The caller
 * makes it again;
 * if that fails as well, the pass was not why (trim_kept()). A picture is never lost to a pass that
 * this GPU
 * cannot draw. */
static bool trim_retry(struct dvbridge_renderer *r, bool ok)
{
    if (ok || !r->trim_tried)
        return false;
    r->trim_failed = true;
    r->trim_tried = false;
    note(r, NOTE_TRIM_FAILED);
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    return true;
}

static void trim_kept(struct dvbridge_renderer *r, bool ok)
{
    if (!ok)
        r->trim_failed = false;
}

/* Hades: the 3D LUT of the display (dvbridge_render_set_lut()). Only what the bridge maps to a display takes it: the
 * pictures of dvbridge_render_hdr10() and dvbridge_render_plain() (not into the tunnel) and those of Low-Latency;
 * the caller sets the LUT of the output's kind (SDR or HDR) or none. A new LUT, or none, is tried again where an
 * earlier one failed. */
void dvbridge_render_set_lut(struct dvbridge_renderer *r, const struct dvbridge_lut *lut)
{
    const struct dvbridge_lut_chain chain = {.part = {[DVBRIDGE_LUT_PART_FILE] = lut}};
    dvbridge_render_set_luts(r, &chain);
}

/* Hades: the same with everything that goes in its place (dvbridge_lut_chain) */
void dvbridge_render_set_luts(struct dvbridge_renderer *r, const struct dvbridge_lut_chain *chain)
{
    static const struct dvbridge_lut_chain none;
    if (!r)
        return;
    if (!chain)
        chain = &none;
    /* (by what they are too: one freed and another made may be at the same address) */
    const uint64_t signature = dvbridge_lut_chain_signature(chain);
    if (memcmp(chain, &r->lut, sizeof(r->lut)) || signature != r->lut_signature)
        r->lut_failed = false;
    r->lut = *chain;
    r->lut_signature = signature;
    if (dvbridge_lut_chain_empty(chain))
        r->lut_applied = false;
}

/* Hades: what Lanczos 3 leaves beside an edge of the chroma of a plain picture is taken out, there alone
 * (pl_filter_config.antiring_edges of Hades' libplacebo). The value: a pattern with steps on its calmer side of 1/8 of
 * those of the other or more is left as it is. Kodi's own shaders do the same (gles_yuv2rgb_chroma.frag). */
void dvbridge_render_set_chroma_edges(struct dvbridge_renderer *r, bool on)
{
    if (!r)
        return;
    r->chroma_edges = on;
    if (on) {
        r->chroma_filter = pl_filter_lanczos;
        r->chroma_filter.antiring = 1.0f;
        r->chroma_filter.antiring_edges = 8.0f;
    }
}

void dvbridge_render_set_smaller(struct dvbridge_renderer *r, bool smaller)
{
    if (r)
        r->smaller = smaller;
}

void dvbridge_render_set_headroom(struct dvbridge_renderer *r, bool on)
{
    if (r)
        r->headroom = on;
}

void dvbridge_render_set_lut_half(struct dvbridge_renderer *r, bool half)
{
    if (r)
        r->lut_half = half;
}

bool dvbridge_render_lut_applied(const struct dvbridge_renderer *r)
{
    return r && r->lut_applied;
}

bool dvbridge_render_lut_failed(const struct dvbridge_renderer *r)
{
    return r && !dvbridge_lut_chain_empty(&r->lut) && r->lut_failed;
}

/* Hades: after a render with the 3D LUT that failed: whether to make it again without it (it is noted as failed
 * until another one is set, and the errors that libplacebo keeps reset), as the trim pass (trim_retry()). Where the
 * render without it draws, the LUT was why: the picture goes on without it, and the caller says so
 * (dvbridge_render_lut_failed()); where it does not either, the reason was another one and nothing is concluded. */
static bool lut_retry(struct dvbridge_renderer *r, bool ok)
{
    if (ok || !r->lut_tried)
        return false;
    r->lut_failed = true;
    r->lut_tried = false;
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
    return true;
}

static void lut_kept(struct dvbridge_renderer *r, bool ok)
{
    if (!ok)
        r->lut_failed = false;
}

void dvbridge_render_set_gamut_table(struct dvbridge_renderer *r, int table)
{
    if (!r)
        return;
    const int asked = table == DVBRIDGE_GAMUT_TABLE_FINE ? DVBRIDGE_GAMUT_TABLE_FINE
                                                         : DVBRIDGE_GAMUT_TABLE_STANDARD;
    const bool changed = asked != r->gamut_asked;
    if (changed)
        r->gamut_fine_failed = false;
    r->gamut_asked = asked;
    /* Hades: (the table made ahead is then of the other size) */
    if (changed && r->low_latency)
        gamut_ahead_start(r, &r->ll_mapping);
    else if (changed && r->hdr10_mapping.enabled)
        gamut_ahead_start(r, &r->hdr10_mapping);
}

bool dvbridge_render_gamut_table(const struct dvbridge_renderer *r, struct dvbridge_gamut_table *table)
{
    if (!r || !table || !r->gamut_mapped)
        return false;
    *table = r->gamut_last;
    return true;
}

/* Hades: the format of a picture kept as 10-bit codes (dvbridge_render_hdr10_store()), or NULL */
static pl_fmt hdr10_codes_format(pl_gpu gpu)
{
    pl_fmt fmt = pl_find_named_fmt(gpu, "rgb10a2");
    const enum pl_fmt_caps caps = PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE;
    return fmt && fmt->type == PL_FMT_UNORM && fmt->num_components == 4 &&
                   fmt->component_depth[0] == 10 && fmt->component_depth[1] == 10 &&
                   fmt->component_depth[2] == 10 && (fmt->caps & caps) == caps
               ? fmt
               : NULL;
}

bool dvbridge_render_hdr10_store(struct dvbridge_renderer *r, int levels, bool limited)
{
    if (!r)
        return false;
    const bool codes = levels == 1023 && !limited && hdr10_codes_format(r->gpu);
    /* a picture kept in the other form is not copied to this target */
    if (codes != r->hdr10_codes)
        r->hdr10_whole = false;
    r->hdr10_codes = codes;
    return codes;
}

/* Hades: a texture of the picture for output as HDR10 (hdr10[i]), of that size and format (made again when it
 * is of another, and then it holds nothing) */
static bool hdr10_texture(struct dvbridge_renderer *r, pl_fmt fmt, int i, int width, int height)
{
    pl_tex *tex = &r->hdr10[i];
    if (*tex && (*tex)->params.w == width && (*tex)->params.h == height &&
        (*tex)->params.format == fmt)
        return true;
    r->hdr10_holds[i] = false;
    return pl_tex_recreate(r->gpu, tex, pl_tex_params(.w = width, .h = height, .format = fmt,
                                                       .sampleable = true, .renderable = true));
}

/* Hades: the key of a picture drawn into a texture of hdr10, from the picture that the caller names (struct
 * hdr10_held): false where there is none (no picture named, reuse turned off, a texture of the picture that is not
 * a GL one, no bytes of metadata or colour to compare) */
static bool hdr10_held_key(const struct dvbridge_renderer *r, const struct pl_frame *source, const void *blob,
                           size_t bytes, double pts, double el_pts, struct dvbridge_view view, int width, int height,
                           bool codes, struct hdr10_held *k)
{
    memset(k, 0, sizeof(*k));
    if (!r->picture || r->reuse_off || !blob || !bytes ||
        !reuse_key_of(r, source, bytes, pts, el_pts,
                      (struct dvbridge_geometry){.source_width = (int)source->crop.x1,
                                                 .source_height = (int)source->crop.y1, .x = view.dst_x,
                                                 .y = view.dst_y, .width = view.dst_width,
                                                 .height = view.dst_height},
                      NULL, false, false, &k->key))
        return false;
    k->key.view = view;
    k->key.out_w = width;
    k->key.out_h = height;
    k->key.hdr10_mapping = r->hdr10_mapping;
    k->key.upscaler = (uintptr_t)r->upscaler;
    k->picture = r->picture;
    k->codes = codes;
    k->formed = r->formed;
    k->flip = r->form_flip;
    k->form.levels = r->form.levels;
    k->form.range = r->form.range;
    k->form.noise = r->form.noise;
    k->upscale_failed = r->upscale_failed;
    k->headroom = r->headroom;
    return true;
}

/* Hades: the texture of hdr10 that holds the picture of that key and those bytes, drawn whole, or -1 */
static int hdr10_held_by(const struct dvbridge_renderer *r, const struct hdr10_held *k, const void *blob,
                         size_t bytes)
{
    for (int i = 0; i < 2; ++i)
        if (r->hdr10_holds[i] && r->hdr10[i] && r->hdr10_held_bytes[i] == bytes &&
            !memcmp(&r->hdr10_held[i], k, sizeof(*k)) && !memcmp(r->hdr10_held_meta[i], blob, bytes))
            return i;
    return -1;
}

/* Hades: the picture just drawn whole into hdr10[i], kept with its key and bytes (nothing where they cannot be) */
static void hdr10_hold(struct dvbridge_renderer *r, int i, const struct hdr10_held *k, const void *blob, size_t bytes)
{
    r->hdr10_holds[i] = false;
    if (r->hdr10_held_bytes[i] != bytes) {
        void *m = realloc(r->hdr10_held_meta[i], bytes);
        if (!m)
            return;
        r->hdr10_held_meta[i] = m;
        r->hdr10_held_bytes[i] = bytes;
    }
    memcpy(r->hdr10_held_meta[i], blob, bytes);
    r->hdr10_held[i] = *k;
    r->hdr10_held_ccm[i] = r->composed == DVBRIDGE_COMPOSED_CCM;
    r->hdr10_holds[i] = true;
}

/* Hades: the colour of a picture that is no Dolby Vision one (dvbridge_render_plain()): BT.2020,
 * the matrix of BT.2020 for non-constant luminance, PQ or HLG, and its HDR10 metadata, which must
 * hold: every value from 0 (not known) to 10000 cd/m2, and the mastering display darker at black
 * than at white. */
/* Hades: the signal of a plain picture, R'G'B' once converted from YCbCr, within [0, 1], before it is
 * linearized and mapped: where its chroma is scaled up across an edge of two saturated colours, the
 * values between them (and the lobes of the upscaler) fall outside it, up to PQ beyond 10000 cd/m2.
 * The picture as it is (the output for HDR10) is clamped there anyway, at its output; the mapping
 * now maps that same signal. */
struct signal_clamp {
    bool called;
    struct headroom *headroom; /* Hades: what is outside, kept (NULL: not) */
};

static struct pl_hook_res clamp_signal(void *priv, const struct pl_hook_params *p)
{
    struct signal_clamp *s = priv;
    struct headroom *h = s->headroom;
    const bool beside = h && h->beside;
    if (h) {
        const float w = fabsf(pl_rect_w(p->rect)), high = fabsf(pl_rect_h(p->rect));
        h->scaled = fabsf(w - h->view.dst_width) > 1e-3f || fabsf(high - h->view.dst_height) > 1e-3f;
        /* (no upscaler's shader ran, their conditions: nothing of theirs to hold; and one program takes a texture once) */
        if (h->luma && fabsf(w - fabsf(pl_rect_w(h->luma_rect))) < 1e-3f &&
            fabsf(high - fabsf(pl_rect_h(h->luma_rect))) < 1e-3f)
            h->luma = NULL;
    }
    const bool kept = h && !beside;
    const struct pl_custom_shader shader = {
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        /* (the nearest sample of a texture has no size of its own: that of the texture) */
        .output_w = beside ? p->tex->params.w : 0, .output_h = beside ? p->tex->params.h : 0,
        .header = kept ? "vec3 dvbridge_beyond_kept;\n" : NULL,
        .body = kept ? "dvbridge_beyond_kept = color.rgb;\n"
                       "color.rgb = clamp(color.rgb, 0.0, 1.0);\n"
                     : "color.rgb = clamp(color.rgb, 0.0, 1.0);\n",
        .description = "the signal of a plain picture within [0, 1]"};
    if (!beside) {
        s->called = p->stage == PL_HOOK_RGB && pl_shader_custom(p->sh, &shader);
        return (struct pl_hook_res){.failed = !s->called, .output = PL_HOOK_SIG_NONE};
    }
    pl_shader sh = pl_dispatch_begin(p->dispatch);
    h->tex = p->tex;
    h->rect = p->rect;
    s->called = p->stage == PL_HOOK_RGB && pl_shader_sample_nearest(sh, pl_sample_src(.tex = p->tex)) &&
                pl_shader_custom(sh, &shader);
    if (!s->called) {
        pl_dispatch_abort(p->dispatch, &sh);
        return (struct pl_hook_res){.failed = true};
    }
    return (struct pl_hook_res){.output = PL_HOOK_SIG_COLOR, .sh = sh, .repr = p->repr, .color = p->color,
                                .components = p->components, .rect = p->rect};
}

static bool plain_color(struct dvbridge_color *out, const struct dvbridge_plain *p)
{
    const float lumas[] = {p->max_luma, p->min_luma, p->max_cll, p->max_fall};
    for (unsigned i = 0; i < sizeof(lumas) / sizeof(*lumas); ++i)
        if (!isfinite(lumas[i]) || lumas[i] < 0 || lumas[i] > 10000)
            return false;
    if (p->max_luma && p->min_luma >= p->max_luma)
        return false;
    /* Hades: an SDR picture (dvbridge_plain::sdr): its matrix and primaries, BT.1886, no HDR metadata */
    if (p->sdr != DVBRIDGE_PLAIN_HDR) {
        enum pl_color_system sys;
        enum pl_color_primaries prim;
        switch (p->sdr) {
        case DVBRIDGE_PLAIN_SDR_BT709: sys = PL_COLOR_SYSTEM_BT_709; break;
        case DVBRIDGE_PLAIN_SDR_BT601: sys = PL_COLOR_SYSTEM_BT_601; break;
        case DVBRIDGE_PLAIN_SDR_BT2020: sys = PL_COLOR_SYSTEM_BT_2020_NC; break;
        default: return false;
        }
        switch (p->sdr_primaries) {
        case DVBRIDGE_PLAIN_PRIM_BT709: prim = PL_COLOR_PRIM_BT_709; break;
        case DVBRIDGE_PLAIN_PRIM_BT601_625: prim = PL_COLOR_PRIM_BT_601_625; break;
        case DVBRIDGE_PLAIN_PRIM_BT601_525: prim = PL_COLOR_PRIM_BT_601_525; break;
        case DVBRIDGE_PLAIN_PRIM_BT2020: prim = PL_COLOR_PRIM_BT_2020; break;
        default: return false;
        }
        if (p->hlg)
            return false;
        if (p->sdr_container != DVBRIDGE_PLAIN_PRIM_BT709 && p->sdr_container != DVBRIDGE_PLAIN_PRIM_BT2020)
            return false;
        *out = (struct dvbridge_color){
            .color = {.primaries = prim, .transfer = PL_COLOR_TRC_BT_1886},
            .repr = {.sys = sys, .levels = p->full_range ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED},
        };
        return true;
    }
    *out = (struct dvbridge_color){
        .color = {.primaries = PL_COLOR_PRIM_BT_2020,
                  .transfer = p->hlg ? PL_COLOR_TRC_HLG : PL_COLOR_TRC_PQ,
                  .hdr = {.min_luma = p->min_luma, .max_luma = p->max_luma,
                          .max_cll = p->max_cll, .max_fall = p->max_fall}},
        .repr = {.sys = PL_COLOR_SYSTEM_BT_2020_NC,
                 .levels = p->full_range ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED},
    };
    return true;
}

void dvbridge_render_set_direct(struct dvbridge_renderer *r, pl_tex target)
{
    if (r)
        r->direct = target;
}

/* Hades: the texture of a picture kept in that form, or NULL */
static pl_fmt form_format(pl_gpu gpu, float levels)
{
    if (levels == 1023.0f)
        return hdr10_codes_format(gpu);
    const bool half = levels == 0.0f;
    const int bits = half ? 16 : 8;
    pl_fmt fmt = half || levels == 255.0f ? pl_find_named_fmt(gpu, half ? "rgba16hf" : "rgba8") : NULL;
    const enum pl_fmt_caps caps = PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE;
    return fmt && fmt->type == (half ? PL_FMT_FLOAT : PL_FMT_UNORM) && fmt->num_components == 4 &&
                   fmt->component_depth[0] == bits && (fmt->caps & caps) == caps
               ? fmt
               : NULL;
}

bool dvbridge_render_hdr10_form(struct dvbridge_renderer *r, const struct dvbridge_gl_copy_form *form, bool flip)
{
    if (!r)
        return false;
    const bool formed = form && !r->tunnel && form_format(r->gpu, form->levels);
    /* a picture kept in another form is not put into this framebuffer */
    if (formed != r->formed ||
        (formed && (flip != r->form_flip || form->levels != r->form.levels || form->range != r->form.range ||
                    form->noise != r->form.noise)))
        r->hdr10_whole = false;
    r->formed = formed;
    r->form_flip = formed && flip;
    r->form = (struct dvbridge_gl_copy_form){0};
    if (formed)
        r->form = *form;
    return formed;
}

bool dvbridge_render_direct_drawn(const struct dvbridge_renderer *r)
{
    return r && r->direct_drawn;
}

size_t dvbridge_render_hdr10_release(struct dvbridge_renderer *r)
{
    if (!r || r->hdr10_whole || r->hdr10_ready)
        return 0;
    size_t bytes = 0;
    for (int i = 0; i < 2; ++i) {
        if (r->hdr10[i])
            bytes += (size_t)r->hdr10[i]->params.w * r->hdr10[i]->params.h * r->hdr10[i]->params.format->texel_size;
        pl_tex_destroy(r->gpu, &r->hdr10[i]);
        r->hdr10_holds[i] = false;
    }
    return bytes;
}

/* Hades: the thresholds of the dither (dvbridge_gl_copy_form::noise) as libplacebo binds them; NULL where they cannot
 * be wrapped */
static pl_tex noise_texture(struct dvbridge_renderer *r, unsigned name)
{
    if (r->noise && r->noise_name == name)
        return r->noise;
    pl_tex_destroy(r->gpu, &r->noise);
    r->noise = pl_opengl_wrap(r->gpu, pl_opengl_wrap_params(.texture = name, .target = GL_TEXTURE_2D,
                                                            .iformat = GL_R32F, .width = DVBRIDGE_GL_NOISE,
                                                            .height = DVBRIDGE_GL_NOISE));
    r->noise_name = name;
    return r->noise;
}

/* Hades: a picture mapped to the display at its own size and then made larger, not the other way round: a quarter of the
 * pixels to map for a 1920x1080 picture on a 3840x2160 output. It gives other codes: as near to the picture of the full
 * size as those of the usual order on a bright display, and a little farther on a dim one and in SDR
 * (dvbridge_render_set_step()), so it is for a GPU that cannot keep up. The picture between the two is in floats, whole (a part of it is taken by the second step, whose
 * filter reads around it), and held within the display's peak, which its filter would otherwise ring from. small: the
 * hooks of the first step; params: those of the whole picture, whose hooks are here the last one, of the output. */
static struct pl_hook_res small_as_it_is(void *priv, const struct pl_hook_params *p)
{
    /* (the scaler reads the whole texture itself, not a copy of it that libplacebo would draw first) */
    const pl_tex tex = priv;
    const struct pl_hook_res left = {.output = PL_HOOK_SIG_NONE};
    if (p->rect.x0 != 0 || p->rect.y0 != 0 || p->rect.x1 != tex->params.w || p->rect.y1 != tex->params.h)
        return left;
    pl_shader copy = p->sh;
    pl_dispatch_abort(p->dispatch, &copy);
    return (struct pl_hook_res){.output = PL_HOOK_SIG_TEX, .tex = tex, .repr = p->repr, .color = p->color,
                                .components = p->components, .rect = p->rect};
}

static bool mapped_first(struct dvbridge_renderer *r, const struct pl_frame *image, const struct pl_frame *target,
                         const struct pl_render_params *params, const struct pl_hook *const small[], int num_small)
{
    const int w = image->planes[0].texture->params.w, h = image->planes[0].texture->params.h;
    pl_fmt fmt = pl_find_fmt(r->gpu, PL_FMT_FLOAT, 4, 32, 32, PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
    if (!fmt || !pl_tex_recreate(r->gpu, &r->small, pl_tex_params(.w = w, .h = h, .format = fmt, .sampleable = true,
                                                                  .renderable = true)))
        return false;
    struct pl_frame whole = *image, middle = {
        .num_planes = 1,
        .planes = {{.texture = r->small, .components = 4, .component_mapping = {0, 1, 2, 3}}},
        .repr = pl_color_repr_rgb,
        .color = target->color,
        .crop = {0, 0, w, h},
    };
    whole.crop = middle.crop;
    struct pl_render_params first = *params;
    first.hooks = small;
    first.num_hooks = num_small;
    if (!render_image(r, &whole, &middle, &first))
        return false;
    middle.crop = image->crop;
    struct pl_render_params second = base_params(r, NULL, 0);
    second.dovi_ccm = false;
    second.min_fbo_precision = 32;
    second.sigmoid_params = NULL;
    second.disable_linear_scaling = true;
    const struct pl_hook as_it_is = {.stages = PL_HOOK_RGB, .input = PL_HOOK_SIG_COLOR, .priv = (void *)r->small,
                                     .hook = small_as_it_is, .signature = 0x4456424844524d31ULL};
    const struct pl_hook *hooks[] = {&as_it_is, params->hooks[params->num_hooks - 1]};
    second.hooks = hooks;
    second.num_hooks = 2;
    if (r->passtime) {
        second.info_callback = pass_info;
        second.info_priv = r;
    }
    return pl_render_image(r->renderer, &middle, target, &second);
}

/* (Hades: plain, a picture that is no Dolby Vision one, of that colour: no metadata, no layer) */
static bool render_hdr10(struct dvbridge_renderer *r, const struct pl_frame *source,
                         const void *metadata, size_t bytes, double pts, double el_pts,
                         struct dvbridge_view view, int width, int height,
                         const struct dvbridge_plain *plain)
{
    /* Hades: (why nothing is drawn, for the log: dvbridge_render_refused(), dvbridge_render_not_drawn()) */
    r->refused = NULL;
    r->not_drawn = NULL;
    r->curve_given = r->curve_noted = r->curve_fits = false; /* (Hades: dvbridge_render_hdr10plus_fits()) */
    r->composed = DVBRIDGE_COMPOSED_NONE;
    /* (Hades: it may draw into rgb: nothing of render() is taken after it; a picture over the tunnel takes
     * what its render before left where it draws the same one, below) */
    const int left = r->reuse_kind;
    r->reuse_kind = REUSE_NONE;
    r->reused = false;
    if (!r->tunnel)
        r->rgb_kept_valid = false;
    /* (Hades: the GUI that the packer of the converted transport composites is that of a frame of
     * dvbridge_render_rgb(), never of this one) */
    r->std_gui = 0;
    /* (HDR over the tunnel: a picture that is not drawn leaves no frame to pack) */
    if (r->tunnel) {
        r->tunnel_frame = false;
        r->ready = false;
    }
    const pl_tex direct = r->direct;
    r->direct_drawn = false;
    if (!source || !isfinite(pts) || width < 1 || height < 1 || width > 16384 || height > 16384 ||
        source->num_planes < 1 || source->num_planes > 4 || source->rotation ||
        !view_fits(view, source, width, height)) {
        r->not_drawn = "the picture has no time, no planes or more than four, or is rotated, or its view or the "
                       "size of the output does not fit";
        return false;
    }
    for (int p = 0; p < source->num_planes; ++p)
        if (!source->planes[p].texture) {
            r->not_drawn = WHY_PLANE;
            return false;
        }
    const struct pl_frame *el = source->enhancement_layer;
    if (el) {
        if (plain || el->num_planes < 1 || el->num_planes > 4 || el->rotation ||
            el->enhancement_layer) {
            r->not_drawn = plain ? "a picture that is not Dolby Vision came with an enhancement layer" : WHY_LAYER;
            return false;
        }
        for (int p = 0; p < el->num_planes; ++p)
            if (!el->planes[p].texture) {
                r->not_drawn = WHY_LAYER;
                return false;
            }
    }
    bool paired = el && isfinite(el_pts) && fabs(pts - el_pts) < 0.00001;
    struct dvbridge_color mapped;
    if (plain && !plain_color(&mapped, plain)) {
        r->not_drawn = "the colour of the picture (HDR10 or HLG) could not be mapped";
        return false;
    }
    /* Hades: an SDR picture is drawn as it is (for an upscaler): never through a mapping to a display, which is
     * made for HDR, nor into the tunnel */
    const bool sdr = plain && plain->sdr != DVBRIDGE_PLAIN_HDR;
    if (sdr && (r->hdr10_mapping.enabled || r->tunnel)) {
        r->not_drawn = "an SDR picture is drawn as it is, and a mapping to a display, or HDR over the tunnel, is on";
        return false;
    }
    if (!plain && !map_layers(r, &mapped, source, metadata, bytes, &paired)) {
        r->refused = dvbridge_map_color_refused(metadata, bytes);
        if (!r->refused)
            r->not_drawn = WHY_BL_DEPTH;
        return false;
    }
    r->residual_drawn = paired && mapped.dovi.nlq_active;
    /* Hades: HDR over the tunnel: drawn into the picture that the transport is packed from, which
     * is the raster of the output: nothing else (fail closed). Never as 10-bit codes: the packer
     * reads floats. */
    const bool tunnel = r->tunnel;
    /* Hades (3.0): ... or packed as it is drawn, into the output itself */
    const pl_tex at_once = tunnel ? r->tunnel_into : NULL;
    if (tunnel && (width != 3840 || height != 2160 || (!at_once && !rgb_here(r)))) {
        r->not_drawn = "HDR over the tunnel is drawn into the 3840x2160 picture of the transport, and the "
                       "output is not that";
        return false;
    }
    /* Hades: or at once into the framebuffer that the caller gives (dvbridge_render_set_direct()) */
    if (direct && (tunnel || !r->formed || direct->params.w != width || direct->params.h != height)) {
        r->not_drawn = "the framebuffer to draw the picture into is not of the size of the output or has no form, or is "
                       "that of HDR over the tunnel";
        return false;
    }
    const bool formed = r->formed && !tunnel;
    struct form_write write = {0};
    if (formed) {
        write.form = r->form;
        if (r->form.noise && !(write.noise = noise_texture(r, r->form.noise))) {
            r->not_drawn = "the thresholds of the dither could not be given to libplacebo";
            return false;
        }
    }
    const bool codes = r->hdr10_codes && !tunnel && !formed;
    /* The format of the picture that the transport is packed from. A half-float one would be half
     * the memory, and it is not as good: stored in one by a software renderer, the picture came
     * out up to half a code of 1023 below this one (the values were cut off, not rounded).
     * Hades: or the codes of a 10-bit target in full range (dvbridge_render_hdr10_store()) */
    pl_fmt fmt = formed  ? form_format(r->gpu, r->form.levels)
                 : codes ? hdr10_codes_format(r->gpu)
                         : pl_find_fmt(r->gpu, PL_FMT_FLOAT, 4, 32, 32,
                                       PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
    if (!fmt) {
        r->not_drawn = "the GPU has no format to draw the picture into (32-bit float, or that of the output)";
        return false;
    }
    /* Hades: a whole picture of another size is of no use any more (it is never copied to an output
     * of another size, CDVBridgeGLES::CopyConversion()), nor one of the other form */
    int into = r->hdr10_shown;
    /* Hades: the picture as one of the two textures holds it, drawn whole from the same inputs (the picture that the
     * caller names, dvbridge_render_set_picture()): taken as it is, nothing drawn (struct hdr10_held) */
    const void *held_blob = plain ? (const void *)plain : metadata;
    const size_t held_blob_bytes = plain ? sizeof(*plain) : bytes;
    struct hdr10_held held_key;
    const bool keyed =
        !tunnel && !direct && hdr10_held_key(r, source, held_blob, held_blob_bytes, pts, el_pts, view, width, height, codes,
                                  &held_key);
    const int kept = keyed ? hdr10_held_by(r, &held_key, held_blob, held_blob_bytes) : -1;
    if (kept >= 0) {
        into = kept;
    } else if (!tunnel && !direct) {
        const pl_tex held = r->hdr10[r->hdr10_shown];
        if (!held || held->params.w != width || held->params.h != height || held->params.format != fmt)
            r->hdr10_whole = false;
        /* the texture to draw into: the other one while the one shown holds a whole picture */
        if (r->hdr10_whole && hdr10_texture(r, fmt, !r->hdr10_shown, width, height))
            into = !r->hdr10_shown;
        if (!hdr10_texture(r, fmt, into, width, height)) {
            r->not_drawn = "the texture to draw the picture into could not be made";
            return false;
        }
        /* (Hades: what it held is drawn over) */
        r->hdr10_holds[into] = false;
    }
    struct pl_frame layer;
    struct pl_frame image = frame_for_render(source, &mapped, &layer);
    image.crop = (pl_rect2df){view.src_x0, view.src_y0, view.src_x1, view.src_y1};
    /* The same colour space on both sides: the picture is reconstructed and not mapped (unless it
     * is mapped to the display, below). */
    struct pl_frame target = {
        .num_planes = 1,
        .planes = {{.texture = at_once ? at_once : direct ? direct : tunnel ? r->rgb : r->hdr10[into],
                    .flipped = at_once ? r->tunnel_flip : formed && r->form_flip, .components = 4,
                    .component_mapping = {0, 1, 2, 3}}},
        .repr = pl_color_repr_rgb,
        .color = mapped.color,
        .crop = {view.dst_x, view.dst_y, view.dst_x + view.dst_width, view.dst_y + view.dst_height},
    };
    /* Hades: an SDR picture goes out in BT.709, as Kodi's own shaders draw one without HDR (the primaries of
     * BT.601 or BT.2020 converted in linear light and clipped, CConvertMatrix): the same conversion, no gamut
     * mapping. Hades: or in BT.2020, where the display is told that container (dvbridge_plain::sdr_container: SDR of
     * BT.2020 sent in BT.2020); it was BT.709 always, and a display told BT.2020 got colours taken into BT.709 */
    struct pl_color_map_params sdr_map;
    if (sdr) {
        target.color.primaries = plain->sdr_container == DVBRIDGE_PLAIN_PRIM_BT2020 ? PL_COLOR_PRIM_BT_2020
                                                                                    : PL_COLOR_PRIM_BT_709;
        sdr_map = pl_color_map_default_params;
        sdr_map.gamut_mapping = &pl_gamut_map_clip;
        sdr_map.tone_mapping_function = &pl_tone_map_clip;
        sdr_map.inverse_tone_mapping = false;
        sdr_map.gamut_expansion = false;
    }
    /* (the levels step down the reconstruction: a plain picture has none) */
    bool ccm_composed = false;
    struct pl_render_params params = base_params(r, &ccm_composed, plain ? 0 : r->step);
    params.min_fbo_precision = 32;
    /* Hades: at the last step-down level, a picture shown smaller than it is (an eye of a 3D video, a 3840x2160
     * picture on a smaller output) is decoded and scaled down through textures of half floats instead of floats:
     * its colour is decoded at the size of the picture into a texture that the scaler then reads twice, the most
     * of the GPU time of such a picture (on a Radeon 780M, 3.4 + 3.5 + 1.3 ms of the 9.3 ms of a 3840x2160 eye
     * into 960x1080), and half the bytes are written and read. Scaled in linear light as before: measured on the
     * fidelity bench against level 3 with floats, pictures 51 and 1440 of the FEL stream with and without the
     * layer, mapped to SDR, into 960x1080 and 1920x1080, the largest difference does not change (30 to 170 codes
     * of 1023, the bilinear chroma of level 3), 1 to 12 % more of the pixels differ from level 0, nearly all by
     * one code, and the PSNR against level 0 goes from 68.0-69.6 to 66.7-68.9 dB. Never at another level, nor
     * into the tunnel, nor for a picture drawn at its size or larger. */
    if (!plain && !tunnel && r->step >= DVBRIDGE_STEP_LEVELS - 1 &&
        (view.dst_width < view.src_x1 - view.src_x0 || view.dst_height < view.src_y1 - view.src_y0))
        params.min_fbo_precision = 16;
    /* (a plain picture is no Dolby Vision one: libplacebo looks at this only for one) */
    if (plain)
        params.dovi_ccm_bl_transfer = PL_COLOR_TRC_UNKNOWN;
    /* Hades: the edges of its chroma cleaned (dvbridge_render_set_chroma_edges()). Never those of a picture of Dolby
     * Vision, whose chroma ETSI GS CCM 001 says how to scale up before it is composed */
    if (plain && r->chroma_edges)
        params.plane_upscaler = &r->chroma_filter;
    if (sdr)
        params.color_map_params = &sdr_map;
    /* Hades: the 3D LUT of the display (dvbridge_render_set_lut()), the last step of the colour of what is mapped to
     * a display or drawn as it is (the caller sets it only for an output whose kind it was made for), never into
     * the tunnel, and not after a render with it failed on this GPU (lut_retry()). Its hooks have signatures of
     * their own; without it, the hooks are those before. */
    r->lut_tried = !tunnel && !dvbridge_lut_chain_empty(&r->lut) && !r->lut_failed;
    const struct dvbridge_lut_chain *lut = r->lut_tried ? &r->lut : NULL;
    const uint64_t lut_sig = lut ? 0x0000000000004c00ULL : 0;
    r->lut_state.split = r->lut_half ? target.crop.x0 + 0.5f * (target.crop.x1 - target.crop.x0) : 0.0f;
    const uint64_t write_sig = !formed ? 0 : write.noise ? 0x0000000000d20000ULL : 0x0000000000d30000ULL;
    struct picture_clamp clamped = {.codes = codes, .levels = 1023.0f, .lut = lut, .lut_state = &r->lut_state,
                                    .form = formed ? &write : NULL};
    /* Hades: what it has above white and below black, for an output of limited range (struct headroom) */
    const bool roomy = r->headroom && plain && (sdr || plain->hlg) && !r->hdr10_mapping.enabled && !tunnel && !formed &&
                       !codes && pl_color_system_is_linear(image.repr.sys);
    struct headroom headroom = {.beside = r->headroom_beside, .view = view};
    if (roomy) {
        clamped.headroom = &headroom;
        struct pl_color_repr full = {.sys = image.repr.sys, .levels = PL_COLOR_LEVELS_FULL};
        pl_matrix3x3 luma = pl_color_repr_decode(&full, NULL).mat;
        pl_matrix3x3_invert(&luma);
        memcpy(headroom.weights, luma.m[0], sizeof headroom.weights);
    }
    const uint64_t room_sig = !roomy ? 0 : headroom.beside ? 0x0000000000e20000ULL : 0x0000000000e10000ULL;
    const struct pl_hook hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &clamped,
        .hook = clamp_picture,
        .signature = (codes ? 0x4456424844523132ULL : 0x4456424844523130ULL) ^ lut_sig ^ write_sig ^ room_sig};
    const struct pl_hook *hooks[] = {&hook};
    params.hooks = hooks;
    params.num_hooks = 1;
    /* Hades: a plain picture's signal held within [0, 1] first (clamp_signal()) */
    struct signal_clamp signal = {.headroom = clamped.headroom};
    const struct pl_hook signal_hook = {
        .stages = PL_HOOK_RGB, .input = roomy && headroom.beside ? PL_HOOK_SIG_TEX : PL_HOOK_SIG_COLOR,
        .priv = &signal, .hook = clamp_signal, .signature = 0x4456424844525347ULL ^ room_sig};
    /* Hades: or mapped to the display, where that is asked for (dvbridge_render_hdr10_mapping()),
     * and then held within its peak (in an SDR signal the peak is 1.0, which the clamp to [0, 1]
     * holds it within) */
    struct pl_color_map_params mapping;
    struct display_clamp to_display = {.codes = codes, .levels = 1023.0f, .lut = lut, .lut_state = &r->lut_state,
                                       .form = formed ? &write : NULL};
    /* Hades: with the display's black (an HDR10 target: dvbridge_hdr10_mapping::black), a shader of its own and
     * signatures of their own; without it, the hook as before */
    const bool lifted = r->hdr10_mapping.enabled && r->hdr10_mapping.target == DVBRIDGE_HDR10_TARGET_HDR10 &&
                        r->hdr10_mapping.black > 0.0f;
    const struct pl_hook display_hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &to_display,
        .hook = clamp_to_display,
        .signature = (lifted ? (codes ? 0x4456424844523135ULL : 0x4456424844523134ULL)
                             : codes ? 0x4456424844523133ULL : 0x4456424844523131ULL) ^ lut_sig ^ write_sig};
    const struct pl_hook *display_hooks[] = {&display_hook};
    const bool peak_hook =
        r->hdr10_mapping.enabled && r->hdr10_mapping.target != DVBRIDGE_HDR10_TARGET_SDR;
    struct trim_pass trim = {0};
    if (r->hdr10_mapping.enabled) {
        struct dvbridge_level1 level1;
        const bool leveled = level1_noted(r, &r->hdr10_mapping, metadata, bytes, &level1);
        r->from = (struct mapped_from){.set = true, .leveled = leveled, .plain = plain != NULL,
                                       .mapping = r->hdr10_mapping, .source = image.color};
        if (leveled)
            r->from.level1 = level1;
        if (plain)
            r->from.picture = *plain;
        else
            r->from.picture.hlg = image.color.transfer == PL_COLOR_TRC_HLG;
        map_to_display(r, &r->hdr10_mapping, &image.color, &target.color, &mapping, leveled ? &level1 : NULL);
        /* Hades: a plain PQ picture with HDR10+ metadata: guided by them (dvbridge_hdr10plus_map.h) */
        if (plain && !plain->hlg)
            map_hdr10plus(r, &r->hdr10_mapping, &image.color, &mapping, &plain->hdr10plus, false);
        /* Hades: ... or, without them, by its own scene as measured (dvbridge_plain::scene), as a Dolby Vision
         * picture is by its level 1 */
        if (plain && !plain->hlg && !plain->hdr10plus.present)
            map_scene(&image.color, plain, &mapping);
        /* Hades: ... and with the trades of its mapping that the user asked for (map_trades()) */
        if (plain && !plain->hlg)
            map_trades(&r->hdr10_mapping, plain, &image.color, &mapping);
        /* Hades: ... and the curve that all of that makes touched up by hand (dvbridge_shape.h) */
        dvbridge_shape_apply(&r->hdr10_mapping.shape, &image.color, &target.color, &mapping);
        params.color_map_params = &mapping;
        if (!plain)
            r->from.trims = trim_prepare(r, &r->hdr10_mapping, metadata, bytes, &trim);
    }
    if (peak_hook) {
        to_display.peak = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, r->hdr10_mapping.peak);
        /* (Hades: the display's black on the scale of [0, its peak] in PQ, as for Low-Latency) */
        if (lifted)
            to_display.black = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, r->hdr10_mapping.black) / to_display.peak;
        params.hooks = display_hooks;
    }
    /* Hades: the trim pass of the display's target, before the clamp (dvbridge_trims.h) */
    const struct pl_hook trim_hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &trim, .hook = trim_hook_run,
        .signature = 0x4456424844525431ULL};
    const struct pl_hook *trim_hooks[] = {&trim_hook, params.hooks[0]};
    if (trim.on) {
        params.hooks = trim_hooks;
        params.num_hooks = 2;
    }
    /* (Hades: the hook of the output, either of them, and the one of a plain picture's signal) */
    const struct pl_hook *plain_hooks[] = {params.hooks[0], &signal_hook};
    if (plain) {
        params.hooks = plain_hooks;
        params.num_hooks = 2;
    }
    /* Hades (3.0): packed as it is drawn: the packing of the converted transport after the hooks of the output, in
     * the same shader, with no metadata; what is outside the place of the picture is written below */
    static const uint32_t no_packets[512];
    struct active_mask packing = {.rect = {0.0f, 0.0f, 3840.0f, 2160.0f}, .whole = true, .packets = no_packets,
                                  .flip = r->tunnel_flip};
    const struct pl_hook pack_hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &packing, .hook = pack_active_area,
        .signature = 0x445642544e4c0001ULL};
    const struct pl_hook *pack_hooks[4];
    if (at_once) {
        for (int i = 0; i < params.num_hooks; ++i)
            pack_hooks[i] = params.hooks[i];
        pack_hooks[params.num_hooks++] = &pack_hook;
        params.hooks = pack_hooks;
    }
    /* from here on the texture drawn into may hold a part of this picture over an earlier one: the
     * one shown keeps its picture unless it is that texture */
    if (!tunnel && !direct && into == r->hdr10_shown)
        r->hdr10_whole = false;
    /* Hades: HDR over the tunnel: the area outside the place of the picture is black (the codes of
     * PQ 0, which the packer makes the black of the limited range of), as for a picture of Dolby
     * Vision that does not fill the raster; written when what is outside is not known to be black
     * (a new texture, another place, something drawn over it) and not for a picture that fills it
     *  */
    struct dvbridge_geometry place = {.x = view.dst_x, .y = view.dst_y, .width = view.dst_width,
                                      .height = view.dst_height};
    const bool fills = view.dst_x == 0 && view.dst_y == 0 && view.dst_width == 3840 &&
                       view.dst_height == 2160;
    /* Hades: HDR over the tunnel drawn again, the same picture the same way (a pause with the OSD over
     * it, a picture shown for another refresh: the tunnel keeps no picture on the screen): rgb as its
     * render before left it, where nothing was drawn into it since, else from the copy of it that the
     * first render of the same picture again kept, as render() takes a converted picture. The key: that
     * of render() with the view, the size of the output, the mapping to the display and the upscaler;
     * the plain picture (its colour, HDR10+ and scene) compared byte for byte as its metadata. */
    const void *blob = plain ? (const void *)plain : metadata;
    const size_t blob_bytes = plain ? sizeof(*plain) : bytes;
    struct reuse_key key_store;
    struct reuse_key *key = NULL;
    if (tunnel && !at_once && !r->reuse_off &&
        reuse_key_of(r, source, blob_bytes, pts, el_pts,
                     (struct dvbridge_geometry){.source_width = (int)source->crop.x1,
                                                .source_height = (int)source->crop.y1, .x = place.x,
                                                .y = place.y, .width = place.width,
                                                .height = place.height},
                     NULL, false, false, &key_store)) {
        key_store.view = view;
        key_store.out_w = width;
        key_store.out_h = height;
        key_store.hdr10_mapping = r->hdr10_mapping;
        key_store.upscaler = (uintptr_t)r->upscaler;
        key = &key_store;
    }
    /* A recycled GL name need not hold the same picture. An unnamed picture cannot be reused. */
    const bool repeat = r->picture && r->picture == r->tunnel_picture &&
                        reuse_same(r, left, REUSE_TUNNEL, key, blob, blob_bytes);
    /* (Hades: or the picture that a texture of hdr10 holds, above) */
    bool reused = kept >= 0;
    if (repeat && !r->rgb_drawn) {
        reused = true;
    } else if (repeat && r->rgb_kept && r->rgb_kept_valid) {
        dvbridge_gl_drain_errors();
        pl_tex_blit(r->gpu, pl_tex_blit_params(.src = r->rgb_kept, .dst = r->rgb));
        reused = glGetError() == GL_NO_ERROR;
        r->rgb_clean = reused && !fills;
        memcpy(r->clean_place, (int[4]){place.x, place.y, place.width, place.height},
               sizeof(r->clean_place));
    }
    if (tunnel) {
        r->tunnel_frame = false;
        r->ready = false;
        r->packed = false;
        dvbridge_candidate_destroy(r->pending);
        r->pending = NULL;
        r->source = false;
        r->scaled_source = false;
        r->gui_drawn = 0;
        dvbridge_source_forget(r->source_packer);
        /* Hades (3.0): (black as it is packed: luma code 256, chroma code 2048, the same two pixels all over) */
        if (at_once && !fills)
            pl_tex_clear(r->gpu, at_once, (float[4]){128.0f / 255.0f, 16.0f / 255.0f, 0.0f, 1.0f});
        if (!at_once && !reused && !fills && (!r->rgb_clean || !same_place(r->clean_place, place))) {
            pl_tex_clear(r->gpu, r->rgb, (float[4]){0, 0, 0, 2});
            r->rgb_clean = true;
            r->clean_place[0] = place.x;
            r->clean_place[1] = place.y;
            r->clean_place[2] = place.width;
            r->clean_place[3] = place.height;
        }
    }
    /* Hades: the upscaler's shaders (dvbridge_render_set_upscaler()), after the bridge's own hooks: not into the
     * tunnel, and not after they failed on this GPU. They read the luma as it is coded, before anything is mapped:
     * of a plain picture, its signal (SDR, PQ or HLG); of a Dolby Vision one, the luma composed by the composer of
     * ETSI GS CCM 001, which libplacebo composes before the stage where the shaders read it (PL_HOOK_LUMA_INPUT;
     * every texel of the composed luma, as the test of the bridge's regression runs it, upscale_hook_test.c). Never
     * with libplacebo's reshaping (the composer off, legacy_composer), which composes after that stage, from the
     * luma of the base layer: none then, and a picture that the composer did not compose is drawn again without
     * them (below, upscale_uncomposed). And of Dolby Vision only the upscalers that, measured, took its pictures
     * no further from the original than the bridge's own scaling (dvbridge_upscale_for_dolby_vision()). */
    const struct dvbridge_upscaler *up = r->upscaler;
    const bool upscale = up && up->method != DVBRIDGE_UPSCALE_OFF && up->num_hooks > 0 && !tunnel &&
                         !r->upscale_failed &&
                         (plain || (!r->legacy_composer && dvbridge_upscale_for_dolby_vision(up->method)));
    const struct pl_hook *with_upscaler[5 + DVBRIDGE_UPSCALE_HOOKS];
    /* (the luma as it is before them, for what the picture has above white and below black: struct headroom) */
    const struct pl_hook luma_hook = {.stages = PL_HOOK_LUMA_INPUT, .input = PL_HOOK_SIG_TEX, .priv = &headroom,
                                      .hook = headroom_luma, .signature = 0x445642484c554d41ULL};
    if (upscale && params.num_hooks <= 4) {
        for (int i = 0; i < params.num_hooks; ++i)
            with_upscaler[i] = params.hooks[i];
        if (roomy)
            with_upscaler[params.num_hooks++] = &luma_hook;
        for (int i = 0; i < up->num_hooks; ++i)
            with_upscaler[params.num_hooks + i] = up->hooks[i];
        params.hooks = with_upscaler;
        params.num_hooks += up->num_hooks;
    }
    r->upscale_tried = upscale && params.hooks == with_upscaler;
    /* Hades: from level 1 on, a picture made larger is mapped before that (mapped_first()); not with the upscaler's
     * shaders, which read the luma as it is coded. Where it fails on this GPU, the usual way in the same frame */
    r->enlarges = !plain && !r->small_failed && !r->upscale_tried && r->hdr10_mapping.enabled &&
                  view.dst_width > view.src_x1 - view.src_x0 && view.dst_height > view.src_y1 - view.src_y0;
    struct picture_clamp small_range = {0};
    struct display_clamp small_peak = {.peak = to_display.peak};
    const struct pl_hook small_hook =
        peak_hook ? (struct pl_hook){.stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &small_peak,
                                     .hook = clamp_to_display, .signature = 0x4456424844523131ULL}
                  : (struct pl_hook){.stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR, .priv = &small_range,
                                     .hook = clamp_picture, .signature = 0x4456424844523130ULL};
    const struct pl_hook *small_hooks[] = {trim.on ? &trim_hook : &small_hook, &small_hook};
    bool rendered = false;
    if (!reused && r->enlarges && r->step >= 1) {
        rendered = mapped_first(r, &image, &target, &params, small_hooks, trim.on ? 2 : 1) &&
                   (peak_hook ? small_peak.called : small_range.called);
        if (!rendered) {
            r->small_failed = true;
            pl_renderer_reset_errors(r->renderer, NULL);
            dvbridge_gl_drain_errors();
            clamped.called = to_display.called = trim.called = false;
        }
    }
    if (rendered) {
        /* (drawn) */
    } else if (reused) {
        /* (what the hooks of that render found, which it succeeded with) */
        rendered = true;
        ccm_composed = kept >= 0 ? r->hdr10_held_ccm[kept] : r->reuse_ccm;
        to_display.called = clamped.called = true;
        signal.called = plain != NULL;
        trim.called = trim.on;
    } else {
        rendered = render_image(r, &image, &target, &params);
    }
    /* Hades: a picture of Dolby Vision drawn with the upscaler's shaders that the composer of CCM 001 did not
     * compose (it refused its metadata or failed, and libplacebo's reshaping composed it after the shaders had read
     * the luma of its base layer): not shown, and drawn again without them (dvbridge_render_hdr10()). One taken
     * from a texture was checked when it was drawn. */
    const bool uncomposed = r->upscale_tried && !plain && !reused && rendered && !ccm_composed;
    if (uncomposed)
        r->upscale_uncomposed = true;
    /* Hades: the picture is scaled after its signal was held within the range, or no longer is: drawn again as such */
    r->headroom_again = roomy && !reused && rendered && signal.called && headroom.scaled != r->headroom_beside;
    if (r->headroom_again)
        r->headroom_beside = headroom.scaled;
    bool ok = rendered && !uncomposed && (peak_hook ? to_display.called : clamped.called) &&
              (!plain || signal.called) && (!trim.on || trim.called) && !r->headroom_again &&
              (!at_once || (packing.called && !packing.failed));
    struct pl_render_errors errors = pl_renderer_get_errors(r->renderer);
    /* (Hades: a picture that a texture holds was drawn without any: those are of another render) */
    const bool clean =
        kept >= 0 || (!(errors.errors & ~PL_RENDER_ERR_DOVI_COMPOSER) && !errors.num_disabled_hooks);
    r->upscaled = r->upscale_tried && rendered && !uncomposed && clean;
    if (!rendered)
        r->not_drawn = WHY_PLACEBO;
    else if (uncomposed)
        r->not_drawn = "the composer of ETSI GS CCM 001 did not compose it, so the upscaler's shaders read the luma "
                       "of its base layer";
    else if (!ok)
        r->not_drawn = "a pass that holds the picture within its range, or within the peak of the display, did not run";
    else if (!clean)
        r->not_drawn = WHY_PLACEBO_ERRORS;
    ok = ok && clean;
    r->lut_applied = ok && lut;
    /* Hades: the HDR10+ tone curve it was given mapped nothing (render()); not known for a picture that a texture
     * held (drawn by a render before, perhaps not the last one) */
    r->curve_fits = ok && r->curve_given && !r->curve_mapped && kept < 0;
    if (r->curve_noted)
        r->notes.hdr10plus_fits = r->curve_fits;
    r->base_refused = r->base_transfer && !plain && !ccm_composed && !ok ? r->base_transfer
                                                                         : DVBRIDGE_BASE_PQ;
    r->composed = !ok || plain   ? DVBRIDGE_COMPOSED_NONE
                  : ccm_composed ? DVBRIDGE_COMPOSED_CCM
                                 : DVBRIDGE_COMPOSED_RESHAPING;
    if (tunnel) {
        /* (a frame that is drawn whole, or that failed, leaves what is outside a place not known)
            */
        if (!at_once && (fills || !ok))
            r->rgb_clean = false;
        r->ready = ok;
        r->tunnel_frame = ok;
        r->packed = ok && at_once;
        /* Hades: what it leaves for the next picture (above): a copy of rgb made by the first render of
         * the same picture again into which the caller had drawn, kept until the stream ends */
        if (ok && !at_once) {
            if (repeat && !reused) {
                if (!r->rgb_kept)
                    r->rgb_kept = pl_tex_create(r->gpu, pl_tex_params(.w = r->rgb->params.w,
                        .h = r->rgb->params.h, .format = r->rgb->params.format, .sampleable = true,
                        .renderable = true, .blit_src = true, .blit_dst = true));
                r->rgb_kept_valid = false;
                if (r->rgb_kept) {
                    dvbridge_gl_drain_errors();
                    pl_tex_blit(r->gpu, pl_tex_blit_params(.src = r->rgb, .dst = r->rgb_kept));
                    r->rgb_kept_valid = glGetError() == GL_NO_ERROR;
                }
            } else if (!repeat) {
                r->rgb_kept_valid = false;
            }
            r->rgb_drawn = false;
            r->reused = reused;
            r->tunnel_picture = r->picture;
            r->reuse_ccm = ccm_composed;
            reuse_leave(r, REUSE_TUNNEL, key, blob, blob_bytes);
        }
    } else if (ok) {
        /* Keep the processing with the pixels, even across the two views of a 3D picture. */
        if (kept < 0) {
            /* sdr describes the input. Only an active SDR mapping supplies a display target. */
            const struct dvbridge_hdr10_mapping *m = &r->hdr10_mapping;
            const bool to_sdr = m->enabled && m->target == DVBRIDGE_HDR10_TARGET_SDR;
            *(direct ? &r->direct_info : &r->picture_info[into]) = (struct dvbridge_picture_info){
                .view = view,
                .upscaler = r->upscaled && up ? up->method : 0,
                .curve = r->hdr10_mapping.curve,
                .mapped = r->hdr10_mapping.enabled,
                .hdr = !sdr,
                .hdr10plus = r->curve_given,
                .fits = r->curve_fits,
                .sdr_white = to_sdr ? m->peak : 0.0f,
                .sdr_gamma = to_sdr ? (m->gamma != 0.0f ? m->gamma : m->gamma22 ? 2.2f : 2.4f) : 0.0f,
            };
        }
        /* Hades: drawn into the framebuffer: no texture holds the last picture */
        r->direct_drawn = direct != NULL;
        r->hdr10_whole = !direct;
        if (!direct)
            r->hdr10_shown = into;
        /* Hades: taken from the texture that held it, or kept with what it was drawn from */
        r->reused = kept >= 0;
        if (keyed && kept < 0)
            hdr10_hold(r, into, &held_key, held_blob, held_blob_bytes);
    }
    return ok;
}

/* Hades: a picture drawn at once into a framebuffer is taken only where OpenGL raised no error (as
 * dvbridge_render_packed()): the caller then draws it the other way */
static bool direct_clean(struct dvbridge_renderer *r, bool drawn)
{
    if (!drawn || !r->direct_drawn || glGetError() == GL_NO_ERROR)
        return drawn;
    r->not_drawn = WHY_DIRECT_GL;
    r->direct_drawn = false;
    return false;
}

bool dvbridge_render_hdr10(struct dvbridge_renderer *r, const struct pl_frame *source,
                          const void *metadata, size_t bytes, double pts, double el_pts,
                          struct dvbridge_view view, int width, int height)
{
    if (!r)
        return false;
    r->hdr10_ready = false;
    r->residual_omitted = false;
    r->residual_drawn = false;
    /* errors left by earlier, unrelated GL work are not ours, as in dvbridge_render_rgb() */
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    const bool fine = fine_gamut_table(r, false);
    r->trim_tried = false;
    r->lut_tried = false;
    r->lut_applied = false;
    r->hdr10_ready = render_hdr10(r, source, metadata, bytes, pts, el_pts, view, width, height,
                                  NULL);
    /* Hades: without the 3D LUT where a render with it failed (first, as for a plain picture:
     * dvbridge_render_plain()) */
    if (lut_retry(r, r->hdr10_ready)) {
        r->hdr10_ready = render_hdr10(r, source, metadata, bytes, pts, el_pts, view, width, height,
                                      NULL);
        lut_kept(r, r->hdr10_ready);
    }
    /* Hades: without the upscaler's shaders where a render with them failed, or did not compose the picture with
     * the composer of CCM 001 (render_hdr10()) */
    if (upscale_retry(r, r->hdr10_ready))
        r->hdr10_ready = render_hdr10(r, source, metadata, bytes, pts, el_pts, view, width, height,
                                      NULL);
    /* Hades: with the standard gamut table where the finer one could not be made */
    if (gamut_table_retry(r, fine, r->hdr10_ready)) {
        r->hdr10_ready = render_hdr10(r, source, metadata, bytes, pts, el_pts, view, width, height,
                                      NULL);
        gamut_table_kept(r, r->hdr10_ready);
    }
    /* Hades: without the trim pass where it could not be drawn */
    if (trim_retry(r, r->hdr10_ready)) {
        r->hdr10_ready = render_hdr10(r, source, metadata, bytes, pts, el_pts, view, width, height,
                                      NULL);
        trim_kept(r, r->hdr10_ready);
    }
    r->hdr10_ready = direct_clean(r, r->hdr10_ready);
    restore_gl_state(&state);
    /* (Hades: named for this render only) */
    r->picture = 0;
    r->direct = NULL;
    {
        const bool drawn = r->hdr10_ready;
        if (r->tunnel || r->direct_drawn)
            r->hdr10_ready = false;
        return drawn;
    }
}

static bool render_plain(struct dvbridge_renderer *r, const struct pl_frame *source, const struct dvbridge_plain *plain,
                         struct dvbridge_view view, int width, int height)
{
    r->headroom_again = false;
    const bool ok = render_hdr10(r, source, NULL, 0, 0.0, NAN, view, width, height, plain);
    /* Hades: what it has above white and below black goes on otherwise where libplacebo scales the picture, which is known
     * once it is drawn: one more render when that changes */
    if (!r->headroom_again)
        return ok;
    r->headroom_again = false;
    return render_hdr10(r, source, NULL, 0, 0.0, NAN, view, width, height, plain);
}

bool dvbridge_render_plain(struct dvbridge_renderer *r, const struct pl_frame *source,
                          const struct dvbridge_plain *plain, struct dvbridge_view view,
                          int width, int height)
{
    if (!r || !plain)
        return false;
    r->hdr10_ready = false;
    r->residual_omitted = false;
    r->residual_drawn = false;
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    const bool fine = fine_gamut_table(r, false);
    r->lut_tried = false;
    r->lut_applied = false;
    r->hdr10_ready = render_plain(r, source, plain, view, width, height);
    /* Hades: without the 3D LUT where a render with it failed (first: a failure of the upscaler's shaders is then
     * found by the render without the LUT, which fails too, and the LUT is kept) */
    if (lut_retry(r, r->hdr10_ready)) {
        r->hdr10_ready = render_plain(r, source, plain, view, width, height);
        lut_kept(r, r->hdr10_ready);
    }
    /* Hades: without the upscaler's shaders where a render with them failed */
    if (upscale_retry(r, r->hdr10_ready))
        r->hdr10_ready = render_plain(r, source, plain, view, width, height);
    /* Hades: with the standard gamut table where the finer one could not be made */
    if (gamut_table_retry(r, fine, r->hdr10_ready)) {
        r->hdr10_ready = render_plain(r, source, plain, view, width, height);
        gamut_table_kept(r, r->hdr10_ready);
    }
    r->hdr10_ready = direct_clean(r, r->hdr10_ready);
    restore_gl_state(&state);
    /* (Hades: named for this render only) */
    r->picture = 0;
    r->direct = NULL;
    {
        const bool drawn = r->hdr10_ready;
        if (r->tunnel || r->direct_drawn)
            r->hdr10_ready = false;
        return drawn;
    }
}

bool dvbridge_render_plain_packs(const struct dvbridge_renderer *r, struct dvbridge_view view)
{
    /* (at its own size: a scaled picture is sampled a hair apart in the two ways, and up to one of its bytes in a
     * thousand comes out different; and the pairs of pixels that share their chroma whole inside its place: the quad
     * swap of the packing takes the even one of each) */
    const float sx = view.src_x0, sy = view.src_y0;
    if (view.src_x1 - sx != (float)view.dst_width || view.src_y1 - sy != (float)view.dst_height || sx != floorf(sx) ||
        sy != floorf(sy))
        return false;
    return r && r->tunnel && r->fragment_quad && view.dst_x >= 0 && view.dst_y >= 0 && view.dst_width > 0 &&
           view.dst_height > 0 && !(view.dst_x & 1) && !(view.dst_width & 1) &&
           view.dst_x <= 3840 - view.dst_width && view.dst_y <= 2160 - view.dst_height;
}

bool dvbridge_render_plain_packed(struct dvbridge_renderer *r, const struct pl_frame *source,
                                  const struct dvbridge_plain *plain, struct dvbridge_view view,
                                  pl_tex target, bool flip)
{
    if (!r)
        return false;
    if (!source || !plain || !direct_target(target) || !dvbridge_render_plain_packs(r, view)) {
        r->ready = false;
        r->tunnel_frame = false;
        r->refused = NULL;
        r->not_drawn = "a picture of HDR over the tunnel is packed as it is drawn only into the output of the "
                       "tunnel, at its own size and an even column, on a GPU with quad operations";
        return false;
    }
    r->tunnel_into = target;
    r->tunnel_flip = flip;
    const bool drawn = dvbridge_render_plain(r, source, plain, view, 3840, 2160);
    r->tunnel_into = NULL;
    if (drawn && glGetError() != GL_NO_ERROR) {
        r->ready = false;
        r->tunnel_frame = false;
        r->not_drawn = WHY_DIRECT_GL;
    }
    return drawn && r->ready;
}

pl_tex dvbridge_render_hdr10_texture(const struct dvbridge_renderer *r)
{
    /* (a picture drawn whole is the one shown) */
    return r && r->hdr10_ready ? r->hdr10[r->hdr10_shown] : NULL;
}

pl_tex dvbridge_render_hdr10_last(const struct dvbridge_renderer *r)
{
    return r && r->hdr10_whole ? r->hdr10[r->hdr10_shown] : NULL;
}

void dvbridge_render_set_picture(struct dvbridge_renderer *r, uint64_t picture)
{
    if (r)
        r->picture = picture;
}

pl_tex dvbridge_render_texture(const struct dvbridge_renderer *r)
{
    return r && r->ready && !r->packed ? r->rgb : NULL;
}

const struct dvbridge_candidate *dvbridge_render_candidate(const struct dvbridge_renderer *r)
{
    return r && r->ready ? r->pending : NULL;
}

bool dvbridge_render_commit(struct dvbridge_renderer *r)
{
    /* Hades: a frame of HDR over the tunnel has no metadata to commit: it is shown or not */
    if (r && r->tunnel_frame)
        return r->ready;
    /* ... nor a frame of graphics alone in Low-Latency (dvbridge_render_graphics()): the one frame of
     * Low-Latency that no metadata are behind */
    if (r && r->low_latency && !r->pending)
        return r->ready;
    return r && r->ready && r->pending && dvbridge_commit(r->context, r->pending);
}

bool dvbridge_render_signal(struct dvbridge_renderer *r, const void *metadata, size_t bytes,
                            const char **why)
{
    if (why)
        *why = NULL;
    if (!r || !metadata) {
        if (why)
            *why = "no renderer, or no metadata";
        return false;
    }
    dvbridge_renderer_recover(r);
    const int w = raster_w(r), h = raster_h(r);
    const struct dvbridge_geometry whole = {w, h, 0, 0, w, h, {0, 0, 0, 0}};
    r->pending = dvbridge_prepare_why(r->serializer ? r->serializer : r->context, metadata, bytes,
                                      0.0, whole, false, false, why);
    r->tunnel_frame = false;
    r->ready = r->pending != NULL;
    /* (no picture: as for a frame drawn into its target, dvbridge_render_texture() gives none) */
    r->packed = r->ready;
    return r->ready;
}

bool dvbridge_render_residual_omitted(const struct dvbridge_renderer *r)
{
    return r && r->residual_omitted;
}

bool dvbridge_render_residual_drawn(const struct dvbridge_renderer *r)
{
    return r && r->residual_drawn;
}

int dvbridge_render_early_mask(const struct dvbridge_renderer *r, bool packed)
{
    if (!r || r->early_off)
        return 0;
    if (r->early_unusable[packed])
        return 2;
    return r->ready && r->packed == packed && r->early_mask;
}

void dvbridge_render_allow_early_mask(struct dvbridge_renderer *r, bool allow)
{
    if (r)
        r->early_off = !allow;
}

void dvbridge_render_allow_identity_planes(struct dvbridge_renderer *r, bool allow)
{
    if (r)
        r->identity_off = !allow;
}

bool dvbridge_render_identity_planes(const struct dvbridge_renderer *r)
{
    return r && r->ready && r->source && r->identity_taken;
}

int dvbridge_render_pq_tables(const struct dvbridge_renderer *r)
{
#ifdef PL_RENDERER_PQ_TABLES
    return r && r->renderer ? pl_renderer_pq_tables(r->renderer) : 0;
#else
    (void)r;
    return 0;
#endif
}

void dvbridge_render_allow_reuse(struct dvbridge_renderer *r, bool allow)
{
    if (!r)
        return;
    r->reuse_off = !allow;
    if (!allow) {
        reuse_forget(r);
        pl_tex_destroy(r->gpu, &r->rgb_kept);
    }
}

bool dvbridge_render_reused(const struct dvbridge_renderer *r)
{
    /* (Hades: or a picture of dvbridge_render_hdr10() or dvbridge_render_plain() that a texture held, which is
     * hdr10_ready, not ready) */
    return r && (r->ready || r->hdr10_ready) && r->reused;
}

void dvbridge_render_set_step(struct dvbridge_renderer *r, int level)
{
    if (r)
        r->step = level < 0 ? 0 : level >= DVBRIDGE_STEP_LEVELS ? DVBRIDGE_STEP_LEVELS - 1 : level;
}

int dvbridge_render_step(const struct dvbridge_renderer *r)
{
    return r ? r->step : 0;
}

unsigned int dvbridge_render_step_levels(const struct dvbridge_renderer *r, bool residual)
{
    /* with the residual, each level changes another filter of step_down(); without it, the
     * reshaping's level 1 still changes the upscaler of the chroma of the base layer, and of the
     * ladder of the composer of the clause only level 3 changes anything, the upscaler of the
     * composed planes */
    /* Hades: a picture scaled to the screen in the source transport, which level 1 sends converted
     * (whatever level it is drawn at, so that its ladder stays one) */
    if (r && r->scaled_source)
        return residual ? 0xfu : 0xbu;
    /* Hades: a frame with GUI elements sent converted at level 1 of the conversion under the GUI
     * (gui_converts()): the ladder of its picture, which the frames without GUI elements take in
     * the source transport, so that the format keeps one */
    if (r && r->gui_converted)
        return 0x1u;
    /* Hades: the IPT tunnel (an expert choice), whose level 3 sends the composer's YCbCr instead
     * (no conversion of its pixels): the last of the levels, and no loss of fidelity. Measured in
     * delta E ITP over I, P and T of every pixel of profile 7 pictures, the composer's YCbCr is as
     * close to the picture as IPT or closer, however a display fills in a pair's right pixel */
    const bool ipt = r && r->source && r->ipt_wanted && dvbridge_source_can_ipt(r->source_packer) &&
                     r->source_params.affine;
    if (residual)
        return r && r->source ? (ipt ? 0xfu : 0x7u) : 0xfu;
    /* Hades: the source transport scales up no composed plane (its last picture went out so) */
    if (r && r->source)
        return ipt ? 0x9u : 0x1u;
    /* Hades: a picture made larger as it is mapped to a display, which level 1 maps first (mapped_first()) */
    return (r && !r->legacy_composer ? 0x9u : 0x3u) | (r && r->enlarges ? 0x2u : 0u);
}

bool dvbridge_render_ccm_composer(const struct dvbridge_renderer *r)
{
    return r && !r->legacy_composer;
}

void dvbridge_render_use_ccm_composer(struct dvbridge_renderer *r, bool use)
{
    if (r)
        r->legacy_composer = !use;
}

void dvbridge_render_set_base_transfer(struct dvbridge_renderer *r, int transfer)
{
    if (r)
        r->base_transfer = transfer == DVBRIDGE_BASE_SDR || transfer == DVBRIDGE_BASE_HLG ||
                                   transfer == DVBRIDGE_BASE_HLG_TO_PQ
                               ? transfer
                               : DVBRIDGE_BASE_PQ;
}

void dvbridge_render_use_mmr_table(struct dvbridge_renderer *r, bool use)
{
    if (r)
        r->mmr_table = use;
}

void dvbridge_render_use_mmr_integers(struct dvbridge_renderer *r, bool use)
{
    if (r)
        r->mmr_integers = use;
}

bool dvbridge_render_mmr_table(const struct dvbridge_renderer *r)
{
#ifdef PL_DOVI_CCM_MMR_TABLE
    return r && r->mmr_table;
#else
    (void)r;
    return false;
#endif
}

int dvbridge_render_composed(const struct dvbridge_renderer *r)
{
    return r ? r->composed : DVBRIDGE_COMPOSED_NONE;
}

int dvbridge_render_base_refused(const struct dvbridge_renderer *r)
{
    return r ? r->base_refused : DVBRIDGE_BASE_PQ;
}

struct dvbridge_renderer *dvbridge_renderer_create_reference(pl_gpu gpu, pl_log log)
{
    /* (Hades: its source transport without quad operations, which are to give the same bytes) */
    struct dvbridge_renderer *r = create_renderer(gpu, log, true, true);
    if (r) {
        r->early_off = true;
        r->all_rows = true;
    }
    return r;
}

/* Hades: a framebuffer of the target, filled with a value that no transport pixel has: the green
 * byte is the high bits of a luma code, which is 256 at the least (16), never 0 */
static void fill_unwritten(unsigned framebuffer)
{
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, 3840, 2160);
    glClearColor(1.0f, 0.0f, 1.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

bool dvbridge_render_reference(struct dvbridge_renderer *ref, const struct dvbridge_renderer *main,
                               const struct pl_frame *source, const void *metadata, size_t bytes,
                               double pts, double el_pts, struct dvbridge_geometry geometry,
                               bool direct, pl_tex target, unsigned framebuffer,
                               struct dvbridge_gl_packer *packer, unsigned *packets)
{
    if (packets)
        *packets = 0;
    if (!ref || !main || ref == main || !framebuffer || (direct ? !target : !packer))
        return false;
    /* Nothing of what a renderer keeps from one frame to the next: no frame of libplacebo's, no
     * hook that it turned off, no candidate, nothing learnt of the bars written first; the area
     * outside the active picture written with the rest. The metadata, the transport state and what
     * chooses another picture on purpose (the fidelity step-down level, the composer) are those of
     * the renderer whose frame this checks. */
    dvbridge_renderer_recover(ref);
    ref->early_off = true;
    ref->early_unusable[0] = ref->early_unusable[1] = false;
    ref->early_failures[0] = ref->early_failures[1] = 0;
    ref->rgb_clean = false;
    ref->step = main->step;
    ref->legacy_composer = main->legacy_composer;
    /* (Hades: and every term of the MMR evaluated in the shader, whatever main does: the table is to
     * give the same bytes, which this then checks, dvbridge_render_use_mmr_table()) */
    ref->mmr_table = false;
    /* (Hades: the transfer of the base layer: as main's pictures have it) */
    ref->base_transfer = main->base_transfer;
    /* the transport: the source transport, or converted (it changes the bytes on
     * purpose). The source transport's switches that are to give the same bytes are off: the rows
     * of the bars left out of the composition (with Opt1: early_off) and the chroma rows and
     * columns that the transport does not read (all_rows). */
    ref->source_wanted = main->source_wanted;
    ref->ipt_wanted = main->ipt_wanted;
    ref->all_rows = true;
    ref->serializer = main->context;
    /* Hades: Low-Latency and its pattern change the picture on purpose: as main has them */
    ref->low_latency = main->low_latency;
    ref->ll_pattern = main->ll_pattern;
    ref->ll_mapping = main->ll_mapping;
    /* (Hades: and the HDR10+ tone curve of its picture, where it maps the picture by it, unless main found that
     * this GPU does not draw it) */
    ref->ll_hdr10plus = main->ll_hdr10plus;
    ref->ll_curve_failed = main->ll_curve_failed;
    /* (Hades: and the 3D LUT of the display, which changes its picture on purpose, unless main found that this GPU
     * does not draw it; ref's table is a GPU object of its own) */
    if (memcmp(&ref->lut, &main->lut, sizeof(ref->lut)))
        dvbridge_render_set_luts(ref, &main->lut);
    ref->lut_failed = main->lut_failed;
    ref->lut_half = main->lut_half;
    /* (and the gamut table of its mapping, which changes the picture on purpose) */
    ref->gamut_asked = main->gamut_asked;
    ref->gamut_fine_failed = main->gamut_fine_failed;
    /* (Hades: and the black lifted, which changes the bytes on purpose) */
    ref->black_lift = main->black_lift;
    /* (Hades: and the upscaler of a picture of Dolby Vision, which changes the bytes on purpose, unless main found
     * that this GPU does not draw it or that its picture was not composed) */
    if (ref->upscaler != main->upscaler)
        dvbridge_render_set_upscaler(ref, main->upscaler);
    ref->upscale_failed = main->upscale_failed;
    ref->upscale_uncomposed = main->upscale_uncomposed;
    /* (Hades: and more brightness, whose curve comes with main's metadata, for the reuse key) */
    ref->brighter = main->brighter;
    ref->brighter_start = main->brighter_start;
    ref->brighter_held = main->brighter_held;
    ref->display_peak = main->display_peak;
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    bool ok;
    if (direct) {
        /* a pixel that the render does not write reads as no transport pixel does */
        fill_unwritten(framebuffer);
        ok = dvbridge_render_packed(ref, source, metadata, bytes, pts, el_pts, geometry, target, true);
    } else {
        /* the whole picture black first, also where the render is to write it all */
        pl_tex_clear(ref->gpu, ref->rgb, (float[4]){0, 0, 0, 1});
        ok = dvbridge_render_rgb(ref, source, metadata, bytes, pts, el_pts, geometry);
        fill_unwritten(framebuffer);
        /* packed in its transport: by packer where it goes out converted. Nothing is drawn over
         * its picture (a frame with GUI elements is not checked): the film's active area */
        ok = ok && dvbridge_render_pack(ref, packer, framebuffer, 3840, 2160, true,
                                        DVBRIDGE_COVER_NONE);
    }
    if (ok && packets && !ref->low_latency)
        dvbridge_packets(ref->pending, packets);
    ref->serializer = NULL;
    restore_gl_state(&state);
    return ok && glGetError() == GL_NO_ERROR;
}

bool dvbridge_render_aside(struct dvbridge_renderer *aside, const struct dvbridge_renderer *main,
                           const struct pl_frame *source, const void *metadata, size_t bytes,
                           const struct dvbridge_plain *plain, double pts, double el_pts,
                           const struct dvbridge_hdr10_mapping *mapping, struct dvbridge_view view,
                           int width, int height)
{
    /* (a renderer of dvbridge_renderer_create_hdr10(): no transport picture) */
    if (!aside || !main || aside == main || aside->rgb || aside->tunnel)
        return false;
    /* what of main chooses another picture on purpose, as dvbridge_render_reference() takes it: the
     * fidelity step-down level, the composer and its MMR table and the gamut table (the transfer of the
     * base layer is the picture's, the caller's); Low-Latency is a way of native output, which this
     * never is */
    aside->step = main->step;
    aside->legacy_composer = main->legacy_composer;
    aside->mmr_table = main->mmr_table;
    aside->mmr_integers = main->mmr_integers;
    aside->gamut_asked = main->gamut_asked;
    aside->gamut_fine_failed = main->gamut_fine_failed;
    aside->low_latency = false;
    /* one texture of its own (its picture is read once, by what is queued after this render, and never shown
     * again): drawn over each time, no second one made to keep the one before */
    aside->hdr10_whole = false;
    /* the picture as it would go out with the mapping given: main's 3D LUT and upscaler too, unless
     * main found that this GPU does not draw them; the picture as composed: neither */
    const bool mapped = mapping && mapping->enabled;
    const struct dvbridge_lut_chain none = {{NULL}}, *lut = mapped ? &main->lut : &none;
    if (memcmp(&aside->lut, lut, sizeof(aside->lut)))
        dvbridge_render_set_luts(aside, lut);
    aside->lut_failed = mapped && main->lut_failed;
    const struct dvbridge_upscaler *upscaler = mapped ? main->upscaler : NULL;
    if (aside->upscaler != upscaler)
        dvbridge_render_set_upscaler(aside, upscaler);
    aside->upscale_failed = mapped && main->upscale_failed;
    aside->upscale_uncomposed = mapped && main->upscale_uncomposed;
    /* (set where it changed: a mapping set makes its gamut table ahead) */
    if (mapped ? !aside->hdr10_mapping.enabled || !dvbridge_hdr10_mapping_same(&aside->hdr10_mapping, mapping)
               : aside->hdr10_mapping.enabled) {
        if (!dvbridge_render_hdr10_mapping(aside, mapped ? mapping : NULL))
            return false;
    }
    return plain ? dvbridge_render_plain(aside, source, plain, view, width, height)
                 : dvbridge_render_hdr10(aside, source, metadata, bytes, pts, el_pts, view, width, height);
}

/* Hades: what dvbridge_render_warm() keeps of the renderer while it draws */
struct kept_state {
    struct dvbridge_candidate *pending;
    bool ready, packed, early_mask, residual_omitted, residual_drawn, early_unusable[2];
    unsigned char early_failures[2];
    int step;
    unsigned noted, fresh;
    struct dvbridge_render_notes notes;
    bool source;
    const char *source_why;
    bool scaled_source;
    struct dvbridge_geometry geometry;
    unsigned drawn_gui;
    int drawn_w, drawn_h;
};

static void keep_state(struct dvbridge_renderer *r, struct kept_state *k)
{
    /* Hades: (what is to be drawn over the next frame is not drawn over these) */
    k->drawn_gui = r->drawn_gui;
    k->drawn_w = r->drawn_w;
    k->drawn_h = r->drawn_h;
    r->drawn_gui = 0;
    k->pending = r->pending;
    r->pending = NULL;
    k->ready = r->ready;
    k->packed = r->packed;
    k->early_mask = r->early_mask;
    k->residual_omitted = r->residual_omitted;
    k->residual_drawn = r->residual_drawn;
    for (int i = 0; i < 2; ++i) {
        k->early_unusable[i] = r->early_unusable[i];
        k->early_failures[i] = r->early_failures[i];
    }
    k->step = r->step;
    k->noted = r->noted;
    k->fresh = r->fresh;
    k->notes = r->notes;
    k->source = r->source;
    k->source_why = r->source_why;
    k->scaled_source = r->scaled_source;
    k->geometry = r->geometry;
}

/* Hades: what a render of the warm-up left (libplacebo's errors and hooks turned off, OpenGL errors)
 * into the report, before it is cleared: it was cleared without a record. libplacebo logged its own
 * when they happened (within the bridge's limit on its messages); the OpenGL errors were never
 * logged, and the window system's look for errors after the warm-up found none left. */
static void take_warm_errors(struct dvbridge_renderer *r, struct dvbridge_warm_report *done)
{
    const struct pl_render_errors errors = pl_renderer_get_errors(r->renderer);
    done->placebo_errors |= (unsigned)errors.errors;
    done->disabled_hooks += (unsigned)errors.num_disabled_hooks;
    for (int i = 0; i < 16; ++i) {
        const GLenum error = glGetError();
        if (error == GL_NO_ERROR)
            break;
        if (!done->gl_errors++)
            done->gl_first = (unsigned)error;
    }
}

static void give_back_state(struct dvbridge_renderer *r, const struct kept_state *k)
{
    dvbridge_candidate_destroy(r->pending);
    r->pending = k->pending;
    r->ready = k->ready;
    r->packed = k->packed;
    r->early_mask = k->early_mask;
    r->residual_omitted = k->residual_omitted;
    r->residual_drawn = k->residual_drawn;
    for (int i = 0; i < 2; ++i) {
        r->early_unusable[i] = k->early_unusable[i];
        r->early_failures[i] = k->early_failures[i];
    }
    r->step = k->step;
    r->noted = k->noted;
    r->fresh = k->fresh;
    r->notes = k->notes;
    r->source = k->source;
    r->source_why = k->source_why;
    r->scaled_source = k->scaled_source;
    r->geometry = k->geometry;
    r->drawn_gui = k->drawn_gui;
    r->drawn_w = k->drawn_w;
    r->drawn_h = k->drawn_h;
    /* (the picture that these made is not the frames') */
    dvbridge_source_forget(r->source_packer);
    /* the picture was drawn into: what is outside the place of the next one is not known to be
     * black (it is cleared then, which writes the same bytes) */
    r->rgb_clean = false;
    /* (Hades: and what these left is not taken by the frames: render()) */
    reuse_forget(r);
    /* a render of these that failed leaves nothing turned off for the frames */
    pl_renderer_reset_errors(r->renderer, NULL);
    dvbridge_gl_drain_errors();
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int dvbridge_render_warm(struct dvbridge_renderer *r, const struct pl_frame *source,
                         const void *metadata, size_t bytes, double pts, double el_pts,
                         struct dvbridge_geometry geometry, unsigned levels, pl_tex scanout,
                         struct dvbridge_gl_packer *packer, unsigned framebuffer, double budget_ms,
                         struct dvbridge_warm_report *report)
{
    struct dvbridge_warm_report done = {0};
    if (!r || !source || !metadata || !rgb_here(r)) {
        if (report)
            *report = done;
        return 0;
    }
    const double start = now_ms();
    struct kept_state kept;
    keep_state(r, &kept);
    /* The frame as it comes, and, when it has the residual of an enhancement layer, without it:
     * as it is drawn while the decoder resynchronizes the layer after a seek */
    struct pl_frame bare = *source;
    bare.enhancement_layer = NULL;
    const bool paired = source->enhancement_layer && isfinite(el_pts) && fabs(pts - el_pts) < 0.00001;
    struct dvbridge_color mapped;
    bool omitted = false;
    const bool residual = paired && dvbridge_map_color(&mapped, metadata, bytes, true, &omitted) &&
                          mapped.dovi.nlq_active;
    /* the level that the frames are drawn at first, then the others that they can be drawn at,
     * the nearest first */
    levels = (levels | 1u << kept.step) & ((1u << DVBRIDGE_STEP_LEVELS) - 1);
    int order[DVBRIDGE_STEP_LEVELS], n = 0;
    order[n++] = kept.step;
    for (int d = 1; d < DVBRIDGE_STEP_LEVELS; ++d) {
        if (kept.step + d < DVBRIDGE_STEP_LEVELS)
            order[n++] = kept.step + d;
        if (kept.step - d >= 0)
            order[n++] = kept.step - d;
    }
    /* Without a residual, every level above 1 draws what level 1 draws (no plane of a layer is
     * scaled up: dvbridge_render_step_levels()): one of them is made, the first of the order. (The
     * source transport scales up no composed plane either: once the first render says that the
     * frame goes out so, the levels are those that change anything there, as the frames take them:
     * CDVStepDown::Effective()) */
    unsigned changes = dvbridge_render_step_levels(r, false);
    unsigned bare_done = 0;
    bool packed_once = false, transport_known = false;
    for (int i = 0; i < n; ++i) {
        const int level = order[i];
        if (!(levels & (1u << level)))
            continue;
        for (int form = 0; form < (residual ? 2 : 1); ++form) {
            /* form 1: the frame without its layer */
            const bool bare_form = form == 1;
            if (!residual || bare_form) {
                int same = level;
                while (same > 0 && !(changes & (1u << same)))
                    --same;
                if (bare_done & (1u << same))
                    continue;
                bare_done |= 1u << same;
            }
            for (int way = 0; way < 2; ++way) {
                /* the direct way: the converted transport's needs quad operations; the source
                 * transport's does not (the last render says which this frame goes out in) */
                if (way == 1 && !(scanout && (r->fragment_quad || r->source)))
                    continue;
                ++done.asked;
                if (now_ms() - start >= budget_ms) {
                    ++done.left;
                    continue;
                }
                r->step = level;
                const struct pl_frame *frame = bare_form ? &bare : source;
                const double frame_el = bare_form ? (double)NAN : el_pts;
                bool ok;
                if (way == 0) {
                    ok = dvbridge_render_rgb(r, frame, metadata, bytes, pts, frame_el, geometry);
                    if (ok && packer && !packed_once) {
                        /* and the packing of a composed picture, once, in its transport: into the
                         * target of the frames, which the first one writes whole. With what is
                         * over the bars measured, as with the GUI over the picture: the program of
                         * that measurement is made too (the packer's are the same either way) */
                        packed_once = dvbridge_render_pack(r, packer, framebuffer, raster_w(r), raster_h(r), true,
                                                           DVBRIDGE_COVER_MEASURE);
                    }
                } else {
                    ok = dvbridge_render_packed(r, frame, metadata, bytes, pts, frame_el, geometry,
                                                scanout, true);
                }
                /* each one waited for, so that the time is the time it took */
                glFinish();
                done.made += ok;
                done.failed += !ok;
                if (!ok && !done.first_failed)
                    done.first_failed = r->refused ? r->refused : r->not_drawn;
                take_warm_errors(r, &done);
                pl_renderer_reset_errors(r->renderer, NULL);
                if (ok && !transport_known) {
                    transport_known = true;
                    if (r->source) {
                        levels &= dvbridge_render_step_levels(r, residual) | 1u << kept.step;
                        changes = dvbridge_render_step_levels(r, false);
                    }
                }
            }
        }
    }
    /* Hades: a picture whose frames with GUI elements go out converted at level 1 of the conversion
     * under the GUI (gui_converts()): that way too, composed and packed once, so that the first
     * such frame does not make its programs (it comes when the frames are already late) */
    if (transport_known && !residual && r->gui_convertible && r->gui_level < 1) {
        ++done.asked;
        if (now_ms() - start >= budget_ms)
            ++done.left;
        else {
            const int level = r->gui_level;
            r->gui_level = 1;
            r->step = kept.step;
            const bool ok =
                dvbridge_render_rgb(r, source, metadata, bytes, pts, el_pts, geometry) &&
                (!packer || dvbridge_render_pack(r, packer, framebuffer, raster_w(r), raster_h(r), true,
                                                 DVBRIDGE_COVER_MEASURE));
            r->gui_level = level;
            glFinish();
            done.made += ok;
            done.failed += !ok;
            if (!ok && !done.first_failed)
                done.first_failed = r->refused ? r->refused : r->not_drawn;
            take_warm_errors(r, &done);
            pl_renderer_reset_errors(r->renderer, NULL);
        }
    }
    /* (what the packing of the composed picture left, after the last render) */
    take_warm_errors(r, &done);
    give_back_state(r, &kept);
    done.ms = now_ms() - start;
    if (report)
        *report = done;
    return done.made;
}

void dvbridge_render_use_source_transport(struct dvbridge_renderer *r, bool use)
{
    if (r)
        r->source_wanted = use;
}

bool dvbridge_render_set_raster(struct dvbridge_renderer *r, int width, int height)
{
    if (!r || !dvbridge_set_raster(r->context, width, height))
        return false;
    const bool small = width == 1920;
    if (r->raster_1080 != small) {
        r->raster_1080 = small;
        /* (nothing of a frame of the other raster is shown or taken again) */
        dvbridge_renderer_recover(r);
        r->rgb_clean = false;
        reuse_forget(r);
        if (small) {
            r->low_latency = false;
            r->tunnel = r->tunnel_frame = false;
        }
    }
    return true;
}

void dvbridge_render_use_ipt(struct dvbridge_renderer *r, bool use)
{
    if (r)
        r->ipt_wanted = use;
}

bool dvbridge_render_ipt(const struct dvbridge_renderer *r)
{
    return r && r->ready && r->source && r->ipt;
}

void dvbridge_render_use_compute_rows(struct dvbridge_renderer *r, bool use)
{
    if (r)
        dvbridge_source_compute_rows(r->source_packer, use);
}

void dvbridge_render_use_fragment_rows(struct dvbridge_renderer *r, bool use)
{
    if (r)
        dvbridge_source_fragment_rows(r->source_packer, use);
}

bool dvbridge_render_compute_rows_usable(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_compute_rows_usable(r->source_packer);
}

bool dvbridge_render_compute_ipt_usable(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_ipt_compute_usable(r->source_packer);
}

bool dvbridge_render_ipt_computed(const struct dvbridge_renderer *r)
{
    return dvbridge_render_ipt(r) && dvbridge_source_ipt_computed(r->source_packer);
}

bool dvbridge_render_can_ipt(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_can_ipt(r->source_packer);
}

unsigned dvbridge_render_source_quad(const struct dvbridge_renderer *r)
{
    return r ? dvbridge_source_quad(r->source_packer) : 0u;
}

bool dvbridge_render_rows_computed(const struct dvbridge_renderer *r)
{
    return r && r->ready && r->source && dvbridge_source_rows_computed(r->source_packer);
}

void dvbridge_render_send_trims(struct dvbridge_renderer *r, bool send)
{
    if (r)
        dvbridge_set_trims(r->context, send);
}

void dvbridge_render_set_own_metadata(struct dvbridge_renderer *r, bool own)
{
    if (r) {
        r->own_metadata = own;
        dvbridge_set_own_metadata(r->context, own);
    }
}

void dvbridge_render_set_black_step(struct dvbridge_renderer *r, int step)
{
    if (r)
        dvbridge_set_black_step(r->context, step);
}

void dvbridge_render_set_black_lift(struct dvbridge_renderer *r, int lift)
{
    if (r)
        r->black_lift = lift < 0 ? 0u : lift > DVBRIDGE_BLACK_LIFT_MAX ? DVBRIDGE_BLACK_LIFT_MAX : (unsigned)lift;
}

/* Hades: more brightness as the serializer is told it: in standard output only. A picture of Low-Latency is mapped
 * to the display and sends no metadata: nothing of it is taken up (brighter_codes()), and so neither its level 1
 * block nor its trims are made otherwise, nor is a scene said to be taken up (dvbridge_candidate_reading()). */
static void brighter_to_serializer(struct dvbridge_renderer *r)
{
    dvbridge_set_brighter(r->context, r->low_latency ? DVBRIDGE_BRIGHTER_OFF : r->brighter);
    dvbridge_set_brighter_shape(r->context, r->brighter_start, r->brighter_held);
}

void dvbridge_render_set_brighter(struct dvbridge_renderer *r, int mode)
{
    if (!r)
        return;
    r->brighter = mode == DVBRIDGE_BRIGHTER_HIGHLIGHTS || mode == DVBRIDGE_BRIGHTER_MIDTONES ? mode
                                                                                         : DVBRIDGE_BRIGHTER_OFF;
    brighter_to_serializer(r);
}

void dvbridge_render_set_brighter_shape(struct dvbridge_renderer *r, int start, int held)
{
    if (!r)
        return;
    /* (as steps, so that two values of one step are one key: dvbridge_brighter_start_step()) */
    r->brighter_start = DVBRIDGE_BRIGHTER_START_MIN +
                        (int)dvbridge_brighter_start_step(start) * DVBRIDGE_BRIGHTER_START_STEP;
    r->brighter_held = (int)dvbridge_brighter_held_step(held) * DVBRIDGE_BRIGHTER_HELD_STEP;
    if (r->brighter_start == DVBRIDGE_BRIGHTER_START_MIN)
        r->brighter_start = 0;
    brighter_to_serializer(r);
}

void dvbridge_render_set_form(struct dvbridge_renderer *r, int l5, unsigned form)
{
    if (r)
        dvbridge_set_form(r->context, l5, form);
}

void dvbridge_render_add_cm40_default(struct dvbridge_renderer *r, bool add)
{
    if (r)
        dvbridge_set_cm40_default(r->context, add);
}

void dvbridge_render_refresh_all(struct dvbridge_renderer *r, bool all)
{
    if (r)
        dvbridge_set_refresh_all(r->context, all);
}

void dvbridge_render_set_cm40(struct dvbridge_renderer *r, int mode, unsigned display_peak_pq)
{
    if (!r)
        return;
    dvbridge_set_cm40(r->context, mode, display_peak_pq);
    /* (Hades: the peak that the curve of more brightness is made with, for the reuse key) */
    r->display_peak = display_peak_pq;
}

void dvbridge_render_ignore_l5(struct dvbridge_renderer *r, unsigned video, const unsigned offsets[4],
                               const char *why)
{
    if (r)
        dvbridge_ignore_l5(r->context, video, offsets, why);
}

void dvbridge_render_l5_of_picture(struct dvbridge_renderer *r, unsigned video, bool on)
{
    if (r)
        dvbridge_l5_of_picture(r->context, video, on);
}

void dvbridge_render_set_cm40_video(struct dvbridge_renderer *r, unsigned video, bool menus,
                                    const struct dvbridge_cm40_decision *known)
{
    if (r)
        dvbridge_set_cm40_video(r->context, video, menus, known);
}

bool dvbridge_render_cm40_decision(const struct dvbridge_renderer *r, struct dvbridge_cm40_decision *decision)
{
    return r && dvbridge_get_cm40_decision(r->context, decision);
}

void dvbridge_render_set_window(struct dvbridge_renderer *r, pl_tex window)
{
    if (r)
        r->window = window;
}

void dvbridge_render_set_drawn(struct dvbridge_renderer *r, unsigned gui, int width, int height)
{
    if (!r)
        return;
    r->drawn_gui = gui;
    r->drawn_w = width;
    r->drawn_h = height;
}

void dvbridge_render_set_gui_in_place(struct dvbridge_renderer *r, float peak, float gamma)
{
    if (r) {
        r->inplace_peak = peak;
        r->inplace_gamma = gamma;
    }
}

void dvbridge_render_set_gui_in_place_standard(struct dvbridge_renderer *r, float peak, float gamma)
{
    if (r) {
        r->std_inplace_peak = peak;
        r->std_inplace_gamma = gamma;
    }
}

bool dvbridge_render_gui_in_place(const struct dvbridge_renderer *r)
{
    /* Hades: (Low-Latency: composited by the packer of the converted transport,
     * dvbridge_render_rgb()) */
    if (r && r->ready && r->low_latency && !r->packed && !r->source && !r->tunnel_frame &&
        r->ll_gui)
        return true;
    /* Hades: (standard Dolby Vision, a frame that goes out converted: so too, as it packs it with its
     * metadata) */
    if (r && r->ready && !r->low_latency && !r->packed && !r->source && !r->tunnel_frame &&
        r->std_gui)
        return true;
    return r && r->ready && r->source && dvbridge_source_gui_in_placed(r->source_packer);
}

bool dvbridge_render_kept(const struct dvbridge_renderer *r)
{
    return r && r->rgb_kept;
}

bool dvbridge_render_can_cover_gui(const struct dvbridge_renderer *r)
{
    return r && (!r->source_packer || dvbridge_source_can_cover_gui(r->source_packer));
}

bool dvbridge_render_can_cover_placed(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_can_cover_placed(r->source_packer);
}

bool dvbridge_render_can_gui_in_place(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_can_gui_in_place(r->source_packer);
}

bool dvbridge_render_tiles_request(struct dvbridge_renderer *r, unsigned serial)
{
    return r && r->ready && r->source && dvbridge_source_tiles_request(r->source_packer, serial);
}

int dvbridge_render_tiles_poll(struct dvbridge_renderer *r, uint8_t *mask, unsigned *serial)
{
    return r && r->source_packer ? dvbridge_source_tiles_poll(r->source_packer, mask, serial) : -1;
}

void dvbridge_render_use_gui_cache(struct dvbridge_renderer *r, bool use)
{
    if (r)
        dvbridge_source_gui_cache(r->source_packer, use);
}

bool dvbridge_render_gui_cache_usable(const struct dvbridge_renderer *r)
{
    return r && dvbridge_source_gui_cache_usable(r->source_packer);
}

void dvbridge_render_set_drawn_key(struct dvbridge_renderer *r, uint64_t key)
{
    if (r)
        r->drawn_key = key;
}

void dvbridge_render_gui_cache_check(struct dvbridge_renderer *r, bool check)
{
    if (r)
        dvbridge_source_gui_cache_check(r->source_packer, check);
}

bool dvbridge_render_gui_cache_tiles(struct dvbridge_renderer *r, unsigned counts[4])
{
    return r && dvbridge_source_gui_cache_tiles(r->source_packer, counts);
}

bool dvbridge_render_gui_cache_read(struct dvbridge_renderer *r, unsigned counts[2])
{
    return r && dvbridge_source_gui_cache_read(r->source_packer, counts);
}

bool dvbridge_render_complete(struct dvbridge_renderer *r)
{
    /* Hades: Low-Latency, whose picture is always whole: a GUI that the packer was to composite is
     * composited over the picture by the caller instead, after what is drawn into it now (PQ
     * subtitles, which the GUI covers), as before (dvbridge_render_gui_in_place() then says so) */
    if (r && r->low_latency && r->ll_gui) {
        r->ll_gui = 0;
        return true;
    }
    /* Hades: so too with standard Dolby Vision, a frame that goes out converted, whose picture is
     * whole as well */
    if (r && !r->low_latency && r->std_gui) {
        r->std_gui = 0;
        return true;
    }
    /* only the composed way of the source transport makes its picture in tiles */
    if (!r || !r->ready || r->packed || !r->source || !r->source_packer)
        return true;
    unsigned margins[4], fbo = 0;
    if (!r->pending || !dvbridge_active_area(r->pending, margins))
        return false;
    pl_opengl_unwrap(r->gpu, r->rgb, NULL, NULL, &fbo);
    r->rgb_drawn = true;
    /* (Hades: the luma at the size it is packed at, render_source()) */
    return fbo && r->pack_luma &&
           dvbridge_source_complete(r->source_packer, transport_params(r), r->pack_luma,
                                    r->pack_w, r->pack_h, r->pack_x, r->pack_y, margins,
                                    fbo);
}

bool dvbridge_render_source(const struct dvbridge_renderer *r, const char **why)
{
    if (why)
        *why = r && r->ready && !r->source ? r->source_why : NULL;
    return r && r->ready && r->source;
}

bool dvbridge_render_source_planes(const struct dvbridge_renderer *r, unsigned textures[2])
{
    if (!r || !r->ready || !r->source || !textures || r->own_luma == LUMA_CODES)
        return false;
    for (int i = 0; i < 2; ++i)
        textures[i] = pl_opengl_unwrap(r->gpu, r->planes[i], NULL, NULL, NULL);
    return textures[0] && textures[1];
}

/* the narrow range of ITU-R BT.2100 at 12 bits, luma 256 to 3760 and chroma 2048 +- 1792, with the matrix of BT.2020 for
 * non-constant luminance: the converted transport, Low-Latency and HDR over the tunnel (dvbridge_gl_pack.c, and
 * pack_active_area() above) */
static void converted_sent(struct dvbridge_sent *sent)
{
    const float y = 4096.0f / 3504.0f, c = 4096.0f / 3584.0f;
    const float kr = 0.2627f, kb = 0.0593f, kg = 1.0f - kr - kb;
    const float to_rgb[9] = {
        y, 0.0f, c * 2.0f * (1.0f - kr),
        y, -c * 2.0f * (1.0f - kb) * kb / kg, -c * 2.0f * (1.0f - kr) * kr / kg,
        y, c * 2.0f * (1.0f - kb), 0.0f,
    };
    memcpy(sent->to_rgb, to_rgb, sizeof(to_rgb));
    sent->offset[0] = 256.0f / 4096.0f;
    sent->offset[1] = sent->offset[2] = 0.5f;
    sent->affine = 1;
    sent->black[0] = 256;
    sent->black[1] = sent->black[2] = 2048;
}

bool dvbridge_render_sent(const struct dvbridge_renderer *r, struct dvbridge_sent *sent)
{
    if (!sent)
        return false;
    memset(sent, 0, sizeof(*sent));
    if (!r || !r->ready)
        return false;
    sent->raster[0] = sent->active[2] = sent->picture[2] = raster_w(r);
    sent->raster[1] = sent->active[3] = sent->picture[3] = raster_h(r);
    const struct dvbridge_source_params *tp = r->source ? transport_params(r) : NULL;
    if (tp) {
        if (tp->bits != 12)
            return false;
        memcpy(sent->to_rgb, tp->ycc_forward, sizeof(sent->to_rgb));
        memcpy(sent->offset, tp->offset, sizeof(sent->offset));
        memcpy(sent->lms, tp->lms_forward, sizeof(sent->lms));
        memcpy(sent->black, tp->black, sizeof(sent->black));
        sent->affine = tp->affine;
    } else
        converted_sent(sent);
    sent->packed = r->packed;
    if (r->packed)
        return true;
    /* (as the packing of each of them does: source_pack(), dvbridge_render_pack()) */
    if (!r->low_latency && !r->tunnel_frame) {
        const unsigned black = sent->black[0] > 0 ? (unsigned)sent->black[0] : 0u;
        sent->black_lift = r->black_lift;
        if (sent->to_rgb[0] > 0.0f)
            brighter_codes(r, black, tp ? 4096.0 / (double)tp->ycc_forward[0] : 3504.0, sent->brighter);
    }
    if (!tp) {
        sent->rgb = r->rgb ? pl_opengl_unwrap(r->gpu, r->rgb, NULL, NULL, NULL) : 0;
        return sent->rgb != 0;
    }
    unsigned margins[4];
    if (!r->pending || !dvbridge_active_area(r->pending, margins))
        return false;
    sent->picture[0] = r->pack_x;
    sent->picture[1] = r->pack_y;
    sent->picture[2] = r->pack_w;
    sent->picture[3] = r->pack_h;
    sent->luma = r->pack_luma;
    sent->rows = dvbridge_source_rows_texture(r->source_packer, r->pack_w, r->pack_h, r->pack_x, r->pack_y, margins,
                                              sent->active);
    return sent->luma && sent->rows;
}

void dvbridge_render_gui_level(struct dvbridge_renderer *r, int level)
{
    if (r) {
        r->gui_level = level < 0 ? 0 : level > 2 ? 2 : level;
        dvbridge_source_gui_level(r->source_packer, level);
    }
}

int dvbridge_render_gui_top(const struct dvbridge_renderer *r)
{
    if (r && r->ready && r->source && !transport_params(r)->affine)
        return dvbridge_source_gui_top(r->source_packer);
    /* Hades: a picture whose frames with GUI elements go out converted at level 1 (gui_converts()) */
    return r && r->ready && r->gui_convertible ? 1 : 0;
}

bool dvbridge_render_gui_converts(const struct dvbridge_renderer *r)
{
    return r && r->ready && r->gui_convertible;
}

int dvbridge_render_gui_drawn(const struct dvbridge_renderer *r)
{
    return r ? r->gui_drawn : 0;
}

void dvbridge_render_gui_release(struct dvbridge_renderer *r)
{
    if (r)
        dvbridge_source_gui_release(r->source_packer);
}

void dvbridge_render_gui_targets(const struct dvbridge_renderer *r, unsigned names[2])
{
    dvbridge_source_gui_targets(r ? r->source_packer : NULL, names);
}

bool dvbridge_render_direct_fits(const struct dvbridge_renderer *r, struct dvbridge_geometry g)
{
    if (!r || r->raster_1080)
        return false;
    /* (Hades: Low-Latency goes out in the layout of the converted transport: packed as it is drawn where the GPU has
     * the quad operations that this takes, a picture that fills the raster) */
    if (r->low_latency)
        return r->fragment_quad && !g.x && !g.y && g.width == 3840 && g.height == 2160;
    if (!g.x && !g.y && g.width == 3840 && g.height == 2160)
        return true;
    /* the source transport packs a picture drawn at its own size anywhere on the raster (Hades: or
     * scaled up, where it scales it) */
    return r->source_wanted && r->source_packer && !r->legacy_composer &&
           (!scaled(g) || dvbridge_render_source_scales(r, g));
}

bool dvbridge_render_own_size(struct dvbridge_geometry g) { return !scaled(g); }

bool dvbridge_render_source_scales(const struct dvbridge_renderer *r, struct dvbridge_geometry g)
{
    float v[4];
    return r && !r->raster_1080 && r->source_wanted && r->source_packer && !r->legacy_composer && scaled(g) &&
           dvbridge_source_can_scale(r->source_packer) &&
           dvbridge_source_scale_covers(g.source_width, g.source_height, view_of(&g, v), g.width,
                                        g.height, NULL);
}

void dvbridge_render_set_cover_box(struct dvbridge_renderer *r, const int box[4], bool supposed)
{
    if (!r)
        return;
    for (int i = 0; i < 4; i++)
        r->cover_box[i] = box ? box[i] : 0;
    r->cover_supposed = supposed;
}

void dvbridge_render_set_subtitles(struct dvbridge_renderer *r, const int box[4], unsigned stream)
{
    if (!r)
        return;
    r->sub_has = box != NULL;
    for (int i = 0; i < 4; i++)
        r->sub_box[i] = box ? box[i] : 0;
    if (r->sub_stream_known && stream != r->sub_stream)
        r->sub_gone = true;
    r->sub_stream = stream;
    r->sub_stream_known = true;
}

/* Hades: the subtitles turned off or changed are told: to the frame packed (its cover, above) and to the
 * state committed, at once. Only the commit of the frame carried it to the state (dvbridge_commit()): a frame
 * packed and then not shown (dropped, or its pack failed after this) lost it, and the bar stayed held up to
 * 30 s after the subtitles were turned off. (A renderer that serializes from another's state, for a
 * reference, changes nothing of it.) */
static void subtitles_gone(struct dvbridge_renderer *r)
{
    if (r->sub_gone && !r->serializer)
        dvbridge_subtitles_gone(r->context);
    r->sub_gone = false;
}

/* (to the state committed, which the next frame is prepared from; a renderer that serializes from another's state,
 * for a reference, changes nothing of it) */
void dvbridge_render_seeked(struct dvbridge_renderer *r)
{
    if (r && !r->serializer)
        dvbridge_seeked(r->context);
}

/* Hades (3.0.1): the GUI texture that the packer of the prepared frame of standard Dolby Vision composites
 * itself, in either transport; 0: none, it is in the picture */
static unsigned gui_placed(const struct dvbridge_renderer *r)
{
    return r->source ? dvbridge_source_gui_placed(r->source_packer) : r->std_gui;
}

bool dvbridge_render_pack(struct dvbridge_renderer *r, struct dvbridge_gl_packer *packer,
                          unsigned framebuffer, int width, int height, bool flip, int cover)
{
    if (r)
        r->gui_drawn = 0; /* (Hades: until a pack in the source transport says otherwise) */
    /* Hades: HDR over the tunnel: the picture alone, in the layout of the converted transport, with
       no
     * metadata in the chroma LSBs (the picture is HDR as the display takes it) */
    if (r && r->tunnel_frame) {
        if (!r->ready || r->packed || !r->rgb)
            return false;
        const unsigned picture = pl_opengl_unwrap(r->gpu, r->rgb, NULL, NULL, NULL);
        return picture && dvbridge_gl_pack_no_metadata(packer, picture, framebuffer, width, height, flip);
    }
    /* (Hades: a frame of graphics alone in Low-Latency has no metadata, dvbridge_render_graphics()) */
    if (!r || !r->ready || r->packed || (!r->pending && !r->low_latency))
        return false;
    /* (Hades: the level 5 block of the frame is of its raster, which is the one it is packed for) */
    if (width != raster_w(r) || height != raster_h(r))
        return false;
    const unsigned rgb = pl_opengl_unwrap(r->gpu, r->rgb, NULL, NULL, NULL);
    if (!rgb)
        return false;
    /* Hades: Low-Latency sends no metadata: the picture alone, in the converted transport's layout;
     * with Kodi's GUI composited as it is packed where the frame takes it
     * (dvbridge_render_rgb()) */
    if (r->low_latency) {
        if (r->source)
            return false;
        const int timer = r->ll_gui ? TIMER_PACK_LL_GUI : TIMER_PACK_CONVERTED;
        timer_begin(r, timer);
        const bool packed =
            r->ll_gui
                ? dvbridge_gl_pack_no_metadata_gui(packer, rgb, r->ll_gui, r->ll_gui_peak,
                                                   r->ll_gui_gamma, framebuffer, width, height,
                                                   flip)
                : dvbridge_gl_pack_no_metadata(packer, rgb, framebuffer, width, height, flip);
        timer_end(r, timer);
        return packed;
    }
    /* Hades: the active area that the display is sent, taken out to what is drawn over the bars:
     * measured, within a box given (DVBRIDGE_COVER_BOX: measured or supposed), or every edge that has
     * bars (dvbridge_candidate_cover()) */
    if (cover != DVBRIDGE_COVER_NONE) {
        unsigned margins[4], edges = 0, known = 0;
        /* (how far into the bars it is drawn; 0: not known, the whole bar) */
        unsigned reach[4] = {0}, sub_reach[4] = {0};
        if (!dvbridge_active_area(r->pending, margins))
            return false;
        const unsigned bars = (margins[0] ? 1u : 0u) | (margins[1] ? 2u : 0u) |
                              (margins[2] ? 4u : 0u) | (margins[3] ? 8u : 0u);
        if (cover == DVBRIDGE_COVER_BOX) {
            edges = dvbridge_cover_edges(margins, r->cover_box);
            dvbridge_cover_reach(margins, r->cover_box, reach);
            known = r->cover_supposed ? DVBRIDGE_DV_COVER_GUESS : DVBRIDGE_DV_COVER_MEASURED;
        } else if (cover == DVBRIDGE_COVER_MEASURE && r->source_packer &&
                   (gui_placed(r)
                        /* (Hades: the GUI that the packer composites as it packs is not in the
                         * picture: measured from its texture, as its composite would draw it; 3.0.1:
                         * so too in the source transport) */
                        ? dvbridge_source_cover_gui(r->source_packer, rgb, gui_placed(r), margins,
                                                    &edges)
                        : dvbridge_source_cover(r->source_packer, rgb, margins, &edges))) {
            known = DVBRIDGE_DV_COVER_MEASURED;
            dvbridge_source_cover_reach(r->source_packer, margins, reach);
        } else
            edges = bars;
        /* Hades: and the edges whose bars the subtitles of this frame reach into
         * (DVBRIDGE_DV_COVER_SUBTITLES), and whether they were turned off or changed */
        const unsigned subs = r->sub_has ? dvbridge_cover_edges(margins, r->sub_box) & bars : 0u;
        if (r->sub_has)
            dvbridge_cover_reach(margins, r->sub_box, sub_reach);
        /* (a picture without bars: nothing to take out, and nothing supposed to let go: as before) */
        if (!dvbridge_candidate_cover_reach(r->pending,
                                            (edges & bars) | (bars ? known : 0u) |
                                                subs * DVBRIDGE_DV_COVER_SUBTITLES |
                                                (r->sub_gone ? DVBRIDGE_DV_SUBTITLES_GONE : 0u),
                                            reach, sub_reach))
            return false;
        r->sub_has = false;
        subtitles_gone(r);
    } else if (r->sub_gone) {
        /* Hades: nothing drawn, and the subtitles turned off or changed: no bar held for them */
        if (!dvbridge_candidate_cover(r->pending, DVBRIDGE_DV_SUBTITLES_GONE))
            return false;
        subtitles_gone(r);
    }
    if (!r->source) {
        unsigned count = 0;
        const uint32_t *packets = dvbridge_packets(r->pending, &count);
        /* Hades: with Kodi's GUI composited as it is packed where the frame takes it
         * (dvbridge_render_rgb()) */
        const int timer = r->std_gui ? TIMER_PACK_STD_GUI : TIMER_PACK_CONVERTED;
        timer_begin(r, timer);
        /* Hades: the black lifted (dvbridge_render_set_black_lift()), in standard output only */
        dvbridge_gl_packer_black_lift(packer, r->low_latency ? 0u : r->black_lift);
        /* Hades: more brightness (dvbridge_render_set_brighter()): the converted transport is in ITU-R BT.2100 narrow
         * range */
        {
            unsigned bright[3];
            brighter_codes(r, 256u, 3504.0, bright);
            dvbridge_gl_packer_brighter(packer, bright);
        }
        const bool packed =
            r->std_gui ? dvbridge_gl_pack_gui(packer, rgb, r->std_gui, r->std_gui_peak,
                                              r->std_gui_gamma, framebuffer, width, height, packets,
                                              count, flip)
                       : dvbridge_gl_pack(packer, rgb, framebuffer, width, height, packets, count, flip);
        timer_end(r, timer);
        /* Hades: a frame sent converted at level 1 of the conversion under the GUI */
        r->gui_drawn = packed && r->gui_converted ? 1 : 0;
        return packed;
    }
    return !r->raster_1080 && source_pack(r, rgb, framebuffer, flip);
}

bool dvbridge_render_graphics(struct dvbridge_renderer *r, const void *metadata, size_t bytes, double pts)
{
    if (!r)
        return false;
    /* as render() begins: nothing of the frame before is left */
    r->ready = false;
    r->ll_gui = 0;
    r->std_gui = 0;
    r->tunnel_frame = false;
    reuse_forget(r); /* (Hades: it draws into rgb) */
    r->refused = NULL;
    r->not_drawn = NULL;
    r->early_mask = false;
    r->residual_omitted = false;
    r->residual_drawn = false;
    r->packed = false;
    r->gui_drawn = 0;
    dvbridge_candidate_destroy(r->pending);
    r->pending = NULL;
    dvbridge_source_forget(r->source_packer);
    r->source = false;
    r->scaled_source = false;
    r->source_why = NULL;
    r->composed = DVBRIDGE_COMPOSED_NONE;
    r->base_refused = DVBRIDGE_BASE_PQ;
    /* Hades: with Low-Latency, no metadata: the frame is the picture alone, packed as a picture of
     * Low-Latency is (dvbridge_render_pack()); metadata given for it are refused (fail closed) */
    if (!isfinite(pts) || (r->low_latency ? metadata || bytes : !metadata || !bytes) || !rgb_here(r))
        return false;
    const struct dvbridge_geometry whole = {.source_width = raster_w(r), .source_height = raster_h(r),
                                            .width = raster_w(r), .height = raster_h(r)};
    r->geometry = whole;
    r->pending = r->low_latency ? NULL
                                : dvbridge_prepare_why(r->serializer ? r->serializer : r->context, metadata,
                                                       bytes, pts, whole, false, false, &r->refused);
    if (!r->pending && !r->low_latency)
        return false;
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    save_gl_state(&state);
    /* (alpha 2: nothing drawn over the pixel, as render() clears it: PICTURE_ALPHA) */
    pl_tex_clear(r->gpu, r->rgb, (float[4]){0, 0, 0, 2});
    restore_gl_state(&state);
    /* (the GUI is drawn into it next: a picture after it clears it again, dvbridge_render_texture_drawn()) */
    r->rgb_clean = false;
    r->ready = true;
    return true;
}

bool dvbridge_render_set_low_latency(struct dvbridge_renderer *r,
                                     const struct dvbridge_hdr10_mapping *mapping)
{
    if (!r)
        return false;
    const bool valid = !mapping || (!r->raster_1080 && mapping->enabled &&
                                    mapping->target == DVBRIDGE_HDR10_TARGET_HDR10 &&
                                    dvbridge_hdr10_mapping_valid(mapping));
    r->low_latency = mapping && valid;
    r->ll_mapping = r->low_latency ? *mapping : (struct dvbridge_hdr10_mapping){0};
    /* Hades: more brightness, in standard output only */
    brighter_to_serializer(r);
    /* Hades: its gamut mapping table, made ahead while nothing waits for it */
    if (r->low_latency)
        gamut_ahead_start(r, &r->ll_mapping);
    else if (!r->hdr10_mapping.enabled)
        gamut_ahead_forget(r);
    return valid;
}

bool dvbridge_render_low_latency(const struct dvbridge_renderer *r)
{
    return r && r->low_latency;
}

bool dvbridge_render_set_tunnel(struct dvbridge_renderer *r, bool tunnel)
{
    if (!r)
        return false;
    /* only a renderer that has the picture of the transport, and never with Low-Latency, which maps
     * the picture of Dolby Vision to the display and is the other tunnel */
    if (tunnel && (!r->transport || r->low_latency || r->raster_1080))
        return false;
    if (r->tunnel != tunnel) {
        r->tunnel = tunnel;
        r->tunnel_frame = false;
        r->ready = false;
        /* (what is outside a place is not known: the other kind of frame drew into the same
           texture) */
        r->rgb_clean = false;
        reuse_forget(r);
    }
    return true;
}

bool dvbridge_render_tunnel(const struct dvbridge_renderer *r)
{
    return r && r->tunnel_frame;
}

void dvbridge_render_set_ll_pattern(struct dvbridge_renderer *r, bool pattern)
{
    if (r)
        r->ll_pattern = pattern;
}

/* Hades: the GPU time of each pass (dvbridge_render.h) */
void dvbridge_render_time_passes(struct dvbridge_renderer *r, bool on)
{
    if (!r)
        return;
    if (on && !r->passtime) {
        r->passtime = calloc(1, sizeof(*r->passtime));
        pl_opengl gl = pl_opengl_get(r->gpu);
        r->gl_timers = r->passtime && gl && pl_opengl_has_ext(gl, "GL_EXT_disjoint_timer_query");
        dvbridge_render_sample_passes(r, true);
    } else if (!on && r->passtime) {
        free(r->passtime);
        r->passtime = NULL;
    }
}

void dvbridge_render_sample_passes(struct dvbridge_renderer *r, bool now)
{
    if (!r || !r->passtime || r->passtime_now == now)
        return;
    r->passtime_now = now;
    pl_opengl_pause_timers(r->gpu, !now);
}

bool dvbridge_render_passes_timed(const struct dvbridge_renderer *r, bool *placebo, bool *own)
{
    if (!r || !r->passtime)
        return false;
    if (placebo) {
        /* libplacebo makes a timer for each of its passes where its GPU has them */
        pl_timer timer = pl_timer_create(r->gpu);
        *placebo = timer != NULL;
        pl_timer_destroy(r->gpu, &timer);
    }
    if (own)
        *own = r->gl_timers;
    return true;
}

unsigned dvbridge_render_take_pass_times(struct dvbridge_renderer *r, struct dvbridge_pass_time *out,
                                         unsigned max)
{
    return r && r->passtime ? dvbridge_passtime_take(r->passtime, out, max) : 0;
}

void dvbridge_render_pass_times_lost(struct dvbridge_renderer *r)
{
    if (r && r->passtime)
        dvbridge_passtime_drop(r->passtime);
}
