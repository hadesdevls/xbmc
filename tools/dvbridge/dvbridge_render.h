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
#ifndef DVBRIDGE_RENDER_H
#define DVBRIDGE_RENDER_H
#include <libplacebo/renderer.h>
#include "dvbridge_core.h"
#include "dvbridge_gl_pack.h"
#include "dvbridge_hdr10plus_map.h"
#include "dvbridge_passtime.h"
#include "dvbridge_trims.h"

struct dvbridge_renderer;
/* log: where libplacebo reports why a render or a GPU object failed (may be NULL). */
struct dvbridge_renderer *dvbridge_renderer_create(pl_gpu gpu, pl_log log);
/* Hades: a renderer whose source transport packs the pixels drawn over without quad operations
 * (dvbridge_source_packer_create_plain(): the same bytes), to measure on hardware what they save */
#define DVBRIDGE_RENDERER_CREATE_PLAIN 1
struct dvbridge_renderer *dvbridge_renderer_create_plain(pl_gpu gpu, pl_log log);
void dvbridge_renderer_destroy(struct dvbridge_renderer *renderer);
/* A new stream: what recover does, and the metadata serializer starts again (the next frame
 * refreshes the scene; dvbridge_reset()). */
void dvbridge_renderer_reset(struct dvbridge_renderer *renderer);
/* Hades: after a render that failed, or a frame that was not presented: the prepared frame is
 * dropped, and libplacebo's cache and errors are cleared (it keeps a hook that failed disabled
 * until then). The serializer goes on from the last presented frame: the metadata id does not
 * start again, and the next frame does not refresh the scene for this (a gap between presented
 * frames does, see dvbridge_set_frame_period()). It did both, a scene cut on every frame after a
 * failed one. */
#define DVBRIDGE_RENDER_RECOVER 1
void dvbridge_renderer_recover(struct dvbridge_renderer *renderer);
/* Hades: the duration of a frame of the stream, in the units of the presentation times
 * (dvbridge_set_frame_period()); 0 when not known */
void dvbridge_render_set_frame_period(struct dvbridge_renderer *renderer, double period);
/* Hades: the version of Dolby Vision display management that the display reads
 * (dvbridge_set_display_management()) */
#define DVBRIDGE_RENDER_DISPLAY_MANAGEMENT 1
void dvbridge_render_set_display_management(struct dvbridge_renderer *renderer, unsigned version);
/* Hades: the caller drew into the picture of dvbridge_render_texture() (the GUI, subtitles): the
 * next render of a picture that does not fill the raster clears it first. It is not cleared
 * otherwise, when the picture comes to the same place (libplacebo writes all of the place and
 * nothing else). */
#define DVBRIDGE_RENDER_TEXTURE_DRAWN 1
void dvbridge_render_texture_drawn(struct dvbridge_renderer *renderer);
/* Hades: what the renderer noticed of a stream, once each between two resets. */
#define DVBRIDGE_RENDER_DEPTH_NOTES 1
#define DVBRIDGE_RENDER_TRIM_NOTE 1
#define DVBRIDGE_RENDER_PAIRS_NOTE 1
#define DVBRIDGE_RENDER_CM40_NOTE 1
struct dvbridge_render_notes {
    bool l5_master;     /* level 5 offsets read as those of a 3840x2160 master (reading) */
    /* Hades: the level 5 offsets of the video left aside (reading: l5, l5_ignored, margins) */
    bool l5_ignored;
    /* Hades: frames of this stream go out without a level 5 block: their metadata have none and the
     * picture fills the raster (reading: l5_none; dvbridge_dv_made_area() in dvbridge_metadata.h) */
    bool l5_none;
    /* Hades: frames of this stream have no level 1 block (reading: l1_none, l1_made; dvbridge_dv_inferred_l1() in
     * dvbridge_metadata.h) */
    bool l1_none;
    /* Hades: the maximum of the level 1 block of Hades' own metadata of this stream went past the source display and
     * was sent at the source display's (reading: l1_capped; dvbridge_set_own_metadata()) */
    bool l1_capped;
    bool level_skipped; /* extension blocks of reserved levels left out (reading) */
    /* Hades: the content mapping v4.0 part of the metadata cannot be carried in this stream and is
     * left out from here on (reading: cm40_why, cm40_level, cm40_length) */
    bool cm40_dropped;
    /* Hades: frames of this stream go out with the default v4.0 part (reading: cm40_added) */
    bool cm40_added;
    bool bl_depth;      /* a frame refused: its base layer is not of the depth of its RPU */
    bool el_depth;      /* an enhancement layer not used: not of the depth of its RPU */
    /* Hades: the pixels drawn over a picture of profile 5 converted by the transport itself, as
     * before the pass that converts each pair of them once (dvbridge_source_pairs_missed()) */
    bool pairs_missed;
    unsigned bl_bits, rpu_bl_bits;   /* for bl_depth: of the layer, and of the RPU */
    unsigned el_bits, rpu_el_bits;   /* for el_depth */
    struct dvbridge_reading reading; /* of the frame that brought those of the reading */
    /* Hades: a picture of this stream was mapped to the display with the level 3 offsets of its metadata
     * added to their level 1 (level3_added; level3 is that first picture's), or with level 1 alone
     * because its level 3 offsets broke ST 2094-10 6.1.9 (level3_refused; level3_not_used):
     * dvbridge_level1_effective() */
    bool level3_added, level3_refused;
    struct dvbridge_level1 level3, level3_not_used;
    /* Hades: the trim pass (level 2 or 8) of the metadata of a picture mapped to the display
     * (dvbridge_hdr10_mapping::trims, dvbridge_trims.h), once each in a stream, of the first
     * picture that has it:
     * trim_used, a pass was drawn (trim: its block); trim_identity, a block of the display's target
     * was found
     * and every code of it is neutral, nothing to draw; trim_none, the metadata have level 2 blocks
     * and none is
     * for the display's peak (trim_peak, cd/m2; trim.targets, trim.blocks: the targets there are).
     *  */
    bool trim_used, trim_identity, trim_none;
    /* ... and trim_failed: a pass could not be drawn on this GPU; the pictures of the rest of the
       stream are mapped
     * without it (they were not lost) */
    bool trim_failed;
    /* ... and trim_off: the pass is off (dvbridge_hdr10_mapping::trims_off, the reason in
       trim_off_why) and a block of the metadata is for the display's peak and would change the
       picture: not applied (trim: that block) */
    bool trim_off;
    int trim_off_why;
    struct dvbridge_trim trim;
    float trim_peak;
    /* Hades: the first picture of the stream whose scene peak the clip trim of a level 8 block moved in the
     * mapping to the display (dvbridge_level1_clip()): clip, its level 1 with the clip; clip_peak, the display's
     * peak (cd/m2; for SDR, the white) */
    bool clip_used;
    struct dvbridge_level1 clip;
    float clip_peak;
    /* Hades: the first picture of the stream mapped by its HDR10+ metadata (dvbridge_plain::hdr10plus), once
     * each: hdr10plus_curve, by its tone curve; hdr10plus_statistics, by the curve of the mapping from the
     * scene's brightest of its statistics (a picture whose HDR10+ metadata carry no usable curve). hdr10plus:
     * that picture's metadata, hdr10plus_peak the peak of the display it was mapped to (cd/m2; for SDR, the
     * white), hdr10plus_sdr whether to SDR. */
#define DVBRIDGE_RENDER_HDR10PLUS_NOTE 1
    bool hdr10plus_curve, hdr10plus_statistics;
    struct dvbridge_plain_hdr10plus hdr10plus;
    float hdr10plus_peak;
    bool hdr10plus_sdr;
    /* Hades: ... hdr10plus_ll, that picture was one of Dolby Vision Low-Latency, made from its HDR10+ metadata
     * (dvbridge_render_set_hdr10plus()), mapped by its tone curve; hdr10plus_ll_failed, a render with that curve
     * could not be drawn on this GPU, and the pictures of the rest of the stream are mapped from their level 1, as
     * without it (none was lost) */
    bool hdr10plus_ll, hdr10plus_ll_failed;
    /* Hades: ... hdr10plus_fits, that picture was mapped by its tone curve (hdr10plus_curve), which mapped nothing in
     * it: the display holds its scene (dvbridge_render_hdr10plus_fits()) */
    bool hdr10plus_fits;
};
/* false when there is nothing new since the last call */
bool dvbridge_render_take_notes(struct dvbridge_renderer *renderer, struct dvbridge_render_notes *notes);
/* Hades: why the metadata of the frame of the last render could not be mapped (dvbridge_map_color_refused())
 * or sent natively (dvbridge_prepare_transport()), a fixed text for the log; NULL when they could, or when
 * the render failed for another reason (dvbridge_render_not_drawn()) */
#define DVBRIDGE_RENDER_REFUSED 1
const char *dvbridge_render_refused(const struct dvbridge_renderer *renderer);
/* Hades: why the last render drew no picture where its metadata were not what refused it: the checks of
 * its layers, a base layer of another depth than its RPU gives, libplacebo, and the target and OpenGL of
 * the direct way. A fixed text for the log (the same reason is the same text); NULL when it drew one, or
 * when its metadata refused it. Of dvbridge_render_rgb(), dvbridge_render_packed(), dvbridge_render_hdr10()
 * and dvbridge_render_plain(). */
#define DVBRIDGE_RENDER_NOT_DRAWN 1
const char *dvbridge_render_not_drawn(const struct dvbridge_renderer *renderer);

/* Produces an intermediate PQ RGB image, not a scanout-ready DV frame. */
bool dvbridge_render_rgb(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                        const void *metadata, size_t bytes, double pts, double el_pts,
                        struct dvbridge_geometry geometry);
/* Hades: where a picture is drawn for output as HDR10: the part of the source that is shown, in
 * its samples, and its place in the target, in pixels from the top left. */
struct dvbridge_view {
    float src_x0, src_y0, src_x1, src_y1;
    int dst_x, dst_y, dst_width, dst_height;
};
/* Hades: the reconstruction alone, for output as HDR10: the picture as its metadata describes
 * it, in BT.2020 with the PQ transfer and full range, within [0, 1]. Nothing of the Dolby Vision
 * transport is prepared, so the metadata does not have to be what the transport carries, and the
 * target is not the 3840x2160 raster: a float texture of the given size that the renderer keeps
 * (first row at the top), in which only the place of the picture is written. pts and el_pts as
 * for dvbridge_render_rgb(): the enhancement layer counts when they are the same. */
#define DVBRIDGE_RENDER_HDR10 1
bool dvbridge_render_hdr10(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                          const void *metadata, size_t bytes, double pts, double el_pts,
                          struct dvbridge_view view, int width, int height);
/* Hades: a picture that is no Dolby Vision one, an HDR10 or an HLG one, drawn as
 * dvbridge_render_hdr10() draws a reconstructed one, into the same texture: mapped as
 * dvbridge_render_hdr10_mapping() says (to an SDR output, or a display), or as it is without a
 * mapping. Its colour (struct dvbridge_plain): BT.2020 primaries, the BT.2020 matrix for
 * non-constant luminance, PQ or HLG, and the HDR10 metadata of the stream, which must hold (from 0,
 * not known, to 10000 cd/m2, the mastering display darker at black than at white); the mastering
 * display's primaries come with the mapping (dvbridge_hdr10_mapping::source_xy). A source with an
 * enhancement layer is refused, and so is metadata that does not hold: false, nothing drawn. */
