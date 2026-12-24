/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_LUT_H
#define DVBRIDGE_LUT_H

/*
 * Hades: a 3D LUT of the user's (a calibration of a display), read from a file, applied by the bridge as the last
 * colour step of what it draws for a display that it maps to (dvbridge_render_set_lut()).
 *
 * The formats, each read here exactly as its file says or refused with the reason:
 *   - .cube (Adobe / Resolve): LUT_3D_SIZE, LUT_1D_SIZE, TITLE, DOMAIN_MIN 0 0 0, DOMAIN_MAX 1 1 1,
 *     LUT_3D_INPUT_RANGE 0 1, LUT_1D_INPUT_RANGE 0 1; red fastest. A 1D LUT alone (three curves) is applied as it
 *     is; a file with both sizes is Resolve's: its 1D LUT (the values first) is a shaper applied before its 3D LUT.
 *     It has no word for the range of its values, which the caller says, except of one that Hades makes itself
 *     (DVBRIDGE_LUT_FULL_RANGE).
 *     Another domain or input range, or any other keyword is refused: libplacebo's pl_lut_parse_cube() passes
 *     unknown keywords over with a warning, reads a file with both a 1D and a 3D size as one of them, scales the
 *     output values by the domain and takes a first data line that starts with a space for a header line; the
 *     values of a LUT that it reads are the same as here.
 *   - .cal (ArgyllCMS's calibration of a display, as dispcal and DisplayCAL write it: the curves that it loads into
 *     the video card's gamma table, the "videoLUT"): CGATS text whose identifier is CAL, DEVICE_CLASS "DISPLAY",
 *     COLOR_REP "RGB", the fields RGB_I, RGB_R, RGB_G and RGB_B, RGB_I on a uniform grid from 0 to 1; its values are
 *     those of the device in full range (TV_OUTPUT_ENCODING says how they were loaded into the hardware, not what
 *     they are: ArgyllCMS's format never stores them encoded), applied as a 1D LUT on the signal of the display.
 *   - .3dl (Autodesk Lustre / Nuke): optional "3DMESH" and "Mesh <in bits> <out bits>", then the shaper line
 *     (the input codes of the grid) and the integer outputs, blue fastest. The shaper of a uniform grid (code
 *     i (max) / (N - 1), rounded) and the shaper of Nuke and Flame (codes i 2^bits / (N - 1), the last one the
 *     maximum: 0, 64, ..., 960, 1023) are read exactly (the second as a shaper of two slopes in the shader);
 *     any other is refused. The output depth is "Mesh"'s, else the smallest of 10, 12, 14 and 16 bits that holds
 *     the largest value.
 *   - .3dlut (madVR's format, as Kodi's CColorManager reads it: the "3DLT" header, version 1, RGB in and out,
 *     16-bit output, no compression): its parameters say the range of its input and output (Input_Range and
 *     Output_Range, on the scale of 0 to 255; video levels, 16 to 235, where it says none, as madVR and Kodi take
 *     it), its primaries (Input_Primaries) and its transfer (Input_Transfer_Function: PQ, HLG or another).
 *
 *   - .clf (the Academy's Common LUT Format): dvbridge_clf.h.
 *
 * The values are kept as the file has them (scaled to [0, 1] where they are integers), on a uniform grid of N
 * points per axis, red fastest: libplacebo's pl_custom_lut, which pl_shader_custom_lut() interpolates
 * tetrahedrally from a 3D texture of 32-bit floats (on OpenGL ES 3, sh_lut() takes RGBA32F, the first float format
 * that is not emulated): at its grid points it gives the values of the file, to the bit.
 *
 * A 1D LUT (curve, curve_size points a channel on a uniform grid of [0, 1] of the LUT's input) is applied before the
 * 3D table, each channel by its own curve, linearly between its points (the interpolation of a 1D LUT that Resolve,
 * OpenColorIO and the gamma table of a video card make), read at the centres of the texels of a texture of 32-bit
 * floats: at its points it gives the values of the file, to the bit, at its own resolution (a curve of 256 points
 * baked into a 3D table of 65 would be 5 times further from it, of 17 points 20 times: measured).
 * A LUT that is a 1D LUT alone has the identity of 2 points a side for its 3D table, which the tetrahedral
 * interpolation gives back to the last places of a float (the same codes of 10 and 12 bits).
 */

