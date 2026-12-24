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
#ifndef DVBRIDGE_GL_PACK_H
#define DVBRIDGE_GL_PACK_H
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct dvbridge_gl_packer;
struct dvbridge_gl_packer *dvbridge_gl_packer_create(const char *vertex, const char *fragment);
/* Hades (3.0): ... the packer of a raster of 1920x1080, for an output that has no 3840x2160: the same packing (ETSI GS
 * CCM 001 V1.1.1 clause 6.4.1 numbers the pixels of a picture of any width). It takes that size of target and no
 * other, and the picture is the first 1920 columns and 1080 rows of its texture. */
#define DVBRIDGE_GL_PACKER_1080 1
struct dvbridge_gl_packer *dvbridge_gl_packer_create_1080(const char *vertex, const char *fragment);
void dvbridge_gl_packer_destroy(struct dvbridge_gl_packer *packer);
/* Hades: the packer was made with DVBRIDGE_PACK_QUAD defined in its fragment shader (the two
 * shaders as ESSL 3.10, the fragment one with the extensions it needs, in place of their #version
 * line): fragment shaders have quad operations here. */
#define DVBRIDGE_GL_PACKER_QUAD 1
bool dvbridge_gl_packer_quad(const struct dvbridge_gl_packer *packer);
/* Hades: a packer whose shaders are made as they are written (two fetches a pixel), never with
 * quad operations: what a check of the bytes of the other form packs with (dvbridge_verify.h) */
#define DVBRIDGE_GL_PACKER_PLAIN 1
struct dvbridge_gl_packer *dvbridge_gl_packer_create_plain(const char *vertex, const char *fragment);
/* Hades: whether the fragment shaders of the current context have the quad operations of
 * GL_KHR_shader_subgroup (its basic and quad features, a subgroup of 4 to 128 invocations): what the
 * packers that take the even pixel of a pair from the invocation next to it need (this one, and pass 4
 * of the source transport: dvbridge_source.h). GL errors of the query are taken. */
#define DVBRIDGE_GL_FRAGMENT_QUAD 1
bool dvbridge_gl_fragment_quad(void);
/* Current GLES3 context; PQ texture and destination must both be 3840x2160 (Hades: the destination 1920x1080 for
 * the packer of dvbridge_gl_packer_create_1080()).
 * Destination must be linear RGB8/RGBA8, without multisampling.
 * packets: as dvbridge_packets() gives them, count of them (1 to 16). */
bool dvbridge_gl_pack(struct dvbridge_gl_packer *packer, unsigned pq_texture,
                     unsigned framebuffer, int width, int height,
                     const uint32_t packets[512], unsigned count, bool flip_y);
/* Hades: the black lifted in the pixels of standard (TV-led) output, a choice that is not the most
 * faithful (videoscreen.hadesdvblacklift, issue #37): the 12-bit luma code y of every pixel, before
 * the metadata bit is put into its chroma (whose scrambling takes this luma, ETSI GS CCM 001 V1.1.1
 * clause 6.4.2), raised by about lift just above the code of black, less and less higher up (the
 * square of the distance left to 4 lift codes above black), and not at all from 4 lift codes above
 * black on: the codes that are 4 lift or more above black are those of the picture. (3.0.1) Black
 * itself and what is below it stay as they are, the black bars too: raised, a TV showed them lighter
 * than black wherever its own mapping took them up. The four codes above black, the first step of a
 * picture of 10 bits, take a quarter of it more each, so that no code jumps. Integers, so
 * every packer on every GPU makes the same codes: this function, the shaders of the source
 * transport (dvbridge_source.c, CCM_HELPERS), of pack_gles300.frag and of the direct way
 * (pack_active_area() of dvbridge_render.c, whose black is 256). Never lower (y' >= y), never
 * decreasing: the same order of codes. lift 0: y. */