#define DVBRIDGE_RENDER_PLAIN 1
struct dvbridge_plain {
    bool hlg;           /* the HLG transfer (ARIB STD-B67); else PQ (SMPTE ST 2084) */
    bool full_range;    /* the YCbCr of the picture in full range; else limited */
    float max_luma;     /* the mastering display's white, cd/m2 (0: not known) */
    float min_luma;     /* ... and black */
    float max_cll;      /* the content light levels, cd/m2 (0: not known) */
    float max_fall;
    /* Hades: the HDR10+ metadata of the picture, which guide its mapping to a display where it is mapped
     * (dvbridge_hdr10plus_map.h; of a PQ picture only). All 0 (present false): none, and the picture is mapped
     * by its static HDR10 metadata above, as before, bit for bit. Not read where the picture is drawn as it
     * is (no mapping). */
#define DVBRIDGE_RENDER_PLAIN_HDR10PLUS 1
    struct dvbridge_plain_hdr10plus hdr10plus;
    /* Hades: the picture's own scene, measured (videoscreen.hadeshdr10scenes, dvbridge_scene_map.h): the brightest
     * of its scene, PQ in (0, 1], that its mapping to a display maps from (as from the level 1 of a Dolby Vision
     * picture: PL_HDR_METADATA_CIE_Y) instead of the static HDR10 metadata. Only for a PQ picture that is mapped and
     * has no HDR10+ statistics (the studio's own come first). present false: none, and the picture is mapped as
     * before, bit for bit. avg_pq: the average of the scene (of maxRGB, PQ in (0, 1)) as its first pictures have
     * it, for a mapping that asks for libplacebo's dynamic target (dvbridge_hdr10_mapping::brightness); 0: none.
     * at_peak: the scene is held at the static peak (dvbridge_scene_map::at_peak), and the picture is mapped by its
     * static metadata themselves, byte for byte as without the setting (avg_pq still serves the dynamic target). */
#define DVBRIDGE_RENDER_PLAIN_SCENE 4
    struct {
        bool present;
        float max_pq;
        float avg_pq;
        bool at_peak;
    } scene;
    /* Hades: an SDR picture drawn as it is, for an upscaler (dvbridge_render_set_upscaler()): its matrix
     * (DVBRIDGE_PLAIN_SDR_*) and its primaries (DVBRIDGE_PLAIN_PRIM_*), the BT.1886 transfer; it goes out in
     * BT.709, as Kodi's shaders draw an SDR picture (the primaries converted and clipped), and nothing is mapped
     * (a mapping that is on refuses it). DVBRIDGE_PLAIN_HDR (0): an HDR10 or HLG picture, as before. */
#define DVBRIDGE_RENDER_PLAIN_SDR 1
    int sdr;
    int sdr_primaries;
    /* Hades: the container that the SDR picture goes out in, as the display is told: DVBRIDGE_PLAIN_PRIM_BT709 (0,
     * as before, bit for bit) or DVBRIDGE_PLAIN_PRIM_BT2020 (SDR of BT.2020 sent in BT.2020, videoscreen.hadessdrbt2020:
     * its colours as they are, not taken into BT.709 for a display that is told BT.2020). Another value refuses the
     * picture. */
#define DVBRIDGE_RENDER_PLAIN_SDR_CONTAINER 1
    int sdr_container;
};
enum {
    DVBRIDGE_PLAIN_HDR = 0,
    DVBRIDGE_PLAIN_SDR_BT709 = 1,  /* the BT.709 matrix */
    DVBRIDGE_PLAIN_SDR_BT601 = 2,  /* the BT.601 matrix */
    DVBRIDGE_PLAIN_SDR_BT2020 = 3, /* the BT.2020 matrix for non-constant luminance */
};
enum {
    DVBRIDGE_PLAIN_PRIM_BT709 = 0,
    DVBRIDGE_PLAIN_PRIM_BT601_625 = 1, /* BT.470 B/G (PAL) */
    DVBRIDGE_PLAIN_PRIM_BT601_525 = 2, /* SMPTE 170M (NTSC) */
    DVBRIDGE_PLAIN_PRIM_BT2020 = 3,
};
/* Hades: the upscaler that the following pictures of dvbridge_render_plain() and dvbridge_render_hdr10() are drawn
 * with (dvbridge_upscale.h): its shaders run on the luma of the picture as it is coded, before anything is mapped (of
 * Dolby Vision, its luma composed by the composer of ETSI GS CCM 001; with libplacebo's reshaping, none; and only
 * the upscalers of dvbridge_upscale_for_dolby_vision()), and what is left to the size of its place is scaled as
 * before. The caller keeps it alive while it is set. NULL, or an OFF one: none, and every picture is drawn as
 * before, bit for bit. Not for native Dolby Vision, nor for HDR over the tunnel. */
#define DVBRIDGE_RENDER_UPSCALER 1
/* (Hades: dvbridge_render_hdr10() too, and dvbridge_render_upscaler_uncomposed()) */
#define DVBRIDGE_RENDER_UPSCALER_DV 1
struct dvbridge_upscaler;
void dvbridge_render_set_upscaler(struct dvbridge_renderer *renderer, const struct dvbridge_upscaler *upscaler);
/* Hades: the last render of dvbridge_render_plain() drew its picture with the upscaler's shaders given to
 * libplacebo, and libplacebo turned none of them off (a shader has its own
 * conditions as well: RAVU runs only for a picture drawn more than 1.41 times its size in width and height,
 * FSRCNNX and ArtCNN more than 1.3 times, AiUpscale more than 1.4 times, ACNet more than 1.2 times) */
bool dvbridge_render_upscaled(const struct dvbridge_renderer *renderer);

/* The processing of the last whole texture available for copying, including a cache hit.
 * A different texture that failed to render must not change what the player reports. */
struct dvbridge_picture_info {
    struct dvbridge_view view;
    int upscaler, curve;
    bool mapped, hdr, hdr10plus, fits;
    /* SDR output target of this texture (white in cd/m2, display gamma). Both zero otherwise. */
    float sdr_white, sdr_gamma;
};
const struct dvbridge_picture_info *dvbridge_render_picture_info(const struct dvbridge_renderer *renderer);
/* Hades: the tone curve that the last picture mapped to a display was mapped with, in numbers, for whoever sets it by
 * hand to see it. Every picture that is mapped leaves what it was mapped from (its colour, its level 1, its HDR10+
 * metadata or its scene as measured), and this makes the mapping again as the renderer does, on the CPU. */
struct dvbridge_curve {
    float peak, black;   /* of the display, cd/m2 (SDR: its white) */
    bool sdr;
    bool hlg;
    float brightest;     /* the most that the scene of that picture, or else the film, is said to have, cd/m2 */
    float film_peak;     /* the display that a picture of HLG is taken to be made for, cd/m2 */
    bool scene;          /* it changes with each scene: brightest is of this one */
    bool own_curve;      /* it is that of the HDR10+ metadata */
    bool trims;          /* the picture has a trim pass of its metadata after it */
};
struct dvbridge_hdr10_mapping;
/* mapping: NULL, the one that it was mapped with; else another one of the same display. of_peak: 0, the picture as it
 * is; else, cd/m2, as one of a film whose HDR10 metadata say that peak, and nothing of its scenes. film: the light of
 * count greys, cd/m2; shown: the one that each has on the display. told: or NULL. false: nothing was mapped. */
#define DVBRIDGE_RENDER_CURVE 1
bool dvbridge_render_curve(const struct dvbridge_renderer *renderer, const struct dvbridge_hdr10_mapping *mapping,
                           float of_peak, const float *film, float *shown, int count, struct dvbridge_curve *told);
/* Hades: a render with the upscaler's shaders failed on this GPU (libplacebo turned one of them off, or the render
 * failed with them and drew without them): the pictures are drawn without them until another upscaler is set */
bool dvbridge_render_upscaler_failed(const struct dvbridge_renderer *renderer);
/* Hades: a picture of Dolby Vision drawn with the upscaler's shaders was not composed by the composer of ETSI GS
 * CCM 001 (its metadata refused, or the composer failed), so that the shaders read the luma of its base layer: that
 * render was not shown, the picture was drawn again without them, and the pictures are drawn without them until
 * another upscaler is set (dvbridge_render_upscaler_failed() says so as well) */
bool dvbridge_render_upscaler_uncomposed(const struct dvbridge_renderer *renderer);
/* Hades: the chroma of the pictures of dvbridge_render_plain(), which is scaled up with Lanczos, without the overshoot
 * that the filter leaves beside an edge (a faint line of another colour), and with everything else as the filter gives
 * it. Never that of a picture of Dolby Vision, however it goes out. false (the default): every picture as before, bit
 * for bit. */
#define DVBRIDGE_RENDER_CHROMA_EDGES 1
void dvbridge_render_set_chroma_edges(struct dvbridge_renderer *renderer, bool on);
/* Hades: the 3D LUT of the display (dvbridge_lut.h), the last step of the colour of the pictures that this renderer
 * maps to a display or draws as they are: those of dvbridge_render_hdr10() and dvbridge_render_plain() (not into the
 * tunnel) and those of Dolby Vision Low-Latency (dvbridge_render_set_low_latency()); never a frame of native Dolby
 * Vision that the display maps itself (that tunnel is bit-exact), whatever is set. The caller sets the LUT made for
 * the kind of the output (SDR or HDR), keeps it while it is set, and NULL (the default) draws every picture as
 * before, bit for bit. A render with it that fails on this GPU is made again without it: the pictures go on without
 * it until another one is set (dvbridge_render_lut_failed()), and the caller says so. */
#define DVBRIDGE_RENDER_LUT 1
struct dvbridge_lut;
void dvbridge_render_set_lut(struct dvbridge_renderer *renderer, const struct dvbridge_lut *lut);
/* Hades: ... with what else the picture goes through at that place: the colour that the user gives the film before it,
 * the fine adjustment of the display, and the greys of the display after it (struct dvbridge_lut_chain, each part the
 * caller's while it is set). NULL, or one without a part: every picture as before, bit for bit. What is said of the 3D
 * LUT above and below is so of all of them together. */
#define DVBRIDGE_RENDER_LUT_CHAIN 1
struct dvbridge_lut_chain;
void dvbridge_render_set_luts(struct dvbridge_renderer *renderer, const struct dvbridge_lut_chain *chain);
/* ... the last picture drawn had it */
bool dvbridge_render_lut_applied(const struct dvbridge_renderer *renderer);
/* ... a render with it failed on this GPU: the pictures are drawn without it */
bool dvbridge_render_lut_failed(const struct dvbridge_renderer *renderer);
/* ... to compare: the left half of each picture drawn without it. false (the default): all of it with the LUT */
void dvbridge_render_set_lut_half(struct dvbridge_renderer *renderer, bool half);
bool dvbridge_render_plain(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                          const struct dvbridge_plain *plain, struct dvbridge_view view,
                          int width, int height);
/* The texture of the last dvbridge_render_hdr10() when it succeeded, or NULL. It goes to the
 * output with dvbridge_gl_copy(). */
pl_tex dvbridge_render_hdr10_texture(const struct dvbridge_renderer *renderer);
/* ... or the picture before it: the last one that was drawn whole, also after a
 * dvbridge_render_hdr10() that failed before it drew anything and, Hades, after one that failed
 * halfway: a picture is drawn into a second texture while the last whole one is kept, and takes its
 * place once it is drawn whole. (Where the GPU does not give that second texture, a picture is drawn
 * over the last one, and one that fails halfway leaves none.) NULL when there is none; one of another
 * size is forgotten by a call that draws at the new size. For a frame that could not be
 * reconstructed, in place of nothing. */