#include <libplacebo/shaders.h>
#include <libplacebo/shaders/lut.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* the formats */
enum dvbridge_lut_format {
    DVBRIDGE_LUT_NONE = 0,
    DVBRIDGE_LUT_CUBE = 1,
    DVBRIDGE_LUT_3DL = 2,
    DVBRIDGE_LUT_MADVR = 3,
    DVBRIDGE_LUT_CAL = 4, /* Hades: ArgyllCMS's .cal: a 1D LUT */
    DVBRIDGE_LUT_CLF = 5, /* Hades: the Academy's Common LUT Format: one step after another (dvbridge_clf.h) */
};

/* what a file says it was made for: its signal (UNKNOWN where it does not say: .cube and .3dl) */
enum dvbridge_lut_signal {
    DVBRIDGE_LUT_SIGNAL_UNKNOWN = 0,
    DVBRIDGE_LUT_SIGNAL_SDR = 1, /* a gamma (BT.1886, a power, sRGB) */
    DVBRIDGE_LUT_SIGNAL_PQ = 2,
    DVBRIDGE_LUT_SIGNAL_HLG = 3,
};

/* ... and its gamut (UNKNOWN where it does not say, or where it is none of these) */
enum dvbridge_lut_gamut {
    DVBRIDGE_LUT_GAMUT_UNKNOWN = 0,
    DVBRIDGE_LUT_GAMUT_BT709 = 1,
    DVBRIDGE_LUT_GAMUT_P3_D65 = 2,
    DVBRIDGE_LUT_GAMUT_BT2020 = 3,
};

/* the range of the values of the input or output of a LUT: full (0 to 1 of the signal), or the levels of video
 * (lo to hi on the scale of 0 to 255: 16 to 235) */
struct dvbridge_lut_range {
    float lo, hi; /* 0 and 255: full */
};

/* the largest grid that is read (256: madVR's LUTs; 268 MB of 32-bit floats on the GPU) */
#define DVBRIDGE_LUT_MAX_SIZE 256
/* the largest file that is read */
#define DVBRIDGE_LUT_MAX_BYTES ((size_t)256 << 20)
/* Hades: the largest 1D LUT that is read (points a curve: 65536, the largest of a .cube's LUT_1D_SIZE), and the
 * texels a row of the texture that holds it (its points in rows of at most this many, so that it fits any GPU) */
#define DVBRIDGE_LUT_MAX_CURVE 65536
#define DVBRIDGE_LUT_CURVE_ROW 4096
/* the line by which a .cube that Hades makes itself says that its values are in full range, whatever the caller says of
 * the files that do not (the format has no word for it: to any other program it is a comment) */
#define DVBRIDGE_LUT_FULL_RANGE "# LibreELEC Hades: full range"

/* Hades: the most values that a step of arithmetic reads (vec4) */
#define DVBRIDGE_LUT_VALUES 32