#define DVBRIDGE_BLACK_LIFT_MAX 256
static inline unsigned dvbridge_black_lift_code(unsigned y, unsigned black, unsigned lift)
{
    if (!lift || y <= black)
        return y;
    const unsigned d = y - black, span = 4u * lift, r = d < span ? span - d : 0u;
    const unsigned up = (r * r + 8u * lift) / (16u * lift);
    return y + (d < 4u ? (up * d + 2u) / 4u : up);
}
/* Hades: the lift of dvbridge_gl_pack() from now on (0 to DVBRIDGE_BLACK_LIFT_MAX; 0, the default: the
 * picture's codes); never that of the packings without metadata (Low-Latency) */
#define DVBRIDGE_GL_PACKER_BLACK_LIFT 1
void dvbridge_gl_packer_black_lift(struct dvbridge_gl_packer *packer, unsigned lift);
/* Hades: more brightness in the pixels of standard (TV-led) output, a choice that is not the most faithful
 * (videoscreen.hadesdvbrighter): the curve of "Brighter than mastered" (expand_inverse() of dvbridge_placebo.c) on the
 * luma code y of every pixel of a scene that it takes up, before the black is lifted and before the metadata bit is
 * put into its chroma (whose scrambling takes this luma, ETSI GS CCM 001 V1.1.1 clause 6.4.2). knee, s and t are the
 * scene's knee K, its brightest S and the code T that S goes to, the level 1 maximum that the display is sent with it
 * (dvbridge_brighter_curve() of dvbridge_core.h), as luma codes of the transport (dvbridge_brighter_code_of()). Up to
 * K, y as it is; from K to S, y + (T - S) ((y - K) / (S - K))^2, which joins y at K with its slope and reaches T at
 * S; from S on, T, or y itself where y is above T. Integers, so every packer on every GPU makes the same codes: this
 * function, the shaders of the source transport (dvbridge_source.c, CCM_HELPERS), of pack_gles300.frag and of the
 * direct way (pack_active_area() of dvbridge_render.c). Never lower (y' >= y), never decreasing, never above the
 * greater of y and T. t <= s or s <= knee: y. */
#define DVBRIDGE_BRIGHTER_CODE 1
static inline unsigned dvbridge_brighter_code(unsigned y, unsigned knee, unsigned s, unsigned t)
{
    if (t <= s || s <= knee || y <= knee)
        return y;
    if (y >= s)
        return y > t ? y : t;
    /* (u (T - S) / d with 4 bits below the code, then times u / d, rounded: within 0.57 code of the curve. Every
     * product stays below 2^28 for codes of 12 bits.) */
    const unsigned d = s - knee, u = y - knee, q = 16u * u * (t - s) / d;
    return y + (q * u + 8u * d) / (16u * d);
}
/* Hades: a 12-bit PQ code c (0 to 4095, as level 1 has it) as a luma code of a transport whose code of black is black
 * and that has scale luma codes from black to PQ 1: black + Round(scale c / 4095). The converted transport and the
 * direct way: 256 and 3504 (ITU-R BT.2100 narrow range at 12 bits); the source transport: the code of black of the
 * picture's representation and 4096 over its YCCtoRGB coefficient of luma (T' = YCCtoRGB (YCC - offset), YCC in
 * units of 2^12) */
