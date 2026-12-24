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
#include <stdbool.h>
#include <stdint.h>
struct dvbridge_gl_packer;
struct dvbridge_gl_packer *dvbridge_gl_packer_create(const char *vertex, const char *fragment);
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
/* Current GLES3 context; PQ texture and destination must both be 3840x2160.
 * Destination must be linear RGB8/RGBA8, without multisampling.
 * packets: as dvbridge_packets() gives them, count of them (1 to 16). */
bool dvbridge_gl_pack(struct dvbridge_gl_packer *packer, unsigned pq_texture,
                     unsigned framebuffer, int width, int height,
                     const uint32_t packets[512], unsigned count, bool flip_y);
/* Hades: the black lifted in the pixels of standard (TV-led) output, a choice that is not the most
 * faithful (videoscreen.hadesdvblacklift, issue #37): the 12-bit luma code y of every pixel, before
 * the metadata bit is put into its chroma (whose scrambling takes this luma, ETSI GS CCM 001 V1.1.1
 * clause 6.4.2), raised by lift at the code of black and below it, less and less above it (the
 * square of the distance left to 4 lift codes above black), and not at all from 4 lift codes above
 * black on: the codes that are 4 lift or more above black are those of the picture. Integers, so
 * every packer on every GPU makes the same codes: this function, the shaders of the source
 * transport (dvbridge_source.c, CCM_HELPERS), of pack_gles300.frag and of the direct way
 * (pack_active_area() of dvbridge_render.c, whose black is 256). Never lower (y' >= y), never
 * decreasing (a step of y moves y' by 0 or 1 above black), the same order of codes. lift 0: y. */
#define DVBRIDGE_BLACK_LIFT_MAX 256
static inline unsigned dvbridge_black_lift_code(unsigned y, unsigned black, unsigned lift)
{
    if (!lift)
        return y;
    if (y < black)
        return y + lift;
    const unsigned span = 4u * lift, d = y - black < span ? y - black : span, r = span - d;
    return y + (r * r + 8u * lift) / (16u * lift);
}
/* Hades: the lift of dvbridge_gl_pack() from now on (0 to DVBRIDGE_BLACK_LIFT_MAX; 0, the default: the
 * picture's codes); never that of the packings without metadata (Low-Latency) */
#define DVBRIDGE_GL_PACKER_BLACK_LIFT 1
void dvbridge_gl_packer_black_lift(struct dvbridge_gl_packer *packer, unsigned lift);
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
void dvbridge_gl_eos_destroy(struct dvbridge_gl_eos *eos);
bool dvbridge_gl_eos_draw(struct dvbridge_gl_eos *eos, unsigned framebuffer, int width, int height,
                          const uint32_t packets[512], unsigned count, const unsigned black[3],
                          bool flip_y);
#endif