#define DVBRIDGE_RENDER_HDR10_KEPT 1
pl_tex dvbridge_render_hdr10_last(const struct dvbridge_renderer *renderer);
/* Hades: the picture that the next dvbridge_render_hdr10() or dvbridge_render_plain() draws, as the caller tells it
 * from every other one (Kodi: its serial, the same for the views of a 3D picture), or 0: not named. A picture named
 * is kept, with everything it was drawn from, in the texture it was drawn into, and the renderer keeps two: a
 * render later of the same picture from the same inputs (the same textures of its planes, place, size of the output,
 * metadata or colour, mapping, LUT, step-down level, upscaler and every other setting that the render reads, and the
 * same form, codes or floats) takes that texture as it is and draws nothing: the same bytes. So the two views of a
 * 3D picture, each drawn into its eye at every refresh, are each drawn once for as long as the picture is shown (a
 * 24p video in a 60 Hz mode, the pause). Anything that differs draws it again; a texture drawn into, made again or
 * given another form holds nothing. dvbridge_render_reused() then says that the render took it. For that render
 * only: 0 after it. Over the HDR tunnel the same nonzero identity is required for the last picture to be
 * reused (dvbridge_render_allow_reuse()). Nothing is reused where reuse is turned off. */
#define DVBRIDGE_RENDER_PICTURE 1
void dvbridge_render_set_picture(struct dvbridge_renderer *renderer, uint64_t picture);
/* Hades: what the pictures of dvbridge_render_hdr10() and dvbridge_render_plain() are copied to: the
 * levels of that framebuffer (dvbridge_gl_copy_levels()) and the range the copy writes. Where that is
 * a 10-bit fixed-point target in full range (levels 1023, not limited), a picture is kept as the
 * codes the copy writes, in an RGB10_A2 texture of the GPU: the output hook quantizes it as the copy
 * does (COPY_FRAGMENT), and the copy of a code is then that code, the same bytes as from the float
 * texture. A quarter of the memory, and of what each copy reads. Any other target (floating point, 8
 * or 12 bits, the limited range, where the copy computes from the value), a GPU without that format,
 * and a renderer that is not told: the float texture, as always. From the next picture drawn; the
 * one kept in the other form is forgotten (dvbridge_render_hdr10_last() is NULL until one is drawn).
 * True when the pictures are kept as codes. */
#define DVBRIDGE_RENDER_HDR10_STORE 1
bool dvbridge_render_hdr10_store(struct dvbridge_renderer *renderer, int levels, bool limited);
/* Hades: for an output of limited range: the SDR and HLG pictures of dvbridge_render_plain() that follow keep what they
 * have above their white and below their black (the codes of 10 bits over 940 and under 64, down to 0 and up to 1023), as
 * Kodi's own shaders do: that range has a place for them, and it is the display that shows or cuts them. Everything within
 * the range is drawn as without it, bit for bit, the 3D LUT of the display included, and what is outside goes on beside it.
 * For a picture kept as values (dvbridge_render_hdr10_store() in limited range), whose copy must keep them too
 * (dvbridge_gl_copier_headroom()). HDR10, whose white is 10000 cd/m2, a picture that is mapped to a display, and one
 * drawn in the form of the framebuffer or into the tunnel are held within the range as before. */
#define DVBRIDGE_RENDER_HEADROOM 1
void dvbridge_render_set_headroom(struct dvbridge_renderer *renderer, bool on);
/* Hades: or as the pixels that the copy writes into the framebuffer (form: dvbridge_gl_copier_form()), in the order of
 * its rows (flip: the first one the last of the picture), dithered there too: the picture is put with
 * dvbridge_gl_copier_put(), the same bytes as its copy, or drawn at once into the framebuffer
 * (dvbridge_render_set_direct()), by the same shader. The texture has the size of a pixel of the output, a quarter of
 * that of values. NULL: as dvbridge_render_hdr10_store() says. False, and as if NULL, for a form of other than 10
 * bits, 8 bits or half-float values, and where the GPU has no texture of it. */
#define DVBRIDGE_RENDER_HDR10_FORM 1
bool dvbridge_render_hdr10_form(struct dvbridge_renderer *renderer, const struct dvbridge_gl_copy_form *form, bool flip);
/* Hades: the next picture of dvbridge_render_hdr10() or dvbridge_render_plain() drawn at once into the framebuffer
 * that target wraps (of the size of the output), at its place, in the form of dvbridge_render_hdr10_form(): no texture
 * is made or drawn into, and none is copied. Nothing of the picture is left to show again:
 * dvbridge_render_hdr10_texture() and dvbridge_render_hdr10_last() are NULL after it, and one that is asked for again
 * is drawn again. Not for HDR over the tunnel, which has dvbridge_render_plain_packed(). For that render only, and one
 * that fails has drawn over the framebuffer: the caller draws the picture again without this. NULL: none. */
#define DVBRIDGE_RENDER_HDR10_DIRECT 1
void dvbridge_render_set_direct(struct dvbridge_renderer *renderer, pl_tex target);
/* the last picture of those calls was drawn so */
bool dvbridge_render_direct_drawn(const struct dvbridge_renderer *renderer);
/* Hades: the textures of the pictures for HDR10 output let go, where the last picture is not in one of them (it was
 * drawn directly): the next picture that needs one makes it again. The bytes that they took (0: none). */
size_t dvbridge_render_hdr10_release(struct dvbridge_renderer *renderer);
/* Hades: lets go of what only frames with something drawn over the picture use, 3840x2160 in 32-bit floats each (127
 * MB): the copy that a pause with a menu open leaves, and with all, the picture that such frames are drawn into, which
 * the next of them makes again; the bytes let go. Not while the frame of now is in them: 0. Making one again takes
 * the GPU's driver time in the frame that needs it, most where it has to clear memory of the system for it. */
size_t dvbridge_render_let_go(struct dvbridge_renderer *renderer, bool all);
/* Hades: a renderer for dvbridge_render_hdr10() alone, without the 3840x2160 picture that the
 * transport is packed from (132 MB that such a renderer never uses). It keeps two pictures of the
 * size of the output instead, the one shown and the one being drawn (132 MB each at 3840x2160). */
struct dvbridge_renderer *dvbridge_renderer_create_hdr10(pl_gpu gpu, pl_log log);
/* Hades: the mapping of the following dvbridge_render_hdr10() pictures to the display
 * (struct dvbridge_hdr10_mapping, dvbridge_placebo.h). A renderer starts with it off, which draws
 * the picture as it always has. NULL turns it off. A mapping that is not valid is not taken: it
 * turns it off, and the call returns false. Hades: a mapping to an SDR output
 * (DVBRIDGE_HDR10_TARGET_SDR) makes the texture of dvbridge_render_hdr10() hold that signal,
 * BT.709 with the BT.1886 EOTF, instead of PQ in BT.2020. */
#define DVBRIDGE_HDR10_MAPPING 1
struct dvbridge_hdr10_mapping;
bool dvbridge_render_hdr10_mapping(struct dvbridge_renderer *renderer,
                                   const struct dvbridge_hdr10_mapping *mapping);
/* Hades: Dolby Vision Low-Latency ("player-led"), for a display that takes Dolby Vision only so
 * (DVBRIDGE_DV_LOW_LATENCY_LAB, NV_HDMI_DV_LOW_LATENCY). The player maps the picture to the display:
 * dvbridge_render_rgb() draws it mapped as dvbridge_render_hdr10() draws it with the same mapping (the
 * curve guided by each scene's level 1 metadata, the perceptual gamut mapping, the black of the source
 * kept, or taken to the display's where the mapping has it (dvbridge_hdr10_mapping::black, BT.2390's black level
 * lift), nothing above the display's peak), to the target that mapping gives: the peak and the gamut
 * of the display's Dolby VSVDB (DVBRIDGE_HDR10_GAMUT_CUSTOM). dvbridge_render_pack() packs it as
 * YCbCr 4:2:2 at 12 bits in the converted transport's layout, with no metadata in the chroma LSBs
 * (the display management is done), and dvbridge_render_packed() draws and packs it at once, the same
 * bytes, where nothing is drawn over it, on a GPU with quad operations and for a picture that fills the
 * raster (dvbridge_render_direct_fits()). Not the source transport: the picture is the mapped one, in
 * BT.2020. Nothing else of a render changes (the step-down levels, the composer, the bars written
 * first). NULL turns it off, the default; a mapping that is not valid, off or not to HDR10 is not
 * taken: it turns it off, and the call returns false. The renderer keeps it through resets. */
/* Hades: the table of the gamut mapping that libplacebo makes for a picture mapped to a display or to
 * SDR (dvbridge_render_hdr10_mapping(), dvbridge_render_set_low_latency()): the standard one
 * (DVBRIDGE_GAMUT_TABLE_STANDARD, the default), or the finer one (DVBRIDGE_GAMUT_TABLE_FINE), which
 * is closer to the mapping computed exactly and takes eight times the memory of the GPU. A renderer
 * whose render with the finer one fails, where it does not with the standard one, uses the standard
 * one from then on: dvbridge_render_gamut_table() says which one the last mapping took, of what size
 * and in what format (libplacebo-9950: 16-bit unorm, else 32-bit or 16-bit floats; where the GPU
 * filters none of them, libplacebo maps the gamut by saturation and there is no table). */
#define DVBRIDGE_RENDER_GAMUT_TABLE 1
enum dvbridge_gamut_table_size {
    DVBRIDGE_GAMUT_TABLE_STANDARD = 0,
    DVBRIDGE_GAMUT_TABLE_FINE = 1,
};
void dvbridge_render_set_gamut_table(struct dvbridge_renderer *renderer, int table);
struct dvbridge_gamut_table {
    int asked;              /* DVBRIDGE_GAMUT_TABLE_* */
    int used;               /* the one the mapping took */
    bool fine_failed;       /* the finer one was asked for and could not be made */
    int size[3];            /* of intensity, chroma and hue */
    const char *format;     /* "rgba16", "rgba32f", "rgba16f"; NULL: no table, the saturation mapping */
    unsigned long long bytes; /* of the table on the GPU */
};
/* false before a render of this renderer mapped a picture */
bool dvbridge_render_gamut_table(const struct dvbridge_renderer *renderer,
                                 struct dvbridge_gamut_table *table);
/* Hades: the gamut mapping table of a mapping to a display is made ahead, on a thread of its own,
 * from when the mapping is set (dvbridge_render_hdr10_mapping(),
 * dvbridge_render_set_low_latency()), and the first picture that maps takes it instead of waiting
 * while libplacebo makes it (libplacebo-9980: the same table, byte for byte; where it is not the
 * one needed, libplacebo makes it as before). On by default; dvbridge_render_use_gamut_ahead()
 * turns it off (to compare). dvbridge_render_gamut_made() says how the last table that libplacebo
 * took was made: false before any. */
#define DVBRIDGE_RENDER_GAMUT_AHEAD 1
void dvbridge_render_use_gamut_ahead(struct dvbridge_renderer *renderer, bool use);
struct dvbridge_gamut_made {
    unsigned serial;  /* counts the tables taken: one that is new to the caller is one to tell */
    bool ahead;       /* made ahead, and taken */
    bool ahead_other; /* made by the render that needed it; the one made ahead was another */
    double make_ms;   /* what making it took (on its thread, or on the thread that draws) */
    double lead_ms;   /* ahead: from when it was asked for to when a render needed it */
    double wait_ms;   /* ahead: what that render waited for the rest of it */
};
bool dvbridge_render_gamut_made(const struct dvbridge_renderer *renderer,
                                struct dvbridge_gamut_made *made);

#define DVBRIDGE_RENDER_LOW_LATENCY 1
bool dvbridge_render_set_low_latency(struct dvbridge_renderer *renderer,
                                     const struct dvbridge_hdr10_mapping *mapping);