struct dvbridge_lut {
    /* the LUT as libplacebo takes it: size (N, N, N), data (N^3 RGB floats, red fastest), signature (of the
     * file's bytes and how it is read) */
    struct pl_custom_lut pl;
    float *data;
    enum dvbridge_lut_format format;
    int size;
    struct dvbridge_lut_range in, out;
    /* the range was said by the file (madVR's parameters, or DVBRIDGE_LUT_FULL_RANGE), not taken from the caller */
    bool range_declared;
    /* a .3dl of Nuke's shaper: the grid's last interval is shorter; the code where it starts (shaper_knee, of
     * [0, 1] of the input) */
    bool shaper_two;
    float shaper_knee;
    enum dvbridge_lut_signal signal;
    enum dvbridge_lut_gamut gamut;
    /* the depth of the integers of a .3dl's output, or of madVR's (16); 0: floats */
    int out_bits;
    char title[128]; /* TITLE of a .cube; empty where none */
    /* Hades: a 1D LUT applied before the 3D table (NULL, 0: none): curve_size points a channel, the red, green and
     * blue of each point one after the other; curve_only: the file is that 1D LUT alone (a .cube of LUT_1D_SIZE
     * alone, a .cal), and the 3D table is the identity of 2 points a side; tv_encoding: a .cal says that it was loaded
     * into the hardware in the levels of video (for the log: its values are not encoded) */
    float *curve;
    int curve_size;
    bool curve_only;
    bool tv_encoding;
    /*
     * Hades: a step of a chain (struct dvbridge_lut_chain) that a file of a 3D LUT never is by itself:
     *   curve_alone: its curve and nothing after it (no table, not even the identity);
     *   math: neither a curve nor a table, but the arithmetic of this GLSL on the colour "c" (a highp vec3; values is
     *     the array of vec4 that it reads as "$"), and the same in double precision, math_at(), for what is worked out
     *     on the CPU;
     *   trilinear: its table is interpolated between the eight points of the cube, not over the tetrahedra;
     *   open: what it gives goes on as it is, not held within [0, 1] (the next step of the same file takes it);
     *   next: the step after it of the same file (a .clf), freed with it.
     */
    bool curve_alone;
    bool trilinear;
    bool open;
    const char *math;
    void (*math_at)(const float (*values)[4], double c[3]);
    float values[DVBRIDGE_LUT_VALUES][4];
    int value_count;
    struct dvbridge_lut *next;
};

/*
 * Hades: what a picture goes through at the end of its colour, in this order, each part there or not (NULL): the
 * colour that the user gives the film, the fine adjustment of the display, the 3D LUT of the display and the greys of
 * the display. All of them the caller's, kept while the chain is set. With the 3D LUT alone, everything is as before
 * there was a chain, to the byte of the shader; with none, there is no shader at all.
 */
enum dvbridge_lut_part {
    DVBRIDGE_LUT_PART_COLOUR = 0,
    DVBRIDGE_LUT_PART_FINE = 1,
    DVBRIDGE_LUT_PART_FILE = 2,
    DVBRIDGE_LUT_PART_GREYS = 3,
    DVBRIDGE_LUT_PARTS = 4,
};
struct dvbridge_lut_chain {
    const struct dvbridge_lut *part[DVBRIDGE_LUT_PARTS];
};
bool dvbridge_lut_chain_empty(const struct dvbridge_lut_chain *chain);
/* the steps that each part may have (those of a .clf) */
#define DVBRIDGE_LUT_STEPS 12
/* a value of its own for the same parts with the same values (0: none) */
uint64_t dvbridge_lut_chain_signature(const struct dvbridge_lut_chain *chain);
/* what a signal in full range, within [0, 1], comes out of the chain as, in double precision but for the tables, whose
 * points are floats */
void dvbridge_lut_chain_at(const struct dvbridge_lut_chain *chain, const double in[3], double out[3]);

/*
 * Hades: what the bridge keeps on the GPU for a LUT, the caller's (one for each renderer): the object of its 3D table
 * (libplacebo's), and the texture of its 1D LUT with the signature of the LUT it holds. All zero: none yet;
 * dvbridge_lut_state_destroy() lets them go. split: to compare, the pixels of the target left of this column (as
 * gl_FragCoord.x has it) are drawn without the LUT; 0 (the default): none, and the shader is the one without it.
 */
struct dvbridge_lut_state {
    pl_shader_obj table;
    pl_tex curve;
    uint64_t curve_signature;
    float split;
    /* Hades: the table of a step that is interpolated between the eight points of the cube, and its signature */
    pl_tex cube;
    uint64_t cube_signature;
};
void dvbridge_lut_state_destroy(pl_gpu gpu, struct dvbridge_lut_state *state);

/* Hades: the same for a chain: a place for each step of each part, so that a part that comes or goes leaves the
 * textures of the others as they are; and the split of all of it */