static inline unsigned dvbridge_brighter_code_of(unsigned c, unsigned black, double scale)
{
    return black + (unsigned)(scale * c / 4095.0 + 0.5);
}
/* Hades: SMPTE ST 2084 (PQ): a level in [0, 1] as cd/m2, and cd/m2 as the nearest 12-bit code (more brightness) */
static inline double dvbridge_dv_pq_nits(double v)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                 c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double p = pow(v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v, 1.0 / m2), n = p - c1 > 0.0 ? p - c1 : 0.0;
    return 10000.0 * pow(n / (c2 - c3 * p), 1.0 / m1);
}
static inline unsigned dvbridge_dv_nits_code(double nits)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0, c1 = 3424.0 / 4096.0,
                 c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    const double y = pow(nits < 0.0 ? 0.0 : nits > 10000.0 ? 1.0 : nits / 10000.0, m1);
    return (unsigned)(4095.0 * pow((c1 + c2 * y) / (1.0 + c3 * y), m2) + 0.5);
}
/* Hades: where more brightness starts and how much of its rise it gives: the shape of the curve below that the user
 * can set (videoscreen.hadesdvbrighterstart and videoscreen.hadesdvbrighteramount, Expert), one for every path of
 * it: dvbridge_brighter_curve_shaped() here and expand_inverse() of dvbridge_placebo.c. start: the brightest that a
 * scene can have and be left as it is, in cd/m2, from DVBRIDGE_BRIGHTER_START_MIN (the default; 0 where nothing sets
 * it) to _MAX in steps of _STEP, the rise growing from there to the whole of it at four times that (from 100 to
 * 400 cd/m2 by default). held: the percent of the rise held back, from 0 (the default: all of it) to 100 (none of it)
 * in steps of DVBRIDGE_BRIGHTER_HELD_STEP. A value between two steps is taken to the nearer one (halfway: the one
 * above), one outside them to the nearer end. Neither takes a scene higher than the default does: a later start
 * gives every scene a smaller share of its rise ((S - start) / (3 start) is smaller for every S), and what is held
 * back lowers the rise itself; with both at their default the curve is the one before them, the most it gives. */
#define DVBRIDGE_BRIGHTER_START_MIN 100
#define DVBRIDGE_BRIGHTER_START_MAX 1000
#define DVBRIDGE_BRIGHTER_START_STEP 50
#define DVBRIDGE_BRIGHTER_START_STEPS 19 /* (_MAX - _MIN) / _STEP + 1 */
#define DVBRIDGE_BRIGHTER_HELD_STEP 5
#define DVBRIDGE_BRIGHTER_HELD_STEPS 21 /* 100 / _STEP + 1 */
/* ... the step of a start, 0 (the default) to DVBRIDGE_BRIGHTER_START_STEPS - 1 */
static inline unsigned dvbridge_brighter_start_step(int start)
{
    if (start <= DVBRIDGE_BRIGHTER_START_MIN)
        return 0u;
    if (start >= DVBRIDGE_BRIGHTER_START_MAX)
        return DVBRIDGE_BRIGHTER_START_STEPS - 1u;
    return (unsigned)(start - DVBRIDGE_BRIGHTER_START_MIN + DVBRIDGE_BRIGHTER_START_STEP / 2) /
           DVBRIDGE_BRIGHTER_START_STEP;
}
/* ... and of a share held back, 0 (the default) to DVBRIDGE_BRIGHTER_HELD_STEPS - 1 (all of it) */
static inline unsigned dvbridge_brighter_held_step(int held)
{
    if (held <= 0)
        return 0u;
    if (held >= 100)
        return DVBRIDGE_BRIGHTER_HELD_STEPS - 1u;
    return (unsigned)(held + DVBRIDGE_BRIGHTER_HELD_STEP / 2) / DVBRIDGE_BRIGHTER_HELD_STEP;
}
/* Hades: the curve of more brightness of a scene, that of "Brighter than mastered" (expand_inverse() of
 * dvbridge_placebo.c): one definition for a video in standard output (dvbridge_dv_brighter() of dvbridge_metadata.h)
 * and for an SDR video expanded to HDR under the menus (dvbridge_graphics_range_expanded() of dvbridge_graphics.h).
 * For a scene whose brightest is S and whose average is A (12-bit PQ codes) on a display whose peak is P (12-bit PQ),
 * with the shape start, held above (L the start in cd/m2, h the share held back):
 *  - T = S + (1 - h) s (P - S) in cd/m2, s the smoothstep of S from L to 4 L (by default from 100 to 400 cd/m2): a
 *    scene whose brightest is at most L, a night or a dark room, is left as it is, and one from 4 L on goes all the
 *    way to the peak (with nothing held back); T at most P and at most limit, the maximum of the display the scene was
 *    mastered on (what is above it is outside what the metadata of the scene describe; 4095: none);
 *  - K halfway between A (10 cd/m2 at least, S at most) and S in codes, or 10 cd/m2 with midtones (the mid-tones
 *    taken up too).
 * NULL where the scene is taken up, its curve in *knee and *top (the codes of its pixels: dvbridge_brighter_code(y,
 * K, S, T)); where it is not, why: the peak not known (0), S at the peak or above it, S at most L, all of the rise
 * held back, S at limit or above it (or less than 2 codes below it), or a curve that would move its codes by less
 * than 2 (T less than 2 codes above S or S less than 2 above K; from 2, the codes of every transport move:
 * dvbridge_brighter_code_of()). With the shape at its default (0, 0) the codes and the reasons are those of the
 * curve before the shape, bit for bit: L is 100.0, 3 L 300.0 and 1 - h 1.0, all exact. */