bool dvbridge_render_low_latency(const struct dvbridge_renderer *renderer);
/* Hades: HDR10+ sent as Dolby Vision, in Low-Latency: the HDR10+ metadata (SMPTE ST 2094-40) of the picture that
 * the renders from now on draw, as dvbridge_hdr10plus_plain() takes them, for a picture whose Dolby Vision metadata
 * are made from them (dvbridge_hdr10plus.h: an identity mapping and level 1 from their statistics). In Low-Latency
 * the player maps the picture to the display: a picture whose metadata carry a tone curve that can be used is
 * mapped by that curve as dvbridge_render_plain() maps an HDR10+ picture (map_hdr10plus(): libplacebo's
 * pl_tone_map_st2094_40 on the Bezier curve, from the brightest of the scene, a table of 1024 entries made again
 * where the metadata change), to the target of the Low-Latency mapping; the rest of the render is as before (the
 * gamut mapping, the black of the display, the peak held, the transport). Everything else is drawn as before, bit
 * for bit: none given (NULL, the default), metadata without such a curve (level 1 guides the curve of the mapping,
 * as always), HLG sent as Dolby Vision, the test pattern, and Low-Latency off (with Dolby Vision Standard the
 * display maps the picture, and nothing of this is read). Metadata that do not hold (a value that is not finite or
 * out of its range) count as none. Fail closed: a render with the curve that fails, where the same picture draws
 * without it, is made again without it, and the pictures of the rest of the stream are drawn without it (the note
 * hdr10plus_ll_failed); no picture is lost to it. The caller sets it for every picture, with that picture's own
 * metadata (and what a picture without metadata of its own gets): it is kept until it is set again, and a reset
 * takes it back to none. The reference renderer of a check of the bytes takes main's (it changes the picture on
 * purpose). dvbridge_render_hdr10plus_curve(): the last render mapped its picture by the curve (gave it to
 * libplacebo as the curve of its mapping). dvbridge_render_hdr10plus_fits(): the last render drew its picture with
 * an HDR10+ tone curve that mapped nothing, because the display holds the scene: libplacebo maps nothing that fits
 * (pl_tone_map_params_noop(): the scene's brightest within the display's peak, the same black), as the steps of its
 * passes say, and the picture's brightness went out as mastered. In Low-Latency, and also of a picture of HDR10+
 * mapped to a display (dvbridge_render_plain()); a picture that a texture held is not said to fit. */
#define DVBRIDGE_RENDER_HDR10PLUS_LL 1
#define DVBRIDGE_RENDER_HDR10PLUS_FITS 1
void dvbridge_render_set_hdr10plus(struct dvbridge_renderer *renderer,
                                   const struct dvbridge_plain_hdr10plus *hdr10plus);
bool dvbridge_render_hdr10plus_curve(const struct dvbridge_renderer *renderer);
bool dvbridge_render_hdr10plus_fits(const struct dvbridge_renderer *renderer);
/* Hades: HDR over the tunnel (DVBRIDGE_HDR10_TUNNEL_LAB): an HDR10, HLG or HDR10+ picture (or a
   Dolby Vision
 * one reconstructed as HDR10) that is sent as YCbCr 4:2:2 at 12 bits packed in the RGB 8 bpc
 * transport, as it is:
 * with the tunnel set, dvbridge_render_plain() and dvbridge_render_hdr10() draw their picture into
 * the 3840x2160
 * picture of the transport (dvbridge_render_texture(), what the GUI is drawn over), BT.2020 with
 * the transfer of
 * the stream, in [0, 1], black outside the place of the picture; the output is the raster, so
 * another size is
 * refused (false, nothing drawn). dvbridge_render_pack() then packs it with no metadata (the
 * picture alone: the
 * layout and the arithmetic of the converted transport, dvbridge_gl_pack_no_metadata()) and
 * dvbridge_render_commit() has nothing to send. False where the renderer has no picture of the
 * transport (the one
 * of dvbridge_renderer_create_hdr10()) or Low-Latency is on. Off by default.
 * dvbridge_render_tunnel(): the last
 * picture drawn was such a frame, and is ready to pack. */
#define DVBRIDGE_RENDER_TUNNEL 1
bool dvbridge_render_set_tunnel(struct dvbridge_renderer *renderer, bool tunnel);
bool dvbridge_render_tunnel(const struct dvbridge_renderer *renderer);
/* Hades (3.0): a picture of dvbridge_render_plain() for the tunnel, drawn into the output and packed at once: the
 * bytes that dvbridge_render_pack() makes of it, without the 3840x2160 picture of 32-bit floats between the two
 * (127 MB written and read again for every picture). For a frame that nothing is drawn over: there is no picture to
 * draw on (dvbridge_render_texture() gives none), and nothing is kept for the same picture drawn again, which costs
 * less the other way (dvbridge_render_reused()). target: as for dvbridge_render_packed(). False, with nothing to
 * present, where it cannot be: dvbridge_render_plain_packs() says so before (the tunnel set, quad operations in
 * fragment shaders, and the picture at its own size, at an even column and of an even width). */
#define DVBRIDGE_RENDER_PLAIN_PACKED 1
bool dvbridge_render_plain_packs(const struct dvbridge_renderer *renderer, struct dvbridge_view view);
bool dvbridge_render_plain_packed(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                                  const struct dvbridge_plain *plain, struct dvbridge_view view, pl_tex target,
                                  bool flip_y);
/* Hades: with Low-Latency on, a test pattern instead of the picture, for the first look at a display
 * (the tunnel's layout as the display reads its Low-Latency input): from the top, in quarters of the
 * raster, eight BT.709 bars at 100 cd/m2 (white, yellow, cyan, green, magenta, red, blue, black) in
 * BT.2020; a grey ramp from black to the display's peak; a staircase of luma codes 1024 to 1279, one
 * code every 15 pixels, grey; and staircases of chroma codes, Cr 1920 to 2047 on the left and Cb 2048
 * to 2175 on the right, at luma code 1536. The GUI is drawn over it as over a picture. */
void dvbridge_render_set_ll_pattern(struct dvbridge_renderer *renderer, bool pattern);

/* Optional full-raster, overlay-free fast path. The caller owns an exact RGBA8
 * linear target; all other layouts keep the separate full-precision path. */
bool dvbridge_render_packed(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                           const void *metadata, size_t bytes, double pts, double el_pts,
                           struct dvbridge_geometry geometry, pl_tex target, bool flip_y);
pl_tex dvbridge_render_texture(const struct dvbridge_renderer *renderer);
const struct dvbridge_candidate *dvbridge_render_candidate(const struct dvbridge_renderer *renderer);
bool dvbridge_render_commit(struct dvbridge_renderer *renderer);
/* Hades: the frame that sets the Dolby Vision signal up with the change of mode of a video that
 * opens, before its first picture (CDVBridgeGLES::DrawStartSignal()): no picture; the candidate of
 * metadata (bytes of them) is prepared in the renderer's own serializer as for a picture of the
 * whole raster in the transport converted to BT.2020, and is the renderer's prepared frame:
 * dvbridge_render_candidate() gives its packets, and dvbridge_render_commit() commits it once it is
 * presented, so that the frame after it takes another metadata id. What was prepared before is
 * dropped first (dvbridge_renderer_recover()); nothing is drawn, and there is no picture of it
 * (dvbridge_render_texture() gives none). False where the serializer refuses the metadata: *why
 * (may be NULL) says why, and nothing is prepared. */
#define DVBRIDGE_RENDER_SIGNAL 1
bool dvbridge_render_signal(struct dvbridge_renderer *renderer, const void *metadata, size_t bytes,
                            const char **why);
/* Hades: the last prepared picture is FEL drawn without its residual (no enhancement picture). */
bool dvbridge_render_residual_omitted(const struct dvbridge_renderer *renderer);
/* Hades: the last prepared picture was drawn with the residual of its enhancement layer: the
 * layer was paired with it and the mapping of its metadata reconstructs residuals. What the
 * caller would otherwise map the metadata once more to know, as the render mapped it. */
#define DVBRIDGE_RENDER_RESIDUAL_DRAWN 1
bool dvbridge_render_residual_drawn(const struct dvbridge_renderer *renderer);
/* Hades: what the packed render, or the other one, does with the area outside the active
 * picture. 0: written with the rest (the last render had none, was scaled or was of the other
 * kind, or it is turned off). 1: written before the reconstruction in the last render. 2: no
 * longer written before it by this renderer, because its renders failed with that and not
 * without it. */
int dvbridge_render_early_mask(const struct dvbridge_renderer *renderer, bool packed);
/* Hades: whether the area outside the active picture may be written before the reconstruction
 * (the default). Turned off to measure on hardware what it saves, and by the host test. */
void dvbridge_render_allow_early_mask(struct dvbridge_renderer *renderer, bool allow);
/* Hades: whether the source transport may take the decoder's planes as the composer's where the
 * RPU maps the base layer with the identity (the default; see identity_planes() in
 * dvbridge_render.c: the same codes, and the composer's pass is not made). Turned off by the host
 * test, to compare. identity_planes: the last picture prepared took them. */
#define DVBRIDGE_RENDER_IDENTITY_PLANES 1
void dvbridge_render_allow_identity_planes(struct dvbridge_renderer *renderer, bool allow);
bool dvbridge_render_identity_planes(const struct dvbridge_renderer *renderer);
/* Hades: a render of a frame with something drawn over it (dvbridge_render_set_drawn()) that draws
 * the picture of the render before it again, the same way (the same GL textures of its planes and of
 * its layer, the same times, metadata, place, part of the picture, active area, settings and
 * target), takes what that render made instead of making it again: in
 * the source transport its composed planes, their rows of 4:2:2 and the codes of the IPT tunnel
 * (the picture under the GUI is made again from them, and packed); converted (Low-Latency too),
 * its picture, as that render left it where nothing was drawn into it since, else from a copy of it
 * that the first render of the same picture again keeps (132 MB at 3840x2160, until the stream
 * ends). The same inputs, the same bytes: a pause with the OSD or a menu over it, and a picture
 * shown for more than one refresh with something over it, no longer compose and convert the
 * picture at every refresh. reuse (the default): allowed; turned off to measure what it saves, and
 * by the host test, to compare. reused: the last render took it (such a frame costs less than the
 * render of a picture, and is not one to measure the cost of a picture by), Hades: or the picture that
 * a texture of dvbridge_render_hdr10() held (dvbridge_render_set_picture()). The caller tells the
 * renderer when it draws into the picture (dvbridge_render_texture_drawn()). */
/* Hades: how the mapping to a display (libplacebo's colour mapping) of this renderer takes the PQ curves:
 * 1 read from tables made in double precision (libplacebo-9982), -1 computed with pow() (this GPU does not
 * make the tables; libplacebo says why), 0 not known yet (nothing mapped) */