struct dvbridge_lut_chain_state {
    struct dvbridge_lut_state step[DVBRIDGE_LUT_PARTS][DVBRIDGE_LUT_STEPS];
    float split;
};
void dvbridge_lut_chain_state_destroy(pl_gpu gpu, struct dvbridge_lut_chain_state *state);

/*
 * Reads a LUT from the bytes of its file. name: the file's name (its extension says the format where its bytes
 * do not: a madVR LUT by its header, a .cube by its keywords, a .3dl by its shaper line). range: the range of the
 * input and output of a .cube or .3dl (which say none): full (0, 255) or video levels (16, 235).
 * NULL where the file is not one of these formats or cannot be read exactly: why says why (a fixed text and what
 * was found, at most why_size bytes).
 */
struct dvbridge_lut *dvbridge_lut_parse(const void *bytes, size_t size, const char *name,
                                        struct dvbridge_lut_range range, char *why, size_t why_size);
void dvbridge_lut_free(struct dvbridge_lut **lut);

/* Hades: a step of a chain that is a curve of so many points a channel, to be filled in (lut->curve) and then signed
 * (dvbridge_lut_step_sign(), which any step made elsewhere than from a file needs). NULL: no memory */
struct dvbridge_lut *dvbridge_lut_step_curve(int points);
struct dvbridge_lut *dvbridge_lut_step_table(int size);
/* a number between at and end, as the C locale writes it, and nothing else */
bool dvbridge_lut_number(const char *at, const char *end, double *out);
void dvbridge_lut_step_sign(struct dvbridge_lut *lut);
/* What is said of a file quotes parts of it, which may be in any encoding or be cut in the middle of a letter: in plain
 * ASCII, a '?' for each byte that is not. It goes to a screen, to a log and to a phone, which take no other text */
static inline void dvbridge_lut_plain(char *text)
{
    for (; *text; ++text)
        if (*text < 0x20 || *text > 0x7e)
            *text = '?';
}
/* ... and one that is arithmetic (dvbridge_lut::math; the text stays the caller's, for as long as the step is used),
 * signed: its values are not part of the signature, which is that of the shader */
struct dvbridge_lut *dvbridge_lut_step_math(const char *math, void (*at)(const float (*values)[4], double c[3]),
                                            int values);

/* Hades: what a signal in full range, within [0, 1], comes out as: what the shader draws of it, worked out here */
void dvbridge_lut_at(const struct dvbridge_lut *lut, const float in[3], float out[3]);

/* Hades: whether a picture is still seen through it: white comes out clearly brighter than black, and a grey somewhere
 * between the two. One of zeros, of one value or upside down is a file gone wrong, and would leave the screen black:
 * false, and why. */
bool dvbridge_lut_shows(const struct dvbridge_lut *lut, char *why, size_t why_size);

/* The name of a format and of a signal, for the log */
const char *dvbridge_lut_format_name(enum dvbridge_lut_format format);
const char *dvbridge_lut_signal_name(enum dvbridge_lut_signal signal);
const char *dvbridge_lut_gamut_name(enum dvbridge_lut_gamut gamut);

/*
 * Appends the LUT to a shader whose colour is the signal in full range within [0, 1] (the output of the bridge's
 * last pass): the input taken to the LUT's range and grid (its shaper: Nuke's of a .3dl, or its 1D LUT), the LUT
 * (pl_shader_custom_lut(), with state->table, the GPU object that holds its table), the output taken back from its
 * range and held within [0, 1]. state: the caller's (dvbridge_lut_state_destroy()); gpu: the shader's, which makes the
 * texture of a 1D LUT. False where the shader could not take it (nothing then is to be drawn with this shader). A LUT
 * without a 1D LUT gives the shader of before, to the byte.
 */
bool dvbridge_lut_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state);

/* Hades: the same for a chain (nothing appended for an empty one: true) */
bool dvbridge_lut_chain_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut_chain *chain,
                               struct dvbridge_lut_chain_state *state);

/* The value of the LUT at grid point (r, g, b), as the file gives it (for the tests) */
void dvbridge_lut_point(const struct dvbridge_lut *lut, int r, int g, int b, float rgb[3]);

#endif
