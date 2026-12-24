/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the Dolby Vision signal as clause 6 of ETSI GS CCM 001 V1.1.1 describes it for the output
 * of the composer, or in IPT-PQ-c2 (dvbridge_source_to_ipt(), below), as licensed players are
 * reported to send it. As composed, the picture of the tunnel is the output picture of the composer (clause 5.4) as it is,
 * in the colour representation that its RPU describes (YCbCr for profiles 7 and 8, IPT-PQ-c2 in
 * the places of Y, Cb and Cr for profile 5, clause 5.2.1 note), 12-bit 4:2:2, and the DM header
 * describes that picture (clause 6.2.2: the YCCtoRGB matrix and offsets, RGBtoLMS, signal_bit_depth
 * = hdr_bit_depth, signal_color_space). The chroma of the composer is 4:2:0; the rows of 4:2:2 are
 * interpolated vertically (the clause gives no filter).
 *
 * Where something is drawn over the video (the GUI, subtitles), it is drawn over a picture made
 * here from the transport itself: its codes decoded with the chain that its DM header describes,
 * to PQ BT.2020 RGB within [0, 1] (dvbridge_source_picture()), with an alpha of 2. Kodi's blend functions leave
 * a pixel drawn over with RGB = a colour + (1 - a) picture and alpha 2 - a (a + dst (1 - a)), a
 * the opacity of all that was drawn over it. The packer recomputes the picture and converts the
 * blended RGB back with the inverse of the chain, as Kodi blended it:
 * to_source(blended) + (1 - a) (codes - to_source(picture)), whose second term gives the codes of
 * the picture as a goes to 0 whatever the GPU's float arithmetic loses on the way there and back.
 * Where decoding is not invertible (IPT with a component of T' out of [0, 1], which it clamps, or
 * a picture out of [0, 1], which the picture clamps; affine, the first form holds as it is), it
 * takes what was drawn, colour and a, from the blended RGB and blends the converted colour with
 * the codes of the picture: (1 - a) codes + a to_source(colour). Both are the codes of the picture
 * as a goes to 0 and the codes of what was drawn at a = 1. */