static inline const char *dvbridge_brighter_curve_shaped(bool midtones, int start, int held, unsigned s, unsigned a,
                                                         unsigned peak, unsigned limit, unsigned *knee, unsigned *top)
{
    if (!peak)
        return "the display's peak is not known";
    const double s_nits = dvbridge_dv_pq_nits(s / 4095.0), p_nits = dvbridge_dv_pq_nits(peak / 4095.0);
    if (s_nits >= p_nits - 0.01)
        return "the scene's brightest is at the display's peak or above it";
    const unsigned from_step = dvbridge_brighter_start_step(start), held_step = dvbridge_brighter_held_step(held);
    const double from = DVBRIDGE_BRIGHTER_START_MIN + (double)(from_step * DVBRIDGE_BRIGHTER_START_STEP);
    if (s_nits <= from)
        return from_step ? "the scene's brightest is at most where more brightness starts (a night or a dark room is "
                           "left as it is)"
                         : "the scene's brightest is at most 100 cd/m2 (a night or a dark room is left as it is)";
    if (held_step == DVBRIDGE_BRIGHTER_HELD_STEPS - 1u)
        return "all of the rise of more brightness is held back";
    double f = (s_nits - from) / (3.0 * from);
    f = f > 1.0 ? 1.0 : f;
    f = f * f * (3.0 - 2.0 * f);
    f *= (100 - (int)(held_step * DVBRIDGE_BRIGHTER_HELD_STEP)) / 100.0;
    unsigned t = dvbridge_dv_nits_code(s_nits + f * (p_nits - s_nits));
    if (t > peak)
        t = peak;
    if (t > limit) {
        t = limit;
        if (t < s + 2u)
            return "the scene's brightest is at the maximum of the display it was mastered on (or less than 2 codes "
                   "below it) or above it";
    }
    const unsigned floor10 = dvbridge_dv_nits_code(10.0);
    unsigned m = a > floor10 ? a : floor10;
    if (m > s)
        m = s;
    const unsigned k = midtones ? floor10 : m + (s - m) / 2u;
    if (t < s + 2u || s < k + 2u)
        return "the curve of the scene would move its codes by less than 2";
    *knee = k;
    *top = t;
    return NULL;
}
/* ... with the shape at its default: the curve as it was before the shape */
static inline const char *dvbridge_brighter_curve_of(bool midtones, unsigned s, unsigned a, unsigned peak,
                                                     unsigned limit, unsigned *knee, unsigned *top)
{
    return dvbridge_brighter_curve_shaped(midtones, 0, 0, s, a, peak, limit, knee, top);
}
/* Hades: the curve of more brightness of dvbridge_gl_pack() from now on: knee, s, t as luma codes
 * (dvbridge_brighter_code(); NULL or t <= s: none, the default); never that of the packings without metadata
 * (Low-Latency) */
#define DVBRIDGE_GL_PACKER_BRIGHTER 1
void dvbridge_gl_packer_brighter(struct dvbridge_gl_packer *packer, const unsigned codes[3]);
/* Hades: Dolby Vision Low-Latency: the same packing, with no metadata in the chroma LSBs (no packet:
 * the picture's own bits), for a picture that is already mapped to the display */