int dvbridge_render_pq_tables(const struct dvbridge_renderer *renderer);
#define DVBRIDGE_RENDER_REUSE 1
void dvbridge_render_allow_reuse(struct dvbridge_renderer *renderer, bool allow);
bool dvbridge_render_reused(const struct dvbridge_renderer *renderer);
/* Hades: a step down from the faithful picture, for graphics that cannot draw a frame in the time
 * of a refresh. With libplacebo's reshaping (dvbridge_render_use_ccm_composer(), false), the
 * planes that are scaled up to the size of the picture are scaled up bilinearly (the sampling of
 * the GPU itself) instead of with Lanczos, more of them at each level:
 *   0: none, the faithful picture (the default);
 *   1: the chroma of the base layer;
 *   2: also the chroma of the enhancement layer;
 *   3: also the luma of the enhancement layer.
 * Measured on three pictures of a profile 7 FEL stream on a software renderer, against level 0, in
 * codes of 4095 of the reconstructed PQ picture: levels 1, 2 and 3 change up to 22 %, 48 % and 56 %
 * of the pixels, most of them by one code, none by more than 7, 10 and 16 codes. Nothing else
 * changes: the metadata, the transport, the area outside the active picture. For every render of
 * this renderer after the call, of either kind; a level out of range counts as the nearest one,
 * and dvbridge_renderer_reset() keeps it.
 * With the composer of ETSI GS CCM 001 (the default), which resamples the enhancement layer with
 * the integer filters of annex B.3 (libplacebo-9940), ordered by what each costs in fidelity for
 * the texture fetches it saves (about 197 million a 3840x2160 frame at level 0, counted in the
 * shaders):
 *   1: the luma of the enhancement layer between columns from the two nearest samples (8 taps:
 *      25 million fetches fewer);
 *   2: also between rows, and its chroma between columns (39 million);
 *   3: also the composed chroma scaled up bilinearly (106 million, a pass fewer); and, with either composer, a
 *      picture shown smaller than it is decoded and scaled down through textures of half floats (half the bytes
 *      of its largest passes; dvbridge_render_hdr10()).
 * Measured the same way, on the composer's planes: levels 1 and 2 change nothing where the
 * enhancement layer is flat (pictures 3 and 27), and on picture 51 11.7 % and 34.3 % of the
 * pixels of the active picture, by 12 codes at most; level 3 changes 2.1 % to 47.8 %, up to 331
 * codes at edges of strong colour, which is why it comes last although it saves the most. A
 * picture that the clause does not cover is composed by the reshaping, at its own level.
 * Since 3.0, with either composer, a picture mapped to HDR10 or SDR and shown larger than it is (1920x1080 on a
 * 3840x2160 output; dvbridge_render_hdr10()) is mapped first and made larger then, from level 1 on: a quarter of the
 * pixels to map, 27 to 40 % less work on a software renderer. Measured on 112 pictures of two films of which the full
 * size is known, and on a chart of hard edges, against the full size mapped in the same way (Delta E ITP):
 *   display       film of 69 pictures   film of 43            pictures nearer / farther by over 0.1 %
 *                 usual  mapped first   usual  mapped first
 *   1000 cd/m2    7.635  7.633          6.885  6.895          11 / 16
 *   600 cd/m2     7.272  7.272          6.678  6.691          20 / 36
 *   400 cd/m2     6.962  6.964          6.469  6.485          24 / 45
 *   150 cd/m2     6.166  6.171          5.917  5.955          29 / 61
 *   SDR           5.283  5.313          5.464  5.517           4 / 97
 * As near on a bright display, and a little farther on a dim one and in SDR (7.5 % in the worst picture; the chart 1.4
 * to 5.4 %), so the usual order stays where the GPU keeps up. */
#define DVBRIDGE_STEP_LEVELS 4
void dvbridge_render_set_step(struct dvbridge_renderer *renderer, int level);
int dvbridge_render_step(const struct dvbridge_renderer *renderer);
/* Hades: the step-down levels that change anything in a render of this renderer, as a mask: bit n is
 * set when level n draws another picture than the level of the mask above it (bit 0, the faithful
 * picture, always is). residual: the render draws the residual of an enhancement layer. With it,
 * levels 1, 2 and 3 all do: this renderer has the planes of that layer scaled up with the upscalers
 * that levels 2 and 3 change (libplacebo-9920). Without it no plane of that layer is drawn (there is
 * none, or libplacebo leaves out a layer whose metadata reconstructs no residual), and only level 1
 * does. A caller that lowers the fidelity by itself steps only between the levels of the mask: a
 * level outside it would change nothing. With the composer of ETSI GS CCM 001 the enhancement layer
 * is resampled with the filters that levels 1 and 2 change (libplacebo-9940), and without the
 * residual only level 3 changes anything, the upscaler of the composed planes: 0x9. Hades: with the
 * source transport (its last picture went out so), which scales up no composed plane, level 3
 * changes nothing: 0x7 with the residual, 0x1 without. Hades: but a picture scaled to the screen,
 * which the source transport scales in the composer's representation (more GPU time than
 * converted), goes out converted from level 1 on, as earlier builds sent it, and level 3 scales it
 * up bilinearly there: 0xf with the residual, 0xb without, at every level it is drawn at. Hades (3.0):
 * and one mapped to HDR10 or SDR that is made larger, which level 1 maps first: 0xb without the residual. */
unsigned int dvbridge_render_step_levels(const struct dvbridge_renderer *renderer, bool residual);
/* Hades: whether the renderer composes the picture as ETSI GS CCM 001 does (see
 * dvbridge_render_use_ccm_composer()) */
bool dvbridge_render_ccm_composer(const struct dvbridge_renderer *renderer);
/* Hades: whether the picture is composed as the composer of ETSI GS CCM 001 V1.1.1 (clause 5.4)
 * composes it (the default): the chroma mapped at 4:2:0 with the luma down-sampled as the clause
 * says, codes read as s / 2^n, the residual inverse-quantized on the integer codes of the
 * resampled enhancement layer (libplacebo's pl_render_params.dovi_ccm). Off: libplacebo's own
 * reshaping, as before, to compare on hardware. A picture outside the clause's scope is composed
 * by libplacebo's reshaping either way (libplacebo logs why). */
void dvbridge_render_use_ccm_composer(struct dvbridge_renderer *renderer, bool use);
/* Hades: whether the composer of ETSI GS CCM 001 maps the chroma by MMR with a table for each of its
 * three samples (libplacebo's pl_render_params.dovi_ccm_mmr_table, libplacebo-9977): the terms of one
 * sample alone summed on the CPU for every code of it, read from a texture, the others evaluated in
 * the shader. The same composed planes, bit for bit (measured on Mesa's zink); whether it is faster
 * depends on the GPU: off here until it is asked for, which Kodi does where the GPU's compiler makes
 * the table's program the lighter one, or as advancedsettings.xml says
 * (<video><dvmmrtable>true</dvmmrtable></video>, DVMmrTableChoice.h): the composer's chroma pass
 * then has a name of its own in the GPU time of each pass ("DV composer: chroma (CCM 001 5.4, MMR
 * table)", dvbridge_render_time_passes()). The reference of a check of the bytes
 * (dvbridge_render_reference()) always evaluates every term: a check with it on compares the two.
 * Without libplacebo's switch it does nothing. */
void dvbridge_render_use_mmr_table(struct dvbridge_renderer *renderer, bool use);
bool dvbridge_render_mmr_table(const struct dvbridge_renderer *renderer);
/* Hades: ... with the arithmetic of that table in integers of up to 24 bits instead of in floats
 * (pl_render_params.dovi_ccm_mmr_ints): the same planes, by the lighter program for a GPU that multiplies
 * such integers as fast as floats. False by default; nothing without the table. */
#define DVBRIDGE_RENDER_MMR_INTEGERS 1
void dvbridge_render_use_mmr_integers(struct dvbridge_renderer *renderer, bool use);
/* Hades: how the picture of the last render was composed, which is not always what was asked for
 * (dvbridge_render_use_ccm_composer()): DVBRIDGE_COMPOSED_CCM as the composer of ETSI GS CCM 001
 * composes it; DVBRIDGE_COMPOSED_RESHAPING by libplacebo's own reshaping, which the setting asks for,
 * or where the composer does not cover the picture (MMR on the luma, a layer of another size...:
 * libplacebo logs why) or failed on the GPU; DVBRIDGE_COMPOSED_NONE before a render, after one that
 * failed, and for a picture that is no Dolby Vision one (dvbridge_render_plain()). */
#define DVBRIDGE_COMPOSED_NONE 0
#define DVBRIDGE_COMPOSED_CCM 1
#define DVBRIDGE_COMPOSED_RESHAPING 2
int dvbridge_render_composed(const struct dvbridge_renderer *renderer);
/* Hades: the transfer of the base layer of the pictures that follow, as the Dolby Vision configuration
 * of the stream says it (its base layer signal compatibility; DVBRIDGE::BaseLayerTransferOf() in Kodi):
 *  - DVBRIDGE_BASE_PQ: SMPTE ST 2084, or a compatibility that says nothing of it: composed as always;
 *  - DVBRIDGE_BASE_SDR: SDR, in Recommendation ITU-R BT.1886 (compatibility 2: profile 8.2). ETSI GS
 *    CCM 001 then composes its samples at 14 bits and converts them to SMPTE ST 2084 (clause 5.5),
 *    which libplacebo does (libplacebo-9955);
 *  - DVBRIDGE_BASE_HLG: HLG (compatibility 4: profile 8.4), which the clause does not name. Composed
 *    as a base layer in ST 2084 where the RPU declares its HDR picture in ST 2084 at hdr_bit_depth, as
 *    the clause sends one: the reshaping of the RPU then takes the HLG signal to that picture
 *    (libplacebo-9975);
 *  - DVBRIDGE_BASE_HLG_TO_PQ: HLG in BT.2020 as an ordinary HLG video is (no Dolby Vision metadata
 *  of
 *    its own: HLG sent as Dolby Vision, videoscreen.hadeshlgasdv), whose RPU is that of profile 8.1
 *    (the identity mapping: the metadata describe a picture in ST 2084). Not composed: libplacebo
 *    draws it to BT.2020 in ST 2084, through the HLG system of BT.2100 (the inverse OETF and the
 *    OOTF)
 *    for a display of DVBRIDGE_HLG_NOMINAL_PEAK cd/m2 and no more, with no tone mapping, and it
 *    goes
 *    out in the converted transport (never the source transport, whose composer would take the HLG
 *    signal for one in ST 2084).
 * Where libplacebo does not compose such a picture so (the setting of libplacebo's reshaping for a
 * base layer in BT.1886, an RPU over HLG that declares another picture, or a reason that libplacebo
 * logs), the picture is not drawn, never one composed as if its base layer were in PQ. The bridge
 * gives libplacebo pl_render_params.dovi_ccm_bl_transfer. DVBRIDGE_BASE_PQ when a renderer is made. */
enum dvbridge_base_transfer {
    DVBRIDGE_BASE_PQ = 0,
    DVBRIDGE_BASE_SDR = 1,
    DVBRIDGE_BASE_HLG = 2,
    DVBRIDGE_BASE_HLG_TO_PQ = 3,
};
/* Hades: the nominal peak luminance of the display that an HLG picture is drawn for when it is sent
   as Dolby
 * Vision (DVBRIDGE_BASE_HLG_TO_PQ), in cd/m2; in Low-Latency, where the player maps the picture to
 * the display,
 * the peak of the display instead (the picture is then shown as BT.2100 says on that display). 1000
 * is the
 * nominal peak of the reference HLG display of
 * Recommendation ITU-R BT.2100 (table 5, "nominal peak luminance of the display 1000 cd/m2"), where
 * the system
 * gamma of the OOTF is 1.2, and the display of Report ITU-R BT.2408 that puts reference white (HLG
 * signal 0.75) at
 * 203 cd/m2: the same white as HDR10 video's graphic white. It is the peak at which the BT.2100
 * gamma needs no
 * extension, the same as libplacebo uses for HLG without any other (PL_COLOR_HLG_PEAK). The picture
 * is made as
 * that display shows it, and the real display maps it from there by its Dolby Vision metadata. */
#define DVBRIDGE_HLG_NOMINAL_PEAK 1000.0f
void dvbridge_render_set_base_transfer(struct dvbridge_renderer *renderer, int transfer);
/* Hades: the last render of a picture whose base layer is not in PQ (above) failed because libplacebo
 * did not compose it: that transfer, or DVBRIDGE_BASE_PQ */
int dvbridge_render_base_refused(const struct dvbridge_renderer *renderer);