#ifndef DVBRIDGE_SOURCE_H
#define DVBRIDGE_SOURCE_H
#include "dvbridge_tiles.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The filter that brings the 4:2:0 chroma to the rows of 4:2:2 (and, for chroma that is not on the
 * even luma column, onto it first): Lanczos with a = 6, 12 taps, integer weights that sum to 2^14.
 * Chosen by measurement against the band-limited interpolation (float64) of the composer's chroma
 * of eight pictures of a profile 7 FEL stream and of band-limited noise: of the Lanczos windows 2
 * to 8, bilinear (CCM 001 annex B.3, 64/192), the 6 and 8 taps of annex B.2 and Catmull-Rom (annex
 * B.3's luma filter), the shortest whose magnitude response stays within 3 % of 1 up to 0.4 cycles
 * per sample at every phase the chroma locations need (1/4, 1/2, 3/4: 0.973 to 1.022; Lanczos 5,
 * 0.904 to 1.024), and the longest whose rows stay within the 6 chroma rows around the active
 * picture that libplacebo's composer writes when it leaves the rows of the bars out
 * (pl_render_params.active_rows). On the real pictures its error against that interpolation (RMS,
 * codes of 4095) is 0.235 and 0.205 for the left and the top-left locations, Lanczos 8's 0.227 and
 * 0.195, bilinear's 0.378 and 0.377. */
#define DVBRIDGE_SOURCE_TAPS 12
#define DVBRIDGE_SOURCE_LANCZOS 6
#define DVBRIDGE_SOURCE_WEIGHT_BITS 14
/* fractional bits kept by the horizontal pass (chroma that is not on the even luma column): the
 * vertical sum over them stays within 31 bits (dvbridge_source_setup() checks it) */
#define DVBRIDGE_SOURCE_FRAC_BITS 2

struct dvbridge_source_params {
    int bits;      /* hdr_bit_depth of the composer: 12 */
    int code_max;  /* 2^bits - 1 */
    int black[3];  /* the codes of black (T' = 0): the offsets of the RPU, in codes */
    float ycc_forward[9]; /* the RPU's ycc_to_rgb: YCC - offset -> T', row-major */
    float ycc_inverse[9]; /* its inverse: T' -> YCC */
    float offset[3];      /* the RPU's ycc_to_rgb_offset (the units of h / 2^bits) */
    /* The display computes LMS = rgb_to_lms T from the DM header of this transport, and LMS =
     * RGBtoLMS RGB from that of the converted one (BT.2020's RGBtoLMS, the matrix of the RPUs of
     * profile 8.1, dvbridge_metadata.h). lms_forward = RGBtoLMS_2020^-1 rgb_to_lms takes the T of
     * the RPU to the linear BT.2020 RGB of the same LMS; lms_inverse is its inverse. Row-major. */
    float lms_forward[9];
    float lms_inverse[9];
    /* the RPU's rgb_to_lms is that of BT.2020 (profiles 7 and 8): T' is BT.2020 R'G'B' itself, and
     * decoding and its inverse are affine */
    int affine;
    /* Hades: the RPU's rgb_to_lms, its integers (14 fractional bits): the IPT tunnel takes the LMS of
     * the picture through it (dvbridge_source_to_ipt()) */
    int lms_rpu[9];
    /* the vertical filter for even [0] and odd [1] rows of the picture: it reads taps[i] chroma
     * rows from (row >> 1) + first[i], with weights[i] (sum 2^14). One tap: the row itself. */
    int vtaps[2], vfirst[2], vweights[2][DVBRIDGE_SOURCE_TAPS];
    /* the horizontal one, for chroma that is not on the even luma column (htaps 0: it is) */
    int htaps, hfirst, hweights[DVBRIDGE_SOURCE_TAPS];
    /* Hades: the shift of the chroma planes that the filters were made for (luma samples, as given
     * to dvbridge_source_setup()), which dvbridge_source_scale() places its chroma by */
    float shift_x, shift_y;
};

/* For a picture with this metadata (an AVDOVIMetadata the caller has checked, as for the renderer)
 * whose chroma planes are shifted by shift_x, shift_y luma samples (libplacebo's pl_plane shift:
 * -0.5 left or top, 0 centred, 0.5 bottom). False, with *why set, where this transport does not
 * cover it. */
bool dvbridge_source_setup(struct dvbridge_source_params *out, const void *metadata, size_t bytes,
                           float shift_x, float shift_y, const char **why);

/* The filter at a phase in [0, 1) of a chroma sample: the sample at j + phase is
 * sum weights[i] * c[j + first + i] / 2^14, i < *taps (for tests) */
void dvbridge_source_filter(double phase, int weights[DVBRIDGE_SOURCE_TAPS], int *first, int *taps);
/* Hades: the same with a Lanczos window of a lobes (2 a taps, a at most DVBRIDGE_SOURCE_TAPS / 2) */
void dvbridge_source_filter_a(double phase, int a, int weights[DVBRIDGE_SOURCE_TAPS], int *first,
                              int *taps);

/* Hades: a picture drawn at another size than its own (an HD stream on the 3840x2160 raster), or a
 * part of it drawn (the view of dvbridge_geometry: zoom, a shift out of the raster, stretching), is
 * scaled in the representation of the composer's planes, as the composer's output picture is
 * scaled: clause 6.2.2 has the DM header describe the picture that is sent (its
 * YCCtoRGB, signal_color_space), and nothing in clause 6 ties that picture to the composer's size
 * (clause 4, note 1, and annex B resample only the layers before composing). The converted
 * transport decodes the picture to BT.2020 R'G'B', scales that, and sends it as BT.2020 YCbCr: three
 * resamplings of the chroma, the colours outside BT.2020 lost (an IPT picture of profile 5 has
 * them), and the decoding of profile 5 off its reference by up to 39 codes of 4095.
 * Here the luma is scaled by Lanczos 3 (the filter of libplacebo's main scaler, which the converted
 * transport scales its picture with), the 4:2:0 chroma straight to the 4:2:2 of the raster by
 * Lanczos 3 as well, separably (columns, then rows), from the composer's integer codes with integer
 * weights (each position's sum 2^14) and 2 fractional bits between the passes, the planes' edges
 * repeated: every GPU gets the same bytes. Only scaling up or not at all on each axis (a filter that
 * scales down would have to be widened); the converted transport draws the rest.
 * The filters by measurement (Mesa's software OpenGL ES): 1920x1080 renditions of 4K base layers
 * (each plane brought to half its size by Lanczos 3 widened, as an encoder makes the HD rendition
 * of a master, with the same RPU), drawn on the raster and compared with the composed 4K master,
 * Delta E ITP of what a display decodes from each transport. Mean, the converted transport against
 * this one: a profile 5 chart 1.312 against 1.170, two natural profile 5 pictures 0.349 against
 * 0.266 and 0.382 against 0.312, three of a profile 7 stream without its layer (YCbCr) 0.199
 * against 0.150, 0.667 against 0.661 and 0.699 against 0.691; the median lower in all six; the 99th
 * percentile from 1.5 % above (the chart's edges) to 0.7 % below. The same with renditions made by
 * FFmpeg's bicubic (four pictures): lower means and medians, the chart's 99th percentile 2.8 %
 * above. Lanczos 6 for the chroma (the transport's filter where the picture is not scaled, chosen
 * against the band-limited interpolation) came out further from the master in all of them, and in
 * two YCbCr pictures further than the converted transport; Lanczos 2 nearer in the mean, but the
 * chart's 99th percentile 4.5 % above the converted transport's. */
#define DVBRIDGE_SOURCE_LUMA_LANCZOS 3
#define DVBRIDGE_SOURCE_SCALE_CHROMA_LANCZOS 3
/* ints for each position of a scaled axis: first, taps, 12 weights, 2 unused (four RGBA32I texels) */
#define DVBRIDGE_SOURCE_ENTRY 16

/* The table of an axis: n positions. Output sample o is at luma position
 * u = start + (stride * o + 0.5) * step - 0.5 of the picture (start: the edge of the part shown,
 * step: the picture's luma samples per sample of the raster; stride 2 for the chroma of the pairs
 * of 4:2:2, whose chroma is that of their even pixel), and read at t = (u - centre) / sub of the
 * plane (luma: centre 0, sub 1; 4:2:0 chroma: centre 0.5 + its shift, sub 2), with Lanczos a, its
 * samples from table[o * DVBRIDGE_SOURCE_ENTRY] (clamped to the plane by the reader). False where a
 * position is not finite. */
bool dvbridge_source_axis(int *table, int n, double start, double step, int stride, double centre,
                          int sub, int a);
/* Hades: the same, the window widened where step / sub is more than 1 (a plane made smaller: Lanczos a at
 * d / (step / sub), as libplacebo widens a filter that scales down), at most DVBRIDGE_SOURCE_TAPS samples a
 * position (false beyond) */
bool dvbridge_source_axis_wide(int *table, int n, double start, double step, int stride, double centre,
                               int sub, int a);
/* Whether the source transport scales the part view (x0, y0, x1, y1 of the picture, in luma
 * samples; NULL: the whole picture) of a source_width x source_height picture to width x height:
 * not scaling down on either axis, within 3840x2160. *why: why not. */
bool dvbridge_source_scale_covers(int source_width, int source_height, const float view[4],
                                  int width, int height, const char **why);

struct dvbridge_source_packer;
struct dvbridge_source_packer *dvbridge_source_packer_create(void);
/* Hades: a packer whose pass 4 never takes the even pixel of a pair from the invocation next to it
 * (PAIR_CODES in dvbridge_source.c), as it was before: the reference of a check of the bytes
 * (dvbridge_render_reference()), and a renderer made to measure on hardware what that saves
 * (dvbridge_renderer_create_plain()). dvbridge_source_quad(): which forms of pass 4 this packer made
 * with quad operations: bit 1, PACK_GUI (the GUI read in place); bit 0, PACK (the picture of pass 3
 * with what was composited over it), is never set: it is made as written. 0 where fragment shaders
 * have none (dvbridge_gl_fragment_quad()), for a plain packer, and for none. The same bytes either
 * way. */
#define DVBRIDGE_SOURCE_PACKER_PLAIN 1
struct dvbridge_source_packer *dvbridge_source_packer_create_plain(void);
unsigned dvbridge_source_quad(const struct dvbridge_source_packer *packer);
void dvbridge_source_packer_destroy(struct dvbridge_source_packer *packer);

/* The composed planes are GL textures that hold h / 2^bits: luma (one float component) of the
 * picture's size width x height, placed at x, y of the 3840x2160 raster, and chroma (Cb, Cr: two)
 * at 4:2:0. margins: left, right, top, bottom of the active picture in the raster; outside it, and
 * outside the picture, the transport is black. The GL state is put back by each call. */

/* The rows of 4:2:2 chroma of the composed chroma plane, kept in the packer for the picture and
 * the transport of this composition (the calls below take the same picture and margins).
 * Only the rows and columns that the transport reads are made, those of the active picture; all:
 * every one (the reference of a check of the bytes: dvbridge_render_reference()). */
bool dvbridge_source_rows(struct dvbridge_source_packer *packer,
                          const struct dvbridge_source_params *params, unsigned chroma, int width,
                          int height, int x, int y, const unsigned margins[4], bool all);
/* Hades: the same for a picture that is scaled (see DVBRIDGE_SOURCE_LUMA_LANCZOS): the composed planes
 * of a source_width x source_height picture, its part view (NULL: all of it) drawn at width x height
 * at x, y. Makes the luma of that size in a texture of the packer (*scaled_luma: the luma that the
 * calls below then take, with width and height as the picture's size) and the rows of 4:2:2 chroma
 * at that size, every row and column. False where dvbridge_source_scale_covers() does not cover it. */
/* Hades: whether the passes of a scaled picture were made on this GPU */
bool dvbridge_source_can_scale(const struct dvbridge_source_packer *packer);
bool dvbridge_source_scale(struct dvbridge_source_packer *packer,
                           const struct dvbridge_source_params *params, unsigned luma,
                           unsigned chroma, int source_width, int source_height,
                           const float view[4], int width, int height, int x, int y,
                           const unsigned margins[4], unsigned *scaled_luma);
/* Hades (V11): a luma that the upscaler's shaders drew from the composed one (dvbridge_render_set_upscaler()):
 * texture, a GL texture of width x height whose first component holds values as the composed luma holds them
 * (code / 2^bits), and rect, where the part of the picture that is shown lies in it (x0, y0, x1, y1, in its
 * samples). */
struct dvbridge_source_luma {
    unsigned texture;
    int width, height;
    float rect[4];
};
/* Whether drawn (NULL: none) can be scaled to width x height: within 8192x8192, its rect within it, and not
 * made smaller than half (the widened filter's reach) */
bool dvbridge_source_drawn_luma_fits(const struct dvbridge_source_luma *drawn, int width, int height);
/* dvbridge_source_scale() with the luma taken from drawn (NULL: the composed luma, the same bytes as
 * dvbridge_source_scale()): each of its values within [0, code_max] codes, and one that is not a number taken as
 * 0, rounded to a code, then scaled to width x height by Lanczos 3 (dvbridge_source_axis_wide(): widened where
 * drawn is larger than that). The chroma as dvbridge_source_scale() scales it. False where
 * dvbridge_source_drawn_luma_fits() or dvbridge_source_scale_covers() (for the composed picture) does not hold. */
bool dvbridge_source_scale_from(struct dvbridge_source_packer *packer,
                                const struct dvbridge_source_params *params, unsigned luma,
                                unsigned chroma, int source_width, int source_height,
                                const float view[4], int width, int height, int x, int y,
                                const unsigned margins[4], const struct dvbridge_source_luma *drawn,
                                unsigned *scaled_luma);

/* The picture that Kodi draws over, into a 3840x2160 RGBA32F framebuffer: the transport decoded
 * with the chain of its DM header, PQ BT.2020 RGB within [0, 1] (the chroma of an odd pixel halfway
 * between its pair's and the next pair's), 0 outside the active picture, alpha 2.
 * Hades: where dvbridge_source_drawn() said what will be drawn over it, only in the tiles of the
 * raster that that may reach; the rest of the framebuffer is not written, and the calls below that
 * take that picture read it in those tiles only (nothing is drawn over it elsewhere), until
 * dvbridge_source_complete() or dvbridge_source_forget(). */
bool dvbridge_source_picture(struct dvbridge_source_packer *packer,
                             const struct dvbridge_source_params *params, unsigned luma, int width,
                             int height, int x, int y, const unsigned margins[4],
                             unsigned framebuffer);
/* Hades: what will be drawn over the next picture of dvbridge_source_picture(), and nothing else:
 * the texture gui, of width x height, composited over the whole raster as Kodi's CompositeGui()
 * composites its GUI (its last row on the first row of the raster, sampled with its bilinear filter
 * clamped to its edges) with blend factors that leave a pixel as it is where the alpha of the sample
 * is 0. 0: not known (the whole picture is made). For that picture only. */
#define DVBRIDGE_SOURCE_DRAWN 1
void dvbridge_source_drawn(struct dvbridge_source_packer *packer, unsigned gui, int width,
                           int height);
/* Hades: the rest of the last picture of dvbridge_source_picture() (outside its tiles), so that
 * anything may be drawn over it; the calls that take it then read it whole. Nothing to do where it
 * is whole already. The arguments are those of that picture. */
bool dvbridge_source_complete(struct dvbridge_source_packer *packer,
                              const struct dvbridge_source_params *params, unsigned luma, int width,
                              int height, int x, int y, const unsigned margins[4],
                              unsigned framebuffer);
/* Hades: Kodi's GUI read in place by the packer (PACK_GUI, dvbridge_source.c). For the next
 * dvbridge_source_picture() that takes a GUI of dvbridge_source_drawn(), of a picture whose decoding is
 * affine (profiles 7 and 8 in YCbCr), without the GUI cache: peak, the GUI white of Kodi's composite in
 * units of 10000 cd/m2 (its u_pqPeak; 0: not asked). Pass 3 is then not drawn and the caller does not
 * composite the GUI over the picture (dvbridge_source_gui_in_placed()): dvbridge_source_pack(), given a
 * layer, composites it at each pixel from the GUI texture, with the arithmetic of Kodi's composite where
 * fragment shaders have highp, into PQ, not in limited range, with Kodi's blend factors.
 * dvbridge_source_complete() draws the picture whole and gives the composite back to the caller;
 * dvbridge_source_cover() cannot measure such a picture (false), dvbridge_source_cover_gui() can. The same bytes wherever the GUI covers
 * no pixel (the alpha of its sample is 0); under it, the same expressions as the composite and the
 * blend unit. can: the program was made, and no pack so failed. Hades: gamma, the tone curve of Kodi's
 * composite (its u_guiGamma: the exponent of a pure power from 1 to 3, or 0 for the sRGB EOTF of IEC
 * 61966-2-1); another value is not asked (peak 0). */
void dvbridge_source_gui_in_place(struct dvbridge_source_packer *packer, float peak, float gamma);
bool dvbridge_source_can_gui_in_place(const struct dvbridge_source_packer *packer);
bool dvbridge_source_gui_in_placed(const struct dvbridge_source_packer *packer);
/* Hades (3.0.1): the GUI texture so read, 0: none (dvbridge_source_cover_gui()) */
unsigned dvbridge_source_gui_placed(const struct dvbridge_source_packer *packer);
/* Hades: the tile mask of what is drawn over the picture of the last dvbridge_source_picture(), to
   the CPU
 * without waiting for it: the tiles of the raster (DVBRIDGE_SOURCE_TILE x DVBRIDGE_SOURCE_TILE
 * pixels, row 0
 * the top of the raster) that the composite of the GUI texture may draw on (pass 7). request:
 * copies the
 * mask into a buffer read back by the GPU on its own time (a fence), tagged serial; false where the
 * last
 * picture has no mask (a picture whose tiles were not made, or a frame with none drawn over it), or
 * where
 * a request is still waiting. poll: 1 and the mask (one byte a tile, 0 or 1, columns x rows) and
 * the
 * serial of its request where it is back, 0 where it is not back yet, -1 where nothing waits or the
 * request was lost. For the composite to draw its quad under glScissor (dvbridge_tiles.h). */
bool dvbridge_source_tiles_request(struct dvbridge_source_packer *packer, unsigned serial);
int dvbridge_source_tiles_poll(struct dvbridge_source_packer *packer, uint8_t *mask, unsigned *serial);
/* Hades: no picture of dvbridge_source_picture() is taken from now on (another render) */
void dvbridge_source_forget(struct dvbridge_source_packer *packer);

/* Packs the transport into a 3840x2160 framebuffer (linear RGBA8/RGB8, no multisampling). layer:
 * 0, or the picture of dvbridge_source_picture() with what was drawn over it: where its alpha is
 * not 2 something was, and the pixel is converted back (see above), the luma of each pixel from
 * its own and the chroma of a pair from its even pixel. packets: the DM metadata packets, count of
 * them (at most 16: dvbridge_packets(), 32 words each, four bytes to a word, the first in the high
 * bits). Hades: where decoding is not affine (profile 5), the pixels drawn over are converted back
 * in a pass of their own before the transport, three conversions for a pair where four were (the
 * same codes). */
bool dvbridge_source_pack(struct dvbridge_source_packer *packer,
                          const struct dvbridge_source_params *params, unsigned luma, int width,
                          int height, int x, int y, unsigned layer, const unsigned margins[4],
                          unsigned framebuffer, const uint32_t packets[512], unsigned count,
                          bool flip_y);
/* Hades: dvbridge_source_pack() of a picture with nothing drawn over it (layer 0) that makes its luma as it packs
 * it, in place of reading a texture that a pass over the whole picture wrote for it (that pass, and its texture, are
 * then not made). codes: the composer's luma from what libplacebo's composer makes it from
 * (pl_render_params.dovi_ccm_luma, libplacebo-9989: base, the plane of the base layer; table, its mapping in row 0
 * and the residual in row 3; layer, 0 or the luma of the enhancement layer at the samples of the base layer, four to a
 * texel, PL_DOVI_CCM_LAYER_TEXELS), with the arithmetic of the composer (clause 5.4 of ETSI GS CCM 001, of whole
 * numbers): the same codes. NULL: the luma of the last dvbridge_source_scale_from() that left it (its rows by their
 * weights, as the pass it does not draw makes them). can: its programs were made and no pack so failed on this GPU;
 * false: not packed (the caller has the luma drawn). */
#define DVBRIDGE_SOURCE_OWN_LUMA 1
struct dvbridge_source_codes {
    unsigned base, table, layer; /* GL textures */
    float base_scale;
    int base_max;
};
bool dvbridge_source_can_own_luma(const struct dvbridge_source_packer *packer);
bool dvbridge_source_pack_own(struct dvbridge_source_packer *packer, const struct dvbridge_source_params *params,
                              const struct dvbridge_source_codes *codes, int width, int height, int x, int y,
                              const unsigned margins[4], unsigned framebuffer, const uint32_t packets[512],
                              unsigned count, bool flip_y);
/* Whether the next dvbridge_source_scale() or dvbridge_source_scale_from() leaves the rows of its luma to
 * dvbridge_source_pack_own() (its *scaled_luma is then no luma for the other calls, only not 0); for that one only */
void dvbridge_source_leave_luma(struct dvbridge_source_packer *packer, bool leave);
/* Hades: the black lifted by dvbridge_source_pack() from the next call on (0 to DVBRIDGE_BLACK_LIFT_MAX;
 * 0, the default: the codes of the composer), at the code of black of the picture's representation
 * (black[0] of its parameters): dvbridge_black_lift_code() of dvbridge_gl_pack.h, on the luma of every
 * pixel, the metadata bit put into its chroma after it. A choice that is not the most faithful
 * (videoscreen.hadesdvblacklift, issue #37). What the GUI cache keeps is kept for one lift. */
#define DVBRIDGE_SOURCE_BLACK_LIFT 1
void dvbridge_source_black_lift(struct dvbridge_source_packer *packer, unsigned lift);
/* Hades: more brightness in the pixels of dvbridge_source_pack() from the next call on (videoscreen.hadesdvbrighter,
 * a choice that is not the most faithful): codes, the curve of the scene as luma codes of the picture's representation
 * (dvbridge_brighter_code() of dvbridge_gl_pack.h: the knee, the scene's brightest and the code it goes to), on the
 * luma of every pixel before the black is lifted and the metadata bit is put into its chroma; NULL or t <= s, the
 * default: none. What the GUI cache keeps is kept for one curve. */
#define DVBRIDGE_SOURCE_BRIGHTER 1
void dvbridge_source_brighter(struct dvbridge_source_packer *packer, const unsigned codes[3]);
/* Hades: the last dvbridge_source_pack() was of a picture whose decoding is not affine, with
 * something drawn over it, and its pixels drawn over were not converted by the pass of their own
 * (it could not be made on this GPU, or not drawn): the transport converted them as before. */
bool dvbridge_source_pairs_missed(const struct dvbridge_source_packer *packer);

/* Hades: the level of the conversion of the pixels drawn over a picture whose decoding is not
 * affine (pass 8 of dvbridge_source.c), which a caller asks for where the frames with GUI elements
 * of a profile 5 picture do not keep up: 0, the default, pass 8 as it was; 1, the picture under
 * each pixel taken from pass 3 (PICTURE_CORR, PAIRS_CORR: the same codes, and a target of
 * 132.7 MB); 2, the simplified rounding (PICTURE_FLAG, PAIRS_SIMPLE: without the correction of the
 * round trip of the picture under the pixel, which changes a code by one in values close to a
 * half, and a target of 8.3 MB). Asked for from the next dvbridge_source_picture() on, until asked
 * otherwise; where a level cannot be drawn (its programs, its target), the highest below it.
 * top: the highest level whose programs were made; drawn: the level the last
 * dvbridge_source_pack() drew pass 8 at (0 where it did not draw it); release: the targets of
 * levels 1 and 2 freed (made again when a picture is drawn at them); targets: their texture
 * names (0: none), for the tests. */
void dvbridge_source_gui_level(struct dvbridge_source_packer *packer, int level);
int dvbridge_source_gui_top(const struct dvbridge_source_packer *packer);
int dvbridge_source_gui_drawn(const struct dvbridge_source_packer *packer);
void dvbridge_source_gui_release(struct dvbridge_source_packer *packer);
void dvbridge_source_gui_targets(const struct dvbridge_source_packer *packer, unsigned names[2]);

/* The edges of the active picture beyond which something was drawn over a picture of the composed
 * way (layer: its alpha is 2 where nothing was), as a mask: 1 left, 2 right, 4 top, 8 bottom (the
 * order of margins, which give the active picture in the 3840x2160 raster). Measured on the GPU and
 * read back at once: the call waits for the GPU. False where it could not be measured. */
bool dvbridge_source_cover(struct dvbridge_source_packer *packer, unsigned layer,
                           const unsigned margins[4], unsigned *edges);
/* Hades: how far into the bars above and below the picture (reach[2], reach[3]: pixels of the raster from
 * the picture outwards) something was drawn in the last measurement that dvbridge_source_cover() or
 * dvbridge_source_cover_gui() made with these margins, to its blocks of 16 x 16; 0 where nothing was, and
 * for the bars at the sides (dvbridge_cover_reach()). Read from what they read back: no work of the GPU. */
void dvbridge_source_cover_reach(const struct dvbridge_source_packer *packer, const unsigned margins[4],
                                 unsigned reach[4]);
/* Hades: the same for a picture that nothing was drawn into for the GUI, whose GUI texture gui (Kodi's
 * GUI FBO) the packer of the converted transport composites as it packs (dvbridge_gl_pack_gui()): a
 * pixel of the bars is drawn over where the layer's alpha is not 2, or where Kodi's composite of that
 * texture would leave it not 2 (COVER_GUI, dvbridge_source.c): the edges that dvbridge_source_cover()
 * measures on the picture with the GUI composited into it. can: that pass was made on this GPU.
 * Hades (3.0.1): and of a picture whose GUI is read in place (dvbridge_source_gui_in_placed()), which has
 * no pixel of its own yet: measured from the GUI alone. can_cover_placed: that can be measured. It asks
 * nothing of this GPU's blend, which is not used: where that rounds otherwise, only an opacity under
 * 2.5e-4 (the far tail of the filter on a faint texel, no code of the picture) is counted another way. */
#define DVBRIDGE_SOURCE_COVER_GUI 1
bool dvbridge_source_cover_gui(struct dvbridge_source_packer *packer, unsigned layer, unsigned gui,
                               const unsigned margins[4], unsigned *edges);
bool dvbridge_source_can_cover_gui(const struct dvbridge_source_packer *packer);
bool dvbridge_source_can_cover_placed(const struct dvbridge_source_packer *packer);

/* Hades: the GUI cache. Where every texel of the GUI texture of dvbridge_source_drawn() that a
 * tile of the raster may read is opaque (alpha 1) and is the texel it was at the frame before, the
 * pixels of that tile depend on the GUI alone: the composite leaves a colour + (1 - a) picture =
 * the colour where a = 1, and the conversion back to codes of the transport then takes nothing of
 * the picture under it (its second term is (1 - a) times a finite value: 0). Such a tile is packed
 * once as before, into a texture of the packer's (with a check that every one of its pixels came
 * out of the composite with an alpha of exactly 1), and from the next frame on its bytes are
 * copied from there: passes 3, 8 and 4 are not drawn in it, until a texel that it may read
 * changes, or what the codes of those pixels are made with does: the metadata's representation
 * (dvbridge_source_params), the level of the conversion under the GUI of a picture whose decoding
 * is not affine, the size of the GUI texture, the key of its composite, or (Hades) the black lifted
 * (dvbridge_source_black_lift()). The tiles of the first
 * row of the raster (that hold the metadata) are never kept. The same bytes as packing them again,
 * for any picture under them. Off until asked for (use), and only where the caller gives the key
 * of its composite (dvbridge_source_drawn_key()); without the programs it needs, off. */
#define DVBRIDGE_SOURCE_GUI_CACHE 1
void dvbridge_source_gui_cache(struct dvbridge_source_packer *packer, bool use);
bool dvbridge_source_gui_cache_usable(const struct dvbridge_source_packer *packer);
/* What decides the colours that the composite of the texture of dvbridge_source_drawn() draws
 * from its texels (its program, its tables: Kodi's transfer and GUI white), for the next picture
 * of dvbridge_source_picture(), as dvbridge_source_drawn(): another key, another composite. 0: not
 * known (nothing is kept, and what was is forgotten). */
void dvbridge_source_drawn_key(struct dvbridge_source_packer *packer, uint64_t key);
/* A check of the cache: the frames that copy kept bytes also pack those tiles again into a
 * texture of the packer's, as without it, and compare the two (each such frame waits for the
 * GPU). For a check on hardware. */
void dvbridge_source_gui_cache_check(struct dvbridge_source_packer *packer, bool check);
/* The tiles of the last dvbridge_source_pack() (each DRAWN_TILE x DRAWN_TILE pixels): [0] copied
 * from the cache, [1] packed into it, [2] (check) copied and not the same bytes as packed again,
 * [3] whether the check ran. Reads back what the GPU decided (waits for it): for tests and the
 * check. False where that frame did not take the cache. */
bool dvbridge_source_gui_cache_tiles(struct dvbridge_source_packer *packer, unsigned counts[4]);
/* (for tests) the tiles that the passes of the last picture decided to copy [0] and to pack into
 * the cache [1], read back */
bool dvbridge_source_gui_cache_read(struct dvbridge_source_packer *packer, unsigned counts[2]);

/* Hades: the tunnel in IPT-PQ-c2 with the matrices of a licensed core (dvbridge_ipt.h) for a composer's
 * picture of 12 bits: YCbCr whose RGBtoLMS is that of BT.2020 (src->affine: profiles 7 and 8, an AV1
 * stream of profile 10 with such a base layer), or IPT-PQ-c2 with the matrices of its RPU (profile 5,
 * which a licensed core sends in its own matrices as well). ipt: the parameters of that transport, as
 * dvbridge_source_setup() makes them for an RPU of profile 5 with those matrices (not affine: the calls
 * below then convert what is drawn over as for profile 5), with the filters and the chroma place of
 * src; false where src is not of 12 bits. */
bool dvbridge_source_ipt_setup(struct dvbridge_source_params *ipt,
                               const struct dvbridge_source_params *src);
/* Hades: whether the passes of the IPT tunnel were made on this GPU */
bool dvbridge_source_can_ipt(const struct dvbridge_source_packer *packer);
/* Hades (3.0.1): for who reads the codes of a picture as the packer reads them (dvbridge_render_sent()): the texture
 * of the rows of 4:2:2 chroma that the next pack takes (GL_RGBA16UI: rows 2 i in rg and 2 i + 1 in ba of row i), and
 * where the active picture is, x0, y0, x1, y1 on the raster. 0: none were made for a picture of this place */
unsigned dvbridge_source_rows_texture(const struct dvbridge_source_packer *packer, int width, int height, int x,
                                      int y, const unsigned margins[4], int active[4]);

/* Hades: the rows of 4:2:2 of dvbridge_source_rows() made by a compute shader (OpenGL ES 3.1) that
 * fetches the rows of 4:2:0 that a workgroup of 32 columns by 8 of its rows reads into shared memory
 * once, about 2.5 fetches a texel of the rows where the fragments of pass 2 make 12 or 13 (the
 * technique of the pack of YBLOD's Vulkan engine). The same integer sums of the same codes: the same
 * bytes. Off until asked for (use); where the GL does not make it, or it fails on the GPU (it is
 * then not tried again), pass 2. usable: it was made and has not failed; computed: the last rows
 * made were made by it. */
#define DVBRIDGE_SOURCE_COMPUTE_ROWS 1
void dvbridge_source_compute_rows(struct dvbridge_source_packer *packer, bool use);
bool dvbridge_source_compute_rows_usable(const struct dvbridge_source_packer *packer);
bool dvbridge_source_rows_computed(const struct dvbridge_source_packer *packer);
/* Hades: the rows made by the fragments of pass 2 also where the compute shader was asked for, which is
 * then the conversion of the IPT tunnel alone (use): the lighter ones for the GPUs whose compilers were read
 * (DVMmrTableChoice.h of Kodi), since the fragments inside the picture read 4 texels at once. The same bytes. */
#define DVBRIDGE_SOURCE_FRAGMENT_ROWS 1
void dvbridge_source_fragment_rows(struct dvbridge_source_packer *packer, bool use);
/* Hades: use (above) asks for the compute form of dvbridge_source_to_ipt() as well: one pass where
 * each invocation takes the chain of each pixel of two pairs once (the even pixel gives its I and its
 * pair's P and T), where the fragment passes take that of the even pixel twice; the same functions
 * on the same codes: the same bytes, measured with the software bridge. Where the GL does not make
 * it (OpenGL ES 3.1), or it fails on the GPU (it is then not tried again), the fragment passes.
 * usable: it was
 * made and has not failed; computed: the codes of the rows in use (dvbridge_source_to_ipt()) were
 * made by it. */
#define DVBRIDGE_SOURCE_COMPUTE_IPT 1
bool dvbridge_source_ipt_compute_usable(const struct dvbridge_source_packer *packer);
bool dvbridge_source_ipt_computed(const struct dvbridge_source_packer *packer);
/* Hades: after dvbridge_source_rows() or dvbridge_source_scale() of a picture of src, its codes in
 * IPT-PQ-c2, 12 bits, in two fragment passes or one compute pass (above): the chroma of every pixel (between the pairs, Lanczos 6 in
 * integers, the filter of the rows, DVBRIDGE_SOURCE_LANCZOS), its codes through YCCtoRGB of the RPU,
 * the PQ EOTF, RGBtoLMS of the RPU (src->lms_rpu), the crosstalk of the tunnel undone, the PQ OETF and
 * the inverse of YCCtoRGB of the tunnel (dvbridge_ipt.h), in floats, PQ from tables made in double
 * precision (the comment above IPT_HEAD in dvbridge_source.c); I of every pixel, P and T of each pair from its even pixel (where
 * the chroma of the composer is, so that those samples are the composer's colour exactly). luma: the
 * luma that the calls above would take (the composed one, or *scaled_luma), at width x height;
 * *ipt_luma: the one that they take instead, with the parameters of dvbridge_source_ipt_setup(). The
 * rows of the packer are those of IPT until the next dvbridge_source_rows() or
 * dvbridge_source_scale(). */
bool dvbridge_source_to_ipt(struct dvbridge_source_packer *packer,
                            const struct dvbridge_source_params *src, unsigned luma, int width,
                            int height, int x, int y, const unsigned margins[4],
                            unsigned *ipt_luma);

#ifdef __cplusplus
}
#endif
#endif