#define DVBRIDGE_GL_PACK_NO_METADATA 1
bool dvbridge_gl_pack_no_metadata(struct dvbridge_gl_packer *packer, unsigned pq_texture,
                                  unsigned framebuffer, int width, int height, bool flip_y);
/* Hades: the same, with Kodi's GUI composited over the picture as it is packed, instead of into the
 * picture first (CWinSystemGbmGLESContext::CompositeGui()): the GUI texture gui (Kodi's GUI FBO, of
 * the raster's size, its last row the top of the screen) sampled where the composite samples it,
 * with the arithmetic of the composite where fragment shaders have highp (gles_gui_composite.frag,
 * KODI_GUI_EXACT, PQ in full range) and the blend of its factors: peak, the GUI white in units of
 * 10000 cd/m2 (its u_pqPeak); gamma, its tone curve (its u_guiGamma: a pure power of 1 to 3, or 0
 * for the sRGB EOTF). Where the GUI covers nothing, the bytes of dvbridge_gl_pack_no_metadata();
 * under it, those of the composite and then that packing (measured on the software bridge; a GPU
 * may round its blend unit apart from the shader by a code here and there). The 3840x2160
 * picture of 32-bit floats is then neither read and written by the composite nor cleared again
 * where the GUI drew over its bars. false where the packer has no such program
 * (dvbridge_gl_packer_gui(): made only in the form with quad operations,
 * dvbridge_gl_packer_quad(); never by dvbridge_gl_packer_create_plain()), for a peak or a curve
 * outside those, or where the pack failed: then the packer never packs so again, and the caller
 * composites the GUI first, as before.
 * dvbridge_gl_pack_gui_curve(): whether a peak and a curve are ones this packing takes. */
#define DVBRIDGE_GL_PACK_NO_METADATA_GUI 1
bool dvbridge_gl_pack_no_metadata_gui(struct dvbridge_gl_packer *packer, unsigned pq_texture,
                                      unsigned gui, float peak, float gamma, unsigned framebuffer,
                                      int width, int height, bool flip_y);
bool dvbridge_gl_packer_gui(const struct dvbridge_gl_packer *packer);
bool dvbridge_gl_pack_gui_curve(float peak, float gamma);
/* Hades: standard (TV-led) Dolby Vision: dvbridge_gl_pack() with Kodi's GUI composited over the
 * picture as it is packed, as dvbridge_gl_pack_no_metadata_gui() composites it, before the black is
 * lifted, more brightness and the metadata bits, as dvbridge_gl_pack() takes them from a picture with
 * the GUI composited into it. Where the GUI covers nothing (the alpha of its sample is 0), the bytes
 * of dvbridge_gl_pack(); under it, the composite's arithmetic in 32-bit floats (a GPU may round its
 * blend unit apart from the shader by a code here and there). false, and never again, as that call. */
#define DVBRIDGE_GL_PACK_GUI 1
bool dvbridge_gl_pack_gui(struct dvbridge_gl_packer *packer, unsigned pq_texture, unsigned gui,
                          float peak, float gamma, unsigned framebuffer, int width, int height,
                          const uint32_t packets[512], unsigned count, bool flip_y);
/* Hades: copies a picture from a float texture (first row at the top) into a framebuffer of the
 * same size, sample for sample, for output as HDR10. A fixed-point framebuffer gets the nearest
 * of its levels of every value: the shader picks the level, since a framebuffer may also cut a
 * value off (a software renderer's copy of one framebuffer to another did). A floating-point one
 * gets the values as they are. Only the rectangle given (from the top left) is written.
 * flip_y: the first row of the framebuffer is the bottom one, as in a window. limited: the
 * values go into the limited range of an RGB signal of the framebuffer's depth (64 to 940 of 1023,
 * 16 to 235 of 255), as those of Kodi's video do when its output is set to that. The GL state is
 * put back. */