/* Hades: a check of the bytes that a renderer sends (dvbridge_verify.h). The reference renderer is
 * one of its own, made with dvbridge_renderer_create_reference(), never committed, and set up for
 * every render it makes as a new renderer is: it keeps no frame, no hook turned off and nothing
 * learnt of the bars written first, writes the area outside the active picture with the rest and
 * its picture black first. dvbridge_render_reference() draws with it the picture that the other
 * renderer (main) draws or would draw now, at its fidelity step-down level, with its composer and
 * from its transport state (the candidate is prepared from main's context, which it does not
 * change), into the framebuffer of a 3840x2160 RGBA8 texture, first row at the bottom as in a
 * window. (What chooses another picture on purpose is taken from main; what is to give the same
 * bytes as without it is off in the reference: a switch of either kind added to the renderer has
 * to be one or the other here.) The ways:
 *  - direct: the way that writes the transport directly (dvbridge_render_packed(), into target,
 *    which is that texture), as main draws a frame without GUI elements when it can; the two ways
 *    differ by a code here and there, so a check draws the way that main drew;
 *  - else composed: the picture into the reference's own RGBA32F texture, packed by packer (one
 *    with two fetches a pixel: dvbridge_gl_packer_create_plain()).
 * Every pixel that the render does not write reads as no transport pixel does (0xff00ff).
 * packets: the transport packets that the frame carries, for where its metadata bits are. */
#define DVBRIDGE_RENDER_REFERENCE 1
struct dvbridge_gl_packer;
struct dvbridge_renderer *dvbridge_renderer_create_reference(pl_gpu gpu, pl_log log);
bool dvbridge_render_reference(struct dvbridge_renderer *reference,
                               const struct dvbridge_renderer *main, const struct pl_frame *source,
                               const void *metadata, size_t bytes, double pts, double el_pts,
                               struct dvbridge_geometry geometry, bool direct, pl_tex target,
                               unsigned framebuffer, struct dvbridge_gl_packer *packer,
                               unsigned *packets);

/* Hades: a picture for a reader alone (Kodi's video analyser), never one that goes out: the picture
 * that the renderer main draws with dvbridge_render_hdr10() (plain NULL) or dvbridge_render_plain(),
 * drawn again by a renderer of its own (aside, made with dvbridge_renderer_create_hdr10()) into its
 * texture (dvbridge_render_hdr10_texture(aside)), with what of main chooses another picture on purpose
 * (as dvbridge_render_reference() takes it: the fidelity step-down level, the composer and its MMR
 * table, the gamut table) and with the mapping given in place of main's; the transfer of the base layer
 * is the picture's own, which the caller sets on aside (dvbridge_render_set_base_transfer()), as for
 * main:
 *  - NULL, or one that is off: the picture as composed, before anything maps it (of Dolby Vision, the
 *    reconstruction alone: BT.2020, PQ), without main's 3D LUT or upscaler;
 *  - else that mapping, with main's 3D LUT and upscaler (unless main found that this GPU does not draw
 *    them): the picture as it would go out with that mapping.
 * Nothing of main changes, nor of what it draws: aside has its own libplacebo renderer (which keeps
 * nothing of one frame for the next: no frame mixer, no peak detection) and its own textures. false:
 * nothing drawn (a mapping that is not valid, or the render failed). */
#define DVBRIDGE_RENDER_ASIDE 1
bool dvbridge_render_aside(struct dvbridge_renderer *aside, const struct dvbridge_renderer *main,
                           const struct pl_frame *source, const void *metadata, size_t bytes,
                           const struct dvbridge_plain *plain, double pts, double el_pts,
                           const struct dvbridge_hdr10_mapping *mapping, struct dvbridge_view view,
                           int width, int height);

/* Hades: the GPU programs of the ways a session can draw the frames of a stream, made ready before
 * the first one is presented, with that frame (dvbridge_render_warm()). Each program is made when a
 * frame first needs it: the first frame with GUI elements or subtitles over a picture drawn directly
 * (it is composed), the first frame at another fidelity step-down level, the first frame of an
 * enhancement layer that is resynchronizing after a seek (drawn without its residual). On a GPU that
 * has little time to spare, that frame is late. What is drawn here: the frame composed and, where
 * scanout is given and the GPU can, drawn directly; at every level of the mask levels (the level
 * the renderer is set to always, first, then the nearest), and when it has the residual of its
 * enhancement layer, also without that layer. Composed into the renderer's picture, directly into
 * scanout, and one composed picture packed with packer into framebuffer (the target of the frames,
 * which the next frame writes whole); each render waited for. Nothing is presented, and nothing of
 * the renderer's state changes: not its candidate, transport state, notes, level or what it has
 * found of the bars written first; libplacebo's errors are reset. Renders are made while the time
 * since the start is under budget_ms. Returns how many renders were made. */
#define DVBRIDGE_RENDER_WARM 1
struct dvbridge_gl_packer;
struct dvbridge_warm_report {
    unsigned asked;  /* renders of the list */
    unsigned made;   /* ... made */
    unsigned failed; /* ... that failed (libplacebo or the metadata refused them) */
    unsigned left;   /* ... not made: the time was up */
    double ms;       /* the time it took */
    /* Hades: why the first of the renders that failed drew nothing (dvbridge_render_refused(), else
     * dvbridge_render_not_drawn(), after it); NULL where none failed, or it gave no reason */
#define DVBRIDGE_WARM_REPORT_WHY 1
    const char *first_failed;
    /* Hades: what the renders left, which is cleared so that the frames do not inherit it (it was
     * cleared without a record): libplacebo's errors (a mask of enum pl_render_error; libplacebo
     * logs each when it happens, PL_RENDER_ERR_DOVI_COMPOSER among them) and the hooks it turned
     * off, and the OpenGL errors that they left (none of which was logged; a render that writes
     * the transport directly takes those it raises as its failure, counted in failed) with the
     * first of them */
#define DVBRIDGE_WARM_REPORT_ERRORS 1
    unsigned placebo_errors;
    unsigned disabled_hooks;
    unsigned gl_errors;
    unsigned gl_first;
};
int dvbridge_render_warm(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                         const void *metadata, size_t bytes, double pts, double el_pts,
                         struct dvbridge_geometry geometry, unsigned levels, pl_tex scanout,
                         struct dvbridge_gl_packer *packer, unsigned framebuffer, double budget_ms,
                         struct dvbridge_warm_report *report);

/* Hades: how the Dolby Vision signal is sent (ETSI GS CCM 001 V1.1.1, clause 6). With the source
 * transport (dvbridge_source.h): the composer's picture as it
 * is, in the colour representation of its RPU, and a DM header that describes it; where it does
 * not cover a picture (a scaled one, one that is not composed as CCM 001 composes it, a composer
 * output of other than 12 bits), that picture goes out as without it. Without it (the default of
 * the renderer): reconstructed and converted to BT.2020 YCbCr, as before. */
#define DVBRIDGE_RENDER_SOURCE 1
void dvbridge_render_use_source_transport(struct dvbridge_renderer *renderer, bool use);
/* Hades (3.0): the next pictures of native output are smaller than they come because the user wants the whole film in the
 * shape of a screen (xbmc/windowing/ScreenShape.h). Such a picture goes out converted, as every one that is scaled down,
 * and here it is scaled with the filter of Catmull and Rom in linear light, which keeps more of the fine detail of a film
 * than the one of every other picture that is scaled down, and rings a little around the hardest edges, such as those of
 * letters: for no other picture is it changed. false, the default: nothing is */
#define DVBRIDGE_RENDER_SMALLER 1
void dvbridge_render_set_smaller(struct dvbridge_renderer *renderer, bool smaller);
/* Hades (3.0): the raster of the output, from the next frame on: 3840x2160 (the default), or 1920x1080 for an output that
 * has no 3840x2160 (dvbridge_set_raster()). At 1920x1080 a frame of standard Dolby Vision is composed whole, scaled
 * into the top left 1920x1080 of the picture of the transport and packed from there by the packer of that raster
 * (dvbridge_gl_packer_create_1080()): the converted transport alone. The source transport, a picture drawn into its
 * target, Low-Latency and HDR over the tunnel are for 3840x2160. False, and nothing changed, for any other size. */
bool dvbridge_render_set_raster(struct dvbridge_renderer *renderer, int width, int height);
/* Hades: with the source transport, a picture (YCbCr of profiles 7 and 8, or IPT of profile 5 in the
 * matrices of its RPU) goes out in IPT-PQ-c2 with the matrices of a licensed core, as a licensed core
 * sends it (dvbridge_source_to_ipt(), dvbridge_ipt.h), below step-down level 3; false: as composed. Off by default. ipt: the last picture
 * went out so. */
void dvbridge_render_use_ipt(struct dvbridge_renderer *renderer, bool use);
bool dvbridge_render_ipt(const struct dvbridge_renderer *renderer);
/* Hades: the rows of 4:2:2 chroma of the source transport made by a compute shader with a shared tile
 * of the rows of 4:2:0 (dvbridge_source_compute_rows(): the same bytes, fewer texture fetches). Off
 * until asked for, and in the reference of a check of the bytes (dvbridge_render_reference(): its own
 * packer, which is never asked), so that a check compares it with pass 2. usable: made on this GPU
 * and not failed; computed: the rows of the last picture prepared in the source transport were made
 * so. */
#define DVBRIDGE_RENDER_COMPUTE_ROWS 1
void dvbridge_render_use_compute_rows(struct dvbridge_renderer *renderer, bool use);
bool dvbridge_render_compute_rows_usable(const struct dvbridge_renderer *renderer);
/* Hades: ... and the rows by pass 2 all the same, the request above then being of the IPT tunnel alone
 * (dvbridge_source_fragment_rows(): the same bytes) */
#define DVBRIDGE_RENDER_FRAGMENT_ROWS 1
void dvbridge_render_use_fragment_rows(struct dvbridge_renderer *renderer, bool use);
/* Hades: the request above takes the conversion of the IPT tunnel (dvbridge_render_use_ipt()) to one
 * compute pass as well, where each pixel's chain is taken once and not the left pixel's of a pair
 * twice (dvbridge_source_ipt_compute_usable(); OpenGL ES 3.1). usable: made on this GPU and not
 * failed; computed: the last picture prepared in IPT was converted so. */
#define DVBRIDGE_RENDER_COMPUTE_IPT 1
bool dvbridge_render_compute_ipt_usable(const struct dvbridge_renderer *renderer);
bool dvbridge_render_ipt_computed(const struct dvbridge_renderer *renderer);
/* Hades: whether the passes of the IPT tunnel were made on this GPU at all
 * (dvbridge_source_can_ipt()); without them, a picture of the source transport goes out as composed
 * where the tunnel is asked for */
#define DVBRIDGE_RENDER_CAN_IPT 1
bool dvbridge_render_can_ipt(const struct dvbridge_renderer *renderer);
/* Hades: which forms of pass 4 of the source transport take the even pixel's codes of a pair drawn
 * over from the invocation next to it (dvbridge_source_quad(): bit 1, the GUI read in place; bit 0,
 * the composited picture, is never set); 0 without quad operations, and in the reference of a check
 * of the bytes */
#define DVBRIDGE_RENDER_SOURCE_QUAD 1
unsigned dvbridge_render_source_quad(const struct dvbridge_renderer *renderer);
bool dvbridge_render_rows_computed(const struct dvbridge_renderer *renderer);
/* Hades: whether the display is sent the trims of the metadata (dvbridge_set_trims()); true by
 * default */
void dvbridge_render_send_trims(struct dvbridge_renderer *renderer, bool send);
/* Hades: the metadata of the pictures drawn from now on are Hades' own (HDR10+ sent as Dolby Vision, HDR10 or HLG
 * measured as Dolby Vision), not an RPU of the video (dvbridge_set_own_metadata()); set with every picture */
void dvbridge_render_set_own_metadata(struct dvbridge_renderer *renderer, bool own);
/* Hades: the form of the metadata sent (dvbridge_set_form(): the level 5 block, DVBRIDGE_L5_*, and DVBRIDGE_FORM_*);
 * DVBRIDGE_L5_PLACED and 0 by default */