#define DVBRIDGE_GL_COPY_LIMITED_AT_DEPTH 1
/* Hades: reads the errors that earlier GL work left, which are not the caller's: libplacebo takes one pending
 * when it makes its first GL object as its own, and a check after a pass would take it for the pass's. One flag
 * per kind of error, so a few reads at most (16 bounds it). */
void dvbridge_gl_drain_errors(void);
struct dvbridge_gl_copier;
struct dvbridge_gl_copier *dvbridge_gl_copier_create(void);
void dvbridge_gl_copier_destroy(struct dvbridge_gl_copier *copier);
/* Hades: the bits of the codes that a floating-point framebuffer becomes, those of its link, for the
 * limited range of the copies that follow: 8, 10 (without this call) or 12. A fixed-point one has
 * the codes of its own depth. */
void dvbridge_gl_copier_code_bits(struct dvbridge_gl_copier *copier, int bits);
/* Hades: the copies that follow into a limited range keep what the texture has above its white and below its black, which
 * that range has a place for (dvbridge_render_set_headroom()); without it, or in full range, held within [0, 1] */
void dvbridge_gl_copier_headroom(struct dvbridge_gl_copier *copier, bool on);
/* the least and the most of a signal that limited range has a code for: 0 and 1023 of the 10 bits whose black is 64 and
 * whose white is 940 (at 8 bits, a hair further than 0 and 255, which the framebuffer holds) */
#define DVBRIDGE_HEADROOM_LOW (-64.0f / 876.0f)
#define DVBRIDGE_HEADROOM_HIGH (959.0f / 876.0f)
/* Hades: the copies that follow sharpen the picture, by strength (0: not, and the copy is the one without it,
 * shader and all; 1 at most), its luma as luma[] weighs red, green and blue. Each pixel is taken away from the mean of
 * the 3 x 3 around it, and stays within the lightest and the darkest of those: no line appears beside an edge. What is
 * under the level of grain (1.5 of 255) is left as it is, more and more. The values are those of the picture (gamma, or
 * PQ), before the range of the output. */
void dvbridge_gl_copier_sharpen(struct dvbridge_gl_copier *copier, float strength, const float luma[3]);
/* Hades: whether the next copy sharpens (a GPU that did not make the shader copies without it) */
bool dvbridge_gl_copier_sharpens(const struct dvbridge_gl_copier *copier);
/* Hades: the copies that follow write this many levels (the highest code) where the framebuffer has more, dithered as
 * into one of 8 bits; 0: those of the framebuffer. For a picture that goes out with fewer bits than the framebuffer
 * has: 1023 / 4 puts the codes of 8 bits in 10 for a pipe that drops the 2 lower ones (windowing/gbm/LinkDither.h).
 * Not in a copy that makes the limited range. */
void dvbridge_gl_copier_levels(struct dvbridge_gl_copier *copier, float levels);
bool dvbridge_gl_copy(struct dvbridge_gl_copier *copier, unsigned texture, unsigned framebuffer,
                     int width, int height, int x, int y, int w, int h, bool flip_y,
                     bool limited);
/* Hades: as dvbridge_gl_copy(), with the area of the framebuffer that the picture is given (from
 * the top left, within the framebuffer): the picture is written where its rectangle is within the
 * area, and the rest of the area is made black, the black that the copy writes for a value of 0
 * (of the limited range, where limited). Nothing outside the area is written. The caller draws
 * around the area itself (Kodi's black bars); its pixels are then all written, also where the
 * rectangle does not cover them (a picture kept from another place). */
#define DVBRIDGE_GL_COPY_AREA 1
/* Hades: the levels that a copy into that framebuffer quantizes to: the highest code of a
 * fixed-point framebuffer of up to 12 bits (1023 for 10 bits), 0 for a floating-point one or one of
 * more bits (the values go as they are), -1 for one that a copy cannot write (incomplete,
 * multisampled, sRGB, of unequal or of fewer than 8 bits per component). The same query as
 * dvbridge_gl_copy() makes; GL errors left by earlier work are taken, and the framebuffer that was
 * bound is bound again. */
#define DVBRIDGE_GL_COPY_LEVELS 1
int dvbridge_gl_copy_levels(unsigned framebuffer);
/* Hades: how a copy writes a value into a framebuffer: the levels that it quantizes to (their highest code; 0: the
 * value as it is), the range (0: full; 1: limited, of the depth of those levels or of 10 bits; 8 or 12: limited, of
 * those bits, for a floating-point framebuffer) and the GL texture of the thresholds of the dither (64 x 64, R32F;
 * 0: rounded). For who draws a picture into the framebuffer at once, without a texture to copy
 * (dvbridge_render_set_direct()): DVBRIDGE_GL_COPY_FORM_GLSL is the arithmetic of the copy itself, its threshold that
 * of the texel ivec2(gl_FragCoord.xy) & 63, or 0.5.
 * dvbridge_gl_copier_form(): that of the next copy into a framebuffer of those levels (dvbridge_gl_copy_levels()). false
 * where the copy does more than write each pixel (it sharpens), or cannot write there. */
#define DVBRIDGE_GL_COPY_FORM 1
struct dvbridge_gl_copy_form {
    float levels;
    int range;
    unsigned noise;
};
#define DVBRIDGE_GL_COPY_FORM_GLSL \
    "vec3 dvbridge_copy_form(vec3 c, float levels, int limited, float threshold)\n" \
    "{\n" \
    "    float step8 = (levels + 1.0) / 256.0;\n" \
    "    if (limited != 0 && levels > 0.0 && levels != 1023.0)\n" \
    "        c = (c * (219.0 * step8) + 16.0 * step8) / levels;\n" \
    "    else if (limited > 1) {\n" \
    "        float unit = float(1 << (limited - 8));\n" \
    "        c = (c * (219.0 * unit) + 16.0 * unit) / (256.0 * unit - 1.0);\n" \
    "    } else if (limited != 0)\n" \
    "        c = (c * 876.0 + 64.0) / 1023.0;\n" \
    "    if (levels > 0.0)\n" \
    "        c = (floor(c * levels + threshold) + 0.00390625) / levels;\n" \
    "    return c;\n" \
    "}\n"
bool dvbridge_gl_copier_form(const struct dvbridge_gl_copier *copier, int framebuffer_levels, bool limited,
                             struct dvbridge_gl_copy_form *form);
/* Hades: a picture that is kept in that form already (dvbridge_render_hdr10_form()), its rows as those of the
 * framebuffer, put into it as dvbridge_gl_copy_area() puts one of values: the pixels of the area, from the texel of
 * the same place, and black in that form where the picture does not reach. The pixels are taken as they are
 * (glBlitFramebuffer()), not computed again: false, with the area not to be relied on, where the texture does not have
 * the kind and the bits of the framebuffer's channels. */
struct dvbridge_gl_rect;
bool dvbridge_gl_copier_put(struct dvbridge_gl_copier *copier, unsigned texture, unsigned framebuffer, int width,
                            int height, const struct dvbridge_gl_rect *picture, const struct dvbridge_gl_rect *area,
                            bool flip_y, const struct dvbridge_gl_copy_form *form);
/* Hades: into a framebuffer of 255 levels (8 bits) the copy dithers: each value goes to the level below
 * it or the one above, by a threshold of blue noise of 64 x 64 (dvbridge_gl_blue_noise()), so that a
 * gradient keeps its slope instead of steps of a whole level. Measured on gradients of 10 and 12 bits
 * mapped from PQ to SDR and on six film frames (against the same picture in floating point, blurred 2 px
 * as the eye sees banding from a distance): Delta E ITP of what is left of the steps -90 % on gradients,
 * -45 % on film in SDR and -23 % in PQ at 8 bits, for a noise of 0.4 of a level. Exact levels, black
 * among them, stay as they are; 10 bits, floating point and more get the values as before, and so does
 * everything that is not this copy (the transport of native Dolby Vision is packed elsewhere,
 * dvbridge_gl_pack()). */