void dvbridge_render_set_form(struct dvbridge_renderer *renderer, int l5, unsigned form);
/* Hades: the black adjustment of standard output (dvbridge_set_black_step()) */
void dvbridge_render_set_black_step(struct dvbridge_renderer *renderer, int step);
/* Hades: the black lifted in the pixels of standard (TV-led) output, a choice that is not the most faithful
 * (videoscreen.hadesdvblacklift, issue #37): lift codes of 12 bits just above black, which stays as it is with
 * the bars (3.0.1: pure black came out grey, and the picture had to be darkened on the TV), 0 to DVBRIDGE_BLACK_LIFT_MAX
 * (dvbridge_black_lift_code() of dvbridge_gl_pack.h), in every transport of a frame with metadata: the source
 * transport (dvbridge_source_black_lift()), the converted one (dvbridge_gl_packer_black_lift()) and the direct
 * way (its packing and the bars it writes first); never in Low-Latency, whose picture is mapped to the display.
 * From the next frame packed; 0, the default: the picture's codes, the same bytes as without it. */
#define DVBRIDGE_RENDER_BLACK_LIFT 1
void dvbridge_render_set_black_lift(struct dvbridge_renderer *renderer, int lift);
/* Hades: more brightness in standard (TV-led) output, a choice that is not the most faithful
 * (videoscreen.hadesdvbrighter, DVBRIDGE_BRIGHTER_* of dvbridge_core.h): a scene of a video whose brightest is below
 * the display's peak (the one given to dvbridge_render_set_cm40()) and above 100 cd/m2 is taken up towards that peak,
 * in its pixels in every transport of a frame with metadata (dvbridge_brighter_code() of dvbridge_gl_pack.h: the
 * source transport, the converted one and the direct way) and in the level 1 block that the display is sent, the
 * trims of the video left out while it is (dvbridge_set_brighter()); never in Low-Latency, whose picture is mapped to
 * the display ("Brighter than mastered", dvbridge_hdr10_mapping::expand, takes that one up), nor in the frames of the
 * menus. From the next frame prepared; DVBRIDGE_BRIGHTER_OFF, the default: the same bytes as without it. */
#define DVBRIDGE_RENDER_BRIGHTER 1
void dvbridge_render_set_brighter(struct dvbridge_renderer *renderer, int mode);
/* Hades: where more brightness starts and how much of its rise it gives (videoscreen.hadesdvbrighterstart and
 * videoscreen.hadesdvbrighteramount; dvbridge_set_brighter_shape() of dvbridge_core.h: start in cd/m2, held the
 * percent of the rise held back), from the next frame prepared; 0, 0, the default: the curve as before, the same
 * bytes */
#define DVBRIDGE_RENDER_BRIGHTER_SHAPE 1
void dvbridge_render_set_brighter_shape(struct dvbridge_renderer *renderer, int start, int held);
/* Hades: whether a frame whose RPU has no content mapping v4.0 part is sent with dovi_tool's default one
 * (dvbridge_set_cm40_default()); false by default */
void dvbridge_render_add_cm40_default(struct dvbridge_renderer *renderer, bool add);
/* Hades: whether every frame is sent as the first picture of a scene (dvbridge_set_refresh_all()); false by
 * default */
void dvbridge_render_refresh_all(struct dvbridge_renderer *renderer, bool all);
/* Hades: the content mapping v4.0 setting (dvbridge_set_cm40(): DVBRIDGE_CM40_*), the peak of the display a 12-bit
 * PQ level (0 not known) */
void dvbridge_render_set_cm40(struct dvbridge_renderer *renderer, int mode, unsigned display_peak_pq);
/* Hades: these level 5 offsets of video left aside from its next frame on, or taken again (dvbridge_ignore_l5()) */
void dvbridge_render_ignore_l5(struct dvbridge_renderer *renderer, unsigned video, const unsigned offsets[4],
                               const char *why);
/* Hades: the level 5 offsets of video read as offsets of its picture from its next frame on, or as before
 * (dvbridge_l5_of_picture()) */
void dvbridge_render_l5_of_picture(struct dvbridge_renderer *renderer, unsigned video, bool on);
/* Hades: the video of the frames prepared from now on, and the decision kept for it (dvbridge_set_cm40_video()); and
 * the decision of the renderer (dvbridge_get_cm40_decision()) */
struct dvbridge_cm40_decision;
void dvbridge_render_set_cm40_video(struct dvbridge_renderer *renderer, unsigned video, bool menus,
                                    const struct dvbridge_cm40_decision *known);
bool dvbridge_render_cm40_decision(const struct dvbridge_renderer *renderer, struct dvbridge_cm40_decision *decision);
/* Whether the last picture prepared goes out in the source transport; *why, where it is asked
 * for and it does not: why (else NULL) */
bool dvbridge_render_source(const struct dvbridge_renderer *renderer, const char **why);
/* The GL textures of the composed planes of the last picture, where it goes out in the source
 * transport: the luma and the chroma (Cb, Cr at 4:2:0), h / 2^12 (for the host test) */
bool dvbridge_render_source_planes(const struct dvbridge_renderer *renderer, unsigned textures[2]);
/* Hades (3.0.1): where the last picture prepared is as it leaves for the display, and how it is read, for who measures
 * it (the video analyser) without a picture drawn for that. One of three:
 * - packed: the codes of the transport are in the target that it was drawn into (the direct ways: dvbridge_render_direct(),
 *   dvbridge_render_plain_packed()), as HDMI carries YCbCr 4:2:2 of 12 bits in RGB888 (ccm_rgb888() of
 *   dvbridge_source.c), black_lift and brighter in them already;
 * - luma and rows: the planes that the packer of the source transport takes, whose codes are read as its COMMON does;
 * - rgb: the picture of PQ R'G'B' that the packer of the converted transport takes (HDR over the tunnel too).
 * The codes c (luma, Cb, Cr) are R'G'B' = to_rgb (c / 4096 - offset), in PQ BT.2020 where affine is set; else that is
 * the T' of the DM header: PQ OETF(lms (PQ EOTF(T' within 0 and 1))). The textures are the renderer's: as they are until
 * the next picture is prepared, but that rgb takes what is drawn over the picture. */
struct dvbridge_sent {
    int packed;
    unsigned luma, rows, rgb;
    int raster[2];  /* its width and height */
    int picture[4]; /* x, y, width and height of the picture on it */
    int active[4];  /* x0, y0, x1, y1: black outside */
    int black[3];   /* the codes of black */
    int affine;
    float to_rgb[9], offset[3], lms[9]; /* row-major */
    /* what the packer does to the luma code after the picture (dvbridge_black_lift_code(), dvbridge_brighter_code()): of
     * a picture that is not packed; 0: nothing */
    unsigned black_lift, brighter[3];
};
bool dvbridge_render_sent(const struct dvbridge_renderer *renderer, struct dvbridge_sent *sent);
/* Hades: the level of the conversion of the pixels drawn over a picture of profile 5 that goes
 * out in the source transport (dvbridge_source_gui_level()), asked for from the next frame on: 0,
 * the default; 1, the same bytes another way; 2, the simplified rounding (a code apart in values
 * close to a half, under what is drawn over only). top: the highest level the last picture
 * prepared can be drawn at (0 where it is not one of those, or nothing above 0 was made); drawn:
 * the level the last frame packed was drawn at (0 for a frame not packed in the source transport,
 * or not packed); release: the targets of levels 1 and 2 freed; targets: their texture names.
 * Hades: a picture that the source transport carries in YCbCr at its own size without the residual
 * of an enhancement layer drawn (not in the IPT tunnel) has level 1 only: a frame with GUI elements
 * that is composed at it goes out converted (its top 1, its drawn 1; frames drawn directly as
 * before); gui_converts: the last picture prepared is one of those. See gui_converts() in
 * dvbridge_render.c for what it saves and changes. */
#define DVBRIDGE_RENDER_GUI_LEVELS 1
#define DVBRIDGE_RENDER_GUI_CONVERTS 1
void dvbridge_render_gui_level(struct dvbridge_renderer *renderer, int level);
int dvbridge_render_gui_top(const struct dvbridge_renderer *renderer);
bool dvbridge_render_gui_converts(const struct dvbridge_renderer *renderer);
int dvbridge_render_gui_drawn(const struct dvbridge_renderer *renderer);
void dvbridge_render_gui_release(struct dvbridge_renderer *renderer);
void dvbridge_render_gui_targets(const struct dvbridge_renderer *renderer, unsigned names[2]);
/* Hades: the target of dvbridge_render_packed() that wraps the window: the default framebuffer
 * (pl_opengl_wrap() without a texture or a framebuffer), which the packer of the source transport
 * draws into as framebuffer 0. Any other target is a texture, which is packed into through the
 * framebuffer that libplacebo made with it. NULL: none. Set again whenever that wrapper is made anew
 * or destroyed (another object may take its address). */
#define DVBRIDGE_RENDER_WINDOW 1
void dvbridge_render_set_window(struct dvbridge_renderer *renderer, pl_tex window);
/* Hades: what will be drawn over the picture of the next dvbridge_render_rgb(), where it is known
 * before: the GL texture gui (width x height) composited over it as Kodi composites its GUI
 * (dvbridge_source_drawn()), and nothing else. The composed way of the source transport then makes
 * the picture that Kodi draws over only where that may reach, and packs the frame reading it there
 * only (the same bytes: nothing is drawn over it elsewhere). 0: not known, the whole picture, as
 * without it. For that frame only. Anything else that is to be drawn over the picture (subtitles
 * drawn into it, a capture that reads it) asks for the rest of it first: dvbridge_render_complete(). */
#define DVBRIDGE_RENDER_DRAWN 1
void dvbridge_render_set_drawn(struct dvbridge_renderer *renderer, unsigned gui, int width,
                               int height);
/* Hades: Kodi's GUI read in place by the packer of the source transport (dvbridge_source_gui_in_place()),
 * for the next frame that is composed with a GUI of dvbridge_render_set_drawn(), as that call: peak, the
 * GUI white of Kodi's composite in units of 10000 cd/m2 (0: not asked). It takes that frame out of the
 * GUI cache. dvbridge_render_gui_in_place(): the prepared frame takes it, and the caller does not
 * composite its GUI over the picture of dvbridge_render_texture() (dvbridge_render_complete() draws the
 * picture whole and gives the composite back: false after that). Hades (3.0.1): DVBRIDGE_COVER_MEASURE
 * measures what is drawn over its bars from the GUI texture (dvbridge_source_cover_gui()), and takes every
 * edge that has bars where that cannot be (dvbridge_render_can_cover_placed()). can: the packer has the program,
 * and no frame packed so failed. Hades: gamma, the tone curve of that composite (the exponent of a pure
 * power, or 0 for the sRGB EOTF of IEC 61966-2-1); another value is not composited in place.
 * Hades: with Low-Latency the same call asks dvbridge_render_pack() to composite the GUI as it
 * packs the converted transport (dvbridge_gl_pack_no_metadata_gui(): the caller asks only where
 * the packer it gives that call has the program, dvbridge_gl_packer_gui()); the picture is drawn
 * whole as always, and dvbridge_render_gui_in_place() says so for that frame.
 * dvbridge_render_complete() gives the composite back to the caller. A pack so that fails is not
 * packed (the packer never packs so again). */
#define DVBRIDGE_RENDER_GUI_IN_PLACE 1
#define DVBRIDGE_RENDER_GUI_IN_PLACE_LL 1
void dvbridge_render_set_gui_in_place(struct dvbridge_renderer *renderer, float peak, float gamma);
bool dvbridge_render_gui_in_place(const struct dvbridge_renderer *renderer);
bool dvbridge_render_can_gui_in_place(const struct dvbridge_renderer *renderer);
/* Hades: standard (TV-led) Dolby Vision: Kodi's GUI composited by the packer of the converted transport
 * as it packs the frame with its metadata (dvbridge_gl_pack_gui()), for the next frame that is composed
 * with a GUI of dvbridge_render_set_drawn() and goes out converted (not in the source transport, whose
 * packer composites it itself where dvbridge_render_set_gui_in_place() asks): peak and gamma as that
 * call's (0: not asked; the caller asks only where the packer it gives dvbridge_render_pack() has the
 * program, dvbridge_gl_packer_gui(), and where its composite converts exactly). The picture is drawn
 * whole as always and nothing is drawn into it; the caller then does not composite the GUI
 * (dvbridge_render_gui_in_place() says so for that frame), and dvbridge_render_complete() gives the
 * composite back. With DVBRIDGE_COVER_MEASURE the edges drawn over are measured from the GUI texture as
 * its composite would draw them (dvbridge_source_cover_gui()); only where the packer of the source
 * transport has that pass, or where there is no such packer (every edge with bars, as without it). A
 * pack so that fails is not packed, and the packer never packs so again. Not with Low-Latency, which
 * dvbridge_render_set_gui_in_place() asks for. */
#define DVBRIDGE_RENDER_GUI_IN_PLACE_STANDARD 1
void dvbridge_render_set_gui_in_place_standard(struct dvbridge_renderer *renderer, float peak,
                                               float gamma);
/* Hades: the edges drawn over can be measured from the GUI texture on this GPU (the pass was made, and
 * its blend rounds as the pass supposes: dvbridge_source_can_cover_gui()), or nothing measures them:
 * dvbridge_render_set_gui_in_place_standard() is taken where the frame goes out converted. */
bool dvbridge_render_can_cover_gui(const struct dvbridge_renderer *renderer);
/* Hades (3.0.1): and those of a frame in the source transport whose GUI its packer reads in place
 * (dvbridge_source_can_cover_placed()): dvbridge_render_set_gui_in_place() may be asked for any frame. */
#define DVBRIDGE_RENDER_COVER_PLACED 1
bool dvbridge_render_can_cover_placed(const struct dvbridge_renderer *renderer);
/* Hades: (for tests) whether the renderer holds a copy of a converted picture drawn again, which the
 * caller drew into (render(): 132 MB, until the stream ends) */
#define DVBRIDGE_RENDER_KEPT 1
bool dvbridge_render_kept(const struct dvbridge_renderer *renderer);
/* Hades: the tile mask of what is drawn over the prepared frame (dvbridge_source_tiles_request(),
   _poll()):
 * only for a frame prepared in the source transport with its GUI told (dvbridge_render_set_drawn())
 *  */
bool dvbridge_render_tiles_request(struct dvbridge_renderer *renderer, unsigned serial);
int dvbridge_render_tiles_poll(struct dvbridge_renderer *renderer, uint8_t *mask, unsigned *serial);
/* Hades: the GUI cache of the source transport (dvbridge_source_gui_cache(): the bytes of the
 * tiles where the GUI is opaque and did not change are copied from the frame before that packed
 * them, not converted again; the same bytes). Off until asked for; it takes the frames whose
 * composite's key is given (dvbridge_render_set_drawn_key(), as dvbridge_render_set_drawn(): for
 * the next frame). check: those frames also pack the tiles copied again and compare them
 * (dvbridge_render_gui_cache_tiles(): each such frame waits for the GPU). usable: its passes were
 * made on this GPU. */
#define DVBRIDGE_RENDER_GUI_CACHE 1
void dvbridge_render_use_gui_cache(struct dvbridge_renderer *renderer, bool use);
bool dvbridge_render_gui_cache_usable(const struct dvbridge_renderer *renderer);
void dvbridge_render_set_drawn_key(struct dvbridge_renderer *renderer, uint64_t key);
void dvbridge_render_gui_cache_check(struct dvbridge_renderer *renderer, bool check);
/* of the last dvbridge_render_pack(): tiles copied, packed into the cache, (check) copied and not
 * the same as packed again, whether the check ran; false where that frame did not take the cache
 * or there is no check */
bool dvbridge_render_gui_cache_tiles(struct dvbridge_renderer *renderer, unsigned counts[4]);
/* (for tests) the tiles that the last picture's passes decided to copy [0] and to pack into the
 * cache [1], read back (waits for the GPU) */
bool dvbridge_render_gui_cache_read(struct dvbridge_renderer *renderer, unsigned counts[2]);
/* Hades: the picture of the last dvbridge_render_rgb() whole, if it was made in tiles; false where
 * that could not be done (the picture is then whole only in those tiles). Hades: and a GUI that the
 * packer was to composite (dvbridge_render_set_gui_in_place()) is left to the caller again. */
bool dvbridge_render_complete(struct dvbridge_renderer *renderer);
/* Whether dvbridge_render_packed() may draw a picture of this geometry: full raster, or, with the
 * source transport, a picture drawn at its own size anywhere (Hades: or one that it scales,
 * dvbridge_render_source_scales()) */
bool dvbridge_render_direct_fits(const struct dvbridge_renderer *renderer,
                                 struct dvbridge_geometry geometry);
/* Hades (3.0): whether every pixel of the place of a picture of this geometry is one of its samples: the whole of it at its
 * own size, or a part of it sample by sample, which the source transport sends as it sends the whole */
bool dvbridge_render_own_size(struct dvbridge_geometry geometry);
/* Hades: whether the source transport, where it is asked for, would take a picture of this geometry
 * that is not drawn at its own size: scaled up in the composer's representation
 * (dvbridge_source_scale(); the passes made on this GPU, the composer of CCM 001 on). Its metadata
 * may still keep it out (dvbridge_render_source() says, once it is drawn). */
bool dvbridge_render_source_scales(const struct dvbridge_renderer *renderer,
                                   struct dvbridge_geometry geometry);
/* Packs the last picture of dvbridge_render_rgb() (and what was drawn over it in its texture)
 * into a 3840x2160 framebuffer, in its transport: packer is the one of the converted transport.
 * cover: whether something was drawn over the picture, and so how the level 5 block that the
 * display is sent describes it (dvbridge_candidate_cover()): nothing was (as prepared, the film's
 * active area); something was, and the edges of the active picture it goes beyond are measured on
 * the GPU (the call waits for it); something was, and the area is taken out on every edge that has
 * bars (where the caller does not wait for the GPU). */
#define DVBRIDGE_COVER_NONE 0
#define DVBRIDGE_COVER_MEASURE 1
#define DVBRIDGE_COVER_BARS 2
/* Hades: something was, within the rectangle of the raster that dvbridge_render_set_cover_box() gave for
 * this pack: the edges whose bars it reaches into are taken out (dvbridge_cover_edges()), as measured,
 * or, where the box is supposed (the drawing of a frame presented a frame ahead not known yet), held only
 * until a measured box lets them go (DVBRIDGE_DV_COVER_GUESS). Nothing waits for the GPU. (A frame ahead
 * took every edge with bars, held 2 s: a subtitle inside the picture opened the bars.) */
#define DVBRIDGE_COVER_BOX 3
void dvbridge_render_set_cover_box(struct dvbridge_renderer *renderer, const int box[4], bool supposed);
/* Hades: the subtitles of the frame, for the next pack with something drawn: box, the rectangle of the
 * raster they are drawn in (as dvbridge_render_set_cover_box(); NULL: none drawn); stream, which
 * subtitles are on (0: none; any other value that changes when others are chosen). A bar that they keep
 * coming over stays in the level 5 area sent (DVBRIDGE_DV_COVER_SUBTITLES, issue #40). */
#define DVBRIDGE_RENDER_SUBTITLES 1
void dvbridge_render_set_subtitles(struct dvbridge_renderer *renderer, const int box[4], unsigned stream);
/* Hades: the renderer's queue was emptied (a seek, a chapter, another stream), told before the frame after it is
 * drawn: a bar held for subtitles that the seek lets go is armed again from the frame of the seek
 * (dvbridge_seeked()). */
#define DVBRIDGE_RENDER_SEEKED 1
void dvbridge_render_seeked(struct dvbridge_renderer *renderer);
struct dvbridge_gl_packer;
bool dvbridge_render_pack(struct dvbridge_renderer *renderer, struct dvbridge_gl_packer *packer,
                          unsigned framebuffer, int width, int height, bool flip_y, int cover);
/* Hades: a frame of graphics alone, without a picture (Kodi's menus in Dolby Vision, videoscreen.hadesdvmenus):
 * nothing is composed. The transport picture is made black (PQ 0, and the alpha of a pixel that nothing is drawn
 * over) for the caller to draw the GUI into (dvbridge_render_texture()), and the frame is made with metadata,
 * dvbridge_graphics_metadata()'s, over the whole raster, in the converted transport (BT.2020 YCbCr): then
 * dvbridge_render_pack(), and dvbridge_render_commit() once it is shown, as for a picture. pts: its time in the
 * units of the pictures' (a frame that follows on from the one before keeps the scene). Hades: with Low-Latency,
 * which sends no metadata and a picture that the display shows as it is sent, no metadata are given (NULL, 0;
 * any given are refused): the frame is the picture alone, packed as a picture of Low-Latency is, with no
 * metadata in the chroma, and committed once shown with nothing to commit. false: nothing is prepared (why,
 * where the metadata could not be made: dvbridge_render_refused()). The GL state is put back. */
#define DVBRIDGE_RENDER_GRAPHICS 1
bool dvbridge_render_graphics(struct dvbridge_renderer *renderer, const void *metadata, size_t bytes,
                              double pts);
/* Hades: the GPU time of each pass that draws the frames, to measure on a GPU what each part of a
 * frame costs. libplacebo's passes are timed by its own timer queries, read through the info callback
 * of every render; it has them on OpenGL ES only where the pl_opengl was made with
 * gles_timer_queries (libplacebo-9944) and the GL has GL_EXT_disjoint_timer_query. The bridge's own
 * passes (the rows of 4:2:2 and the picture drawn over of the source transport, and the packing of
 * either transport) take queries of their own, with that extension. Every time is read back when it
 * has come, on a later frame: nothing waits for the GPU. Off, nothing of it is made or called: off is
 * how a renderer is made. */
#define DVBRIDGE_RENDER_PASS_TIMES 1
void dvbridge_render_time_passes(struct dvbridge_renderer *renderer, bool on);
/* while on: whether libplacebo's passes are timed (its GPU has timers) and the bridge's own */
bool dvbridge_render_passes_timed(const struct dvbridge_renderer *renderer, bool *placebo, bool *own);
/* the passes of the window since the last call, the most time first and merged by name
 * (dvbridge_passtime_take()), up to max of them in out; the window starts again. Returns how many
 * there were in all (0 while off). */
unsigned dvbridge_render_take_pass_times(struct dvbridge_renderer *renderer, struct dvbridge_pass_time *out,
                                         unsigned max);
/* the times of the window are not to be trusted (the GL said GL_GPU_DISJOINT_EXT): dropped */
void dvbridge_render_pass_times_lost(struct dvbridge_renderer *renderer);
/* while on: whether the passes of the frames from now on are timed. A frame that is not is drawn without a query of
 * its time, of libplacebo's passes (pl_opengl_pause_timers(), libplacebo-9947) and of the bridge's own, so that the
 * times taken of some frames cost the others nothing; the times already taken are read back as they come. Timed,
 * every frame, where this is never called. */
#define DVBRIDGE_RENDER_SAMPLE_PASSES 1
void dvbridge_render_sample_passes(struct dvbridge_renderer *renderer, bool now);
#endif