#define DVBRIDGE_GL_NOISE 64
/* the thresholds, (rank + 0.5) / 4096, a rank of void-and-cluster (R. Ulichney, 1993; Gaussian of sigma 1.9
 * on the torus) for each texel; the same for every call */
void dvbridge_gl_blue_noise(float out[DVBRIDGE_GL_NOISE * DVBRIDGE_GL_NOISE]);
struct dvbridge_gl_rect {
    int x, y, width, height;
};
bool dvbridge_gl_copy_area(struct dvbridge_gl_copier *copier, unsigned texture,
                          unsigned framebuffer, int width, int height,
                          const struct dvbridge_gl_rect *picture,
                          const struct dvbridge_gl_rect *area, bool flip_y, bool limited);
/* Hades: as dvbridge_gl_copy_area(), with the picture moved by dx and dy from its place in the
 * texture, from (in the coordinates of the rectangles: from the top left where flip_y, so dy > 0 is
 * down): the pixel at (x, y) of the framebuffer takes the texel at (x - dx, y - dy). The picture, moved, is cut to the area as one at its own place is; both
 * its places must be within the framebuffer. 0, 0: the same copy as dvbridge_gl_copy_area(), the same
 * values. For the right eye of a window split between the eyes, where the picture was placed in the
 * left one (Kodi's GUI side by side or top and bottom, as for AR glasses). */
#define DVBRIDGE_GL_COPY_MOVED 1
bool dvbridge_gl_copy_moved(struct dvbridge_gl_copier *copier, unsigned texture,
                           unsigned framebuffer, int width, int height,
                           const struct dvbridge_gl_rect *from,
                           const struct dvbridge_gl_rect *area, int dx, int dy, bool flip_y,
                           bool limited);
/* Hades: the GL state that a caller goes on drawing with when a picture is reconstructed in the
 * middle of its frame, as it is for output as HDR10: Kodi draws its GUI over the video
 * afterwards, with client-side vertex arrays and the viewport of the window. libplacebo leaves
 * its own state (dvbridge_render_hdr10(), and the first use of a pl_opengl). Saved before and
 * restored after; dvbridge_gl_copy() does the same by itself. The 2D texture and the sampler of
 * the first texture units are among it: libplacebo binds the textures of a pass to the units
 * from 0 on and leaves them unbound (seven of them for a picture with an enhancement layer). */
#define DVBRIDGE_GL_STATE_UNITS 16
struct dvbridge_gl_state {
    int program, vertex_array, array_buffer, draw_framebuffer, read_framebuffer;
    int viewport[4], scissor[4], blend[4];
    int unpack_alignment, active_texture;
    int texture[DVBRIDGE_GL_STATE_UNITS], sampler[DVBRIDGE_GL_STATE_UNITS]; /* 2D, by unit */
    unsigned char mask[4];
    unsigned char enabled[9];
};
void dvbridge_gl_state_save(struct dvbridge_gl_state *state);
void dvbridge_gl_state_restore(const struct dvbridge_gl_state *state);
/* Hades: a transport frame of black with metadata (dvbridge_eos.h: the end of the signal, video/
 * dveos): every pixel the codes black gives (luma, and the chroma of the even and of the odd pixel
 * of a pair: Cb and Cr), the bits of the packets in the chroma LSBs where every packer puts them.
 * The framebuffer as for dvbridge_gl_pack(); the GL state is put back. */
#define DVBRIDGE_GL_EOS 1
struct dvbridge_gl_eos;
struct dvbridge_gl_eos *dvbridge_gl_eos_create(void);
/* Hades (3.0): ... of a raster of 1920x1080 */
struct dvbridge_gl_eos *dvbridge_gl_eos_create_1080(void);
void dvbridge_gl_eos_destroy(struct dvbridge_gl_eos *eos);
bool dvbridge_gl_eos_draw(struct dvbridge_gl_eos *eos, unsigned framebuffer, int width, int height,
                          const uint32_t packets[512], unsigned count, const unsigned black[3],
                          bool flip_y);
#endif
