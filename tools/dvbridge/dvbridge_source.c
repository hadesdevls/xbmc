/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the Dolby Vision signal of the composer's picture, as composed or in IPT-PQ-c2 (see
 * dvbridge_source.h). */
#include "dvbridge_source.h"
#include "dvbridge_ipt.h"
#include "dvbridge_gl_pack.h"
#include <GLES3/gl31.h>
#include <libavutil/dovi_meta.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double sinc(double x)
{
    return x == 0.0 ? 1.0 : sin(M_PI * x) / (M_PI * x);
}

void dvbridge_source_filter(double phase, int weights[DVBRIDGE_SOURCE_TAPS], int *first, int *taps)
{
    dvbridge_source_filter_a(phase, DVBRIDGE_SOURCE_LANCZOS, weights, first, taps);
}

void dvbridge_source_filter_a(double phase, int a, int weights[DVBRIDGE_SOURCE_TAPS], int *first,
                              int *taps)
{
    memset(weights, 0, DVBRIDGE_SOURCE_TAPS * sizeof(*weights));
    const int one = 1 << DVBRIDGE_SOURCE_WEIGHT_BITS;
    if (phase < 1e-9 || phase > 1.0 - 1e-9) {
        /* on a sample: the sample itself (a phase just below 1 is the next one) */
        weights[0] = one;
        *first = phase < 1e-9 ? 0 : 1;
        *taps = 1;
        return;
    }
    /* (the windows that the arrays hold: 1 to DVBRIDGE_SOURCE_TAPS / 2 lobes) */
    a = a < 1 ? 1 : 2 * a > DVBRIDGE_SOURCE_TAPS ? DVBRIDGE_SOURCE_TAPS / 2 : a;
    double w[DVBRIDGE_SOURCE_TAPS], sum = 0.0;
    for (int i = 0; i < 2 * a; ++i) {
        const double d = (i - a + 1) - phase; /* samples j - a + 1 .. j + a */
        w[i] = sinc(d) * sinc(d / a);
        sum += w[i];
    }
    int total = 0, largest = 0;
    for (int i = 0; i < 2 * a; ++i) {
        weights[i] = (int)lround(w[i] / sum * one);
        total += weights[i];
        if (w[i] > w[largest])
            largest = i;
    }
    weights[largest] += one - total; /* the sum is 2^14 exactly */
    *first = 1 - a;
    *taps = 2 * a;
}

/* the chroma sample at luma position r of 4:2:2 (or the even luma column), relative to sample
 * r >> 1 of the 4:2:0 plane: t = (r - 0.5 - shift) / 2 (libplacebo's plane shift) */
static void place(int parity, double shift, int weights[DVBRIDGE_SOURCE_TAPS], int *first,
                  int *taps)
{
    const double t = (parity - 0.5 - shift) / 2.0;
    const double base = floor(t + 1e-9);
    dvbridge_source_filter(t - base, weights, first, taps);
    *first += (int)base;
}

/* Hades: Lanczos a widened by scale > 1, as libplacebo widens a filter that scales down (its kernel at
 * distance d / scale): the sample at j + phase is the sum of weights[i] * c[j + first + i] / 2^14 over the
 * samples nearer to it than a * scale, the weights summing to 2^14 exactly. False where those are more than
 * DVBRIDGE_SOURCE_TAPS. */
static bool filter_wide(double phase, int a, double scale, int weights[DVBRIDGE_SOURCE_TAPS], int *first,
                        int *taps)
{
    memset(weights, 0, DVBRIDGE_SOURCE_TAPS * sizeof(*weights));
    const double radius = a * scale;
    const int lo = (int)floor(phase - radius) + 1, hi = (int)ceil(phase + radius) - 1;
    const int n = hi - lo + 1;
    if (a < 1 || !(scale >= 1.0) || n < 1 || n > DVBRIDGE_SOURCE_TAPS)
        return false;
    const int one = 1 << DVBRIDGE_SOURCE_WEIGHT_BITS;
    double w[DVBRIDGE_SOURCE_TAPS], sum = 0.0;
    for (int i = 0; i < n; ++i) {
        const double d = (lo + i - phase) / scale;
        w[i] = sinc(d) * sinc(d / a);
        sum += w[i];
    }
    if (!(sum > 0.0))
        return false;
    int total = 0, largest = 0;
    for (int i = 0; i < n; ++i) {
        weights[i] = (int)lround(w[i] / sum * one);
        total += weights[i];
        if (w[i] > w[largest])
            largest = i;
    }
    weights[largest] += one - total;
    *first = lo;
    *taps = n;
    return true;
}

/* (widen: a step of more than one sample of the plane a sample, a plane made smaller, takes filter_wide()) */
static bool axis_table(int *table, int n, double start, double step, int stride, double centre, int sub,
                       int a, bool widen)
{
    if (!table || n < 1 || sub < 1 || !isfinite(start) || !isfinite(step) || !isfinite(centre))
        return false;
    const double scale = step / sub;
    for (int o = 0; o < n; ++o) {
        int *e = table + (size_t)o * DVBRIDGE_SOURCE_ENTRY;
        memset(e, 0, DVBRIDGE_SOURCE_ENTRY * sizeof(*e));
        const double u = start + ((double)stride * o + 0.5) * step - 0.5;
        const double t = (u - centre) / sub;
        if (!isfinite(t) || fabs(t) > 1e6)
            return false;
        /* (as place(): a position a hair below a sample is that sample) */
        const double base = floor(t + 1e-9);
        int first = 0, taps = 0;
        if (widen && scale > 1.0 + 1e-6) {
            if (!filter_wide(t - base, a, scale, e + 2, &first, &taps))
                return false;
        } else
            dvbridge_source_filter_a(t - base, a, e + 2, &first, &taps);
        e[0] = first + (int)base;
        e[1] = taps;
    }
    return true;
}

bool dvbridge_source_axis(int *table, int n, double start, double step, int stride, double centre,
                          int sub, int a)
{
    return axis_table(table, n, start, step, stride, centre, sub, a, false);
}

bool dvbridge_source_axis_wide(int *table, int n, double start, double step, int stride, double centre,
                               int sub, int a)
{
    return axis_table(table, n, start, step, stride, centre, sub, a, true);
}

bool dvbridge_source_scale_covers(int source_width, int source_height, const float view[4],
                                  int width, int height, const char **why)
{
    const float v[4] = {view ? view[0] : 0.0f, view ? view[1] : 0.0f,
                        view ? view[2] : (float)source_width, view ? view[3] : (float)source_height};
    const char *no = NULL;
    if (source_width < 2 || source_height < 2 || source_width > 3840 || source_height > 2160 ||
        width < 2 || height < 2 || width > 3840 || height > 2160 || (width & 1))
        no = "the picture is drawn at a size that the transport does not take";
    else if (!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2]) || !isfinite(v[3]) ||
             v[0] < 0.0f || v[1] < 0.0f || v[2] > source_width || v[3] > source_height ||
             v[2] - v[0] < 1.0f || v[3] - v[1] < 1.0f)
        no = "the part of the picture shown is not within the picture";
    /* (a hundredth of a pixel of slack: a picture placed with its edges moved to even columns) */
    else if (width < v[2] - v[0] - 0.01f || height < v[3] - v[1] - 0.01f)
        no = "the picture is scaled down";
    if (why)
        *why = no;
    return !no;
}

static bool invert3(const double m[9], double out[9])
{
    const double c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8],
                 c2 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (!isfinite(det) || fabs(det) < 1e-9)
        return false;
    const double inv[9] = {c0, m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                           c1, m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                           c2, m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    for (int i = 0; i < 9; ++i)
        out[i] = inv[i] / det;
    return true;
}

static void multiply3(const double a[9], const double b[9], double out[9])
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
}

/* Hades: a weight of pass 2 in the two parts that its shader adds up apart (ROWS): 64 high + low, low from 0 to 63 */
static int weight_low(int weight)
{
    return weight & 63;
}

static int weight_high(int weight)
{
    return (weight - weight_low(weight)) / 64;
}

#define WHY(text) do { if (why) *why = (text); return false; } while (0)

bool dvbridge_source_setup(struct dvbridge_source_params *out, const void *metadata, size_t bytes,
                           float shift_x, float shift_y, const char **why)
{
    if (why)
        *why = NULL;
    if (!out || !metadata || bytes < sizeof(AVDOVIMetadata))
        WHY("no metadata");
    const AVDOVIMetadata *m = metadata;
    const AVDOVIRpuDataHeader *h = av_dovi_get_header(m);
    const AVDOVIColorMetadata *c = av_dovi_get_color(m);
    memset(out, 0, sizeof(*out));
    /* signal_bit_depth = hdr_bit_depth (CCM 001 6.2.2), and the samples of the tunnel have 12 bits
     * (6.4.1): a composer output of 10 bits would need a placement the clause does not give */
    if (h->vdr_bit_depth != 12)
        WHY("the composer's output does not have 12 bits");
    if (c->signal_color_space != 0 && c->signal_color_space != 2)
        WHY("the colour space of the RPU is neither YCbCr nor ICtCp (CCM 001 table 6)");
    double yccm[9], lms[9], yccinv[9];
    for (int i = 0; i < 9; ++i) {
        /* the integers of the RPU, which the DM header carries as they are */
        if (c->ycc_to_rgb_matrix[i].den != 8192 || c->rgb_to_lms_matrix[i].den != 16384 ||
            c->ycc_to_rgb_matrix[i].num < -32768 || c->ycc_to_rgb_matrix[i].num > 32767 ||
            c->rgb_to_lms_matrix[i].num < -32768 || c->rgb_to_lms_matrix[i].num > 32767)
            WHY("the matrices of the RPU are not in the units of the DM header");
        yccm[i] = c->ycc_to_rgb_matrix[i].num / 8192.0;
        lms[i] = c->rgb_to_lms_matrix[i].num / 16384.0;
        out->lms_rpu[i] = c->rgb_to_lms_matrix[i].num;
    }
    if (!invert3(yccm, yccinv))
        WHY("the YCCtoRGB matrix of the RPU cannot be inverted");
    for (int i = 0; i < 3; ++i) {
        if (c->ycc_to_rgb_offset[i].den != (1 << 28) || c->ycc_to_rgb_offset[i].num < 0)
            WHY("the offsets of the RPU are not in the units of the DM header");
        out->offset[i] = (float)(c->ycc_to_rgb_offset[i].num / (double)(1 << 28));
        /* black: the code whose value h / 2^bits is the offset (T' = 0); the nearest one where
         * the offset is not a whole code */
        out->black[i] = (int)((((int64_t)c->ycc_to_rgb_offset[i].num << 12) + (1 << 27)) >> 28);
        if (out->black[i] > 4095)
            WHY("an offset of the RPU is beyond the codes of the signal");
    }
    /* What Kodi draws over the video is blended in PQ BT.2020 RGB, whose LMS for the display is
     * that of the converted transport's header (RGBtoLMS of BT.2020). The header of this transport
     * tells the display LMS = rgb_to_lms T, T = PQ EOTF(T'), T' = ycc_to_rgb (YCC - offset): the
     * linear BT.2020 RGB of the same LMS is RGBtoLMS_2020^-1 rgb_to_lms T (lms_forward), and back
     * T = rgb_to_lms^-1 RGBtoLMS_2020 RGB (lms_inverse). Where rgb_to_lms is that of BT.2020
     * (profiles 7 and 8), T is RGB and T' is R'G'B': both ways are affine in R'G'B'. */
    static const int lms2020[9] = {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962};
    double l2020[9], l2020inv[9], lmsinv[9], forward[9], inverse[9];
    for (int i = 0; i < 9; ++i)
        l2020[i] = lms2020[i] / 16384.0;
    if (!invert3(lms, lmsinv) || !invert3(l2020, l2020inv))
        WHY("the RGBtoLMS matrix of the RPU cannot be inverted");
    out->affine = 1;
    for (int i = 0; i < 9; ++i)
        out->affine &= c->rgb_to_lms_matrix[i].num == lms2020[i];
    multiply3(l2020inv, lms, forward);
    multiply3(lmsinv, l2020, inverse);
    for (int i = 0; i < 9; ++i) {
        out->ycc_forward[i] = (float)yccm[i];
        out->ycc_inverse[i] = (float)yccinv[i];
        out->lms_forward[i] = (float)forward[i];
        out->lms_inverse[i] = (float)inverse[i];
    }
    if (!isfinite(shift_x) || !isfinite(shift_y) || fabsf(shift_x) > 1.0f || fabsf(shift_y) > 1.0f)
        WHY("the chroma location is not one of 4:2:0");
    for (int parity = 0; parity < 2; ++parity)
        place(parity, shift_y, out->vweights[parity], &out->vfirst[parity], &out->vtaps[parity]);
    place(0, shift_x, out->hweights, &out->hfirst, &out->htaps);
    if (out->htaps == 1 && out->hfirst == 0)
        out->htaps = 0; /* on the even luma column already */
    /* the sums of the shaders stay within 31 bits: of the horizontal pass over codes, and of the
     * vertical one over codes or over the values of the horizontal one (4 fractional bits) */
    double hsum = 0.0, vsum = 0.0;
    for (int i = 0; i < out->htaps; ++i)
        hsum += abs(out->hweights[i]);
    for (int parity = 0; parity < 2; ++parity) {
        double s = 0.0;
        for (int i = 0; i < out->vtaps[parity]; ++i)
            s += abs(out->vweights[parity][i]);
        vsum = fmax(vsum, s);
    }
    const double read = out->htaps ? 4095.0 * hsum / (1 << (DVBRIDGE_SOURCE_WEIGHT_BITS -
                                                           DVBRIDGE_SOURCE_FRAC_BITS)) + 1.0
                                   : 4095.0;
    if (4095.0 * hsum >= 2147483647.0 || vsum * read >= 2147483647.0)
        WHY("the filter of the chroma would overflow");
    /* Hades: ... and those of pass 2 in floats, of the two parts of each weight, within 24 (ROWS) */
    for (int parity = 0; parity < 2; ++parity) {
        double high = 1 << (DVBRIDGE_SOURCE_WEIGHT_BITS + DVBRIDGE_SOURCE_FRAC_BITS - 7), low = 0.0;
        for (int i = 0; i < out->vtaps[parity]; ++i) {
            low += weight_low(out->vweights[parity][i]) * read;
            high += abs(weight_high(out->vweights[parity][i])) * read;
        }
        if (low >= 16777216.0 || high + low / 64.0 >= 16777216.0)
            WHY("the filter of the chroma would overflow");
    }
    out->bits = 12;
    out->code_max = 4095;
    out->shift_x = shift_x;
    out->shift_y = shift_y;
    return true;
}

/* --- the packer ---
 *  1. (chroma that is not on the even luma column only) the chroma moved onto it, horizontally;
 *  2. the chroma of every row of 4:2:2, from the rows of 4:2:0: in a texture of 16-bit integers
 *     with a texel for each row of 4:2:0, which holds the chroma of the two rows of 4:2:2 at it
 *     (the even one in rg, the odd one in ba), each with its own filter (one sample, or 12)
 *     (dvbridge_source_rows()). Hades: it was a texel for each row of 4:2:2, the even rows in its
 *     first half and the odd ones in its second, drawn in two draws: the two filters of a pair of
 *     rows read the same rows of 4:2:0 but one, and each read them on its own (24 fetches for the
 *     two rows with HEVC's chroma location, 13 for UHD Blu-ray's); now a fragment reads each row
 *     once (13, and 12) and makes both rows, with the same integer sums;
 *  3. where Kodi draws over the video, the picture it draws over (dvbridge_source_picture());
 *  4. the transport: per pixel its luma, the chroma of its pair, the metadata bit
 *     (dvbridge_source_pack()).
 * The planes hold h / 2^bits, and passes 1, 2 and the pixels of 4 that nothing was drawn over are
 * integer arithmetic: they get the same bytes on any GPU.
 * Hades: where what is drawn over the picture is known before it is drawn (Kodi's GUI, composited
 * from a texture: dvbridge_source_drawn()), the tiles of the raster (DRAWN_TILE x DRAWN_TILE
 * pixels) that it may reach are found first (passes 6 and 7), and passes 3 and 4 read and write the
 * picture that Kodi draws over in those tiles only: everywhere else nothing is drawn over the
 * picture, and pass 4 takes the codes of the transport there, as it did where it read an alpha of
 * 2. What else is drawn over it (PQ subtitles, a capture) asks for the rest of that picture first
 * (dvbridge_source_complete()).
 * Hades: where decoding is not affine (IPT-PQ-c2, profile 5), converting a pixel drawn over back to
 * codes takes three PQ round trips (the picture under it, its inverse, and the blended colour's),
 * and pass 4 converted each pixel twice: for its own luma, and for the chroma of its pair, which the
 * odd pixel takes from the even one. Under a GUI that spans most of the raster (the background of
 * the player information) the packing took about 60 ms on an integrated Radeon (through D3D12),
 * five times what it takes for the affine profiles. There pass 8 converts them first, a fragment
 * for each pair, with the code of pass 4 (DRAWN_OVER) in the calls that pass 4 made but the odd
 * pixel's second one, and pass 4 takes their codes.
 * Hades: and where the frames with GUI elements of such a picture are measured not to keep up
 * (dvbridge_source_gui_level()), pass 3 can write with the picture what those calls take of the
 * picture under each pixel (level 1, PICTURE_CORR: the correction of the first form, and whether it
 * holds), once for each pixel where each call made it again: the calls of pass 8 (PAIRS_CORR) make
 * one PQ round trip each, not three, with the same codes; and, at level 2, without that correction
 * (PICTURE_FLAG, PAIRS_SIMPLE: a code apart in values close to a half). Level 0, the default, is
 * pass 8 as it was. */
#define DRAWN_TILE 16
#define DRAWN_COLUMNS ((3840 + DRAWN_TILE - 1) / DRAWN_TILE)
#define DRAWN_ROWS ((2160 + DRAWN_TILE - 1) / DRAWN_TILE)
#define DRAWN_STRING2(x) #x
#define DRAWN_STRING(x) DRAWN_STRING2(x)
/* the GUI texels beyond those that a sample of the composite reads (its bilinear footprint), on
 * every side, that a tile takes as reachable: for the precision of the interpolated coordinates of
 * a shader that may run at medium precision (half a step of a 16-bit float at 1 is 0.94 texels of a
 * 3840 texel wide GUI) */
#define DRAWN_MARGIN 4

static const char VERTEX[] =
    "#version 300 es\n"
    "void main()\n"
    "{\n"
    "    vec2 position = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* 1. The chroma moved onto the even luma column (horizontally centred chroma): integer weights over
 * 2^14, the result kept with DVBRIDGE_SOURCE_FRAC_BITS fractional bits (exact in a float). */
_Static_assert(DVBRIDGE_SOURCE_FRAC_BITS == 2 && DVBRIDGE_SOURCE_WEIGHT_BITS == 14,
               "the shader of the horizontal pass shifts by 12");
static const char RESITE[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D chroma_plane;\n"
    "uniform float code_scale;\n"
    "uniform int taps, first, last_col;\n"
    "uniform int weights[12];\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    ivec2 acc = ivec2(0);\n"
    "    for (int i = 0; i < taps; i++) {\n"
    "        int col = clamp(p.x + first + i, 0, last_col);\n"
    "        vec2 v = texelFetch(chroma_plane, ivec2(col, p.y), 0).rg;\n"
    "        acc += weights[i] * ivec2(floor(v * code_scale + 0.5));\n"
    "    }\n"
    "    acc = (acc + (1 << 11)) >> 12;\n" /* 14 - DVBRIDGE_SOURCE_FRAC_BITS */
    "    color = vec4(vec2(acc), 0.0, 1.0);\n"
    "}\n";

/* 2. The rows of 4:2:2 at a row of 4:2:0: fragment row i of the draw is rows 2 i (rg) and 2 i + 1
 * (ba) of the picture. Each is the filter of its parity over rows i + first ... of 4:2:0; the rows
 * that the two read, i + lo ... i + lo + span - 1 (13 at most, ROWS_SPAN), are fetched once, and go
 * into both sums as they come, each with its weight in either (0: not of that one's filter). Only the
 * columns and rows that the transport reads (the active picture) are computed; the others are 0.
 * Hades: the sums are of whole numbers in floats, exact: a weight w (of 14 fractional bits) is 64 h + l, l from 0
 * to 63, and the codes c (of 12 bits, or 2 more of the horizontal pass, which may go past the ends of the range) are
 * added up apart by both, each sum below 2^24 (dvbridge_source_setup() takes no other filter);
 * floor((sum w c + 2^(s - 1)) / 2^s) = floor((sum h c + floor(sum l c / 64) + 2^(s - 7)) / 2^(s - 6)).
 * Two multiply-adds of floats for one of 32-bit integers, which GPUs make at a quarter of the speed or, on Intel, in
 * two parts. With DVBRIDGE_SOURCE_INNER: for the fragments whose rows are all read, from rows of the plane and none
 * beyond its edges, the most of them; the same bytes, with nothing of that asked for each. */
#define ROWS_SPAN 13
#define ROWS_AT(K)                                                                                \
    "    c = floor(texelFetch(chroma_plane, ivec2(q.x, ROW(top + " #K ")), 0).rg * chroma_read + 0.5);\n" \
    "    h += weights[" #K "].xxyy * c.xyxy;\n"                                                  \
    "    l += weights[" #K "].zzww * c.xyxy;\n"
static const char ROWS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D chroma_plane;\n"
    "uniform float chroma_read;\n" /* the factor from a chroma value to an integer */
    "uniform vec2 scale;\n" /* 2^(s - 7) and 2^-(s - 6), s: 14 + the fractional bits of the chroma read */
    "uniform int lo;\n"
    "uniform float code_top;\n"
    "uniform vec4 weights[" DRAWN_STRING(ROWS_SPAN) "];\n" /* of row i + lo + k: h in rows 2 i and 2 i + 1, l in them */
    "out uvec4 color;\n"
    "#ifdef DVBRIDGE_SOURCE_INNER\n"
    "#define ROW(r) (r)\n"
    "#else\n"
    "uniform int last_row;\n"
    "uniform ivec4 needed;\n" /* columns x0..x1 and rows y0..y1 (of the picture) read */
    "#define ROW(r) clamp(r, 0, last_row)\n"
    "#endif\n"
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_FragCoord.xy);\n"
    "#ifndef DVBRIDGE_SOURCE_INNER\n"
    "    bool column = q.x >= needed.x && q.x < needed.y;\n"
    "    bool even = column && 2 * q.y >= needed.z && 2 * q.y < needed.w;\n"
    "    bool odd = column && 2 * q.y + 1 >= needed.z && 2 * q.y + 1 < needed.w;\n"
    "    if (!even && !odd) {\n"
    "        color = uvec4(0u);\n"
    "        return;\n"
    "    }\n"
    "#endif\n"
    "    int top = q.y + lo;\n"
    "    vec4 h = vec4(scale.x), l = vec4(0.0);\n"
    "    vec2 c;\n"
    ROWS_AT(0) ROWS_AT(1) ROWS_AT(2) ROWS_AT(3) ROWS_AT(4) ROWS_AT(5) ROWS_AT(6)
    ROWS_AT(7) ROWS_AT(8) ROWS_AT(9) ROWS_AT(10) ROWS_AT(11) ROWS_AT(12)
    "    color = uvec4(clamp(floor((h + floor(l * (1.0 / 64.0))) * scale.y), 0.0, code_top));\n"
    "#ifndef DVBRIDGE_SOURCE_INNER\n"
    "    color = uvec4(even ? color.xy : uvec2(0u), odd ? color.zw : uvec2(0u));\n"
    "#endif\n"
    "}\n";

/* 2c. Hades: pass 2 as a compute shader (dvbridge_source_compute_rows()), with the technique of the
 * pack of YBLOD's Vulkan engine (yblod-engine-vk 2e7f9bbc85, "the CB1 contract pack from a shared
 * chroma tile"): a workgroup of 32 x 4 invocations makes 32 columns by 8 fragment rows of pass 2,
 * two each (4 apart), from a tile of the rows of 4:2:0 that those read (8 + span - 1 of them, 20 at
 * most) fetched into shared memory once. Pass 2 fetches span rows (12 or 13) for every fragment, each
 * row once for every fragment that reads it; here a texel of the rows takes (8 + span - 1) / 8 = 2.4
 * or 2.5 fetches. Each code is the fragment's: floor(c * chroma_read + 0.5) of the same texel, which
 * is exact (a code times a power of 2, plus a half); and the same integer sums of the same codes:
 * the same bytes as pass 2, every texel of the rows (those outside the columns and rows that the
 * transport reads 0, as in pass 2). A workgroup that makes none of the texels that the transport
 * reads (the rows of the bars) loads nothing, as YBLOD's pack leaves out its workgroups in the bars:
 * pass 2 fetches nothing there either. */
#define ROWS_GROUP_W 32
#define ROWS_GROUP_H 8
#define ROWS_TILE ((ROWS_GROUP_H + ROWS_SPAN - 1) * ROWS_GROUP_W)
_Static_assert(ROWS_GROUP_W == 32 && ROWS_GROUP_H == 8 && ROWS_TILE == 640,
               "the compute form of pass 2 is written for workgroups of 32 x 4, 2 rows each");
static const char ROWS_COMPUTE[] =
    "#version 310 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "layout(local_size_x = 32, local_size_y = 4) in;\n"
    "uniform highp sampler2D chroma_plane;\n"
    "layout(rgba16ui, binding = 0) writeonly uniform highp uimage2D rows_out;\n"
    "uniform float chroma_read;\n" /* as in pass 2 */
    "uniform int chroma_shift;\n"
    "uniform int lo, span;\n"
    "uniform int taps0, first0, taps1, first1, last_row, code_max;\n"
    "uniform int weights0[12], weights1[12];\n"
    "uniform ivec4 needed;\n"
    "uniform ivec2 size;\n" /* of the rows: the columns of the chroma plane, the fragment rows of pass 2 */
    "shared ivec2 tile[640];\n" /* rows g.y + lo ... g.y + lo + 8 + span - 2 of 4:2:0, 32 columns */
    "void main()\n"
    "{\n"
    "    ivec2 g = ivec2(gl_WorkGroupID.xy) * ivec2(32, 8);\n"
    "    bool used = g.x < needed.y && g.x + 32 > needed.x && 2 * g.y < needed.w &&\n"
    "                2 * (g.y + 8) > needed.z;\n" /* (the same for the whole workgroup) */
    "    int count = used ? (8 + span - 1) * 32 : 0;\n"
    "    for (int e = int(gl_LocalInvocationIndex); e < count; e += 128) {\n"
    "        int tr = e / 32, tc = e - tr * 32;\n"
    "        int col = min(g.x + tc, size.x - 1);\n" /* (a column beyond the plane is never read) */
    "        int row = clamp(g.y + lo + tr, 0, last_row);\n"
    "        vec2 c = texelFetch(chroma_plane, ivec2(col, row), 0).rg;\n"
    "        tile[e] = ivec2(floor(c * chroma_read + 0.5));\n"
    "    }\n"
    /* (the tile's writes made visible to the workgroup, then every invocation waits: the
     * portable form) */
    "    memoryBarrierShared();\n"
    "    barrier();\n"
    "    int lx = int(gl_LocalInvocationID.x);\n"
    "    for (int h = 0; h < 2; h++) {\n"
    "        int ly = int(gl_LocalInvocationID.y) + 4 * h;\n"
    "        ivec2 q = g + ivec2(lx, ly);\n"
    "        if (q.x >= size.x || q.y >= size.y)\n"
    "            continue;\n"
    "        bool column = q.x >= needed.x && q.x < needed.y;\n"
    "        bool even = column && 2 * q.y >= needed.z && 2 * q.y < needed.w;\n"
    "        bool odd = column && 2 * q.y + 1 >= needed.z && 2 * q.y + 1 < needed.w;\n"
    "        uvec4 color = uvec4(0u);\n"
    "        if (even || odd) {\n"
    /* row q.y + lo + k of 4:2:0 (clamped) is tile row ly + k: the tile's rows start at g.y + lo */
    "            ivec2 a0 = ivec2(0), a1 = ivec2(0);\n"
    "            for (int k = 0; k < taps0; k++)\n"
    "                a0 += weights0[k] * tile[(ly + first0 - lo + k) * 32 + lx];\n"
    "            for (int k = 0; k < taps1; k++)\n"
    "                a1 += weights1[k] * tile[(ly + first1 - lo + k) * 32 + lx];\n"
    "            a0 = (a0 + (1 << (chroma_shift - 1))) >> chroma_shift;\n"
    "            a1 = (a1 + (1 << (chroma_shift - 1))) >> chroma_shift;\n"
    "            uvec2 c0 = even ? uvec2(clamp(a0, ivec2(0), ivec2(code_max))) : uvec2(0u);\n"
    "            uvec2 c1 = odd ? uvec2(clamp(a1, ivec2(0), ivec2(code_max))) : uvec2(0u);\n"
    "            color = uvec4(c0, c1);\n"
    "        }\n"
    "        imageStore(rows_out, q, color);\n"
    "    }\n"
    "}\n";

/* Hades: the passes of a picture that is scaled (dvbridge_source_scale()), in place of 1 and 2. The
 * weights of each output position (dvbridge_source_axis()) are four texels of an integer texture:
 * first, taps, w0, w1 / w2 .. w5 / w6 .. w9 / w10, w11. */
#define SCALE_ENTRY                                                                               \
    "void entry(highp isampler2D t, int o, out int first, out int taps, out int w[12])\n"        \
    "{\n"                                                                                         \
    "    ivec4 a = texelFetch(t, ivec2(0, o), 0), b = texelFetch(t, ivec2(1, o), 0);\n"          \
    "    ivec4 c = texelFetch(t, ivec2(2, o), 0), d = texelFetch(t, ivec2(3, o), 0);\n"          \
    "    first = a.x; taps = a.y;\n"                                                             \
    "    w[0] = a.z; w[1] = a.w; w[2] = b.x; w[3] = b.y; w[4] = b.z; w[5] = b.w;\n"               \
    "    w[6] = c.x; w[7] = c.y; w[8] = c.z; w[9] = c.w; w[10] = d.x; w[11] = d.y;\n"             \
    "}\n"

/* 1s. The columns of the raster from a composed plane (luma, or the two of the chroma): the codes
 * (plane * 2^bits) by the weights of the output column, kept with 2 fractional bits (an integer in a
 * float: exact). Fragment (x, y): column x of the output, row y of the plane. */
static const char SCALE_COLUMNS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D plane;\n"
    "uniform highp isampler2D table;\n"
    "uniform float code_scale;\n"
    "uniform int last_col;\n"
    /* Hades: guard 1, a luma that the upscaler's shaders drew (dvbridge_source_scale_from()): each value
     * within [0, code_top] codes, and one that is not a number 0 (the comparisons are false for it) */
    "uniform int guard;\n"
    "uniform float code_top;\n"
    "out vec4 color;\n"
    SCALE_ENTRY
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    int first, taps, w[12];\n"
    "    entry(table, p.x, first, taps, w);\n"
    "    ivec2 acc = ivec2(0);\n"
    "    for (int i = 0; i < taps; i++) {\n"
    "        vec2 v = texelFetch(plane, ivec2(clamp(first + i, 0, last_col), p.y), 0).rg;\n"
    "        if (guard != 0) {\n"
    "            float c = v.x * code_scale;\n"
    "            v = vec2(c > 0.0 ? min(c, code_top) : 0.0, 0.0) / code_scale;\n"
    "        }\n"
    "        acc += w[i] * ivec2(floor(v * code_scale + 0.5));\n"
    "    }\n"
    "    acc = (acc + (1 << 11)) >> 12;\n" /* 14 - DVBRIDGE_SOURCE_FRAC_BITS */
    "    color = vec4(vec2(acc), 0.0, 1.0);\n"
    "}\n";

/* 2s. The rows of the luma: from those columns, by the weights of the output row, rounded to a code
 * (the 14 bits of the weights and the 2 fractional ones), within [0, code_max], as the composed luma
 * holds it (code / 2^bits). */
static const char SCALE_LUMA_ROWS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D columns;\n"
    "uniform highp isampler2D table;\n"
    "uniform float code_scale;\n"
    "uniform int last_row, code_max;\n"
    "out vec4 color;\n"
    SCALE_ENTRY
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    int first, taps, w[12];\n"
    "    entry(table, p.y, first, taps, w);\n"
    "    int acc = 0;\n"
    "    for (int i = 0; i < taps; i++)\n"
    "        acc += w[i] * int(texelFetch(columns, ivec2(p.x, clamp(first + i, 0, last_row)), 0).r);\n"
    "    int code = clamp((acc + (1 << 15)) >> 16, 0, code_max);\n"
    "    color = vec4(float(code) / code_scale, 0.0, 0.0, 1.0);\n"
    "}\n";

/* 3s. The rows of 4:2:2 chroma, as pass 2 lays them out (fragment row i: rows 2 i in rg and
 * 2 i + 1 in ba), each by the weights of its own row from the chroma columns of 1s. */
static const char SCALE_CHROMA_ROWS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D columns;\n"
    "uniform highp isampler2D table;\n"
    "uniform int last_row, code_max, rows;\n"
    "out uvec4 color;\n"
    SCALE_ENTRY
    "uvec2 row_at(int x, int r)\n"
    "{\n"
    "    int first, taps, w[12];\n"
    "    entry(table, r, first, taps, w);\n"
    "    ivec2 acc = ivec2(0);\n"
    "    for (int i = 0; i < taps; i++)\n"
    "        acc += w[i] * ivec2(texelFetch(columns, ivec2(x, clamp(first + i, 0, last_row)), 0).rg);\n"
    "    return uvec2(clamp((acc + (1 << 15)) >> 16, ivec2(0), ivec2(code_max)));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_FragCoord.xy);\n"
    "    uvec2 c0 = row_at(q.x, 2 * q.y);\n"
    "    uvec2 c1 = 2 * q.y + 1 < rows ? row_at(q.x, 2 * q.y + 1) : uvec2(0u);\n"
    "    color = uvec4(c0, c1);\n"
    "}\n";

/* Hades: 1s, 3s and the packing of the luma's rows (4) for a picture made larger, where no position of an axis reads
 * more than SCALE_FEW samples: the same integer sums from fewer fetches. The columns are kept in integers of 16 bits,
 * four rows of the luma to a texel (two of the chroma, Cb and Cr of each), so that the six rows that a pixel reads
 * are three texels in place of six; the two rows of chroma that a texel of 3s holds read theirs once for both. The
 * tables (few_tables()) hold weights for the samples as the texels hold them, two of 16 bits to an integer where they
 * are nine or sixteen, 0 for those that a position does not read; and what a position reads beyond the edge of the
 * picture, which is the sample at the edge, is in the weight of that one, so that nothing is clamped here. */
#define SCALE_FEW 6
#define FEW_HEAD                                                                                  \
    "#version 300 es\n"                                                                           \
    "precision highp float;\n"                                                                    \
    "precision highp int;\n"
#define FEW_HALVES                                                                                \
    "int lo(int v) { return (v << 16) >> 16; }\n"                                                 \
    "int hi(int v) { return v >> 16; }\n"
/* a table of columns: first, w0, w1, w2 / w3, w4, w5, 0 */
#define FEW_COLUMNS(CODES)                                                                        \
    FEW_HEAD                                                                                      \
    "uniform highp sampler2D plane;\n"                                                            \
    "uniform highp isampler2D table;\n"                                                           \
    "uniform float code_scale;\n"                                                                 \
    "uniform int last_line;\n"                                                                    \
    CODES                                                                                         \
    "out ivec4 color;\n"                                                                          \
    "void main()\n"                                                                               \
    "{\n"                                                                                         \
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"                                                     \
    "    ivec4 a = texelFetch(table, ivec2(0, p.x), 0), b = texelFetch(table, ivec2(1, p.x), 0);\n" \
    "    ivec4 acc = a.y * codes(a.x, p.y) + a.z * codes(a.x + 1, p.y) +\n"                       \
    "                a.w * codes(a.x + 2, p.y) + b.x * codes(a.x + 3, p.y) +\n"                   \
    "                b.y * codes(a.x + 4, p.y) + b.z * codes(a.x + 5, p.y);\n"                    \
    "    color = (acc + (1 << 11)) >> 12;\n" /* 14 - DVBRIDGE_SOURCE_FRAC_BITS */                 \
    "}\n"
static const char FEW_LUMA_COLUMNS[] = FEW_COLUMNS(
    "uniform int guard;\n" /* as in 1s */
    "uniform float code_top;\n"
    "ivec4 codes(int x, int y)\n"
    "{\n"
    "    ivec4 r = min(4 * y + ivec4(0, 1, 2, 3), last_line);\n"
    "    vec4 c = code_scale * vec4(texelFetch(plane, ivec2(x, r.x), 0).r, texelFetch(plane, ivec2(x, r.y), 0).r,\n"
    "                               texelFetch(plane, ivec2(x, r.z), 0).r, texelFetch(plane, ivec2(x, r.w), 0).r);\n"
    "    if (guard != 0)\n"
    "        c = mix(vec4(0.0), min(c, code_top), greaterThan(c, vec4(0.0)));\n"
    "    return ivec4(floor(c + 0.5));\n"
    "}\n");
static const char FEW_CHROMA_COLUMNS[] = FEW_COLUMNS(
    "ivec4 codes(int x, int y)\n"
    "{\n"
    "    vec4 c = vec4(texelFetch(plane, ivec2(x, 2 * y), 0).rg,\n"
    "                  texelFetch(plane, ivec2(x, min(2 * y + 1, last_line)), 0).rg);\n"
    "    return ivec4(floor(c * code_scale + 0.5));\n"
    "}\n");
/* a table of chroma rows, for the rows 2 i and 2 i + 1: the first texel of the columns / the weights of the first of
 * those rows for the eight rows from it, two to an integer / those of the second */
static const char FEW_CHROMA_ROWS[] =
    FEW_HEAD
    "uniform highp isampler2D columns;\n"
    "uniform highp isampler2D table;\n"
    "uniform int last_texel, code_max;\n"
    "out uvec4 color;\n"
    FEW_HALVES
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_FragCoord.xy);\n"
    "    int r = texelFetch(table, ivec2(0, q.y), 0).x;\n"
    "    ivec4 a = texelFetch(table, ivec2(1, q.y), 0), b = texelFetch(table, ivec2(2, q.y), 0);\n"
    "    ivec4 s = texelFetch(columns, ivec2(q.x, r), 0), t = texelFetch(columns, ivec2(q.x, r + 1), 0);\n"
    "    ivec4 u = texelFetch(columns, ivec2(q.x, r + 2), 0);\n"
    "    ivec4 v = texelFetch(columns, ivec2(q.x, min(r + 3, last_texel)), 0);\n"
    "    ivec4 acc = ivec4(lo(a.x) * s.xy + hi(a.x) * s.zw + lo(a.y) * t.xy + hi(a.y) * t.zw +\n"
    "                      lo(a.z) * u.xy + hi(a.z) * u.zw + lo(a.w) * v.xy + hi(a.w) * v.zw,\n"
    "                      lo(b.x) * s.xy + hi(b.x) * s.zw + lo(b.y) * t.xy + hi(b.y) * t.zw +\n"
    "                      lo(b.z) * u.xy + hi(b.z) * u.zw + lo(b.w) * v.xy + hi(b.w) * v.zw);\n"
    "    color = uvec4(clamp((acc + (1 << 15)) >> 16, 0, code_max));\n"
    "}\n";

/* Hades: where a pixel is, for passes 3 and 4 in all their forms, and the chroma of its pair (without quad
 * operations) */
#define PLACE PLACE_FROM("sampler2D")
#define PLACE_FROM(SAMPLER)                                                                       \
    "precision highp float;\n"                                                                    \
    "precision highp int;\n"                                                                      \
    "uniform highp " SAMPLER " luma_plane;\n"                                                     \
    "uniform highp usampler2D chroma_rows;\n" /* pass 2: rows 2 i (rg) and 2 i + 1 (ba) at row i */ \
    "uniform ivec4 picture_rect;\n" /* x, y, width, height on the raster */                       \
    "uniform ivec4 active_rect;\n"  /* x0, y0, x1, y1 of the active picture, within picture_rect (active_rect()) */ \
    "uniform ivec3 black;\n"                                                                      \
    "bool inside(int x, int y)\n"                                                                 \
    "{\n"                                                                                         \
    "    return x >= active_rect.x && x < active_rect.z && y >= active_rect.y && y < active_rect.w;\n" \
    "}\n"
#define PAIR_CHROMA                                                                               \
    /* the chroma of the pair whose even pixel is ex */                                           \
    "uvec2 pair_chroma(int ex, int y)\n"                                                          \
    "{\n"                                                                                         \
    "    if (!inside(ex, y))\n"                                                                   \
    "        return uvec2(black.yz);\n"                                                           \
    "    int r = y - picture_rect.y;\n"                                                           \
    "    uvec4 t = texelFetch(chroma_rows, ivec2((ex - picture_rect.x) >> 1, r >> 1), 0);\n"      \
    "    return (r & 1) != 0 ? t.ba : t.rg;\n"                                                    \
    "}\n"

/* What passes 3 and 4 share, the same code in both: the codes of the transport at a pixel and the
 * chain of the DM header from them to PQ BT.2020 RGB. Pass 4 recomputes the picture of pass 3 where
 * something was drawn over it, so they must compute it alike. */
#define COMMON                                                                                    \
    PLACE                                                                                         \
    "uniform float code_scale;\n" /* 2^bits */                                                    \
    "uniform mat3 ycc_forward, lms_forward;\n"                                                    \
    "uniform vec3 ycc_offset;\n"                                                                  \
    "uniform int affine;\n"                                                                       \
    "const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;\n"                          \
    "const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;\n" \
    /* (Hades: in the programs with quad operations (DVBRIDGE_SOURCE_QUAD) the reads below are made    \
     * without a branch, the value outside the picture chosen after the fetch (of a clamped texel): no   \
     * invocation of a quad takes another way than the others before the quad's values are swapped     \
     * (PAIR_CODES); the same values) */                                                            \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                                \
    "uint luma_code(ivec2 p)\n"                                                                   \
    "{\n"                                                                                         \
    "    ivec2 q = clamp(p - picture_rect.xy, ivec2(0), textureSize(luma_plane, 0) - 1);\n"        \
    "    uint v = uint(floor(texelFetch(luma_plane, q, 0).r * code_scale + 0.5));\n"              \
    "    return inside(p.x, p.y) ? v : uint(black.x);\n"                                          \
    "}\n"                                                                                         \
    "uvec2 pair_chroma(int ex, int y)\n"                                                          \
    "{\n"                                                                                         \
    "    int r = y - picture_rect.y;\n"                                                           \
    "    ivec2 q = clamp(ivec2((ex - picture_rect.x) >> 1, r >> 1), ivec2(0),\n"                  \
    "                    textureSize(chroma_rows, 0) - 1);\n"                                    \
    "    uvec4 t = texelFetch(chroma_rows, q, 0);\n"                                              \
    "    uvec2 c = (r & 1) != 0 ? t.ba : t.rg;\n"                                                 \
    "    return inside(ex, y) ? c : uvec2(black.yz);\n"                                           \
    "}\n"                                                                                         \
    "vec3 codes_at(ivec2 p)\n"                                                                    \
    "{\n"                                                                                         \
    "    int ex = p.x & ~1;\n"                                                                    \
    "    vec2 c = vec2(pair_chroma(ex, p.y));\n"                                                  \
    "    vec2 next = vec2(pair_chroma(ex + 2, p.y));\n"                                           \
    "    c = (p.x & 1) != 0 && inside(ex + 2, p.y) ? (c + next) * 0.5 : c;\n"                     \
    "    return vec3(float(luma_code(p)), c);\n"                                                  \
    "}\n"                                                                                         \
    "#else\n"                                                                                     \
    "uint luma_code(ivec2 p)\n"                                                                   \
    "{\n"                                                                                         \
    "    return inside(p.x, p.y) ? uint(floor(texelFetch(luma_plane, p - picture_rect.xy, 0).r *\n" \
    "                                         code_scale + 0.5)) : uint(black.x);\n"             \
    "}\n"                                                                                         \
    PAIR_CHROMA                                                                                   \
    /* the codes of a pixel: its luma, the chroma of its pair, at an odd pixel halfway to the next \
     * pair's (the chroma of 4:2:2 is on the even pixels) */                                      \
    "vec3 codes_at(ivec2 p)\n"                                                                    \
    "{\n"                                                                                         \
    "    int ex = p.x & ~1;\n"                                                                    \
    "    vec2 c = vec2(pair_chroma(ex, p.y));\n"                                                  \
    "    if ((p.x & 1) != 0 && inside(ex + 2, p.y))\n"                                            \
    "        c = (c + vec2(pair_chroma(ex + 2, p.y))) * 0.5;\n"                                   \
    "    return vec3(float(luma_code(p)), c);\n"                                                  \
    "}\n"                                                                                         \
    "#endif\n"                                                                                    \
    /* the PQ EOTF and OETF, odd functions, so that negative components (a colour out of the gamut \
     * of BT.2020) go there and back; the divisor kept positive where the signal is beyond 1.99 */ \
    "vec3 pq_eotf(vec3 v)\n"                                                                      \
    "{\n"                                                                                         \
    "    vec3 e = pow(abs(v), vec3(1.0 / m2));\n"                                                 \
    "    return sign(v) * pow(max(e - vec3(c1), 0.0) / max(vec3(c2) - vec3(c3) * e, vec3(1e-6)),\n" \
    "                         vec3(1.0 / m1));\n"                                                 \
    "}\n"                                                                                         \
    "vec3 pq_oetf(vec3 l)\n"                                                                      \
    "{\n"                                                                                         \
    "    vec3 t = pow(abs(l), vec3(m1));\n"                                                       \
    "    return sign(l) * pow((vec3(c1) + vec3(c2) * t) / (vec3(1.0) + vec3(c3) * t), vec3(m2));\n" \
    "}\n"                                                                                         \
    /* codes -> T' -> (not affine: T = PQ EOTF of T' within [0, 1], the domain of the EOTF, then   \
     * the linear BT.2020 RGB of the same LMS) -> PQ BT.2020 RGB, not clamped */                  \
    "vec3 decode(vec3 codes)\n"                                                                   \
    "{\n"                                                                                         \
    "    vec3 tp = ycc_forward * (codes / code_scale - ycc_offset);\n"                            \
    "    if (affine == 0)\n"                                                                      \
    "        tp = pq_oetf(lms_forward * pq_eotf(clamp(tp, 0.0, 1.0)));\n"                         \
    "    return tp;\n"                                                                            \
    "}\n"                                                                                         \
    /* the picture that Kodi draws over: the transport decoded, within [0, 1] as a picture        \
     * of Kodi's is (as the converted transport's is, which captures read the same way), 0        \
     * outside the active picture */                                                              \
    "vec3 picture_at(ivec2 p)\n"                                                                  \
    "{\n"                                                                                         \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                                \
    "    vec3 v = clamp(decode(codes_at(p)), 0.0, 1.0);\n"                                        \
    "    return inside(p.x, p.y) ? v : vec3(0.0);\n"                                              \
    "#else\n"                                                                                     \
    "    return inside(p.x, p.y) ? clamp(decode(codes_at(p)), 0.0, 1.0) : vec3(0.0);\n"           \
    "#endif\n"                                                                                    \
    "}\n"

/* Hades: the vertices of passes 3 and 4: the triangle over the whole raster, as for the other passes
 * (tiles_mode 0), or a quad for each tile of the raster (DRAWN_TILE x DRAWN_TILE pixels), whose flag
 * (pass 7: something may be drawn over it) the vertices read and hand on to its fragments: 1 the
 * tiles with the flag only, 2 those without it only, 3 all of them. A tile that is not drawn has its
 * vertices outside the clip volume: it has no fragments. The quads meet at the edges of the pixels,
 * so every pixel of a tile drawn is drawn once. tiles_flip: the rows of the framebuffer are those of
 * the raster the other way up (a window).
 * Hades: with the GUI cache (dvbridge_source_gui_cache()) the tiles hold, besides that flag (red),
 * whether the tile is copied from the cache this frame (green) and whether it is packed into it
 * (blue), and modes 4 to 9 draw: 4 the tiles with the flag but those copied; 5 those without the
 * flag and those copied (the rest of the picture); 6 every tile but those copied or packed into the
 * cache; 7 those packed into it; 8 those copied or packed into it; 9 those copied. */
static const char TILED_VERTEX[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D drawn_tiles;\n"
    "uniform int tiles_mode;\n"
    "uniform int tiles_flip;\n"
    "flat out int tile_drawn;\n"
    "const int corner_x[6] = int[6](0, 1, 0, 0, 1, 1);\n"
    "const int corner_y[6] = int[6](0, 0, 1, 1, 0, 1);\n"
    "void main()\n"
    "{\n"
    "    if (tiles_mode == 0) {\n"
    "        vec2 position = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "        gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);\n"
    "        tile_drawn = 1;\n"
    "        return;\n"
    "    }\n"
    "    int quad = gl_VertexID / 6, corner = gl_VertexID - quad * 6;\n"
    "    ivec2 t = ivec2(quad % " DRAWN_STRING(DRAWN_COLUMNS) ", quad / " DRAWN_STRING(DRAWN_COLUMNS) ");\n"
    "    tile_drawn = texelFetch(drawn_tiles, t, 0).r > 0.5 ? 1 : 0;\n"
    "    if (tiles_mode >= 4) {\n"
    "        vec4 f = texelFetch(drawn_tiles, t, 0);\n"
    "        bool use = f.g > 0.5, fill = f.b > 0.5;\n"
    "        bool keep = tiles_mode == 4 ? tile_drawn != 0 && !use :\n"
    "                    tiles_mode == 5 ? tile_drawn == 0 || use :\n"
    "                    tiles_mode == 6 ? !use && !fill :\n"
    "                    tiles_mode == 7 ? fill :\n"
    "                    tiles_mode == 8 ? use || fill : use;\n"
    "        if (!keep) {\n"
    "            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);\n"
    "            return;\n"
    "        }\n"
    "    } else if ((tiles_mode == 1 && tile_drawn == 0) || (tiles_mode == 2 && tile_drawn != 0)) {\n"
    "        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    ivec2 a = t * " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    ivec2 b = min(a + " DRAWN_STRING(DRAWN_TILE) ", ivec2(3840, 2160));\n"
    "    ivec2 q = ivec2(corner_x[corner] != 0 ? b.x : a.x, corner_y[corner] != 0 ? b.y : a.y);\n"
    "    float y = tiles_flip != 0 ? float(2160 - q.y) : float(q.y);\n"
    "    gl_Position = vec4(float(q.x) / 1920.0 - 1.0, y / 1080.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* 3. The picture that Kodi draws over (Hades: over the whole raster, or the tiles asked for). */
static const char PICTURE[] =
    "#version 300 es\n"
    COMMON
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    color = vec4(picture_at(ivec2(gl_FragCoord.xy)), 2.0);\n"
    "}\n";

/* A pixel drawn over converted back to codes. (Hades: the same code in passes 4 and 8; pass 8 makes
 * three of the four calls that pass 4 made for a pair, see above. DRAWN_OVER_CODE is the GLSL that
 * PACK has as it had it; DRAWN_OVER, that with its uniforms, for PACK_PAIRS and PAIRS.) */
#define DRAWN_OVER_UNIFORMS                                                                       \
    "uniform int code_max;\n"                                                                     \
    "uniform mat3 ycc_inverse, lms_inverse;\n"
#define DRAWN_OVER_CODE                                                                           \
    /* the inverse of decode(): PQ BT.2020 RGB -> codes, not rounded */                           \
    "vec3 to_source(vec3 rgb)\n"                                                                  \
    "{\n"                                                                                         \
    "    vec3 tp = rgb;\n"                                                                        \
    "    if (affine == 0)\n"                                                                      \
    "        tp = pq_oetf(lms_inverse * pq_eotf(rgb));\n"                                         \
    "    return (ycc_inverse * tp + ycc_offset) * code_scale;\n"                                  \
    "}\n"                                                                                         \
    /* the codes of a pixel that something was drawn over: d.a = 2 - a, a the opacity of all that \
     * was drawn over it, and d.rgb = a colour + (1 - a) picture (dvbridge_source.h) */           \
    "vec3 drawn_over(ivec2 p, vec4 d)\n"                                                          \
    "{\n"                                                                                         \
    "    float a = 2.0 - d.a;\n"                                                                  \
    /* (Hades: opaque, a = 1: both forms below add the picture under it times 1 - a = 0 to the     \
     * conversion of d.rgb (and divide d.rgb by 1): what they return, without reading the codes    \
     * under it and converting them; the same codes) */                                           \
    "#ifndef DVBRIDGE_SOURCE_QUAD\n"                                                               \
    "    if (a == 1.0)\n"                                                                          \
    "        return to_source(d.rgb);\n"                                                           \
    "#endif\n"                                                                                    \
    /* (Hades: the picture under the pixel, as picture_at() has it, from the decode() that the    \
     * test below takes, not from a second one: compilers need not merge the two, and the D3D12   \
     * one of an integrated Radeon made both, a tenth of the packing's time under a GUI over the  \
     * whole raster) */                                                                           \
    "    vec3 codes = codes_at(p);\n"                                                             \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                                \
    "    vec3 decoded = decode(codes);\n"                                                          \
    "    vec3 raw = inside(p.x, p.y) ? decoded : vec3(0.0);\n"                                     \
    "#else\n"                                                                                     \
    "    vec3 raw = inside(p.x, p.y) ? decode(codes) : vec3(0.0);\n"                              \
    "#endif\n"                                                                                    \
    "    vec3 under = clamp(raw, 0.0, 1.0);\n"                                                    \
    /* the first form where decoding is invertible: affine, whatever the picture clamps; else with \
     * T' within [0, 1] and the picture not clamped */                                            \
    "    bool exact = affine != 0;\n"                                                             \
    "    if (!exact) {\n"                                                                         \
    "        vec3 tp = ycc_forward * (codes / code_scale - ycc_offset);\n"                        \
    "        exact = all(greaterThanEqual(tp, vec3(0.0))) && all(lessThanEqual(tp, vec3(1.0))) &&\n" \
    "                raw == under;\n"                                                             \
    "    }\n"                                                                                     \
    "    if (exact)\n"                                                                            \
    "        return to_source(d.rgb) + (1.0 - a) * (codes - to_source(under));\n"                 \
    "    vec3 colour = (d.rgb - (1.0 - a) * under) / a;\n"                                        \
    "    return (1.0 - a) * codes + a * to_source(colour);\n"                                     \
    "}\n"                                                                                         \
    "uint code(float v)\n"                                                                        \
    "{\n"                                                                                         \
    "    return uint(clamp(int(floor(v + 0.5)), 0, code_max));\n"                                 \
    "}\n"
#define DRAWN_OVER DRAWN_OVER_UNIFORMS DRAWN_OVER_CODE

/* Hades: what pass 8 writes for a pixel that nothing was drawn over (the codes are below 4096) */
#define NOT_OVER "65535u"

/* What every form of pass 4 shares (ETSI GS CCM 001 V1.1.1, clause 6.4): the functions that put a bit of
 * the metadata packets, scrambled, into the least significant bit of the chroma code of its pixel and
 * write the 12-bit YCbCr 4:2:2 codes of a pixel as HDMI carries them in RGB888, before main(); they read
 * metadata_words and packet_count, which each program declares before them, */
#define CCM_HELPERS \
    /* Embedding of HDR DM metadata transmission packets in the least significant */ \
    /* bits of the 12-bit chroma samples (ETSI GS CCM 001 V1.1.1, clause 6.4), and */ \
    /* the bytes of a 12-bit YCbCr 4:2:2 pixel sent through an RGB888 framebuffer. */ \
    /* They read only the uniforms metadata_words[128] and packet_count, which the */ \
    /* including shader declares (as highp) before this text (Hades: and black_lift and */ \
    /* brighter, declared here, with COMMON's black). */ \
    /* All integer work is highp: a pixel index reaches 3840 * 2160 and a metadata */ \
    /* word has 32 bits, more than mediump guarantees. */ \
    /* Parity of v: 1 when an odd number of its bits are set (the XOR of all bits). */ \
    "highp uint ccm_parity(highp uint v)\n" \
    "{\n" \
    "    v ^= v >> 16u;\n" \
    "    v ^= v >> 8u;\n" \
    "    v ^= v >> 4u;\n" \
    "    v ^= v >> 2u;\n" \
    "    v ^= v >> 1u;\n" \
    "    return v & 1u;\n" \
    "}\n" \
    /* Bit b (0 .. 1023) of packet number packet (0-based), in transmission order. */ \
    /* Clause 6.4.1: the first byte goes first and each byte goes most significant */ \
    /* bit first, so bit b is bit[m] of byte[n] with b = n*8 + (7 - m). */ \
    "highp uint ccm_packet_bit(highp uint packet, highp uint b)\n" \
    "{\n" \
    "    highp uint n = b / 8u;\n" /* byte of the packet, 0 .. 127 */ \
    "    highp uint m = 7u - (b % 8u);\n" /* bit of that byte, 7 = most significant */ \
    /* Packet P is words P*32 .. P*32+31; byte n is in word n/4, and the first */ \
    /* byte of a word is in its bits 31..24, the next in 23..16, and so on. */ \
    "    highp uint w = packet * 32u + n / 4u;\n" \
    "    highp uint word = metadata_words[int(w / 4u)][int(w % 4u)];\n" \
    "    highp uint byte_shift = 24u - 8u * (n % 4u);\n" \
    "    return (word >> (byte_shift + m)) & 1u;\n" \
    "}\n" \
    /* The chroma code c of pixel i (raster order, i = 3840*row + column) with the */ \
    /* metadata bit that clause 6.4 places on that pixel; y is the luma code of the */ \
    /* same pixel. A pixel that carries no metadata gets c back unchanged. */ \
    "highp uint ccm_embed_metadata(highp uint i, highp uint y, highp uint c)\n" \
    "{\n" \
    /* metadata_words holds at most 16 packets of 32 words. */ \
    "    highp uint count = min(packet_count, 16u);\n" \
    /* Clauses 6.4.3 and 6.4.4: packet P takes the 3072 pixels starting at */ \
    /* P*3072, three consecutive copies of its 1024 bits. Pixels after the */ \
    /* last packet carry nothing. */ \
    "    if (i >= count * 3072u)\n" \
    "        return c;\n" \
    "    highp uint packet = i / 3072u;\n" \
    /* Position inside the copy: copies 1, 2 and 3 start at pixels 0, 1024 and */ \
    /* 2048 of the packet's run and carry the same bits (clause 6.4.3). */ \
    "    highp uint b = (i % 3072u) % 1024u;\n" \
    "    highp uint md_bit = ccm_packet_bit(packet, b);\n" \
    /* Clause 6.4.2: the bit is scrambled with the parity of bits 11..1 of this */ \
    /* chroma sample combined (XOR) with the parity of bits 11..0 of the luma */ \
    /* sample that follows it in the 4:2:2 stream (table 14: Cb0 Y0 Cr0 Y1 ...), */ \
    /* which is the luma of the same pixel. */ \
    "    highp uint scrambled = md_bit ^ ccm_parity((c >> 1u) & 0x7FFu) ^ ccm_parity(y & 0xFFFu);\n" \
    /* Clause 6.4.1: the result is the least significant bit of the chroma code. */ \
    "    return (c & ~1u) | scrambled;\n" \
    "}\n" \
    /* The framebuffer value of a pixel with 12-bit codes y (luma) and c (chroma): */ \
    /* HDMI "YCbCr 4:2:2, 12 bits" in RGB888, TMDS channels 0, 1, 2 being the blue, */ \
    /* green and red components. */ \
    "highp vec4 ccm_rgb888(highp uint y, highp uint c)\n" \
    "{\n" \
    "    highp uint r = (c >> 4u) & 0xFFu;\n" /* channel 2: chroma bits 11..4 */ \
    "    highp uint g = (y >> 4u) & 0xFFu;\n" /* channel 1: luma bits 11..4 */ \
    "    highp uint b = ((c & 0xFu) << 4u) | (y & 0xFu);\n" /* channel 0: chroma bits 3..0, luma bits 3..0 */ \
    /* Normalized RGBA8: each 8-bit value v is written as v / 255.0; alpha 255. */ \
    "    return vec4(float(r) / 255.0, float(g) / 255.0, float(b) / 255.0, 255.0 / 255.0);\n" \
    "}\n" \
    /* Hades: the black lifted (dvbridge_source_black_lift(), 0: not), a choice that is not the most */ \
    /* faithful: the luma code y raised by about black_lift just above the code of black (black.x), */ \
    /* which stays as it is, less and less higher up, and not at all from 4 black_lift above black */ \
    /* on. Integers: the codes of dvbridge_black_lift_code() (dvbridge_gl_pack.h). */ \
    "uniform highp uint black_lift;\n" \
    "highp uint ccm_lift(highp uint y)\n" \
    "{\n" \
    "    highp uint b = uint(max(black.x, 0));\n" \
    "    if (black_lift == 0u || y <= b)\n" \
    "        return y;\n" \
    "    highp uint d = y - b;\n" \
    "    highp uint span = 4u * black_lift;\n" \
    "    highp uint r = span - min(d, span);\n" \
    "    highp uint up = (r * r + 8u * black_lift) / (16u * black_lift);\n" \
    "    return y + (d < 4u ? (up * d + 2u) / 4u : up);\n" \
    "}\n" \
    /* Hades: more brightness (dvbridge_source_brighter(), 0 0 0: none), a choice that is not the */ \
    /* most faithful: the luma code y of a scene that it takes up, on its curve (its knee, the */ \
    /* scene's brightest and the code that goes to). Integers: the codes of */ \
    /* dvbridge_brighter_code() (dvbridge_gl_pack.h). */ \
    "uniform highp uvec3 brighter;\n" \
    "highp uint ccm_bright(highp uint y)\n" \
    "{\n" \
    "    if (brighter.z <= brighter.y || brighter.y <= brighter.x || y <= brighter.x)\n" \
    "        return y;\n" \
    "    if (y >= brighter.y)\n" \
    "        return max(y, brighter.z);\n" \
    "    highp uint d = brighter.y - brighter.x;\n" \
    "    highp uint u = y - brighter.x;\n" \
    "    highp uint q = 16u * u * (brighter.z - brighter.y) / d;\n" \
    "    return y + (q * u + 8u * d) / (16u * d);\n" \
    "}\n"
/* and the end of main(): p, y and c in scope (the raster position, the luma and chroma codes).
 * Hades: y taken up by more brightness (ccm_bright()) and with the black lifted (ccm_lift()) first, y
 * itself where neither is asked, so that the scrambling of the metadata bit takes the luma that is sent. */
#define CCM_END \
    "    y = ccm_lift(ccm_bright(y));\n" \
    /* (Hades: 16 packets, the most there are, end in the 13th row: the others ask nothing else) */ \
    /* Clause 6.4.1: raster-order index of the pixel, i = W*row + column with */ \
    /* W = 3840 (row 0 at the top). Only a pixel inside the picture's columns */ \
    /* and rows is indexed; every pixel of a 3840x2160 target is. */ \
    "    if (p.y < 13 && p.x >= 0 && p.x < 3840 && p.y >= 0) {\n" \
    "        highp uint ccm_row = uint(p.y);\n" \
    "        highp uint ccm_i = ccm_row * 3840u + uint(p.x);\n" \
    "        c = ccm_embed_metadata(ccm_i, y, c);\n" \
    "    }\n" \
    "    color = ccm_rgb888(y, c);\n" \
    "}\n"

/* Hades: what the four invocations of a quad say together (any of them, all of them), from the
 * quad operations of GL_KHR_shader_subgroup: each swaps with its horizontal and its vertical
 * neighbour, outside any branch of its own. A decision taken on it is the same in the whole quad, so
 * no invocation of a quad leaves the others before a swap (PAIR_CODES). Only in the programs with
 * quad operations (DVBRIDGE_SOURCE_QUAD). */
#define QUAD_HELPERS                                                                              \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                                \
    "bool quad_any(bool b)\n"                                                                     \
    "{\n"                                                                                         \
    "    uint v = b ? 1u : 0u;\n"                                                                  \
    "    v |= subgroupQuadSwapHorizontal(v);\n"                                                   \
    "    v |= subgroupQuadSwapVertical(v);\n"                                                     \
    "    return v != 0u;\n"                                                                       \
    "}\n"                                                                                         \
    "bool quad_all(bool b)\n"                                                                     \
    "{\n"                                                                                         \
    "    uint v = b ? 1u : 0u;\n"                                                                  \
    "    v &= subgroupQuadSwapHorizontal(v);\n"                                                   \
    "    v &= subgroupQuadSwapVertical(v);\n"                                                     \
    "    return v != 0u;\n"                                                                       \
    "}\n"                                                                                         \
    "#endif\n"

/* Hades: the codes of a pixel of pass 4 (its luma, and the chroma of its pair) from own, what is drawn
 * over it, and even, what is drawn over the even pixel of its pair (alpha 2: nothing), in PACK and
 * PACK_GUI. Where fragment shaders have the quad operations of GL_KHR_shader_subgroup
 * (DVBRIDGE_SOURCE_QUAD), each pixel converts what is drawn over it once (drawn_over()), and the odd
 * pixel takes what its even pixel made of it (the two chroma codes, and whether anything is drawn
 * over it) from the invocation next to it, instead of making the even pixel's picture again (EVEN:
 * the composite of the GUI, or a fetch of pass 3) and converting it again: a pair drawn over is made
 * and converted twice, not three or four times. Only PACK_GUI (the GUI read in place, where the GPU
 * presents a frame ahead) is made so: PACK in that form (the picture composited first) measured no
 * faster on zink (56.0 against 59.7 ms with a GUI over half the raster) and is made as written; its
 * text keeps the form, which only DVBRIDGE_SOURCE_QUAD compiles. The swap is outside any branch, and
 * no invocation of a quad takes another way than the others before it: what may be skipped (nothing
 * drawn over, an opaque or a black GUI texel) is skipped only where the whole quad can skip it
 * (quad_any(), quad_all()), the reads of the planes choose the value outside the picture after the
 * fetch, and each pixel's own case is chosen after; a quad that went apart there showed wrong chroma
 * on a few odd pixels in a software GPU. What comes with the swap is tagged with the raster position
 * it is of (below 2^24: exact in a float), and where the invocation next to an odd pixel is not its
 * even pixel, the odd pixel makes it as before. The same expressions on the same values: the
 * same codes, which a check of the bytes compares with the form without quads (dvbridge_source_packer_create_plain()). The idea of handing
 * the pair's value through the quad is that of CroqueMr's composite of the GUI (CB1_GUI_QUAD,
 * cb1_composite_glsl.h); the form without it is the one PACK and PACK_GUI had. */
#define PAIR_CODES(EVEN)                                                                          \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                               \
    "    bool some = quad_any(own.a != 2.0);\n"                                                    \
    "    bool opaque = quad_all(own.a == 1.0);\n"                                                  \
    "    vec3 mine = vec3(0.0);\n"                                                                 \
    "    if (some)\n"                                                                              \
    "        mine = opaque ? to_source(own.rgb) : drawn_over(p, own);\n"                           \
    "    vec4 got = subgroupQuadSwapHorizontal(vec4(mine.yz, own.a, float(p.y * 4096 + p.x)));\n"  \
    "    uint y = own.a != 2.0 ? code(mine.x) : luma_code(p);\n"                                  \
    "    vec3 e = mine;\n"                                                                        \
    "    even = own;\n"                                                                           \
    "    if (odd) {\n"                                                                            \
    "        if (got.w == float(p.y * 4096 + ex)) {\n"                                            \
    "            e = vec3(0.0, got.xy);\n"                                                        \
    "            even.a = got.z;\n"                                                               \
    "        } else {\n"                                                                          \
    "            even = has_layer != 0 && tile_drawn != 0 ? " EVEN " : vec4(0.0, 0.0, 0.0, 2.0);\n" \
    "            e = even.a != 2.0 ? drawn_over(ivec2(ex, p.y), even) : vec3(0.0);\n"            \
    "        }\n"                                                                                 \
    "    }\n"                                                                                     \
    "    uint c;\n"                                                                               \
    "    if (even.a != 2.0) {\n"                                                                  \
    "        c = code(odd ? e.z : e.y);\n"                                                        \
    "    } else {\n"                                                                              \
    "        uvec2 cc = pair_chroma(ex, p.y);\n"                                                  \
    "        c = odd ? cc.y : cc.x;\n"                                                            \
    "    }\n"                                                                                     \
    "#else\n"                                                                                     \
    "    uint y = own.a != 2.0 ? code(drawn_over(p, own).x) : luma_code(p);\n"                   \
    "    uint c;\n"                                                                               \
    "    if (even.a != 2.0) {\n"                                                                  \
    "        vec3 e = drawn_over(ivec2(ex, p.y), even);\n"                                        \
    "        c = code(odd ? e.z : e.y);\n"                                                        \
    "    } else {\n"                                                                              \
    "        uvec2 cc = pair_chroma(ex, p.y);\n"                                                  \
    "        c = odd ? cc.y : cc.x;\n"                                                            \
    "    }\n"                                                                                     \
    "#endif\n"

/* 4. The transport. */
static const char PACK[] =
    "#version 300 es\n"
    COMMON
    "uniform highp sampler2D drawn;\n" /* the picture of pass 3, with what was drawn over it */
    "uniform int has_layer, code_max;\n"
    "uniform mat3 ycc_inverse, lms_inverse;\n"
    "uniform uvec4 metadata_words[128];\n"
    "uniform uint packet_count;\n"
    "uniform uint flip_y;\n"
    "flat in int tile_drawn;\n" /* Hades: (TILED_VERTEX) something may be drawn over this tile */
    "out vec4 color;\n"
    CCM_HELPERS
    QUAD_HELPERS
    DRAWN_OVER_CODE
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"
    "    int ex = p.x & ~1;\n"
    "    bool odd = (p.x & 1) != 0;\n"
    "    vec4 own = vec4(0.0, 0.0, 0.0, 2.0), even = own;\n"
    /* (Hades: outside the tiles that what is drawn over may reach, nothing is drawn over the
     * picture; a pair is in the tile of its even pixel) */
    "    if (has_layer != 0 && tile_drawn != 0) {\n"
    "        own = texelFetch(drawn, p, 0);\n"
    "#ifndef DVBRIDGE_SOURCE_QUAD\n"
    "        even = odd ? texelFetch(drawn, ivec2(ex, p.y), 0) : own;\n"
    "#endif\n"
    "    }\n"
    PAIR_CODES("texelFetch(drawn, ivec2(ex, p.y), 0)")
    CCM_END;

/* Hades: 4 of a picture with nothing drawn over it that makes its own luma (dvbridge_source_pack_own()): LUMA
 * defines own_luma(q), the 12-bit code of the picture's luma at its sample q, from luma_plane and what it declares.
 * The luma was written by a pass over the whole picture, and read once a pixel by pass 4 alone.
 * With DVBRIDGE_SOURCE_INNER: the same bytes for a pixel of the active picture whose pair has its even pixel there too,
 * below the rows of the metadata, where the luma is neither lifted nor made brighter: nothing of that is asked at each
 * pixel, and the codes are split into the bytes of ccm_rgb888() in floats. */
#define PACK_OWN(LUMA) PACK_OWN_FROM("sampler2D", LUMA)
#define PACK_OWN_FROM(SAMPLER, LUMA)                                                              \
    "#version 300 es\n"                                                                           \
    PLACE_FROM(SAMPLER)                                                                           \
    PAIR_CHROMA                                                                                   \
    LUMA                                                                                          \
    "out vec4 color;\n"                                                                           \
    "#ifdef DVBRIDGE_SOURCE_INNER\n"                                                              \
    "uniform ivec3 place;\n" /* the sample at the fragment 0, 0, and what a row of fragments adds: 1 or -1 */ \
    "void main()\n"                                                                               \
    "{\n"                                                                                         \
    "    ivec2 f = ivec2(gl_FragCoord.xy), q = ivec2(f.x, f.y * place.z) + place.xy;\n"           \
    "    uvec4 t = texelFetch(chroma_rows, q >> 1, 0);\n"                                         \
    "    uvec2 cc = (q.y & 1) != 0 ? t.ba : t.rg;\n"                                              \
    "    vec2 code = vec2(float((q.x & 1) != 0 ? cc.y : cc.x), own_luma(q));\n"                   \
    "    vec2 high = floor(code * (1.0 / 16.0)), low = code - 16.0 * high;\n"                     \
    "    color = vec4(high, 16.0 * low.x + low.y, 255.0) * (1.0 / 255.0);\n"                      \
    "}\n"                                                                                         \
    "#else\n"                                                                                     \
    "uniform uvec4 metadata_words[128];\n"                                                        \
    "uniform uint packet_count;\n"                                                                \
    "uniform uint flip_y;\n"                                                                      \
    CCM_HELPERS                                                                                   \
    "void main()\n"                                                                               \
    "{\n"                                                                                         \
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"                                                     \
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"                                                   \
    "    uint y = inside(p.x, p.y) ? uint(own_luma(p - picture_rect.xy)) : uint(black.x);\n"      \
    "    uvec2 cc = pair_chroma(p.x & ~1, p.y);\n"                                                \
    "    uint c = (p.x & 1) != 0 ? cc.y : cc.x;\n"                                                \
    CCM_END                                                                                       \
    "#endif\n"

/* the composer's luma, ccm_luma() of libplacebo's renderer.c (libplacebo-9930): the code s of the base layer through
 * its mapping, and with an enhancement layer (layer_plane: its luma at the samples of the base layer, annex B.3, four
 * to a texel) the residual of its code; the sum v rounded to the 12 bits of the picture (5.4.3.3) */
#define OWN_CODES                                                                                 \
    "uniform highp sampler2D luma_table;\n"                                                       \
    "uniform float base_scale;\n"                                                                 \
    "uniform int base_max;\n"                                                                     \
    "float mapped(ivec2 q)\n"                                                                     \
    "{\n"                                                                                         \
    "    int s = min(int(texelFetch(luma_plane, q, 0).r * base_scale + 0.5), base_max);\n"       \
    "    return texelFetch(luma_table, ivec2(s, 0), 0).r;\n"                                      \
    "}\n"
/* (v, whole numbers below 2^23: floats hold every step exactly) */
#define OWN_ROUND "clamp(floor((v + 8.0) * (1.0/16.0)), 0.0, 4095.0)"
static const char PACK_CODES[] = PACK_OWN(
    OWN_CODES
    "float own_luma(ivec2 q)\n"
    "{\n"
    "    float v = mapped(q);\n"
    "    return " OWN_ROUND ";\n"
    "}\n");
static const char PACK_LAYER[] = PACK_OWN(
    OWN_CODES
    "uniform highp sampler2D layer_plane;\n" /* PL_DOVI_CCM_LAYER_TEXELS */
    "float own_luma(ivec2 q)\n"
    "{\n"
    "    vec4 t = texelFetch(layer_plane, q >> 1, 0);\n"
    "    vec2 r = (q.x & 1) == 0 ? t.xy : t.zw;\n"
    "    int e = int((q.y & 1) == 0 ? r.x : r.y);\n"
    "    float v = mapped(q) + texelFetch(luma_table, ivec2(e, 3), 0).r;\n"
    "    return " OWN_ROUND ";\n"
    "}\n");
/* the luma of a picture that is scaled, from the columns of 1s (luma_plane): what 2s writes */
static const char PACK_ROWS[] = PACK_OWN(
    "uniform highp isampler2D table;\n"
    "uniform int last_row, code_max;\n"
    SCALE_ENTRY
    "float own_luma(ivec2 q)\n"
    "{\n"
    "    int first, taps, w[12];\n"
    "    entry(table, q.y, first, taps, w);\n"
    "    int acc = 0;\n"
    "    for (int i = 0; i < taps; i++)\n"
    "        acc += w[i] * int(texelFetch(luma_plane, ivec2(q.x, clamp(first + i, 0, last_row)), 0).r);\n"
    "    return float(clamp((acc + (1 << 15)) >> 16, 0, code_max));\n"
    "}\n");
/* ... from those of FEW_LUMA_COLUMNS. A table of luma rows: the first texel of the columns, then the weights of the
 * nine rows from it, two to an integer */
static const char PACK_ROWS_FEW[] = PACK_OWN_FROM("isampler2D",
    "uniform highp isampler2D table;\n"
    "uniform int last_texel, code_max;\n"
    FEW_HALVES
    "float own_luma(ivec2 q)\n"
    "{\n"
    "    ivec4 a = texelFetch(table, ivec2(0, q.y), 0), b = texelFetch(table, ivec2(1, q.y), 0);\n"
    "    ivec4 s = texelFetch(luma_plane, ivec2(q.x, a.x), 0), t = texelFetch(luma_plane, ivec2(q.x, a.x + 1), 0);\n"
    "    int u = texelFetch(luma_plane, ivec2(q.x, min(a.x + 2, last_texel)), 0).r;\n"
    "    int acc = lo(a.y) * s.x + hi(a.y) * s.y + lo(a.z) * s.z + hi(a.z) * s.w +\n"
    "              lo(a.w) * t.x + hi(a.w) * t.y + lo(b.x) * t.z + hi(b.x) * t.w + lo(b.y) * u;\n"
    "    return float(clamp((acc + (1 << 15)) >> 16, 0, code_max));\n"
    "}\n");

/* Hades: 4 with Kodi's GUI read in place (dvbridge_source_gui_in_place()). What CompositeGui()
 * would composite over the picture of pass 3 is composited here, at each pixel, with the arithmetic
 * of Kodi's composite where fragment shaders have highp (gles_gui_composite.frag, KODI_GUI_EXACT: the
 * GUI's tone curve (Hades: gui_gamma, its u_guiGamma: a pure power, or 0 for the sRGB EOTF of IEC
 * 61966-2-1), BT.709 to BT.2020 in linear light, the PQ signal of the GUI white, the coverage squared)
 * and then the blend of its factors (colour a + picture (1 - a); alpha a + 2 (1 -
 * a)), from the GUI texture sampled where the composite samples it: the pixel centre of the raster,
 * its last row on the first row of the raster, with the texture's own (bilinear, clamped) filter.
 * Nothing is written into a picture of 32-bit floats: pass 3 (16 bytes a pixel), the composite's
 * read and write of it (32) and pass 4's read (16) are not made where the GUI reaches, nor the
 * composite's fragments over the rest of the raster. Where the sample's alpha is 0, which the
 * composite discards, the pixel is the transport's, as in PACK: the same bytes wherever the GUI
 * covers nothing. Under the GUI the same expressions; a GPU may round its blend unit apart from
 * them by a code here and there. Affine decoding only (profiles 7 and 8 in YCbCr): profile 5 and the
 * IPT tunnel convert what is drawn over in pass 8, from the picture of pass 3. */
#define GUI_COMPOSITE                                                                             \
    "uniform highp sampler2D gui;\n"                                                              \
    "uniform float gui_peak;\n" /* the GUI white in units of 10000 cd/m2 (Kodi's u_pqPeak) */      \
    "uniform float gui_gamma;\n" /* Hades: the GUI's tone curve (Kodi's u_guiGamma) */             \
    "const mat3 bt709_to_bt2020 = mat3(0.627403896, 0.069097289, 0.016391439,\n"                  \
    "                                  0.329283038, 0.919540395, 0.088013308,\n"                  \
    "                                  0.043313066, 0.011362316, 0.895595253);\n"                 \
    "vec3 srgb_to_linear(vec3 c)\n"                                                               \
    "{\n"                                                                                         \
    "    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));\n"   \
    "}\n"                                                                                         \
    "vec3 gui_to_linear(vec3 c)\n"                                                                \
    "{\n"                                                                                         \
    "    return gui_gamma > 0.0 ? pow(c, vec3(gui_gamma)) : srgb_to_linear(c);\n"                  \
    "}\n"                                                                                         \
    "vec3 gui_pq(vec3 l)\n"                                                                       \
    "{\n"                                                                                         \
    "    vec3 t = pow(max(l, vec3(0.0)), vec3(m1));\n"                                            \
    "    return pow((c1 + c2 * t) / (1.0 + c3 * t), vec3(m2));\n"                                 \
    "}\n"                                                                                         \
    /* the pixel as the composite leaves it in the picture of pass 3 (alpha 2: nothing drawn) */  \
    "vec4 composited(ivec2 p)\n"                                                                  \
    "{\n"                                                                                         \
    /* (level 0, without implicit derivatives: this runs in control flow that is not uniform within  \
     * a quad; the GUI texture has no mipmaps, and the composite samples level 0 with the same filter) */ \
    "    vec4 g = textureLod(gui, vec2((float(p.x) + 0.5) / 3840.0, 1.0 - (float(p.y) + 0.5) / 2160.0), 0.0);\n" \
    "    if (g.a == 0.0)\n"                                                                       \
    "        return vec4(0.0, 0.0, 0.0, 2.0);\n"                                                  \
    /* (Hades: a black texel (the shade behind a panel, the border of a subtitle) is light 0, which \
     * the tone curve (any of them), the matrix and the GUI white leave exactly +0: its PQ signal is \
     * gui_pq() of that 0, taken from the texel itself (its red, +0: a value no compiler can fold)  \
     * and made once for the three components: the same function of the same values, without the   \
     * curve and with two powers of the nine. CroqueMr's composite skips that work for black GUI    \
     * pixels too.) */                                                                            \
    "    vec3 colour = all(equal(g.rgb, vec3(0.0)))\n"                                             \
    "        ? vec3(gui_pq(vec3(g.r)).x)\n"                                                        \
    "        : gui_pq((bt709_to_bt2020 * gui_to_linear(clamp(g.rgb, 0.0, 1.0))) * gui_peak);\n"    \
    "    float a = g.a * g.a;\n"                                                                  \
    /* (Hades: opaque, a = 1: the picture under it times 1 - a = 0 is nothing; not read) */       \
    "    if (a == 1.0)\n"                                                                          \
    "        return vec4(colour, 1.0);\n"                                                          \
    "    return vec4(colour * a + picture_at(p) * (1.0 - a), a + 2.0 * (1.0 - a));\n"             \
    "}\n"                                                                                         \
    /* (Hades: composited(), for the programs with quad operations: the same values, each saving   \
     * taken only where the whole quad takes it (nothing drawn, black, opaque), and the pixel's own  \
     * case chosen after, so that the quad keeps together until PAIR_CODES swaps its values) */     \
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"                                                                \
    "vec4 composited_quad(ivec2 p)\n"                                                             \
    "{\n"                                                                                         \
    "    vec4 g = textureLod(gui, vec2((float(p.x) + 0.5) / 3840.0, 1.0 - (float(p.y) + 0.5) / 2160.0), 0.0);\n" \
    "    vec4 r = vec4(0.0, 0.0, 0.0, 2.0);\n"                                                    \
    "    if (quad_any(g.a != 0.0)) {\n"                                                           \
    "        bool black = quad_all(all(equal(g.rgb, vec3(0.0))));\n"                              \
    "        vec3 colour;\n"                                                                      \
    "        if (black)\n"                                                                        \
    "            colour = vec3(gui_pq(vec3(g.r)).x);\n"                                           \
    "        else\n"                                                                              \
    "            colour = gui_pq((bt709_to_bt2020 * gui_to_linear(clamp(g.rgb, 0.0, 1.0))) * gui_peak);\n" \
    "        float a = g.a * g.a;\n"                                                              \
    "        bool opaque = quad_all(a == 1.0);\n"                                                 \
    "        vec4 mixed;\n"                                                                       \
    "        if (opaque)\n"                                                                       \
    "            mixed = vec4(colour, 1.0);\n"                                                    \
    "        else\n"                                                                              \
    "            mixed = vec4(colour * a + picture_at(p) * (1.0 - a), a + 2.0 * (1.0 - a));\n"    \
    "        r = g.a == 0.0 ? vec4(0.0, 0.0, 0.0, 2.0) : mixed;\n"                                \
    "    }\n"                                                                                     \
    "    return r;\n"                                                                             \
    "}\n"                                                                                         \
    "#endif\n"

static const char PACK_GUI[] =
    "#version 300 es\n"
    COMMON
    QUAD_HELPERS
    GUI_COMPOSITE
    "uniform int has_layer, code_max;\n"
    "uniform mat3 ycc_inverse, lms_inverse;\n"
    "uniform uvec4 metadata_words[128];\n"
    "uniform uint packet_count;\n"
    "uniform uint flip_y;\n"
    "flat in int tile_drawn;\n" /* (TILED_VERTEX) the GUI may reach this tile */
    "out vec4 color;\n"
    CCM_HELPERS
    DRAWN_OVER_CODE
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"
    "    int ex = p.x & ~1;\n"
    "    bool odd = (p.x & 1) != 0;\n"
    "    vec4 own = vec4(0.0, 0.0, 0.0, 2.0), even = own;\n"
    "    if (has_layer != 0 && tile_drawn != 0) {\n"
    "#ifdef DVBRIDGE_SOURCE_QUAD\n"
    "        own = composited_quad(p);\n"
    "#else\n"
    "        own = composited(p);\n"
    "        even = odd ? composited(ivec2(ex, p.y)) : own;\n"
    "#endif\n"
    "    }\n"
    PAIR_CODES("composited(ivec2(ex, p.y))")
    CCM_END;

/* Hades: 4 for the frames whose pixels drawn over pass 8 converted (pairs_made; the other branch is
 * that of PACK). A program of its own, so that PACK stays what it was for every other frame, and
 * where this one or PAIRS cannot be made on a GPU, the packer is made without them, as before. */
static const char PACK_PAIRS[] =
    "#version 300 es\n"
    COMMON
    DRAWN_OVER
    "uniform highp sampler2D drawn;\n" /* the picture of pass 3, with what was drawn over it */
    "uniform int has_layer;\n"
    /* Hades: pass 8 converted the pixels drawn over, into pairs (pairs_made); then drawn is not read */
    "uniform highp usampler2D pairs;\n"
    "uniform int pairs_made;\n"
    "uniform uvec4 metadata_words[128];\n"
    "uniform uint packet_count;\n"
    "uniform uint flip_y;\n"
    "flat in int tile_drawn;\n" /* Hades: (TILED_VERTEX) something may be drawn over this tile */
    "out vec4 color;\n"
    CCM_HELPERS
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"
    "    int ex = p.x & ~1;\n"
    "    bool odd = (p.x & 1) != 0;\n"
    "    vec4 own = vec4(0.0, 0.0, 0.0, 2.0), even = own;\n"
    /* (Hades: pass 8's codes of this pair: the luma of the even pixel, of the odd one, and the
     * chroma of the pair; NOT_OVER where nothing was drawn over that pixel) */
    "    uvec4 pair = uvec4(" NOT_OVER ");\n"
    /* (Hades: outside the tiles that what is drawn over may reach, nothing is drawn over the
     * picture; a pair is in the tile of its even pixel) */
    "    if (has_layer != 0 && tile_drawn != 0) {\n"
    "        if (pairs_made != 0) {\n"
    "            pair = texelFetch(pairs, ivec2(p.x >> 1, p.y), 0);\n"
    "        } else {\n"
    "            own = texelFetch(drawn, p, 0);\n"
    "            even = odd ? texelFetch(drawn, ivec2(ex, p.y), 0) : own;\n"
    "        }\n"
    "    }\n"
    "    uint y, c;\n"
    "    if (pairs_made != 0) {\n"
    "        uint luma = odd ? pair.y : pair.x;\n"
    "        y = luma != " NOT_OVER " ? luma : luma_code(p);\n"
    "    } else {\n"
    "        y = own.a != 2.0 ? code(drawn_over(p, own).x) : luma_code(p);\n"
    "    }\n"
    "    if (pairs_made != 0 && pair.x != " NOT_OVER ") {\n"
    "        c = odd ? pair.w : pair.z;\n"
    "    } else if (pairs_made == 0 && even.a != 2.0) {\n"
    "        vec3 e = drawn_over(ivec2(ex, p.y), even);\n"
    "        c = code(odd ? e.z : e.y);\n"
    "    } else {\n"
    "        uvec2 cc = pair_chroma(ex, p.y);\n"
    "        c = odd ? cc.y : cc.x;\n"
    "    }\n"
    CCM_END;

/* Hades: 8. The pixels drawn over converted back to codes (where decoding is not affine), before
 * pass 4: a fragment for each pair of the raster (fragment x is the pair whose even pixel is 2 x,
 * fragment y its row of the raster; drawn as passes 3 and 4, a 1920 wide viewport makes the tiles'
 * quads those of their pairs), which writes the luma codes of its even and its odd pixel and the
 * chroma codes of the pair, NOT_OVER where nothing was drawn over that pixel. Each as pass 4 computed
 * it: drawn_over() of the even pixel for its luma, another of it for the chroma, and one of the odd
 * pixel for its luma, three calls where pass 4 made four (its odd pixel converted the even one again
 * for the chroma). The two calls of the even pixel stay apart, as pass 4 had them (a coordinate of
 * the second moved by `apart`, a uniform of 0, so that no compiler merges them): one call for both,
 * or for parts of both, gave the same codes on two GPUs' compilers but not on the D3D12 one of an
 * integrated Radeon, where the chroma came out a code apart on about one pixel drawn over in 20,000
 * (values within 0.03 of a half). */
static const char PAIRS[] =
    "#version 300 es\n"
    COMMON
    DRAWN_OVER
    "uniform highp sampler2D drawn;\n"
    "uniform int apart;\n"
    "out uvec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 e = ivec2(gl_FragCoord.xy) * ivec2(2, 1), o = e + ivec2(1, 0);\n"
    "    vec4 de = texelFetch(drawn, e, 0), dq = texelFetch(drawn, o, 0);\n"
    "    uvec4 r = uvec4(" NOT_OVER ");\n"
    "    if (de.a != 2.0) {\n"
    "        vec4 de2 = texelFetch(drawn, ivec2(e.x + apart, e.y), 0);\n"
    "        r.x = code(drawn_over(e, de).x);\n"
    "        vec3 v = drawn_over(ivec2(e.x + apart, e.y), de2);\n"
    "        r.z = code(v.y);\n"
    "        r.w = code(v.z);\n"
    "    }\n"
    "    if (dq.a != 2.0)\n"
    "        r.y = code(drawn_over(o, dq).x);\n"
    "    color = r;\n"
    "}\n";

/* Hades: pass 8 at level 1 (dvbridge_source_gui_level()): the calls of PAIRS with what pass 3
 * (PICTURE_CORR) wrote of the picture under each pixel, the same codes */
static const char PAIRS_CORR[] =
    "#version 300 es\n"
    COMMON
    DRAWN_OVER
    "uniform highp sampler2D drawn;\n"
    /* Hades: of pass 3 (PICTURE_CORR), for each pixel: the correction of drawn_over()'s first form
     * and 1 where that form holds, 0 where it does not */
    "uniform highp sampler2D corrections;\n"
    "uniform int apart;\n"
    "out uvec4 color;\n"
    /* drawn_over() with what pass 3 made of the picture under the pixel: where its first form
     * holds, the round trip of what was drawn over it and nothing else; the second form as it is */
    "vec3 drawn_over_corrected(ivec2 p, vec4 d)\n"
    "{\n"
    "    vec4 k = texelFetch(corrections, p, 0);\n"
    "    float a = 2.0 - d.a;\n"
    "    if (k.w > 0.5)\n"
    "        return to_source(d.rgb) + (1.0 - a) * k.xyz;\n"
    "    vec3 codes = codes_at(p);\n"
    "    vec3 raw = inside(p.x, p.y) ? decode(codes) : vec3(0.0);\n"
    "    vec3 under = clamp(raw, 0.0, 1.0);\n"
    "    vec3 colour = (d.rgb - (1.0 - a) * under) / a;\n"
    "    return (1.0 - a) * codes + a * to_source(colour);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 e = ivec2(gl_FragCoord.xy) * ivec2(2, 1), o = e + ivec2(1, 0);\n"
    "    vec4 de = texelFetch(drawn, e, 0), dq = texelFetch(drawn, o, 0);\n"
    "    uvec4 r = uvec4(" NOT_OVER ");\n"
    "    if (de.a != 2.0) {\n"
    "        vec4 de2 = texelFetch(drawn, ivec2(e.x + apart, e.y), 0);\n"
    "        r.x = code(drawn_over_corrected(e, de).x);\n"
    "        vec3 v = drawn_over_corrected(ivec2(e.x + apart, e.y), de2);\n"
    "        r.z = code(v.y);\n"
    "        r.w = code(v.z);\n"
    "    }\n"
    "    if (dq.a != 2.0)\n"
    "        r.y = code(drawn_over_corrected(o, dq).x);\n"
    "    color = r;\n"
    "}\n";

/* Hades: 3 for a picture whose decoding is not affine, where pass 8 will convert what is drawn over
 * it: the picture, as PICTURE draws it, and in a second target what drawn_over() takes of the
 * picture under each pixel, once for each pixel and before anything is drawn over it: whether its
 * first form holds (w), and its correction, codes - to_source(under) (xyz), each from the same
 * expressions on the same values as drawn_over(). Pass 8 then makes one PQ round trip in each of
 * its calls where it made three (the picture under the pixel, its inverse, and what was drawn
 * over it). */
static const char PICTURE_CORR[] =
    "#version 300 es\n"
    COMMON
    DRAWN_OVER
    "layout(location = 0) out vec4 color;\n"
    "layout(location = 1) out vec4 correction;\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    vec3 codes = codes_at(p);\n"
    "    vec3 raw = inside(p.x, p.y) ? decode(codes) : vec3(0.0);\n"
    "    vec3 under = clamp(raw, 0.0, 1.0);\n"
    "    color = vec4(under, 2.0);\n"
    "    bool exact = affine != 0;\n"
    "    if (!exact) {\n"
    "        vec3 tp = ycc_forward * (codes / code_scale - ycc_offset);\n"
    "        exact = all(greaterThanEqual(tp, vec3(0.0))) && all(lessThanEqual(tp, vec3(1.0))) &&\n"
    "                raw == under;\n"
    "    }\n"
    "    correction = exact ? vec4(codes - to_source(under), 1.0) : vec4(0.0);\n"
    "}\n";

/* Hades: the simplified rounding under the GUI, level 2 of dvbridge_source_gui_level(), which the
 * caller asks for where the frames with GUI elements of a profile 5 picture do not keep up at
 * level 1: passes 3 and 8
 * without the correction of the first form of drawn_over(), the float error of the round trip of
 * the picture under the pixel, which the rounding of a code takes in all but a value close to a
 * half; and the even pixel's luma and the chroma of the pair from one call. A pixel drawn over can
 * come out a code apart from the exact conversion in those values (measured with lavapipe, and an
 * integrated Radeon and an RTX 4080 through D3D12, on 81 frames of three profile 5 pictures under
 * nine kinds of GUI: at most one code, for one pixel drawn over in 190 to 320); the pixels that
 * nothing is drawn over, and the affine profiles, are not drawn by these. Pass 3: the picture as
 * PICTURE_CORR draws it, and whether the first form holds without its correction, in a target of
 * its own of a byte a pixel (a sixteenth of what the corrections take to write and to read). */
static const char PICTURE_FLAG[] =
    "#version 300 es\n"
    COMMON
    "layout(location = 0) out vec4 color;\n"
    "layout(location = 1) out vec4 flag;\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    vec3 codes = codes_at(p);\n"
    "    vec3 raw = inside(p.x, p.y) ? decode(codes) : vec3(0.0);\n"
    "    vec3 under = clamp(raw, 0.0, 1.0);\n"
    "    color = vec4(under, 2.0);\n"
    "    bool exact = affine != 0;\n"
    "    if (!exact) {\n"
    "        vec3 tp = ycc_forward * (codes / code_scale - ycc_offset);\n"
    "        exact = all(greaterThanEqual(tp, vec3(0.0))) && all(lessThanEqual(tp, vec3(1.0))) &&\n"
    "                raw == under;\n"
    "    }\n"
    "    flag = vec4(exact ? 1.0 : 0.0);\n"
    "}\n";
/* ... and pass 8 */
static const char PAIRS_SIMPLE[] =
    "#version 300 es\n"
    COMMON
    DRAWN_OVER
    "uniform highp sampler2D drawn;\n"
    "uniform highp sampler2D flags;\n"
    "out uvec4 color;\n"
    "vec3 drawn_over_simple(ivec2 p, vec4 d)\n"
    "{\n"
    "    if (texelFetch(flags, p, 0).r > 0.5)\n"
    "        return to_source(d.rgb);\n"
    "    float a = 2.0 - d.a;\n"
    "    vec3 codes = codes_at(p);\n"
    "    vec3 raw = inside(p.x, p.y) ? decode(codes) : vec3(0.0);\n"
    "    vec3 under = clamp(raw, 0.0, 1.0);\n"
    "    vec3 colour = (d.rgb - (1.0 - a) * under) / a;\n"
    "    return (1.0 - a) * codes + a * to_source(colour);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 e = ivec2(gl_FragCoord.xy) * ivec2(2, 1), o = e + ivec2(1, 0);\n"
    "    vec4 de = texelFetch(drawn, e, 0), dq = texelFetch(drawn, o, 0);\n"
    "    uvec4 r = uvec4(" NOT_OVER ");\n"
    "    if (de.a != 2.0) {\n"
    "        vec3 v = drawn_over_simple(e, de);\n"
    "        r.x = code(v.x);\n"
    "        r.z = code(v.y);\n"
    "        r.w = code(v.z);\n"
    "    }\n"
    "    if (dq.a != 2.0)\n"
    "        r.y = code(drawn_over_simple(o, dq).x);\n"
    "    color = r;\n"
    "}\n";

/* 5. The edges drawn over (dvbridge_source_cover()): the raster in blocks of COVER_BLOCK x COVER_BLOCK
 * pixels, a texel for each, which holds as its colour the edges that the pixels of the bars in its block
 * (those outside the active picture) that are drawn over (alpha not 2) lie beyond; read back, the texels
 * together give the edges of all. A pixel lies beyond the left edge where x < x0, the right where
 * x >= x1, the top where y < y0 and the bottom where y >= y1 (a pixel in a corner lies beyond two).
 * Each pixel of the bars is read once (Hades: by the fragment of its 4 x 4, below), and the blocks are
 * read side by side.
 * Hades: it was one point for each pixel of the bars, which landed on the single pixel of a 1x1 target
 * where it was drawn over, blended by their maximum. A GPU blends the fragments that land on one pixel
 * one after the other: under a GUI that covers the bars of a 2.39:1 film (its dimmed background, an
 * OSD that spans the width), 2.1 million of them, which took about 40 ms of the 41.7 ms of a film
 * refresh on a Radeon RX 7600 (issue 3), and made the frames that are not presented a frame ahead late:
 * the GPU time that called for that, and those frames, measured nothing. The edges are the same. */
/* Hades: the blocks are the tiles of what is drawn over (DRAWN_TILE): where those are known, a block
 * outside them has nothing drawn over it.
 * Hades: in two draws that each take 4 x 4 of what they read for a fragment, as pass 6: the pixels of
 * the bars in each 4 x 4 of the raster (a 4 x 4 inside the active picture, or outside the tiles that
 * what is drawn over may reach, reads none), and from those the blocks, which are read back. One
 * fragment for each block, reading its 256 pixels one after the other, took 9 to 11 ms on an integrated
 * Radeon where the GUI spans the bars (an OSD, a dimmed background): a few thousand fragments, each
 * waiting for its reads in turn. */
#define COVER_BLOCK DRAWN_TILE
#define COVER_COLUMNS DRAWN_COLUMNS
#define COVER_ROWS DRAWN_ROWS
#define COVER_STRING(x) DRAWN_STRING(x)
_Static_assert(COVER_BLOCK == 16 && 3840 % COVER_BLOCK == 0 && 2160 % COVER_BLOCK == 0,
               "pass 5 takes 4 x 4 twice, of the whole raster");
static const char COVER[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D drawn;\n"
    "uniform ivec4 active_rect;\n" /* x0, y0, x1, y1 */
    "uniform highp sampler2D drawn_tiles;\n"
    "uniform int tiles_mode;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    vec4 edges = vec4(0.0);\n"
    "    bool inside = b0.x >= active_rect.x && b0.x + 4 <= active_rect.z && b0.y >= active_rect.y &&\n"
    "                  b0.y + 4 <= active_rect.w;\n"
    "    bool none = tiles_mode != 0 && texelFetch(drawn_tiles, b0 / " COVER_STRING(COVER_BLOCK) ", 0).r < 0.5;\n"
    "    if (!inside && !none)\n"
    "        for (int y = b0.y; y < b0.y + 4; ++y)\n"
    "            for (int x = b0.x; x < b0.x + 4; ++x)\n"
    /* a pixel of the bars: beyond an edge of the active picture */
    "                if ((x < active_rect.x || x >= active_rect.z || y < active_rect.y || y >= active_rect.w) &&\n"
    "                    texelFetch(drawn, ivec2(x, y), 0).a != 2.0)\n"
    "                    edges = max(edges, vec4(x < active_rect.x, x >= active_rect.z, y < active_rect.y,\n"
    "                                            y >= active_rect.w));\n"
    "    color = edges;\n"
    "}\n";
/* ... and the blocks, from the 4 x 4 of the draw before */
static const char COVER_BLOCKS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D quads;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    vec4 edges = vec4(0.0);\n"
    "    for (int y = 0; y < 4; ++y)\n"
    "        for (int x = 0; x < 4; ++x)\n"
    "            edges = max(edges, texelFetch(quads, b0 + ivec2(x, y), 0));\n"
    "    color = edges;\n"
    "}\n";

/* Hades: 5 for a frame whose GUI the packer of the converted transport composites as it packs
 * (dvbridge_source_cover_gui()): nothing of the GUI is in the picture, so a pixel of the bars is drawn
 * over where its alpha is not 2 (as COVER reads it) or where Kodi's composite of the GUI texture would
 * leave it so. That composite (CompositeGui()) samples the texture at the pixel's centre, its last row
 * on the first row of the raster, with the texture's own filter (as gui_at() of pack_gles300.frag),
 * discards a sample whose alpha g is 0, and blends a = g g into the picture's alpha of 2 with GL_ONE,
 * GL_ONE_MINUS_SRC_ALPHA: a + 2 (1 - a). In 32-bit floats, 1 - a rounded and then the sum, that is 2
 * again where a is at most 2^-25 (1 - a rounds to 1) and where 2^-24 <= a < 1.5 2^-24 (the sum rounds
 * up to 2): the far bilinear tail of a faint texel, an opacity under 2.5e-4. Such a pixel is not drawn
 * over in that picture, and is not here: the edges are those that COVER measures on the picture with
 * the GUI composited into it. Hades (3.0.1): alone, for a frame of the source transport whose GUI is
 * read in place: no picture was made for it, and nothing but the GUI is over its bars. The bounds are compared as exact values (their bits), so that no
 * contraction of the shader's arithmetic moves them. OpenGL ES leaves the rounding of a blend to the
 * GPU: the pass is made only where this GPU's blend leaves 2 exactly where the bounds say
 * (cover_gui_blends()). One fragment for each 4 x 4 of the raster, as COVER (without the tiles of what
 * is drawn over, which a converted picture does not make), then COVER_BLOCKS. */
static const char COVER_GUI[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D drawn;\n"
    "uniform highp sampler2D gui;\n"
    "uniform ivec4 active_rect;\n" /* x0, y0, x1, y1 */
    "uniform int alone;\n"
    "out vec4 color;\n"
    "bool gui_over(int x, int y)\n"
    "{\n"
    "    float g = textureLod(gui, vec2((float(x) + 0.5) / 3840.0, 1.0 - (float(y) + 0.5) / 2160.0), 0.0).a;\n"
    "    float a = g * g;\n"
    "    return g != 0.0 && a > uintBitsToFloat(0x33000000u) &&\n"
    "           !(a >= uintBitsToFloat(0x33800000u) && a < uintBitsToFloat(0x33C00000u));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    vec4 edges = vec4(0.0);\n"
    "    bool inside = b0.x >= active_rect.x && b0.x + 4 <= active_rect.z && b0.y >= active_rect.y &&\n"
    "                  b0.y + 4 <= active_rect.w;\n"
    "    if (!inside)\n"
    "        for (int y = b0.y; y < b0.y + 4; ++y)\n"
    "            for (int x = b0.x; x < b0.x + 4; ++x)\n"
    "                if ((x < active_rect.x || x >= active_rect.z || y < active_rect.y || y >= active_rect.w) &&\n"
    "                    ((alone == 0 && texelFetch(drawn, ivec2(x, y), 0).a != 2.0) || gui_over(x, y)))\n"
    "                    edges = max(edges, vec4(x < active_rect.x, x >= active_rect.z, y < active_rect.y,\n"
    "                                            y >= active_rect.w));\n"
    "    color = edges;\n"
    "}\n";

/* Hades: Kodi's composite of a GUI sample of alpha g into the picture, its fragment's alpha a = g g
 * (discarded where g is 0), here for the alphas g of a table, one a pixel (cover_gui_blends()) */
#define GUI_BLEND_ALPHAS 32
static const char COVER_GUI_BLEND[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp uint alphas[32];\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    float g = uintBitsToFloat(alphas[int(gl_FragCoord.x)]);\n"
    "    if (g == 0.0)\n"
    "        discard;\n"
    "    color = vec4(1.0, 1.0, 1.0, g * g);\n"
    "}\n";

/* Hades: 6. The tiles of the GUI texture (DRAWN_TILE x DRAWN_TILE texels of it) that hold anything
 * drawn (an alpha above 0), in two draws that each take 4 x 4 texels of what they read for a
 * fragment: from the GUI texture (its alpha) to a quarter of its size, and from that (its red) to
 * the tiles. (One fragment for each tile, reading its 256 texels one after the other, took about 10
 * ms on an integrated Radeon.) A texel beyond the texture read is the last one of its row or column,
 * which is in the same 4 x 4. */
_Static_assert(DRAWN_TILE == 16, "pass 6 takes 4 x 4 twice");
static const char GUI_TILES[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D gui;\n"
    "uniform ivec2 gui_size;\n" /* of the texture read */
    "uniform int from_alpha;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    ivec2 last = gui_size - 1;\n"
    "    float most = 0.0;\n"
    "    for (int y = 0; y < 4; ++y)\n"
    "        for (int x = 0; x < 4; ++x) {\n"
    "            vec4 t = texelFetch(gui, min(b0 + ivec2(x, y), last), 0);\n"
    "            most = max(most, from_alpha != 0 ? t.a : t.r);\n"
    "        }\n"
    "    color = vec4(most > 0.0 ? 1.0 : 0.0);\n"
    "}\n";

/* Hades: 7. The tiles of the raster that the composite of that texture may draw on, one fragment
 * for each. The composite (Kodi's CompositeGui()) draws the whole texture over the whole raster, the
 * texture's rows the other way up (its last row on the first of the raster), sampling it with its
 * bilinear filter clamped to its edges: a raster pixel x, y takes the texels around
 * ((x + 0.5) w / 3840 - 0.5, h - 0.5 - (y + 0.5) h / 2160), and is drawn on only where one of them
 * has an alpha above 0. A tile takes the texels around those of all its pixels, DRAWN_MARGIN more on
 * every side, and is reachable where a tile of pass 6 among them holds anything drawn. */
static const char DRAWN[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D gui_tiles;\n"
    "uniform ivec2 gui_size;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 t = ivec2(gl_FragCoord.xy);\n"
    "    vec2 scale = vec2(gui_size) / vec2(3840.0, 2160.0);\n"
    "    float x0 = float(t.x * " DRAWN_STRING(DRAWN_TILE) ") + 0.5;\n"
    "    float x1 = float(min(t.x * " DRAWN_STRING(DRAWN_TILE) " + " DRAWN_STRING(DRAWN_TILE) ", 3840) - 1) + 0.5;\n"
    "    float y0 = float(t.y * " DRAWN_STRING(DRAWN_TILE) ") + 0.5;\n"
    "    float y1 = float(min(t.y * " DRAWN_STRING(DRAWN_TILE) " + " DRAWN_STRING(DRAWN_TILE) ", 2160) - 1) + 0.5;\n"
    "    int c0 = int(floor(x0 * scale.x - 0.5)) - " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int c1 = int(floor(x1 * scale.x - 0.5)) + 1 + " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int r0 = int(floor(float(gui_size.y) - 0.5 - y1 * scale.y)) - " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int r1 = int(floor(float(gui_size.y) - 0.5 - y0 * scale.y)) + 1 + " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    ivec2 last = gui_size - 1;\n"
    "    ivec2 g0 = clamp(ivec2(c0, r0), ivec2(0), last) / " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    ivec2 g1 = clamp(ivec2(c1, r1), ivec2(0), last) / " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    float drawn = 0.0;\n"
    "    for (int y = g0.y; y <= g1.y; ++y)\n"
    "        for (int x = g0.x; x <= g1.x; ++x)\n"
    "            drawn = max(drawn, texelFetch(gui_tiles, ivec2(x, y), 0).r);\n"
    "    color = vec4(drawn);\n"
    "}\n";

/* Hades: the GUI cache (dvbridge_source_gui_cache(), dvbridge_source.h). 6c, in place of 6 where it
 * is asked for: the blocks of the GUI texture, in two draws as 6 (4 x 4 texels, then 4 x 4 of those),
 * with in red what 6 writes (anything drawn), in green whether every texel is opaque (alpha 1), and
 * in blue whether one of them is not the texel it was at the frame before (prev, a copy that 6p
 * keeps): read for an opaque 4 x 4 only (only those are kept). A texel beyond the texture read is
 * the last one of its row or column, as for 6. */
static const char GUI_BLOCKS[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D gui;\n"
    "uniform highp sampler2D prev;\n"
    "uniform ivec2 gui_size;\n" /* of the texture read */
    "uniform int from_gui;\n"   /* 1: from the GUI texture and prev; 0: from the draw before */
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    ivec2 last = gui_size - 1;\n"
    "    float most = 0.0;\n"
    "    if (from_gui == 0) {\n"
    "        float opaque = 1.0, changed = 0.0;\n"
    "        for (int y = 0; y < 4; ++y)\n"
    "            for (int x = 0; x < 4; ++x) {\n"
    "                vec4 t = texelFetch(gui, min(b0 + ivec2(x, y), last), 0);\n"
    "                most = max(most, t.r);\n"
    "                opaque = min(opaque, t.g);\n"
    "                changed = max(changed, t.b);\n"
    "            }\n"
    "        color = vec4(most > 0.0 ? 1.0 : 0.0, opaque, changed, 0.0);\n"
    "        return;\n"
    "    }\n"
    "    bool opaque = true;\n"
    "    for (int y = 0; y < 4; ++y)\n"
    "        for (int x = 0; x < 4; ++x) {\n"
    "            float a = texelFetch(gui, min(b0 + ivec2(x, y), last), 0).a;\n"
    "            most = max(most, a);\n"
    "            opaque = opaque && a == 1.0;\n"
    "        }\n"
    "    bool changed = false;\n"
    "    if (opaque)\n"
    "        for (int y = 0; y < 4; ++y)\n"
    "            for (int x = 0; x < 4; ++x) {\n"
    "                ivec2 q = min(b0 + ivec2(x, y), last);\n"
    "                changed = changed || texelFetch(gui, q, 0) != texelFetch(prev, q, 0);\n"
    "            }\n"
    "    color = vec4(most > 0.0 ? 1.0 : 0.0, opaque ? 1.0 : 0.0, changed ? 1.0 : 0.0, 0.0);\n"
    "}\n";

/* Hades: 6p. prev made the GUI texture again where a block of 16 x 16 texels changed (a quad for
 * each block, outside the clip volume where it did not): the texels compared at the next frame */
static const char PREV_VERTEX[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D gui_tiles;\n"
    "uniform ivec2 gui_size;\n"
    "const int corner_x[6] = int[6](0, 1, 0, 0, 1, 1);\n"
    "const int corner_y[6] = int[6](0, 0, 1, 1, 0, 1);\n"
    "void main()\n"
    "{\n"
    "    int columns = (gui_size.x + " DRAWN_STRING(DRAWN_TILE) " - 1) / " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    int quad = gl_VertexID / 6, corner = gl_VertexID - quad * 6;\n"
    "    ivec2 t = ivec2(quad % columns, quad / columns);\n"
    "    if (texelFetch(gui_tiles, t, 0).b < 0.5) {\n"
    "        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    ivec2 a = t * " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    ivec2 b = min(a + " DRAWN_STRING(DRAWN_TILE) ", gui_size);\n"
    "    ivec2 q = ivec2(corner_x[corner] != 0 ? b.x : a.x, corner_y[corner] != 0 ? b.y : a.y);\n"
    "    gl_Position = vec4(vec2(q) / vec2(gui_size) * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char PREV_COPY[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform highp sampler2D gui;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    color = texelFetch(gui, ivec2(gl_FragCoord.xy), 0);\n"
    "}\n";

/* Hades: 7c, in place of 7 where the cache is asked for: the flag of 7 (red, the same expressions),
 * and of the tiles that may be kept (allowed, not in the first row of the raster, every block they
 * may read opaque and unchanged) those whose kept bytes hold (state) are copied (green) and the
 * others are packed into the cache (blue); and in a second target the state after the changes of
 * this frame (a tile that may read a block that changed holds nothing) */
static const char DECIDE[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D gui_tiles;\n"
    "uniform highp sampler2D state;\n"
    "uniform ivec2 gui_size;\n"
    "uniform int allowed;\n"
    "layout(location = 0) out vec4 color;\n"
    "layout(location = 1) out vec4 kept;\n"
    "void main()\n"
    "{\n"
    "    ivec2 t = ivec2(gl_FragCoord.xy);\n"
    "    vec2 scale = vec2(gui_size) / vec2(3840.0, 2160.0);\n"
    "    float x0 = float(t.x * " DRAWN_STRING(DRAWN_TILE) ") + 0.5;\n"
    "    float x1 = float(min(t.x * " DRAWN_STRING(DRAWN_TILE) " + " DRAWN_STRING(DRAWN_TILE) ", 3840) - 1) + 0.5;\n"
    "    float y0 = float(t.y * " DRAWN_STRING(DRAWN_TILE) ") + 0.5;\n"
    "    float y1 = float(min(t.y * " DRAWN_STRING(DRAWN_TILE) " + " DRAWN_STRING(DRAWN_TILE) ", 2160) - 1) + 0.5;\n"
    "    int c0 = int(floor(x0 * scale.x - 0.5)) - " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int c1 = int(floor(x1 * scale.x - 0.5)) + 1 + " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int r0 = int(floor(float(gui_size.y) - 0.5 - y1 * scale.y)) - " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    int r1 = int(floor(float(gui_size.y) - 0.5 - y0 * scale.y)) + 1 + " DRAWN_STRING(DRAWN_MARGIN) ";\n"
    "    ivec2 last = gui_size - 1;\n"
    "    ivec2 g0 = clamp(ivec2(c0, r0), ivec2(0), last) / " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    ivec2 g1 = clamp(ivec2(c1, r1), ivec2(0), last) / " DRAWN_STRING(DRAWN_TILE) ";\n"
    "    float drawn = 0.0, opaque = 1.0, changed = 0.0;\n"
    "    for (int y = g0.y; y <= g1.y; ++y)\n"
    "        for (int x = g0.x; x <= g1.x; ++x) {\n"
    "            vec4 f = texelFetch(gui_tiles, ivec2(x, y), 0);\n"
    "            drawn = max(drawn, f.r);\n"
    "            opaque = min(opaque, f.g);\n"
    "            changed = max(changed, f.b);\n"
    "        }\n"
    "    bool valid = texelFetch(state, t, 0).r > 0.5 && changed < 0.5;\n"
    "    bool can = allowed != 0 && t.y > 0 && opaque > 0.5 && changed < 0.5;\n"
    "    color = vec4(drawn, can && valid ? 1.0 : 0.0, can && !valid ? 1.0 : 0.0, 0.0);\n"
    "    kept = vec4(valid ? 1.0 : 0.0);\n"
    "}\n";

/* Hades: 9. Of the tiles packed into the cache (drawn as the tiled passes, mode 7, into a quarter of
 * the raster: a fragment for each 4 x 4 pixels), whether every pixel came out of the composite with
 * an alpha of exactly 1 (2 - a, a = 1: what was drawn over it is opaque), from the picture drawn over
 * (rows of the raster, as pass 4 reads it) */
static const char OPAQUE[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D drawn;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 b0 = ivec2(gl_FragCoord.xy) * 4;\n"
    "    bool opaque = true;\n"
    "    for (int y = 0; y < 4; ++y)\n"
    "        for (int x = 0; x < 4; ++x)\n"
    "            opaque = opaque && texelFetch(drawn, b0 + ivec2(x, y), 0).a == 1.0;\n"
    "    color = vec4(opaque ? 1.0 : 0.0);\n"
    "}\n";
/* ... and the state of each tile after this frame: a tile packed into the cache holds its bytes
 * where all of its 16 x 16 were; every other tile, as 7c left it */
static const char STATE[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D quarter;\n"
    "uniform highp sampler2D drawn_tiles;\n"
    "uniform highp sampler2D state;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 t = ivec2(gl_FragCoord.xy);\n"
    "    bool valid = texelFetch(state, t, 0).r > 0.5;\n"
    "    if (texelFetch(drawn_tiles, t, 0).b > 0.5) {\n"
    "        valid = true;\n"
    "        for (int y = 0; y < 4; ++y)\n"
    "            for (int x = 0; x < 4; ++x)\n"
    "                valid = valid && texelFetch(quarter, t * 4 + ivec2(x, y), 0).r > 0.5;\n"
    "    }\n"
    "    color = vec4(valid ? 1.0 : 0.0);\n"
    "}\n";
/* Hades: 10. The kept bytes, into the framebuffer (drawn as the tiled passes, mode 8): the cache holds
 * the rows of the raster */
static const char COPY[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D cache;\n"
    "uniform uint flip_y;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"
    "    color = texelFetch(cache, p, 0);\n"
    "}\n";
/* Hades: the check of the cache (dvbridge_source_gui_cache_check()): a tile copied whose bytes are
 * not those packed again (a fragment for each tile) */
static const char CHECK[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D cache;\n"
    "uniform highp sampler2D again;\n"
    "uniform highp sampler2D drawn_tiles;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 t = ivec2(gl_FragCoord.xy);\n"
    "    bool differ = false;\n"
    "    if (texelFetch(drawn_tiles, t, 0).g > 0.5)\n"
    "        for (int y = 0; y < " DRAWN_STRING(DRAWN_TILE) "; ++y)\n"
    "            for (int x = 0; x < " DRAWN_STRING(DRAWN_TILE) "; ++x) {\n"
    "                ivec2 p = t * " DRAWN_STRING(DRAWN_TILE) " + ivec2(x, y);\n"
    "                differ = differ || texelFetch(cache, p, 0).rgb != texelFetch(again, p, 0).rgb;\n"
    "            }\n"
    "    color = vec4(differ ? 1.0 : 0.0);\n"
    "}\n";
_Static_assert(DRAWN_TILE == 16 && 3840 % DRAWN_TILE == 0 && 2160 % DRAWN_TILE == 0,
               "the passes of the cache take tiles of 16 x 16 of the whole raster, 4 x 4 twice");

/* what the bytes kept in the cache were made with (see dvbridge_source.h) */
struct cache_key {
    struct dvbridge_source_params params;
    int level, gui_w, gui_h;
    uint64_t composite;
    /* Hades: the black lifted (dvbridge_source_black_lift()) */
    unsigned lift;
    /* Hades: and the curve of more brightness (dvbridge_source_brighter()) */
    unsigned bright[3];
};

struct texture {
    GLuint texture, framebuffer;
    int w, h;
};

/* the uniforms of COMMON, in a program that has them */
struct common_uniforms {
    GLint luma, rows, picture, active, black, code_scale, ycc_forward, lms_forward, offset, affine;
};
/* 9. Hades: the IPT tunnel (dvbridge_source_to_ipt()): the codes of a pixel of the composer's YCbCr
 * picture in IPT-PQ-c2, in floats; the luma of the picture (9a, a float a pixel) and its rows of
 * 4:2:2 (9b, as pass 2 lays them out), or both in one compute pass (9c). The chroma between the
 * pairs is Lanczos 6 in integers, the filter of pass 2. Outside the active picture nothing is read:
 * the transport is black there.
 *
 * PQ is read from two tables made once in double precision (ipt_tables()): no exp, log, power or
 * division in the shader, whose precision would then be that of each GPU's own functions.
 *  - The EOTF of each of R', G' and B': a quadratic in each cell of 1/4096 of [2^-6, 1] and of 1/256
 *    of each octave of [2^-22, 2^-6) (the cell from the bits of the float), 0 below 2^-22 (ST 2084
 *    gives 0 up to 2^-20.4). Against the EOTF in double precision over a dense sample, with the
 *    entries in float: within 6.2e-8 of Y (relative, where Y > 1e-6), 2.6e-5 of a code taken back
 *    to PQ.
 *  - The OETF of each of L, M and S: a quadratic in each cell of 1/128 of each octave of [2^-126, 2)
 *    (again from the bits of the float), its value at the start of the cell held as two floats (hi +
 *    lo); within 3.5e-6 of a code. L'M'S' are kept as hi and the rest, not added.
 *  - I from the hi and the rests; P and T from L' - M' and S' - M' (the rows of the inverse of
 *    YCCtoRGB that give them sum to 0), each the difference of the hi (exact where they are close)
 *    plus that of the rests: no difference of two values rounded in PQ, which the matrix of P and T
 *    would multiply.
 * Measured against the chain in double precision on 14 pictures of a profile 7 FEL stream, on
 * Mesa's software OpenGL ES: 0.008 % of the I, 0.007 % of the P and 0.005 % of the T one code off,
 * never more. Before, as ST 2084 writes it in floats: 0.58 %, 3.6 % and 0.97 %; with exp and log
 * written for float (libplacebo-9942's series, P and T from logarithms of ratios): 0.043 %, 0.029 %
 * and 0.036 %. What is left is the single precision of the matrices: the chain with PQ exact and
 * each matrix product rounded once to float, emulated on the processor, is off on 0.008 %, 0.007 %
 * and 0.001 % of them. */
/* Hades: the weights of the chroma between the pairs (dvbridge_source_filter(0.5): Lanczos 6 over
 * 2^14, -85, 348, -785, 1538, -3128, 10304, 10304, -3128, 1538, -785, 348, -85), each the difference
 * of hpos and hneg, one of them 0. The shaders hold them as constants and take the sums of the
 * positive and of the negative taps apart: every product is then of two values that a GPU knows to
 * be below 2^16 (a weight, and a code read as 16 bits), which it makes in one multiply-add at the
 * full rate (RDNA2: v_mad_u32_u16), where the product of a weight held in a uniform, of either sign,
 * by a code is a 32-bit multiply at a quarter of it (v_mul_lo_u32, 48 in an invocation of 9c). The
 * same integers: the sum of the twelve products is the difference of the two sums. The programs
 * are made only where dvbridge_source_filter() gives these weights (create_packer()). */
#define IPT_HPOS 0, 348, 0, 1538, 0, 10304, 10304, 0, 1538, 0, 348, 0
#define IPT_HNEG 85, 0, 785, 0, 3128, 0, 0, 3128, 0, 785, 0, 85
#define IPT_LIST2(...) #__VA_ARGS__
#define IPT_LIST(...) IPT_LIST2(__VA_ARGS__)
#define IPT_HEAD "#version 300 es\n" IPT_BODY
/* (Hades: and 9c, the compute form, after its own first line) */
#define IPT_BODY                                                                                  \
    "precision highp float;\n"                                                                    \
    "precision highp int;\n"                                                                      \
    "uniform highp sampler2D luma_plane;\n"                                                       \
    "uniform highp usampler2D chroma_rows;\n" /* pass 2: the YCbCr rows of 4:2:2 */               \
    "const float code_scale = 4096.0;\n" /* (12-bit codes only, dvbridge_source_to_ipt()) */      \
    "uniform mat3 ycc_src, to_lms, to_ipt;\n"                                                     \
    "uniform vec3 off_src;\n"                                                                     \
    "uniform ivec4 active_box;\n" /* x0, y0, x1, y1 of the active picture, in the picture */          \
    "uniform ivec2 pairs;\n"  /* the first and the last pair of the active picture */             \
    "const int hpos[12] = int[12](" IPT_LIST(IPT_HPOS) ");\n"                                     \
    "const int hneg[12] = int[12](" IPT_LIST(IPT_HNEG) ");\n"                                     \
    "uniform highp sampler2D eotf_table, oetf_table;\n" /* dvbridge_source_to_ipt() */            \
    /* the PQ EOTF of e in [0, 1] from eotf_table: a quadratic in each cell, of 1/4096 from 2^-6 on, */ \
    /* of 1/256 of an octave from 2^-22 to 2^-6 (cells 4096 on; e by the bits of its float), 0 below */ \
    /* (cell 0, all 0 (ipt_tables()): 0 whatever t is, so t needs no case of its own there) */      \
    "float eotf1(float e)\n"                                                                      \
    "{\n"                                                                                         \
    "    float f = e * 4096.0;\n"                                                                 \
    "    int ju = min(int(f), 4095);\n"                                                           \
    "    uint b = floatBitsToUint(e);\n"                                                          \
    "    bool uni = e >= 1.0 / 64.0, zero = e < 1.0 / 4194304.0;\n"                               \
    "    int j = uni ? ju : zero ? 0 : int(b >> 15u) - 22784;\n" /* 4096 - (105 << 8) */          \
    "    float t = uni ? f - float(ju) : float(b & 32767u) * (1.0 / 32768.0);\n"                  \
    "    vec4 q = texelFetch(eotf_table, ivec2(j & 255, j >> 8), 0);\n"                           \
    "    return q.x + t * (q.y + t * q.z);\n"                                                     \
    "}\n"                                                                                         \
    /* the PQ OETF of x from oetf_table: cells of 1/128 of an octave from 2^-126 to 2 (x by the bits */ \
    /* of its float), each its value at its start as hi + lo and a quadratic for the rest; below 2^-126 */ \
    /* (0, negative) PQ(0), cell 16383, whose quadratic is 0 (ipt_tables()): PQ(0) whatever t is, so */ \
    /* t needs no case of its own there. As (hi, rest), not added: L' - M' and S' - M' are taken from */ \
    /* the hi (exact where they are close) and the rests */                                       \
    "vec2 oetf1(float x)\n"                                                                       \
    "{\n"                                                                                         \
    "    float v = min(x, 1.99999988);\n"                                                         \
    "    uint b = floatBitsToUint(v);\n"                                                          \
    "    bool tiny = !(v > 0.0) || b < 8388608u;\n"                                               \
    "    int k = tiny ? 16383 : int(b >> 16u) - 128;\n"                                           \
    "    float t = float(b & 65535u) * (1.0 / 65536.0);\n"                                        \
    "    vec4 q = texelFetch(oetf_table, ivec2(k & 255, k >> 8), 0);\n"                           \
    "    return vec2(q.x, q.y + t * (q.z + t * q.w));\n"                                          \
    "}\n"                                                                                         \
    "uvec2 pair(int n, int r)\n"                                                                  \
    "{\n"                                                                                         \
    "    uvec4 t = texelFetch(chroma_rows, ivec2(clamp(n, pairs.x, pairs.y), r >> 1), 0);\n"      \
    "    return (r & 1) != 0 ? t.ba : t.rg;\n"                                                    \
    "}\n"                                                                                         \
    "float luma_at(ivec2 q)\n"                                                                    \
    "{\n"                                                                                         \
    "    return floor(texelFetch(luma_plane, q, 0).r * code_scale + 0.5);\n"                      \
    "}\n"                                                                                         \
    "vec3 linear_of(float y, vec2 c)\n"                                                           \
    "{\n"                                                                                         \
    "    vec3 e = clamp(ycc_src * (vec3(y, c) * (1.0 / code_scale) - off_src), 0.0, 1.0);\n"      \
    "    return vec3(eotf1(e.x), eotf1(e.y), eotf1(e.z));\n"                                      \
    "}\n"                                                                                         \
    /* L'M'S' of a pixel, as hi and rest */                                                       \
    "void pq_of(float y, vec2 c, out vec3 hi, out vec3 rest)\n"                                   \
    "{\n"                                                                                         \
    "    vec3 lms = to_lms * linear_of(y, c);\n"                                                  \
    "    vec2 l = oetf1(lms.x), m = oetf1(lms.y), s = oetf1(lms.z);\n"                            \
    "    hi = vec3(l.x, m.x, s.x);\n"                                                             \
    "    rest = vec3(l.y, m.y, s.y);\n"                                                           \
    "}\n"                                                                                         \
    "float i_of(vec3 hi, vec3 rest)\n"                                                            \
    "{\n"                                                                                         \
    "    float i = (to_ipt * hi).x + (to_ipt * rest).x;\n"                                        \
    "    return clamp(floor(i * 4096.0 + 0.5), 0.0, 4095.0);\n"                                   \
    "}\n"                                                                                         \
    /* P and T from L' - M' and S' - M' (the rows of the inverse of YCCtoRGB that give them sum to 0) */ \
    "uvec2 pt_of(vec3 hi, vec3 rest)\n"                                                           \
    "{\n"                                                                                         \
    "    mat3 ir = transpose(to_ipt);\n"                                                          \
    "    vec2 dp = vec2(hi.x - hi.y, hi.z - hi.y) + vec2(rest.x - rest.y, rest.z - rest.y);\n"    \
    "    vec2 pt = vec2(ir[1].x * dp.x + ir[1].z * dp.y, ir[2].x * dp.x + ir[2].z * dp.y);\n"     \
    "    return uvec2(clamp(floor(pt * 4096.0 + 0.5) + 2048.0, 0.0, 4095.0));\n"                  \
    "}\n"                                                                                         \
    "float ipt_i(float y, vec2 c)\n"                                                              \
    "{\n"                                                                                         \
    "    vec3 hi, rest;\n"                                                                        \
    "    pq_of(y, c, hi, rest);\n"                                                                \
    "    return i_of(hi, rest);\n"                                                                \
    "}\n"                                                                                         \
    "uvec2 ipt_pt(float y, vec2 c)\n"                                                             \
    "{\n"                                                                                         \
    "    vec3 hi, rest;\n"                                                                        \
    "    pq_of(y, c, hi, rest);\n"                                                                \
    "    return pt_of(hi, rest);\n"                                                               \
    "}\n"                                                                                         \
    /* (9c) I of the even pixel of a pair and the pair's P and T */                               \
    "float ipt_pair(float y, vec2 c, out uvec2 pt)\n"                                             \
    "{\n"                                                                                         \
    "    vec3 hi, rest;\n"                                                                        \
    "    pq_of(y, c, hi, rest);\n"                                                                \
    "    pt = pt_of(hi, rest);\n"                                                                 \
    "    return i_of(hi, rest);\n"                                                                \
    "}\n"                                                                                         \
    "bool active_at(int x, int y)\n"                                                              \
    "{\n"                                                                                         \
    "    return x >= active_box.x && x < active_box.z && y >= active_box.y && y < active_box.w;\n"                \
    "}\n"

/* 9a. I of each pixel; the chroma of an odd one from the pairs around it */
static const char IPT_LUMA[] =
    IPT_HEAD
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_FragCoord.xy);\n"
    "    if (!active_at(q.x, q.y)) {\n"
    "        color = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    int n = q.x >> 1;\n"
    "    vec2 c;\n"
    "    if ((q.x & 1) == 0) {\n"
    "        c = vec2(pair(n, q.y));\n"
    "    } else {\n"
    "        ivec2 accp = ivec2(0), accn = ivec2(0);\n"
    "        for (int k = 0; k < 12; k++) {\n"
    "            ivec2 t = ivec2(pair(n - 5 + k, q.y) & 0xFFFFu);\n"
    "            accp += hpos[k] * t;\n"
    "            accn += hneg[k] * t;\n"
    "        }\n"
    "        ivec2 acc = accp - accn;\n"
    "        c = vec2(clamp((acc + (1 << 13)) >> 14, ivec2(0), ivec2(4095)));\n"
    "    }\n"
    "    color = vec4(ipt_i(luma_at(q), c) * (1.0 / code_scale), 0.0, 0.0, 1.0);\n"
    "}\n";

/* 9b. P and T of each pair, from its even pixel; fragment (n, i): rows 2 i (rg) and 2 i + 1 (ba) */
static const char IPT_ROWS[] =
    IPT_HEAD
    "uniform int rows;\n"
    "out uvec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_FragCoord.xy);\n"
    "    uvec4 out_ = uvec4(0u);\n"
    "    for (int k = 0; k < 2; k++) {\n"
    "        int r = 2 * q.y + k, x = 2 * q.x;\n"
    "        if (r < rows && active_at(x, r)) {\n"
    "            uvec2 pt = ipt_pt(luma_at(ivec2(x, r)), vec2(pair(q.x, r)));\n"
    "            if (k == 0) out_.rg = pt; else out_.ba = pt;\n"
    "        }\n"
    "    }\n"
    "    color = out_;\n"
    "}\n";

/* 9c. Hades: pass 9 as one compute pass (where the GL makes it and the compute forms are asked for,
 * dvbridge_source_compute_rows()). 9a and 9b take the chain of the even pixel of a pair twice, I in
 * 9a and P and T in 9b, and in 9a the even and the odd pixels of a group of invocations run both
 * sides of its branch (the filter of the odd one); here an invocation makes a texel of 9b's rows,
 * the two pairs of rows 2 i and 2 i + 1: the chain of each pixel once (the even one gives its I and
 * its pair's P and T, ipt_pair()), the odd pixels' chroma from one fetch of each of the 12 texels
 * of the filter (both rows are in it), and no branch between the pixels. The same functions on the
 * same codes, and the same integer sums: the same bytes as 9a and 9b, measured with the software
 * bridge on the 14 pictures of the profile 7 FEL stream. */
#define IPT_GROUP 8
_Static_assert(IPT_GROUP == 8, "the compute form of pass 9 is written for workgroups of 8 x 8");
static const char IPT_COMPUTE[] =
    "#version 310 es\n"
    IPT_BODY
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(r32f, binding = 0) writeonly uniform highp image2D luma_out;\n"
    "layout(rgba16ui, binding = 1) writeonly uniform highp uimage2D rows_out;\n"
    "uniform int rows;\n" /* of the picture */
    "uniform ivec3 size;\n" /* the texels of the rows (x, y) and the width of the picture (z) */
    "void main()\n"
    "{\n"
    "    ivec2 q = ivec2(gl_GlobalInvocationID.xy);\n"
    "    if (q.x >= size.x || q.y >= size.y)\n"
    "        return;\n"
    /* the chroma of the odd pixels of rows 2 q.y (xy) and 2 q.y + 1 (zw), as 9a makes it */
    "    ivec4 accp = ivec4(0), accn = ivec4(0);\n"
    "    for (int k = 0; k < 12; k++) {\n"
    "        ivec4 t = ivec4(texelFetch(chroma_rows, ivec2(clamp(q.x - 5 + k, pairs.x, pairs.y), q.y), 0)\n"
    "                        & 0xFFFFu);\n"
    "        accp += hpos[k] * t;\n"
    "        accn += hneg[k] * t;\n"
    "    }\n"
    "    ivec4 acc = accp - accn;\n"
    "    ivec4 odd = clamp((acc + (1 << 13)) >> 14, ivec4(0), ivec4(4095));\n"
    "    uvec4 even = texelFetch(chroma_rows, ivec2(clamp(q.x, pairs.x, pairs.y), q.y), 0);\n"
    "    uvec4 out_ = uvec4(0u);\n"
    "    for (int h = 0; h < 2; h++) {\n"
    "        int r = 2 * q.y + h, x = 2 * q.x;\n"
    "        if (r >= rows)\n"
    "            break;\n"
    "        float i0 = 0.0, i1 = 0.0;\n"
    "        if (active_at(x, r)) {\n"
    "            uvec2 pt;\n"
    "            i0 = ipt_pair(luma_at(ivec2(x, r)), vec2(h == 0 ? even.rg : even.ba), pt)\n"
    "                 * (1.0 / code_scale);\n"
    "            if (h == 0) out_.rg = pt; else out_.ba = pt;\n"
    "        }\n"
    "        if (active_at(x + 1, r))\n"
    "            i1 = ipt_i(luma_at(ivec2(x + 1, r)), vec2(h == 0 ? odd.xy : odd.zw))\n"
    "                 * (1.0 / code_scale);\n"
    "        imageStore(luma_out, ivec2(x, r), vec4(i0, 0.0, 0.0, 1.0));\n"
    "        if (x + 1 < size.z)\n"
    "            imageStore(luma_out, ivec2(x + 1, r), vec4(i1, 0.0, 0.0, 1.0));\n"
    "    }\n"
    "    imageStore(rows_out, q, out_);\n"
    "}\n";

static const char *const COMMON_NAMES[] = {"luma_plane", "chroma_rows", "picture_rect",
    "active_rect", "black", "code_scale", "ycc_forward", "lms_forward", "ycc_offset", "affine"};

/* the uniforms of pass 4 besides COMMON's (Hades: in either of its forms) */
struct pack_uniforms {
    GLint drawn, has_layer, code_max, ycc_inverse, lms_inverse, words, count, flip, lift, bright;
};

struct dvbridge_source_packer {
    GLuint pack, picture, resite, rows, rows_inner, cover, vao, sampler;
    struct texture resited, chroma, edges;
    GLint cover_drawn, cover_active;
    /* Hades: the second draw of pass 5, and what the first leaves it */
    GLuint cover_blocks;
    GLint cover_quads;
    /* Hades: pass 5 for a frame whose GUI the packer of the converted transport composites (COVER_GUI,
     * dvbridge_source_cover_gui()); 0 where it was not made */
    GLuint cover_gui;
    /* Hades (3.0.1): it leaves the edges of the composite on this GPU, to the last bit of a faint alpha */
    bool cover_gui_exact;
    GLint cg_drawn, cg_gui, cg_active, cg_alone;
    struct texture cover_quarter;
    /* Hades: the texels of the edges that dvbridge_source_cover() reads back */
    uint8_t cover_read[COVER_COLUMNS * COVER_ROWS * 4];
    /* Hades: what is drawn over (passes 6 and 7: dvbridge_source_drawn()). gui: the texture that the
     * next picture will have composited over it, and its size (0: not known). tiles holds the tiles
     * that it may reach, and tiles_mode says how passes 3, 4 and 5 take them: 0 not at all, 1 the
     * picture is in those tiles only (and nothing is drawn over it elsewhere). */
    GLuint gui_tiles_program, drawn_program;
    GLint gt_gui, gt_size, gt_alpha, dr_tiles, dr_size;
    GLint pc_tiles, pc_mode, cc_tiles, cc_mode, cv_tiles, cv_mode, pc_flip, cc_flip;
    struct texture gui_quarter, gui_tiles, tiles;
    bool drawn_usable; /* passes 6 and 7 were made */
    unsigned gui;
    int gui_w, gui_h;
    int tiles_mode;
    /* what the rows of `chroma` are of (dvbridge_source_rows()) */
    bool rows_made;
    int rows_of[8];
    struct common_uniforms pc, cc; /* of pass 4 and of pass 3 */
    struct pack_uniforms u;
    /* Hades: pass 4 with the GUI read in place (PACK_GUI, dvbridge_source_gui_in_place()): its program
     * and uniforms (gc, g); the GUI white asked for the next picture (0: not asked); inplace: the last
     * picture is to be packed so (pass 3 was not drawn, and nothing is to be composited over it), with
     * the GUI texture, its size and white; inplace_failed: a pack so failed on this GPU (never again). */
    GLuint pack_gui;
    struct common_uniforms gc;
    /* Hades: PACK_GUI was made with quad operations (PAIR_CODES, dvbridge_source_quad()) */
    bool quad_gui;
    struct {
        GLint has_layer, code_max, ycc_inverse, lms_inverse, words, count, flip, gui, peak, gamma,
            tiles, mode, tflip, lift, bright;
    } g;
    /* Hades: (and the GUI's tone curve, asked with its white) */
    float inplace_asked, inplace_peak, inplace_gamma_asked, inplace_gamma;
    bool inplace, inplace_failed;
    /* Hades: the black lifted in pass 4 (dvbridge_source_black_lift()) */
    unsigned lift;
    /* Hades: the curve of more brightness in pass 4 (dvbridge_source_brighter()) */
    unsigned bright[3];
    unsigned inplace_gui;
    /* Hades: pass 8, its uniforms, the codes that it writes, and the form of pass 4 that takes them
     * (pack_pairs: its uniforms w, wc and those of w_more). Both programs or neither: where one of
     * them cannot be made, pass 4 is PACK alone and converts the pixels drawn over itself, as it did
     * before pass 8. pairs_missed: the last dvbridge_source_pack() would have taken pass 8 and did
     * not (dvbridge_source_pairs_missed()). */
    GLuint pairs_program, pack_pairs;
    struct common_uniforms qc, wc;
    struct {
        GLint drawn, code_max, ycc_inverse, lms_inverse, tiles, mode, flip, apart;
    } q;
    /* Hades: level 1 of the conversion under the GUI: pass 8 that takes the picture under each
     * pixel from pass 3 (PAIRS_CORR) and the pass 3 that writes it (PICTURE_CORR), both or none and
     * with pass 8 only; the corrections and their framebuffer with the picture, made when a picture
     * is drawn at that level and freed by dvbridge_source_gui_release(). */
    GLuint pairs_corr, picture_corr, corrections_fbo;
    struct common_uniforms q1c;
    struct {
        GLint drawn, code_max, ycc_inverse, lms_inverse, tiles, mode, flip, apart, corrections;
    } q1;
    struct common_uniforms rc;
    struct {
        GLint tiles, mode, flip, ycc_inverse, lms_inverse;
    } r_more;
    struct texture corrections;
    /* Hades: level 2, the simplified rounding under the GUI (PICTURE_FLAG and PAIRS_SIMPLE, both or
     * none and with level 1 only; the flags and their framebuffer with the picture, as the
     * corrections) */
    GLuint picture_flag, pairs_simple, flags_fbo;
    struct texture flags;
    struct common_uniforms fc, sc;
    struct {
        GLint tiles, mode, flip;
    } f_more;
    struct {
        GLint drawn, code_max, ycc_inverse, lms_inverse, tiles, mode, flip, flags;
    } s_more;
    /* Hades: the level asked for (gui_level), the one pass 3 drew the last picture of
     * dvbridge_source_picture() at, wherever pass 8 reads it (picture_level: 0 where it did not, or
     * not everywhere), and the one pass 8 drew the last frame packed at (drawn_level: 0 where pass 8
     * was not drawn) */
    int gui_level, picture_level, drawn_level;
    struct pack_uniforms w;
    struct {
        GLint pairs, pairs_made, tiles, mode, flip;
    } w_more;
    struct texture pairs;
    bool pairs_missed;
    struct {
        GLint chroma, code_scale, taps, first, last_col, weights;
    } h;
    struct {
        GLint chroma, chroma_read, scale, lo, code_top, weights, last_row, needed;
    } v, vi; /* (vi: of rows_inner, which has no last_row and no needed) */
    /* Hades: a picture that is scaled (dvbridge_source_scale()): passes 1s, 2s and 3s and their
     * uniforms (all three or none: without them a scaled picture goes converted, as before); the
     * tables of the luma columns, the luma rows, the chroma columns and the chroma rows, and what they
     * were made for (scale_of); the columns of the luma and of the chroma, and the luma scaled */
    GLuint scale_columns, scale_luma_rows, scale_chroma_rows;
    struct {
        GLint plane, table, code_scale, last_col, guard, code_top;
    } sc_cols;
    struct {
        GLint columns, table, code_scale, last_row, code_max;
    } sc_luma;
    struct {
        GLint columns, table, last_row, code_max, rows;
    } sc_chroma;
    GLuint tables[4];
    int table_rows[4];
    bool scale_made;
    float scale_of[18];
    int *table_data;
    struct texture luma_columns, chroma_columns, scaled_luma;
    /* Hades: the same for a picture made larger that packs its own luma (FEW_LUMA_COLUMNS and those after it): the
     * programs, all four or none (then the ones above draw it), with their uniforms; the tables; whether those of
     * the last picture are such (few), and whether its luma was left in these columns (few_left) */
    GLuint few_program[3]; /* the columns of the luma and of the chroma, the rows of the chroma */
    struct {
        GLint plane, table, code_scale, last_line, guard, code_top;
    } few_cols[2];
    struct {
        GLint columns, table, last_texel, code_max;
    } few_rows;
    GLuint few_table[4];
    int few_table_rows[4];
    bool few, few_left;
    struct texture few_luma, few_chroma;
    /* Hades: pass 4 that makes its own luma (PACK_CODES, PACK_LAYER, PACK_ROWS; all three or none, and none after a
     * pack so failed on this GPU; PACK_ROWS_FEW with few_program): the program for the whole raster and the one for the
     * inside of the picture (DVBRIDGE_SOURCE_INNER), with their uniforms, -1 those that a program does not have; and of
     * a picture that is scaled, whether the next one leaves its luma (leave_luma) and the rows of the columns that the
     * last one left so (luma_left, 0: none) */
    struct own_program {
        GLuint program;
        GLint luma, chroma, table, base_scale, base_max, layer, last, code_max; /* the luma's */
        GLint place;                                                            /* of the inside */
        GLint picture, active, black, words, count, flip, lift, bright;         /* of the whole */
    } own[4][2];
    bool own_failed, leave_luma;
    int luma_left;
    /* Hades: the GUI cache (dvbridge_source_gui_cache()): asked for, its programs made (none of them
     * or all), the key of the composite of the next picture, and check. ctiles: the tiles with what
     * 7c decided (in place of tiles, of which it holds the flag); tiles_texture: the tiles that the
     * tiled passes read this frame. state[state_now]: the tiles whose bytes the cache holds, the
     * other one a target of the passes that change it. key: what those bytes were made with
     * (key_valid). cache_frame: the passes of this frame's picture took the cache (and skipped the
     * tiles copied, unless check). cache_level: the level of the conversion under the GUI that its
     * picture was drawn at. stats: of the last pack (dvbridge_source_gui_cache_tiles()). */
    bool cache_wanted, cache_usable, cache_check, cache_frame, key_valid, stats_valid;
    uint64_t drawn_key;
    GLuint blocks_program, prev_program, decide_program, opaque_program, state_program, copy_program,
        check_program, decide_fbo[2];
    struct {
        GLint gui, prev, size, from_gui;
    } bk;
    struct {
        GLint tiles, size;
    } pv;
    GLint pv_gui, dc_tiles, dc_state, dc_size, dc_allowed, op_drawn, op_tiles, op_mode, op_flip,
        st_quarter, st_tiles, st_state, cp_cache, cp_flip, cp_tiles, cp_mode, cp_tflip, ck_cache,
        ck_again, ck_tiles;
    struct texture gui_prev, blocks_quarter, blocks, ctiles, state[2], opaque_quarter, cache, again,
        differ;
    GLuint tiles_texture;
    /* Hades: the read-back of the tile mask (dvbridge_source_tiles_request()): the framebuffer that
       the
     * tiles are attached to for it, the buffer it is read into, the fence of that read, the serial
     * of
     * the request that waits */
    GLuint tr_framebuffer, tr_buffer;
    GLsync tr_fence;
    unsigned tr_serial;
    int state_now, cache_level;
    struct cache_key key;
    unsigned stats[4];
    /* Hades: the IPT tunnel (pass 9, dvbridge_source_to_ipt()): its programs and their uniforms (both
     * or neither), the luma and the rows it writes, and whether the rows of the passes after it are
     * those (rows_ipt: set by it, cleared by dvbridge_source_rows() and dvbridge_source_scale()) */
    GLuint ipt_luma_program, ipt_rows_program;
    struct ipt_uniforms {
        GLint luma, rows, ycc_src, to_lms, to_ipt, off_src, active, pairs, eotf, oetf;
    } il, ir;
    GLint ir_rows;
    struct texture ipt_luma, ipt_rows;
    /* Hades: the PQ tables of pass 9 (ipt_tables()), made at its first picture */
    GLuint ipt_eotf, ipt_oetf;
    bool rows_ipt;
    /* Hades: pass 9 as one compute pass (9c): its program and uniforms (those of 9a, in their order,
     * and rows and size), whether it failed on this GPU (it is not tried again: 9a and 9b make the
     * codes), and whether it made the last codes */
    GLuint ipt_compute;
    struct ipt_uniforms ic;
    GLint ic_rows, ic_size;
    bool ipt_compute_failed, ipt_computed;
    /* Hades: pass 2 as a compute shader (2c, dvbridge_source_compute_rows()): its program and its
     * uniforms (those of pass 2, in its order, and the size of the rows), whether it is asked for,
     * whether it failed on this GPU (it is not tried again: pass 2 makes the rows), and whether it
     * made the last rows */
    GLuint rows_compute;
    struct {
        GLint chroma, chroma_read, chroma_shift, lo, span, taps0, first0, taps1, first1, last_row,
            code_max, weights0, weights1, needed;
    } vc;
    GLint vc_size;
    bool compute_rows, fragment_rows, compute_failed, rows_computed;
};

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        fprintf(stderr, "DV source transport shader: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

/* the program of two shaders, which are deleted; 0 where one is, or where they do not link */
static GLuint link_stages(GLuint vs, GLuint fs)
{
    GLuint program = 0;
    if (vs && fs) {
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return program;
}

static GLuint link_with(const char *vertex, const char *fragment)
{
    GLuint vs = compile(GL_VERTEX_SHADER, vertex), fs = compile(GL_FRAGMENT_SHADER, fragment);
    return link_stages(vs, fs);
}

static GLuint link(const char *fragment)
{
    return link_with(VERTEX, fragment);
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

/* Hades: a compute program (OpenGL ES 3.1), or 0 where the GL is older or does not make it */
static GLuint link_compute(const char *source)
{
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    while (glGetError() != GL_NO_ERROR) {
    }
    if (major < 3 || (major == 3 && minor < 1))
        return 0;
    GLuint cs = compile(GL_COMPUTE_SHADER, source);
    GLuint program = 0;
    if (cs) {
        program = glCreateProgram();
        glAttachShader(program, cs);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(cs);
    return program;
}

/* the locations of the uniforms of a program, in the order of their names; false if one is missing */
static bool locate(GLuint program, GLint *out, const char *const *names, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if ((out[i] = glGetUniformLocation(program, names[i])) < 0)
            return false;
    return true;
}

/* Hades: a shader whose first line, #version 300 es, is replaced by first; 0 where it does not
 * compile (not reported: link_quad() is tried before the form as written) */
static GLuint compile_first(GLenum type, const char *source, const char *first)
{
    static const char written[] = "#version 300 es\n";
    if (strncmp(source, written, sizeof(written) - 1))
        return 0;
    const char *parts[2] = {first, source + sizeof(written) - 1};
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 2, parts, NULL);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

/* Hades: a program of pass 4 made with the quad operations of GL_KHR_shader_subgroup (PAIR_CODES):
 * both stages as ESSL 3.10, the version that the subgroup extensions need in Mesa (shaders of two ES
 * versions do not link), as the packer of the converted transport makes its own
 * (dvbridge_gl_pack.c). 0 where it is not made: the caller makes it as it is written. */
static GLuint link_quad(const char *vertex, const char *fragment)
{
    static const char version[] = "#version 310 es\n";
    static const char prelude[] = "#version 310 es\n"
                                  "#extension GL_KHR_shader_subgroup_basic : require\n"
                                  "#extension GL_KHR_shader_subgroup_quad : require\n"
                                  "#define DVBRIDGE_SOURCE_QUAD 1\n";
    GLuint vs = compile_first(GL_VERTEX_SHADER, vertex, version);
    GLuint fs = vs ? compile_first(GL_FRAGMENT_SHADER, fragment, prelude) : 0;
    GLuint program = link_stages(vs, fs);
    dvbridge_gl_drain_errors();
    return program;
}

/* Hades: a program with DVBRIDGE_SOURCE_INNER, for the inside of what it draws, where nothing is asked about edges */
static GLuint link_inner(const char *fragment)
{
    return link_stages(compile(GL_VERTEX_SHADER, VERTEX),
                       compile_first(GL_FRAGMENT_SHADER, fragment, "#version 300 es\n"
                                                                   "#define DVBRIDGE_SOURCE_INNER 1\n"));
}

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

/* Hades: the two programs of a form of pass 4 that makes its own luma; last: a uniform that only this form has. Both or
 * false (own_destroy() what is there) */
static bool own_program(struct own_program own[2], const char *text, const char *last)
{
    for (int i = 0; i < 2; ++i) {
        const GLuint program = own[i].program = i ? link_inner(text) : link(text);
        if (!program)
            return false;
#define AT(NAME) glGetUniformLocation(program, NAME)
        own[i] = (struct own_program){.program = program, .luma = AT("luma_plane"), .chroma = AT("chroma_rows"),
            .table = larger(AT("luma_table"), AT("table")), .base_scale = AT("base_scale"), .base_max = AT("base_max"),
            .layer = AT("layer_plane"), .last = larger(AT("last_row"), AT("last_texel")), .code_max = AT("code_max"),
            .place = AT("place"), .picture = AT("picture_rect"), .active = AT("active_rect"), .black = AT("black"),
            .words = AT("metadata_words"), .count = AT("packet_count"), .flip = AT("flip_y"), .lift = AT("black_lift"),
            .bright = AT("brighter")};
        if (own[i].luma < 0 || own[i].chroma < 0 || own[i].table < 0 || AT(last) < 0 ||
            (i ? own[i].place < 0 : own[i].picture < 0 || own[i].active < 0 || own[i].black < 0 || own[i].words < 0 ||
                                    own[i].count < 0 || own[i].flip < 0 || own[i].lift < 0 || own[i].bright < 0))
            return false;
#undef AT
    }
    return true;
}

static void own_destroy(struct own_program own[2])
{
    glDeleteProgram(own[0].program);
    glDeleteProgram(own[1].program);
    memset(own, 0, 2 * sizeof(*own));
}

static struct dvbridge_source_packer *create_packer(bool allow_quad);
static bool cover_gui_blends(void);

struct dvbridge_source_packer *dvbridge_source_packer_create(void)
{
    return create_packer(true);
}

struct dvbridge_source_packer *dvbridge_source_packer_create_plain(void)
{
    return create_packer(false);
}

unsigned dvbridge_source_quad(const struct dvbridge_source_packer *p)
{
    return p && p->quad_gui ? 2u : 0u;
}

static struct dvbridge_source_packer *create_packer(bool allow_quad)
{
    struct dvbridge_source_packer *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    GLint previous = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
    static const char *const pack[] = {"drawn", "has_layer", "code_max", "ycc_inverse",
        "lms_inverse", "metadata_words", "packet_count", "flip_y", "black_lift", "brighter"};
    static const char *const pairs[] = {"drawn", "code_max", "ycc_inverse", "lms_inverse",
        "drawn_tiles", "tiles_mode", "tiles_flip", "apart"};
    static const char *const pairs_corr[] = {"drawn", "code_max", "ycc_inverse", "lms_inverse",
        "drawn_tiles", "tiles_mode", "tiles_flip", "apart", "corrections"};
    static const char *const pack_pairs[] = {"pairs", "pairs_made", "drawn_tiles", "tiles_mode",
                                             "tiles_flip"};
    static const char *const picture_corr[] = {"drawn_tiles", "tiles_mode", "tiles_flip",
                                               "ycc_inverse", "lms_inverse"};
    static const char *const picture_flag[] = {"drawn_tiles", "tiles_mode", "tiles_flip"};
    static const char *const pairs_simple[] = {"drawn", "code_max", "ycc_inverse", "lms_inverse",
        "drawn_tiles", "tiles_mode", "tiles_flip", "flags"};
    static const char *const resite[] = {"chroma_plane", "code_scale", "taps", "first", "last_col",
                                         "weights"};
    static const char *const rows[] = {"chroma_plane", "chroma_read", "scale", "lo", "code_top", "weights",
        "last_row", "needed"};
    static const char *const rows_compute[] = {"chroma_plane", "chroma_read", "chroma_shift", "lo", "span",
        "taps0", "first0", "taps1", "first1", "last_row", "code_max", "weights0", "weights1",
        "needed"};
    _Static_assert(sizeof(struct common_uniforms) == COUNT(COMMON_NAMES) * sizeof(GLint),
                   "common uniforms");
    _Static_assert(sizeof(p->u) == COUNT(pack) * sizeof(GLint), "pack uniforms");
    _Static_assert(sizeof(p->h) == COUNT(resite) * sizeof(GLint), "resite uniforms");
    _Static_assert(sizeof(p->v) == COUNT(rows) * sizeof(GLint), "rows uniforms");
    _Static_assert(sizeof(p->q) == COUNT(pairs) * sizeof(GLint), "pairs uniforms");
    _Static_assert(sizeof(p->q1) == COUNT(pairs_corr) * sizeof(GLint), "pairs_corr uniforms");
    _Static_assert(sizeof(p->w_more) == COUNT(pack_pairs) * sizeof(GLint), "pack_pairs uniforms");
    _Static_assert(sizeof(p->r_more) == COUNT(picture_corr) * sizeof(GLint), "picture_corr uniforms");
    _Static_assert(sizeof(p->f_more) == COUNT(picture_flag) * sizeof(GLint), "picture_flag uniforms");
    _Static_assert(sizeof(p->s_more) == COUNT(pairs_simple) * sizeof(GLint), "pairs_simple uniforms");
    /* (Hades: passes 3 and 4 over the raster or over its tiles) */
    p->pack = link_with(TILED_VERTEX, PACK);
    /* (Hades: PACK_GUI below with quad operations where they are made: PAIR_CODES) */
    const bool quad_ops = allow_quad && dvbridge_gl_fragment_quad();
    p->picture = link_with(TILED_VERTEX, PICTURE);
    p->resite = link(RESITE);
    p->rows = link(ROWS);
    p->rows_inner = link_inner(ROWS);
    p->cover = link(COVER);
    p->cover_drawn = p->cover ? glGetUniformLocation(p->cover, "drawn") : -1;
    p->cover_active = p->cover ? glGetUniformLocation(p->cover, "active_rect") : -1;
    p->cover_blocks = link(COVER_BLOCKS);
    p->cover_quads = p->cover_blocks ? glGetUniformLocation(p->cover_blocks, "quads") : -1;
    /* Hades: (without it the packer of the converted transport does not composite the GUI of standard
     * Dolby Vision as it packs where the level 5 block is measured, dvbridge_source_can_cover_gui(); nor
     * where this GPU's blend does not round as its bounds say) */
    p->cover_gui = link(COVER_GUI);
    p->cg_drawn = p->cover_gui ? glGetUniformLocation(p->cover_gui, "drawn") : -1;
    p->cg_gui = p->cover_gui ? glGetUniformLocation(p->cover_gui, "gui") : -1;
    p->cg_active = p->cover_gui ? glGetUniformLocation(p->cover_gui, "active_rect") : -1;
    p->cg_alone = p->cover_gui ? glGetUniformLocation(p->cover_gui, "alone") : -1;
    if (p->cg_drawn < 0 || p->cg_gui < 0 || p->cg_active < 0 || p->cg_alone < 0) {
        glDeleteProgram(p->cover_gui);
        p->cover_gui = 0;
    }
    p->cover_gui_exact = p->cover_gui && cover_gui_blends();
    /* Hades: passes 6 and 7, and how 3, 4 and 5 take their tiles */
    p->gui_tiles_program = link(GUI_TILES);
    p->drawn_program = link(DRAWN);
    GLint *const slots[][2] = {{&p->pc_tiles, &p->pc_mode}, {&p->cc_tiles, &p->cc_mode},
                               {&p->cv_tiles, &p->cv_mode}};
    const GLuint with_tiles[] = {p->pack, p->picture, p->cover};
    bool found = true;
    for (unsigned i = 0; i < COUNT(with_tiles); ++i) {
        *slots[i][0] = with_tiles[i] ? glGetUniformLocation(with_tiles[i], "drawn_tiles") : -1;
        *slots[i][1] = with_tiles[i] ? glGetUniformLocation(with_tiles[i], "tiles_mode") : -1;
        found = found && *slots[i][0] >= 0 && *slots[i][1] >= 0;
    }
    p->pc_flip = p->pack ? glGetUniformLocation(p->pack, "tiles_flip") : -1;
    p->cc_flip = p->picture ? glGetUniformLocation(p->picture, "tiles_flip") : -1;
    found = found && p->pc_flip >= 0 && p->cc_flip >= 0;
    /* (without passes 6 and 7 what is drawn over is not known: the whole picture, as before) */
    p->gt_gui = p->gui_tiles_program ? glGetUniformLocation(p->gui_tiles_program, "gui") : -1;
    p->gt_size = p->gui_tiles_program ? glGetUniformLocation(p->gui_tiles_program, "gui_size") : -1;
    p->gt_alpha = p->gui_tiles_program ? glGetUniformLocation(p->gui_tiles_program, "from_alpha") : -1;
    p->dr_tiles = p->drawn_program ? glGetUniformLocation(p->drawn_program, "gui_tiles") : -1;
    p->dr_size = p->drawn_program ? glGetUniformLocation(p->drawn_program, "gui_size") : -1;
    p->drawn_usable = p->gt_gui >= 0 && p->gt_size >= 0 && p->gt_alpha >= 0 && p->dr_tiles >= 0 &&
                      p->dr_size >= 0;
    if (!p->pack || !p->picture || !p->resite || !p->rows || !p->cover || p->cover_drawn < 0 ||
        p->cover_active < 0 || !p->cover_blocks || p->cover_quads < 0 || !found ||
        !locate(p->pack, &p->pc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
        !locate(p->picture, &p->cc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
        !locate(p->pack, &p->u.drawn, pack, COUNT(pack)) ||
        !locate(p->resite, &p->h.chroma, resite, COUNT(resite)) ||
        !locate(p->rows, &p->v.chroma, rows, COUNT(rows)) ||
        !p->rows_inner || !locate(p->rows_inner, &p->vi.chroma, rows, COUNT(rows) - 2)) {
        glUseProgram(previous);
        dvbridge_source_packer_destroy(p);
        return NULL;
    }
    /* Hades: pass 8 and the form of pass 4 that takes its codes, after the rest, which they do not
     * change: both or neither, so that a GPU that cannot make one of them has the packer it had
     * before them (said once here; Kodi's log says it of a stream that would take them, through
     * dvbridge_source_pairs_missed()) */
    p->pairs_program = link_with(TILED_VERTEX, PAIRS);
    p->pack_pairs = link_with(TILED_VERTEX, PACK_PAIRS);
    if (!p->pairs_program || !p->pack_pairs ||
        !locate(p->pairs_program, &p->qc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
        !locate(p->pairs_program, &p->q.drawn, pairs, COUNT(pairs)) ||
        !locate(p->pack_pairs, &p->wc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
        !locate(p->pack_pairs, &p->w.drawn, pack, COUNT(pack)) ||
        !locate(p->pack_pairs, &p->w_more.pairs, pack_pairs, COUNT(pack_pairs))) {
        glDeleteProgram(p->pairs_program);
        glDeleteProgram(p->pack_pairs);
        p->pairs_program = p->pack_pairs = 0;
        fprintf(stderr, "DV source transport: the pass that converts the pixels drawn over a "
                        "profile 5 picture once could not be made; they are converted as before\n");
    }
    /* Hades: the levels of the conversion under the GUI, each with the one below it only, and each
     * with both of its programs or none (then the levels above are not drawn, whatever is asked):
     * level 1, the corrections of pass 3 */
    if (p->pairs_program) {
        p->pairs_corr = link_with(TILED_VERTEX, PAIRS_CORR);
        p->picture_corr = link_with(TILED_VERTEX, PICTURE_CORR);
        if (!p->pairs_corr || !p->picture_corr ||
            !locate(p->pairs_corr, &p->q1c.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
            !locate(p->pairs_corr, &p->q1.drawn, pairs_corr, COUNT(pairs_corr)) ||
            !locate(p->picture_corr, &p->rc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
            !locate(p->picture_corr, &p->r_more.tiles, picture_corr, COUNT(picture_corr))) {
            glDeleteProgram(p->pairs_corr);
            glDeleteProgram(p->picture_corr);
            p->pairs_corr = p->picture_corr = 0;
            fprintf(stderr, "DV source transport: the conversion under the GUI with the picture under "
                            "each pixel from pass 3 could not be made; it is converted as before\n");
        }
    }
    /* ... level 2, the simplified rounding */
    if (p->pairs_corr) {
        p->picture_flag = link_with(TILED_VERTEX, PICTURE_FLAG);
        p->pairs_simple = link_with(TILED_VERTEX, PAIRS_SIMPLE);
        if (!p->picture_flag || !p->pairs_simple ||
            !locate(p->picture_flag, &p->fc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
            !locate(p->picture_flag, &p->f_more.tiles, picture_flag, COUNT(picture_flag)) ||
            !locate(p->pairs_simple, &p->sc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
            !locate(p->pairs_simple, &p->s_more.drawn, pairs_simple, COUNT(pairs_simple))) {
            glDeleteProgram(p->picture_flag);
            glDeleteProgram(p->pairs_simple);
            p->picture_flag = p->pairs_simple = 0;
            fprintf(stderr, "DV source transport: the simplified rounding under the GUI could not "
                            "be made; the rounding is the exact one\n");
        }
    }
    /* Hades: the passes of a picture that is scaled, all three or none (then such a picture is not
     * covered: it goes converted, as before them) */
    {
        static const char *const cols[] = {"plane", "table", "code_scale", "last_col", "guard", "code_top"};
        static const char *const lrows[] = {"columns", "table", "code_scale", "last_row",
                                            "code_max"};
        static const char *const crows[] = {"columns", "table", "last_row", "code_max", "rows"};
        _Static_assert(sizeof(p->sc_cols) == COUNT(cols) * sizeof(GLint), "scale uniforms");
        _Static_assert(sizeof(p->sc_luma) == COUNT(lrows) * sizeof(GLint), "scale uniforms");
        _Static_assert(sizeof(p->sc_chroma) == COUNT(crows) * sizeof(GLint), "scale uniforms");
        p->scale_columns = link(SCALE_COLUMNS);
        p->scale_luma_rows = link(SCALE_LUMA_ROWS);
        p->scale_chroma_rows = link(SCALE_CHROMA_ROWS);
        if (!p->scale_columns || !p->scale_luma_rows || !p->scale_chroma_rows ||
            !locate(p->scale_columns, &p->sc_cols.plane, cols, COUNT(cols)) ||
            !locate(p->scale_luma_rows, &p->sc_luma.columns, lrows, COUNT(lrows)) ||
            !locate(p->scale_chroma_rows, &p->sc_chroma.columns, crows, COUNT(crows))) {
            glDeleteProgram(p->scale_columns);
            glDeleteProgram(p->scale_luma_rows);
            glDeleteProgram(p->scale_chroma_rows);
            p->scale_columns = p->scale_luma_rows = p->scale_chroma_rows = 0;
            fprintf(stderr, "DV source transport: the passes that scale a picture could not be "
                            "made; a scaled picture goes converted, as before\n");
        }
    }
    /* Hades: pass 4 that makes its own luma, all its forms or none (then its luma is drawn, as before) */
    {
        bool made = own_program(p->own[0], PACK_CODES, "base_max") && own_program(p->own[1], PACK_LAYER, "layer_plane") &&
                    own_program(p->own[2], PACK_ROWS, "last_row");
        if (!made) {
            for (int i = 0; i < 3; ++i)
                own_destroy(p->own[i]);
            fprintf(stderr, "DV source transport: the packing that makes its own luma could not be made; the luma "
                            "is drawn in a pass of its own, as before\n");
        }
        /* Hades: ... and the passes of a picture made larger, which leave the luma to that packing: all or none */
        if (made && p->scale_columns) {
            static const char *const few[3] = {FEW_LUMA_COLUMNS, FEW_CHROMA_COLUMNS, FEW_CHROMA_ROWS};
            static const char *const cols[] = {"plane", "table", "code_scale", "last_line", "guard", "code_top"};
            static const char *const rows[] = {"columns", "table", "last_texel", "code_max"};
            _Static_assert(sizeof(p->few_cols[0]) == COUNT(cols) * sizeof(GLint), "scale uniforms");
            _Static_assert(sizeof(p->few_rows) == COUNT(rows) * sizeof(GLint), "scale uniforms");
            for (int i = 0; i < 3 && made; ++i)
                made = (p->few_program[i] = link(few[i])) != 0;
            if (!made || !locate(p->few_program[0], &p->few_cols[0].plane, cols, COUNT(cols)) ||
                !locate(p->few_program[1], &p->few_cols[1].plane, cols, 4) ||
                !locate(p->few_program[2], &p->few_rows.columns, rows, COUNT(rows)) ||
                !own_program(p->own[3], PACK_ROWS_FEW, "last_texel")) {
                own_destroy(p->own[3]);
                for (int i = 0; i < 3; ++i) {
                    glDeleteProgram(p->few_program[i]);
                    p->few_program[i] = 0;
                }
                fprintf(stderr, "DV source transport: the passes of a picture made larger that fetch less could not "
                                "be made; it is scaled by those that take any size, as before\n");
            }
        }
    }
    /* Hades: the programs of the GUI cache, all of them or none (then it is not made: as before) */
    {
        p->blocks_program = link(GUI_BLOCKS);
        p->prev_program = link_with(PREV_VERTEX, PREV_COPY);
        p->decide_program = link(DECIDE);
        p->opaque_program = link_with(TILED_VERTEX, OPAQUE);
        p->state_program = link(STATE);
        p->copy_program = link_with(TILED_VERTEX, COPY);
        p->check_program = link(CHECK);
        static const char *const bk[] = {"gui", "prev", "gui_size", "from_gui"};
        static const char *const pv[] = {"gui_tiles", "gui_size"};
        _Static_assert(sizeof(p->bk) == COUNT(bk) * sizeof(GLint), "blocks uniforms");
        _Static_assert(sizeof(p->pv) == COUNT(pv) * sizeof(GLint), "prev uniforms");
        bool made = p->blocks_program && p->prev_program && p->decide_program &&
                    p->opaque_program && p->state_program && p->copy_program && p->check_program &&
                    locate(p->blocks_program, &p->bk.gui, bk, COUNT(bk)) &&
                    locate(p->prev_program, &p->pv.tiles, pv, COUNT(pv));
        if (made) {
            const struct {
                GLuint program;
                GLint *location;
                const char *name;
            } more[] = {{p->prev_program, &p->pv_gui, "gui"},
                        {p->decide_program, &p->dc_tiles, "gui_tiles"},
                        {p->decide_program, &p->dc_state, "state"},
                        {p->decide_program, &p->dc_size, "gui_size"},
                        {p->decide_program, &p->dc_allowed, "allowed"},
                        {p->opaque_program, &p->op_drawn, "drawn"},
                        {p->opaque_program, &p->op_tiles, "drawn_tiles"},
                        {p->opaque_program, &p->op_mode, "tiles_mode"},
                        {p->opaque_program, &p->op_flip, "tiles_flip"},
                        {p->state_program, &p->st_quarter, "quarter"},
                        {p->state_program, &p->st_tiles, "drawn_tiles"},
                        {p->state_program, &p->st_state, "state"},
                        {p->copy_program, &p->cp_cache, "cache"},
                        {p->copy_program, &p->cp_flip, "flip_y"},
                        {p->copy_program, &p->cp_tiles, "drawn_tiles"},
                        {p->copy_program, &p->cp_mode, "tiles_mode"},
                        {p->copy_program, &p->cp_tflip, "tiles_flip"},
                        {p->check_program, &p->ck_cache, "cache"},
                        {p->check_program, &p->ck_again, "again"},
                        {p->check_program, &p->ck_tiles, "drawn_tiles"}};
            for (unsigned i = 0; made && i < COUNT(more); ++i)
                made = (*more[i].location = glGetUniformLocation(more[i].program, more[i].name)) >= 0;
        }
        if (!made) {
            const GLuint programs[] = {p->blocks_program, p->prev_program, p->decide_program,
                                       p->opaque_program, p->state_program, p->copy_program,
                                       p->check_program};
            for (unsigned i = 0; i < COUNT(programs); ++i)
                glDeleteProgram(programs[i]);
            p->blocks_program = p->prev_program = p->decide_program = p->opaque_program = 0;
            p->state_program = p->copy_program = p->check_program = 0;
            fprintf(stderr, "DV source transport: the passes of the GUI cache could not be made; the "
                            "GUI is converted at every frame, as before\n");
        }
        p->cache_usable = made && p->drawn_usable;
    }
    /* Hades: pass 4 with the GUI read in place; without it the GUI is composited over the picture
     * of pass 3, as before */
    {
        static const char *const pack_gui[] = {"has_layer", "code_max", "ycc_inverse",
            "lms_inverse", "metadata_words", "packet_count", "flip_y", "gui", "gui_peak", "gui_gamma",
            "drawn_tiles", "tiles_mode", "tiles_flip", "black_lift", "brighter"};
        _Static_assert(sizeof(p->g) == COUNT(pack_gui) * sizeof(GLint), "pack_gui uniforms");
        /* (Hades: with quad operations where they are made, else as it is written: PAIR_CODES) */
        for (int form = quad_ops ? 0 : 1; form < 2 && !p->pack_gui; ++form) {
            p->pack_gui = form == 0 ? link_quad(TILED_VERTEX, PACK_GUI) : link_with(TILED_VERTEX, PACK_GUI);
            if (p->pack_gui && (!locate(p->pack_gui, &p->gc.luma, COMMON_NAMES, COUNT(COMMON_NAMES)) ||
                                !locate(p->pack_gui, &p->g.has_layer, pack_gui, COUNT(pack_gui)))) {
                glDeleteProgram(p->pack_gui);
                p->pack_gui = 0;
            }
            p->quad_gui = form == 0 && p->pack_gui;
        }
        if (!p->pack_gui)
            fprintf(stderr, "DV source transport: the packing that reads the GUI in place could not "
                            "be made; the GUI is composited over the picture, as before\n");
    }
    /* Hades: pass 9; without it the pictures go out as composed */
    {
        static const char *const ipt[] = {"luma_plane", "chroma_rows", "ycc_src", "to_lms",
                                          "to_ipt", "off_src", "active_box", "pairs",
                                          "eotf_table", "oetf_table"};
        _Static_assert(sizeof(p->il) == COUNT(ipt) * sizeof(GLint), "ipt uniforms");
        /* (Hades: only where the filter is the one whose weights its shaders hold, IPT_HPOS and
         * IPT_HNEG) */
        static const int hpos[12] = {IPT_HPOS}, hneg[12] = {IPT_HNEG};
        int weights[DVBRIDGE_SOURCE_TAPS], first = 0, taps = 0;
        dvbridge_source_filter(0.5, weights, &first, &taps);
        bool filter = taps == 12 && first == -5;
        for (int k = 0; filter && k < 12; ++k)
            filter = weights[k] == hpos[k] - hneg[k] && !(hpos[k] && hneg[k]);
        p->ipt_luma_program = filter ? link(IPT_LUMA) : 0;
        p->ipt_rows_program = filter ? link(IPT_ROWS) : 0;
        p->ir_rows = p->ipt_rows_program ? glGetUniformLocation(p->ipt_rows_program, "rows") : -1;
        if (!filter)
            fprintf(stderr, "DV source transport: the filter of the chroma of the IPT tunnel is not the "
                            "one its shaders hold\n");
        if (!p->ipt_luma_program || !p->ipt_rows_program || p->ir_rows < 0 ||
            !locate(p->ipt_luma_program, &p->il.luma, ipt, COUNT(ipt)) ||
            !locate(p->ipt_rows_program, &p->ir.luma, ipt, COUNT(ipt))) {
            glDeleteProgram(p->ipt_luma_program);
            glDeleteProgram(p->ipt_rows_program);
            p->ipt_luma_program = p->ipt_rows_program = 0;
            fprintf(stderr, "DV source transport: the passes of the IPT tunnel could not be made; "
                            "the pictures go out as composed\n");
        }
        /* (Hades: and 9c where the GL makes it; without it, 9a and 9b) */
        if (p->ipt_luma_program) {
            p->ipt_compute = link_compute(IPT_COMPUTE);
            if (p->ipt_compute &&
                ((p->ic_rows = glGetUniformLocation(p->ipt_compute, "rows")) < 0 ||
                 (p->ic_size = glGetUniformLocation(p->ipt_compute, "size")) < 0 ||
                 !locate(p->ipt_compute, &p->ic.luma, ipt, COUNT(ipt)))) {
                glDeleteProgram(p->ipt_compute);
                p->ipt_compute = 0;
            }
            while (glGetError() != GL_NO_ERROR) {
            }
        }
    }
    /* Hades: pass 2 as a compute shader (2c), where the GL makes it; without it, pass 2 */
    {
        _Static_assert(sizeof(p->vc) == COUNT(rows_compute) * sizeof(GLint), "the uniforms of 2c");
        p->rows_compute = link_compute(ROWS_COMPUTE);
        p->vc_size = p->rows_compute ? glGetUniformLocation(p->rows_compute, "size") : -1;
        if (p->rows_compute &&
            (p->vc_size < 0 || !locate(p->rows_compute, &p->vc.chroma, rows_compute, COUNT(rows_compute)))) {
            glDeleteProgram(p->rows_compute);
            p->rows_compute = 0;
        }
        while (glGetError() != GL_NO_ERROR) {
        }
    }
    glGenVertexArrays(1, &p->vao);
    glGenSamplers(1, &p->sampler);
    glSamplerParameteri(p->sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glSamplerParameteri(p->sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glSamplerParameteri(p->sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(p->sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUseProgram(previous);
    return p;
}

static void texture_destroy(struct texture *t)
{
    glDeleteFramebuffers(1, &t->framebuffer);
    glDeleteTextures(1, &t->texture);
    *t = (struct texture){0};
}

void dvbridge_source_packer_destroy(struct dvbridge_source_packer *p)
{
    if (!p)
        return;
    texture_destroy(&p->resited);
    texture_destroy(&p->chroma);
    texture_destroy(&p->edges);
    texture_destroy(&p->cover_quarter);
    texture_destroy(&p->gui_quarter);
    texture_destroy(&p->gui_tiles);
    texture_destroy(&p->tiles);
    texture_destroy(&p->pairs);
    if (p->tr_fence)
        glDeleteSync(p->tr_fence);
    glDeleteFramebuffers(1, &p->tr_framebuffer);
    glDeleteBuffers(1, &p->tr_buffer);
    dvbridge_source_gui_release(p);
    glDeleteVertexArrays(1, &p->vao);
    glDeleteSamplers(1, &p->sampler);
    glDeleteProgram(p->pack);
    glDeleteProgram(p->pack_gui);
    glDeleteProgram(p->picture);
    glDeleteProgram(p->resite);
    glDeleteProgram(p->rows);
    glDeleteProgram(p->rows_inner);
    glDeleteProgram(p->rows_compute);
    glDeleteProgram(p->cover);
    glDeleteProgram(p->cover_blocks);
    glDeleteProgram(p->cover_gui);
    glDeleteProgram(p->gui_tiles_program);
    glDeleteProgram(p->drawn_program);
    glDeleteProgram(p->pairs_program);
    glDeleteProgram(p->pack_pairs);
    glDeleteProgram(p->picture_corr);
    glDeleteProgram(p->picture_flag);
    glDeleteProgram(p->pairs_simple);
    glDeleteProgram(p->pairs_corr);
    /* Hades: those of a scaled picture */
    texture_destroy(&p->luma_columns);
    texture_destroy(&p->chroma_columns);
    texture_destroy(&p->few_luma);
    texture_destroy(&p->few_chroma);
    glDeleteTextures(4, p->few_table);
    for (int i = 0; i < 3; ++i)
        glDeleteProgram(p->few_program[i]);
    texture_destroy(&p->scaled_luma);
    /* Hades: those of the GUI cache */
    {
        struct texture *const all[] = {&p->gui_prev, &p->blocks_quarter, &p->blocks, &p->ctiles,
                                       &p->state[0], &p->state[1], &p->opaque_quarter, &p->cache,
                                       &p->again, &p->differ};
        for (unsigned i = 0; i < COUNT(all); ++i)
            texture_destroy(all[i]);
        glDeleteFramebuffers(2, p->decide_fbo);
        const GLuint programs[] = {p->blocks_program, p->prev_program, p->decide_program,
                                   p->opaque_program, p->state_program, p->copy_program,
                                   p->check_program};
        for (unsigned i = 0; i < COUNT(programs); ++i)
            glDeleteProgram(programs[i]);
    }
    glDeleteTextures(4, p->tables);
    free(p->table_data);
    glDeleteProgram(p->scale_columns);
    glDeleteProgram(p->scale_luma_rows);
    glDeleteProgram(p->scale_chroma_rows);
    for (int i = 0; i < 4; ++i)
        own_destroy(p->own[i]);
    /* Hades: those of the IPT tunnel */
    texture_destroy(&p->ipt_luma);
    texture_destroy(&p->ipt_rows);
    glDeleteProgram(p->ipt_luma_program);
    glDeleteProgram(p->ipt_rows_program);
    glDeleteProgram(p->ipt_compute);
    glDeleteTextures(1, &p->ipt_eotf);
    glDeleteTextures(1, &p->ipt_oetf);
    free(p);
}

/* a texture of the packer's, with its framebuffer bound and its viewport set */
static bool target(struct texture *t, GLenum format, int w, int h)
{
    if (!t->texture || t->w != w || t->h != h) {
        texture_destroy(t);
        glGenTextures(1, &t->texture);
        glBindTexture(GL_TEXTURE_2D, t->texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
        glGenFramebuffers(1, &t->framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, t->framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            texture_destroy(t);
            return false;
        }
        t->w = w;
        t->h = h;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, t->framebuffer);
    glViewport(0, 0, w, h);
    return true;
}

static void bind(struct dvbridge_source_packer *p, int unit, GLuint texture)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindSampler(unit, p->sampler);
}

static const GLenum CAPS[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST,
    GL_DITHER, GL_CULL_FACE, GL_RASTERIZER_DISCARD, GL_SAMPLE_ALPHA_TO_COVERAGE,
    GL_SAMPLE_COVERAGE};

/* Hades: under the scissor test, the pixels from x0, y0 to x1, y1 of the framebuffer drawn */
static void draw_part(int x0, int y0, int x1, int y1)
{
    if (x1 <= x0 || y1 <= y0)
        return;
    glScissor(x0, y0, x1 - x0, y1 - y0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* ... and those of a framebuffer of w x h that are not among them */
static void draw_around(int w, int h, int x0, int y0, int x1, int y1)
{
    draw_part(0, 0, w, y0);
    draw_part(0, y1, w, h);
    draw_part(0, y0, x0, y1);
    draw_part(x1, y0, w, y1);
}

/* the arguments that every call takes alike, checked; the active picture in the raster */
static bool picture_fits(const struct dvbridge_source_packer *p,
                         const struct dvbridge_source_params *params, int width, int height,
                         int x, int y, const unsigned margins[4])
{
    if (!p || !params || !margins || width < 2 || height < 2 || (x & 1) || margins[0] + margins[1] >= 3840 ||
        margins[2] + margins[3] >= 2160 || params->bits != 12)
        return false;
    /* (3.0) one that reaches beyond the raster is read in its active part alone, which lies on both: nothing outside
     * active_rect is (the programs), but for the rows and columns that the filters of the chroma read next to it, which
     * are those of the picture there and are held to its edges */
    return (x >= 0 && y >= 0 && x <= 3840 - width && y <= 2160 - height) ||
           ((int)margins[0] >= x && 3840 - (int)margins[1] <= x + width && (int)margins[2] >= y &&
            2160 - (int)margins[3] <= y + height);
}

/* the rows were made for this picture */
static bool rows_of(const struct dvbridge_source_packer *p, int width, int height, int x, int y,
                    const unsigned margins[4])
{
    const int key[8] = {width, height, x, y, (int)margins[0], (int)margins[1], (int)margins[2],
                        (int)margins[3]};
    return p->rows_made && !memcmp(p->rows_of, key, sizeof(key));
}

static void begin(struct dvbridge_source_packer *p, struct dvbridge_gl_state *state)
{
    dvbridge_gl_drain_errors();
    dvbridge_gl_state_save(state);
    for (unsigned i = 0; i < COUNT(CAPS); ++i)
        glDisable(CAPS[i]);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(p->vao);
}

static bool end(const struct dvbridge_gl_state *state, bool ok)
{
    ok = ok && glGetError() == GL_NO_ERROR;
    dvbridge_gl_state_restore(state);
    return ok && glGetError() == GL_NO_ERROR;
}

/* Hades: the bounds of COVER_GUI: Kodi's composite of a GUI sample of alpha g leaves the picture's
 * alpha of 2 other than 2 */
static bool gui_alpha_draws(float g)
{
    const float a = g * g;
    return g != 0.0f && a > 0x1p-25f && !(a >= 0x1p-24f && a < 0x1.8p-24f);
}

/* Hades: whether this GPU's blend rounds as the bounds of COVER_GUI say, checked once: Kodi's composite
 * (COVER_GUI_BLEND, blended as CompositeGui() blends, GL_ONE and GL_ONE_MINUS_SRC_ALPHA on the alpha)
 * of alphas g at each bound of a = g g and two floats either side of it, between and beyond the
 * bounds, the far tail of a texel of 1/255 under a GUI drawn at half the raster's size (1/255 times
 * 1/16), 1/255, a half, 1 and 0, over an alpha of 2 in 32-bit floats, read back: every pixel drawn
 * over (its alpha not 2) where the bounds say, and no other. The GL state is put back. */
static bool cover_gui_blends(void)
{
    float alphas[GUI_BLEND_ALPHAS];
    GLuint bits[GUI_BLEND_ALPHAS];
    unsigned n = 0;
    static const float bounds[3] = {0x1p-25f, 0x1p-24f, 0x1.8p-24f};
    for (unsigned b = 0; b < COUNT(bounds); ++b) {
        float g = nextafterf(nextafterf(sqrtf(bounds[b]), 0.0f), 0.0f);
        for (unsigned i = 0; i < 5; ++i, g = nextafterf(g, 1.0f))
            alphas[n++] = g;
    }
    static const float squares[5] = {0x1p-27f, 0x1.8p-25f, 0x1.4p-24f, 0x1p-23f, 0x1p-20f};
    for (unsigned i = 0; i < COUNT(squares); ++i)
        alphas[n++] = sqrtf(squares[i]);
    static const float others[5] = {1.0f / 255.0f / 16.0f, 1.0f / 255.0f, 0.5f, 1.0f, 0.0f};
    for (unsigned i = 0; i < COUNT(others); ++i)
        alphas[n++] = others[i];
    for (unsigned i = 0; i < n; ++i)
        memcpy(&bits[i], &alphas[i], sizeof(bits[i]));
    GLuint program = link(COVER_GUI_BLEND);
    const GLint location = program ? glGetUniformLocation(program, "alphas") : -1;
    if (location < 0) {
        glDeleteProgram(program);
        return false;
    }
    struct dvbridge_gl_state state;
    dvbridge_gl_drain_errors();
    dvbridge_gl_state_save(&state);
    GLint alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0, pack_buffer = 0;
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    for (unsigned i = 0; i < COUNT(CAPS); ++i)
        glDisable(CAPS[i]);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GLuint texture = 0, framebuffer = 0, vao = 0;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, (GLsizei)n, 1);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    bool same = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    float read[GUI_BLEND_ALPHAS * 4];
    if (same) {
        static const GLfloat two[4] = {0.0f, 0.0f, 0.0f, 2.0f};
        glClearBufferfv(GL_COLOR, 0, two);
        glViewport(0, 0, (GLsizei)n, 1);
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glUseProgram(program);
        glUniform1uiv(location, (GLsizei)n, bits);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_BLEND);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, (GLsizei)n, 1, GL_RGBA, GL_FLOAT, read);
        same = glGetError() == GL_NO_ERROR;
        for (unsigned i = 0; same && i < n; ++i)
            same = (read[i * 4 + 3] != 2.0f) == gui_alpha_draws(alphas[i]);
    }
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
    dvbridge_gl_state_restore(&state);
    glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
    glDeleteProgram(program);
    if (!same)
        fprintf(stderr, "DV transport: this GPU's blend does not leave the alpha of 2 as the measure of "
                        "what a GUI composited by the packer draws over the bars supposes; Kodi "
                        "composites that GUI, as before\n");
    return same && glGetError() == GL_NO_ERROR;
}

bool dvbridge_source_rows(struct dvbridge_source_packer *p,
                          const struct dvbridge_source_params *params, unsigned chroma, int width,
                          int height, int x, int y, const unsigned margins[4], bool all)
{
    if (!picture_fits(p, params, width, height, x, y, margins) || !chroma)
        return false;
    p->rows_made = false;
    p->rows_ipt = false;
    struct dvbridge_gl_state state;
    begin(p, &state);
    bool ok = false;
    const int cw = (width + 1) / 2, ch = (height + 1) / 2, half = (height + 1) / 2;
    /* the chroma columns and the rows of the picture that the transport reads: those of the pairs
     * whose even pixel is in the active picture (x is even: so is that pixel's place in the picture) */
    const int x0 = (int)margins[0], x1 = 3840 - (int)margins[1];
    const int y0 = (int)margins[2], y1 = 2160 - (int)margins[3];
    const int a = (x0 > x ? x0 : x) - x, b = (x1 < x + width ? x1 : x + width) - x;
    const int needed[4] = {all ? 0 : (a + 1) / 2, all ? cw : (b + 1) / 2,
                           all ? 0 : (y0 > y ? y0 : y) - y,
                           all ? height : (y1 < y + height ? y1 : y + height) - y};
    unsigned chroma_in = chroma;
    if (params->htaps) {
        if (!target(&p->resited, GL_RG32F, cw, ch))
            return end(&state, false);
        glUseProgram(p->resite);
        bind(p, 0, chroma);
        glUniform1i(p->h.chroma, 0);
        glUniform1f(p->h.code_scale, (float)(1 << params->bits));
        glUniform1i(p->h.taps, params->htaps);
        glUniform1i(p->h.first, params->hfirst);
        glUniform1i(p->h.last_col, cw - 1);
        glUniform1iv(p->h.weights, DVBRIDGE_SOURCE_TAPS, params->hweights);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        chroma_in = p->resited.texture;
    }
    /* the rows of 4:2:0 that the filters of the two parities read, relative to row i: one fetch
     * each in pass 2 */
    const int lo0 = params->vfirst[0], hi0 = params->vfirst[0] + params->vtaps[0];
    const int lo1 = params->vfirst[1], hi1 = params->vfirst[1] + params->vtaps[1];
    const int lo = lo0 < lo1 ? lo0 : lo1, span = (hi0 > hi1 ? hi0 : hi1) - lo;
    if (span < 1 || span > ROWS_SPAN)
        return end(&state, false);
    if (!target(&p->chroma, GL_RGBA16UI, cw, half))
        return end(&state, false);
    /* Hades: by the compute form (2c) where it is asked for and was made; where it fails (a GL error),
     * the rows are made again by pass 2 at once, and 2c is not tried again on this GPU */
    bool compute = p->compute_rows && !p->fragment_rows && p->rows_compute && !p->compute_failed;
    const float chroma_read = params->htaps ? 1.0f : (float)(1 << params->bits);
    const int shift = DVBRIDGE_SOURCE_WEIGHT_BITS + (params->htaps ? DVBRIDGE_SOURCE_FRAC_BITS : 0);
    for (;;) {
        glUseProgram(compute ? p->rows_compute : p->rows);
        bind(p, 0, chroma_in);
        if (!compute) {
            GLfloat both[ROWS_SPAN][4] = {{0.0f}};
            for (int k = 0; k < 2; ++k)
                for (int i = 0; i < params->vtaps[k]; ++i) {
                    both[params->vfirst[k] - lo + i][k] = (float)weight_high(params->vweights[k][i]);
                    both[params->vfirst[k] - lo + i][2 + k] = (float)weight_low(params->vweights[k][i]);
                }
            /* the fragments of rows_inner, and the rest around them */
            const int x0 = needed[0], x1 = needed[1], y0 = larger((needed[2] + 1) >> 1, -lo),
                      y1 = -larger(-(needed[3] >> 1), -(ch - lo - (ROWS_SPAN - 1)));
            const bool inner = x0 < x1 && y0 < y1;
            for (int i = 0; i < 1 + inner; ++i) {
                glUseProgram(i ? p->rows_inner : p->rows);
                glUniform1i(i ? p->vi.chroma : p->v.chroma, 0);
                glUniform1f(i ? p->vi.chroma_read : p->v.chroma_read, chroma_read);
                glUniform2f(i ? p->vi.scale : p->v.scale, ldexpf(1.0f, shift - 7), ldexpf(1.0f, 6 - shift));
                glUniform1i(i ? p->vi.lo : p->v.lo, lo);
                glUniform1f(i ? p->vi.code_top : p->v.code_top, (float)params->code_max);
                glUniform4fv(i ? p->vi.weights : p->v.weights, ROWS_SPAN, both[0]);
                if (i) {
                    draw_part(x0, y0, x1, y1);
                    break;
                }
                glUniform1i(p->v.last_row, ch - 1);
                glUniform4iv(p->v.needed, 1, needed);
                if (inner) {
                    glEnable(GL_SCISSOR_TEST);
                    draw_around(cw, half, x0, y0, x1, y1);
                } else
                    glDrawArrays(GL_TRIANGLES, 0, 3);
            }
            glDisable(GL_SCISSOR_TEST);
            break;
        }
        glUniform1i(p->vc.chroma, 0);
        glUniform1f(p->vc.chroma_read, chroma_read);
        glUniform1i(p->vc.chroma_shift, shift);
        glUniform1i(p->vc.last_row, ch - 1);
        glUniform1i(p->vc.code_max, params->code_max);
        glUniform4iv(p->vc.needed, 1, needed);
        glUniform1i(p->vc.lo, lo);
        glUniform1i(p->vc.span, span);
        glUniform1i(p->vc.taps0, params->vtaps[0]);
        glUniform1i(p->vc.first0, params->vfirst[0]);
        glUniform1i(p->vc.taps1, params->vtaps[1]);
        glUniform1i(p->vc.first1, params->vfirst[1]);
        glUniform1iv(p->vc.weights0, DVBRIDGE_SOURCE_TAPS, params->vweights[0]);
        glUniform1iv(p->vc.weights1, DVBRIDGE_SOURCE_TAPS, params->vweights[1]);
        glUniform2i(p->vc_size, cw, half);
        /* what the GPU did before (the composer that wrote the plane, the passes of the frame before
         * that read these rows) done first; the rows written for the passes that sample them */
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        glBindImageTexture(0, p->chroma.texture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16UI);
        glDispatchCompute((GLuint)((cw + ROWS_GROUP_W - 1) / ROWS_GROUP_W),
                          (GLuint)((half + ROWS_GROUP_H - 1) / ROWS_GROUP_H), 1);
        /* (and before a later write of the same texture through a framebuffer: pass 3s of a scaled
         * picture makes these rows so) */
        glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                        GL_FRAMEBUFFER_BARRIER_BIT);
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16UI);
        if (glGetError() == GL_NO_ERROR)
            break;
        p->compute_failed = true;
        compute = false;
        fprintf(stderr, "DV source transport: the compute form of pass 2 failed on this GPU; the "
                        "rows are made by pass 2\n");
    }
    p->rows_computed = compute;
    ok = end(&state, true);
    if (ok) {
        const int key[8] = {width, height, x, y, (int)margins[0], (int)margins[1],
                            (int)margins[2], (int)margins[3]};
        memcpy(p->rows_of, key, sizeof(key));
        p->rows_made = true;
    }
    return ok;
}

/* Hades: the largest sum of the magnitudes of the weights of a table (the bound of its sums) */
static double table_gain(const int *table, int n)
{
    double most = 0.0;
    for (int o = 0; o < n; ++o) {
        const int *e = table + (size_t)o * DVBRIDGE_SOURCE_ENTRY;
        double s = 0.0;
        for (int i = 0; i < e[1]; ++i)
            s += abs(e[2 + i]);
        most = fmax(most, s);
    }
    return most;
}

/* Hades: the samples that an entry of a table reads (at most SCALE_FEW, of n) as weights of the SCALE_FEW from *first
 * on, all within the picture: what is read beyond its edge is the sample at the edge */
static bool few_entry(const int *e, int n, int *first, int w[SCALE_FEW])
{
    if (e[1] > SCALE_FEW || n < SCALE_FEW)
        return false;
    *first = e[0] < 0 ? 0 : e[0] > n - SCALE_FEW ? n - SCALE_FEW : e[0];
    memset(w, 0, SCALE_FEW * sizeof(*w));
    for (int i = 0; i < e[1]; ++i) {
        const int at = e[0] + i < 0 ? 0 : e[0] + i > n - 1 ? n - 1 : e[0] + i;
        w[at - *first] += e[2 + i];
    }
    for (int i = 0; i < SCALE_FEW; ++i)
        if (w[i] < INT16_MIN || w[i] > INT16_MAX)
            return false;
    return true;
}

/* Hades: weight w of sample at, two of them to an integer from out on */
static void few_half(int *out, int at, int w)
{
    out[at >> 1] |= (int)((unsigned)(w & 0xFFFF) << (at & 1 ? 16 : 0));
}

/* Hades: the tables t of a scaled picture (columns and rows of the luma, of the chroma; n positions over in samples)
 * as FEW_LUMA_COLUMNS and those after it read them; p->few: whether they are made. Not where a position of one of them
 * reads more samples than they take, nor where an axis is not scaled (one sample a position, which 1s and 3s read
 * once), nor where the columns would not fit 16 bits (most: the largest that they hold): 1s and 3s draw that picture,
 * and where a table cannot be uploaded. The pixel store is as scale_tables() has it */
static void few_tables(struct dvbridge_source_packer *p, int *const t[4], const int n[4], const int in[4],
                       double most)
{
    p->few = false;
    if (!p->few_program[0] || most > INT16_MAX)
        return;
    for (int i = 0; i < 4; ++i) {
        int taps = 0;
        for (int o = 0; o < n[i]; ++o)
            if (t[i][(size_t)o * DVBRIDGE_SOURCE_ENTRY + 1] > taps)
                taps = t[i][(size_t)o * DVBRIDGE_SOURCE_ENTRY + 1];
        if (taps < 2 || taps > SCALE_FEW)
            return;
    }
    int *const made = calloc((size_t)3840 * 12, sizeof(*made));
    if (!made)
        return;
    bool ok = true;
    for (int i = 0; i < 4 && ok; ++i) {
        const bool pairs = i == 3;
        const int wide = pairs ? 3 : 2, rows = pairs ? (n[i] + 1) / 2 : n[i];
        memset(made, 0, (size_t)rows * wide * 4 * sizeof(*made));
        for (int o = 0; o < n[i] && ok; ++o) {
            const int *e = t[i] + (size_t)o * DVBRIDGE_SOURCE_ENTRY;
            int *out = made + (size_t)(pairs ? o >> 1 : o) * wide * 4, first, w[SCALE_FEW];
            ok = few_entry(e, in[i], &first, w);
            if (!ok)
                break;
            if (i == 1) { /* the rows of the luma, four to a texel */
                out[0] = first >> 2;
                for (int k = 0; k < SCALE_FEW; ++k)
                    few_half(out + 1, (first & 3) + k, w[k]);
            } else if (pairs) { /* those of the chroma, two to a texel, for two rows (the second starts no earlier) */
                if (!(o & 1))
                    out[0] = first >> 1;
                const int from = first - 2 * out[0];
                ok = from >= 0 && from <= 8 - SCALE_FEW;
                for (int k = 0; k < SCALE_FEW && ok; ++k)
                    few_half(out + (o & 1 ? 8 : 4), from + k, w[k]);
            } else {
                out[0] = first;
                memcpy(out + 1, w, sizeof(w));
            }
        }
        if (!ok)
            break;
        if (!p->few_table[i] || p->few_table_rows[i] != rows) {
            glDeleteTextures(1, &p->few_table[i]);
            glGenTextures(1, &p->few_table[i]);
            glBindTexture(GL_TEXTURE_2D, p->few_table[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32I, wide, rows);
            p->few_table_rows[i] = rows;
        }
        glBindTexture(GL_TEXTURE_2D, p->few_table[i]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, wide, rows, GL_RGBA_INTEGER, GL_INT, made);
        if (glGetError() != GL_NO_ERROR) {
            dvbridge_gl_drain_errors();
            p->few_table_rows[i] = 0;
            ok = false;
        }
    }
    free(made);
    p->few = ok;
}

/* Hades: the tables of a scaled picture, made where they are not those of the last one; the luma's from
 * drawn where it is given (the part v of the picture at drawn->rect of it) */
static bool scale_tables(struct dvbridge_source_packer *p,
                         const struct dvbridge_source_params *params, int sw, int sh,
                         const float v[4], int width, int height,
                         const struct dvbridge_source_luma *drawn)
{
    const float key[18] = {(float)sw, (float)sh, v[0], v[1], v[2], v[3], (float)width,
                           (float)height, params->shift_x, params->shift_y,
                           (float)DVBRIDGE_SOURCE_LUMA_LANCZOS,
                           (float)DVBRIDGE_SOURCE_SCALE_CHROMA_LANCZOS,
                           drawn ? (float)drawn->width : 0.0f, drawn ? (float)drawn->height : 0.0f,
                           drawn ? drawn->rect[0] : 0.0f, drawn ? drawn->rect[1] : 0.0f,
                           drawn ? drawn->rect[2] : 0.0f, drawn ? drawn->rect[3] : 0.0f};
    if (p->scale_made && !memcmp(p->scale_of, key, sizeof(key)))
        return true;
    p->scale_made = false;
    const int n[4] = {width, height, width / 2, height};
    if (!p->table_data &&
        !(p->table_data = malloc((size_t)(3840 + 2160 + 1920 + 2160) * DVBRIDGE_SOURCE_ENTRY *
                                 sizeof(int))))
        return false;
    int *t[4];
    t[0] = p->table_data;
    for (int i = 1; i < 4; ++i)
        t[i] = t[i - 1] + (size_t)n[i - 1] * DVBRIDGE_SOURCE_ENTRY;
    const double sx = ((double)v[2] - (double)v[0]) / width;
    const double sy = ((double)v[3] - (double)v[1]) / height;
    /* (Hades: the luma drawn by the upscaler's shaders: its own place and step, widened where it is made
     * smaller; without it, the composed luma's, as before) */
    const double lx = drawn ? (double)drawn->rect[0] : (double)v[0];
    const double ly = drawn ? (double)drawn->rect[1] : (double)v[1];
    const double lsx = drawn ? ((double)drawn->rect[2] - (double)drawn->rect[0]) / width : sx;
    const double lsy = drawn ? ((double)drawn->rect[3] - (double)drawn->rect[1]) / height : sy;
    if (!axis_table(t[0], n[0], lx, lsx, 1, 0.0, 1, DVBRIDGE_SOURCE_LUMA_LANCZOS, drawn != NULL) ||
        !axis_table(t[1], n[1], ly, lsy, 1, 0.0, 1, DVBRIDGE_SOURCE_LUMA_LANCZOS, drawn != NULL) ||
        !dvbridge_source_axis(t[2], n[2], v[0], sx, 2, 0.5 + (double)params->shift_x, 2,
                              DVBRIDGE_SOURCE_SCALE_CHROMA_LANCZOS) ||
        !dvbridge_source_axis(t[3], n[3], v[1], sy, 1, 0.5 + (double)params->shift_y, 2,
                              DVBRIDGE_SOURCE_SCALE_CHROMA_LANCZOS))
        return false;
    /* the sums stay within 31 bits: of the columns over codes, and of the rows over the columns
     * (2 fractional bits) */
    double most = 0.0;
    for (int k = 0; k < 2; ++k) {
        const double cols = table_gain(t[k ? 2 : 0], n[k ? 2 : 0]);
        const double rows = table_gain(t[k ? 3 : 1], n[k ? 3 : 1]);
        const double read = params->code_max * cols / (1 << (DVBRIDGE_SOURCE_WEIGHT_BITS -
                                                             DVBRIDGE_SOURCE_FRAC_BITS)) + 1.0;
        if (params->code_max * cols >= 2147483647.0 || rows * read >= 2147483647.0)
            return false;
        most = fmax(most, read);
    }
    /* (the pixel store as it is by default, from no buffer, for the uploads; then as it was) */
    GLint unpack_buffer = 0, row_length = 0, skip_rows = 0, skip_pixels = 0;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    bool ok = true;
    for (int i = 0; i < 4 && ok; ++i) {
        if (!p->tables[i] || p->table_rows[i] != n[i]) {
            glDeleteTextures(1, &p->tables[i]);
            glGenTextures(1, &p->tables[i]);
            glBindTexture(GL_TEXTURE_2D, p->tables[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32I, DVBRIDGE_SOURCE_ENTRY / 4, n[i]);
            p->table_rows[i] = n[i];
        }
        glBindTexture(GL_TEXTURE_2D, p->tables[i]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, DVBRIDGE_SOURCE_ENTRY / 4, n[i], GL_RGBA_INTEGER,
                        GL_INT, t[i]);
        ok = glGetError() == GL_NO_ERROR;
        if (!ok)
            p->table_rows[i] = 0;
    }
    const int in[4] = {drawn ? drawn->width : sw, drawn ? drawn->height : sh, (sw + 1) / 2, (sh + 1) / 2};
    if (ok)
        few_tables(p, t, n, in, most);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buffer);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_pixels);
    if (!ok)
        return false;
    memcpy(p->scale_of, key, sizeof(key));
    p->scale_made = true;
    return true;
}

bool dvbridge_source_can_scale(const struct dvbridge_source_packer *p)
{
    return p && p->scale_columns;
}

bool dvbridge_source_scale(struct dvbridge_source_packer *p,
                           const struct dvbridge_source_params *params, unsigned luma,
                           unsigned chroma, int sw, int sh, const float view[4], int width,
                           int height, int x, int y, const unsigned margins[4],
                           unsigned *scaled_luma)
{
    return dvbridge_source_scale_from(p, params, luma, chroma, sw, sh, view, width, height, x, y, margins,
                                      NULL, scaled_luma);
}

bool dvbridge_source_drawn_luma_fits(const struct dvbridge_source_luma *drawn, int width, int height)
{
    if (!drawn)
        return true;
    const float *r = drawn->rect;
    /* (the widened filter reaches at most DVBRIDGE_SOURCE_TAPS samples: a luma made at most half as large) */
    return drawn->texture && drawn->width >= 2 && drawn->height >= 2 && drawn->width <= 8192 &&
           drawn->height <= 8192 && isfinite(r[0]) && isfinite(r[1]) && isfinite(r[2]) && isfinite(r[3]) &&
           r[0] >= 0.0f && r[1] >= 0.0f && r[2] <= drawn->width && r[3] <= drawn->height &&
           r[2] - r[0] >= 1.0f && r[3] - r[1] >= 1.0f && 2.0f * width >= r[2] - r[0] - 0.01f &&
           2.0f * height >= r[3] - r[1] - 0.01f;
}

bool dvbridge_source_scale_from(struct dvbridge_source_packer *p,
                                const struct dvbridge_source_params *params, unsigned luma,
                                unsigned chroma, int sw, int sh, const float view[4], int width,
                                int height, int x, int y, const unsigned margins[4],
                                const struct dvbridge_source_luma *drawn, unsigned *scaled_luma)
{
    if (scaled_luma)
        *scaled_luma = 0;
    const bool leave = p && p->leave_luma && dvbridge_source_can_own_luma(p);
    if (p) {
        p->leave_luma = false;
        p->luma_left = 0;
    }
    if (!picture_fits(p, params, width, height, x, y, margins) || !luma || !chroma ||
        !scaled_luma || !p->scale_columns ||
        !dvbridge_source_scale_covers(sw, sh, view, width, height, NULL) ||
        !dvbridge_source_drawn_luma_fits(drawn, width, height))
        return false;
    p->rows_made = false;
    p->rows_ipt = false;
    p->rows_computed = false; /* (pass 3s makes these rows, never the compute form of pass 2) */
    const float v[4] = {view ? view[0] : 0.0f, view ? view[1] : 0.0f,
                        view ? view[2] : (float)sw, view ? view[3] : (float)sh};
    const int scw = (sw + 1) / 2, sch = (sh + 1) / 2;
    struct dvbridge_gl_state state;
    begin(p, &state);
    if (!scale_tables(p, params, sw, sh, v, width, height, drawn))
        return end(&state, false);
    /* 1s: the columns of the luma (width x sh) and of the chroma (width / 2 x the chroma's rows).
     * Hades: the luma's from the drawn one where it is given (width x its rows), through the guard */
    const float code_scale = (float)(1 << params->bits);
    const int lw = drawn ? drawn->width : sw, lh = drawn ? drawn->height : sh;
    /* Hades: a picture made larger whose luma the packing makes: the passes that fetch less */
    const bool few = leave && p->few;
    for (int k = 0; k < 2 && few; ++k) {
        const int lines = k ? sch : lh;
        if (!target(k ? &p->few_chroma : &p->few_luma, GL_RGBA16I, k ? width / 2 : width,
                    k ? (lines + 1) / 2 : (lines + 3) / 4))
            return end(&state, false);
        glUseProgram(p->few_program[k]);
        bind(p, 0, k ? chroma : drawn ? drawn->texture : luma);
        bind(p, 1, p->few_table[k ? 2 : 0]);
        glUniform1i(p->few_cols[k].plane, 0);
        glUniform1i(p->few_cols[k].table, 1);
        glUniform1f(p->few_cols[k].code_scale, code_scale);
        glUniform1i(p->few_cols[k].last_line, lines - 1);
        if (!k) {
            glUniform1i(p->few_cols[k].guard, drawn ? 1 : 0);
            glUniform1f(p->few_cols[k].code_top, (float)params->code_max);
        }
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    for (int k = 0; k < 2 && !few; ++k) {
        struct texture *into = k ? &p->chroma_columns : &p->luma_columns;
        if (!target(into, k ? GL_RG32F : GL_R32F, k ? width / 2 : width, k ? sch : lh))
            return end(&state, false);
        glUseProgram(p->scale_columns);
        bind(p, 0, k ? chroma : drawn ? drawn->texture : luma);
        bind(p, 1, p->tables[k ? 2 : 0]);
        glUniform1i(p->sc_cols.plane, 0);
        glUniform1i(p->sc_cols.table, 1);
        glUniform1f(p->sc_cols.code_scale, code_scale);
        glUniform1i(p->sc_cols.last_col, (k ? scw : lw) - 1);
        glUniform1i(p->sc_cols.guard, !k && drawn ? 1 : 0);
        glUniform1f(p->sc_cols.code_top, (float)params->code_max);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    /* 2s: the luma at its size (Hades: or left to the pass that packs it, dvbridge_source_leave_luma()) */
    if (!leave) {
        if (!target(&p->scaled_luma, GL_R32F, width, height))
            return end(&state, false);
        glUseProgram(p->scale_luma_rows);
        bind(p, 0, p->luma_columns.texture);
        bind(p, 1, p->tables[1]);
        glUniform1i(p->sc_luma.columns, 0);
        glUniform1i(p->sc_luma.table, 1);
        glUniform1f(p->sc_luma.code_scale, code_scale);
        glUniform1i(p->sc_luma.last_row, lh - 1);
        glUniform1i(p->sc_luma.code_max, params->code_max);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    /* 3s: the rows of 4:2:2 chroma, two to a texel as pass 2 makes them */
    if (!target(&p->chroma, GL_RGBA16UI, width / 2, (height + 1) / 2))
        return end(&state, false);
    glUseProgram(few ? p->few_program[2] : p->scale_chroma_rows);
    bind(p, 0, few ? p->few_chroma.texture : p->chroma_columns.texture);
    bind(p, 1, few ? p->few_table[3] : p->tables[3]);
    if (few) {
        glUniform1i(p->few_rows.columns, 0);
        glUniform1i(p->few_rows.table, 1);
        glUniform1i(p->few_rows.last_texel, (sch - 1) >> 1);
        glUniform1i(p->few_rows.code_max, params->code_max);
    } else {
        glUniform1i(p->sc_chroma.columns, 0);
        glUniform1i(p->sc_chroma.table, 1);
        glUniform1i(p->sc_chroma.last_row, sch - 1);
        glUniform1i(p->sc_chroma.code_max, params->code_max);
        glUniform1i(p->sc_chroma.rows, height);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    const bool ok = end(&state, true);
    if (ok) {
        const int key[8] = {width, height, x, y, (int)margins[0], (int)margins[1],
                            (int)margins[2], (int)margins[3]};
        memcpy(p->rows_of, key, sizeof(key));
        p->rows_made = true;
        *scaled_luma = few ? p->few_luma.texture : leave ? p->luma_columns.texture : p->scaled_luma.texture;
        p->luma_left = leave ? lh : 0;
        p->few_left = few;
    }
    return ok;
}

/* Hades: active_rect: what the margins leave of the raster, within the picture's rectangle: a pixel asks four
 * comparisons whether it is of the picture, not eight, twice a pixel in pass 4 */
static void active_rect(int out[4], int width, int height, int x, int y, const unsigned margins[4])
{
    out[0] = larger((int)margins[0], x);
    out[1] = larger((int)margins[2], y);
    out[2] = -larger((int)margins[1] - 3840, -(x + width));
    out[3] = -larger((int)margins[3] - 2160, -(y + height));
}

unsigned dvbridge_source_rows_texture(const struct dvbridge_source_packer *p, int width, int height, int x, int y,
                                      const unsigned margins[4], int active[4])
{
    if (!p || !rows_of(p, width, height, x, y, margins))
        return 0;
    active_rect(active, width, height, x, y, margins);
    return p->rows_ipt ? p->ipt_rows.texture : p->chroma.texture;
}

/* the uniforms of COMMON; the luma on unit 0, the rows on unit 1 */
static void set_common(struct dvbridge_source_packer *p, const struct common_uniforms *u,
                       const struct dvbridge_source_params *params, unsigned luma, int width,
                       int height, int x, int y, const unsigned margins[4])
{
    bind(p, 0, luma);
    bind(p, 1, p->rows_ipt ? p->ipt_rows.texture : p->chroma.texture);
    glUniform1i(u->luma, 0);
    glUniform1i(u->rows, 1);
    glUniform4i(u->picture, x, y, width, height);
    int active[4];
    active_rect(active, width, height, x, y, margins);
    glUniform4iv(u->active, 1, active);
    glUniform3i(u->black, params->black[0], params->black[1], params->black[2]);
    glUniform1f(u->code_scale, (float)(1 << params->bits));
    /* GLSL matrices are column-major */
    float yf[9], lf[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            yf[j * 3 + i] = params->ycc_forward[i * 3 + j];
            lf[j * 3 + i] = params->lms_forward[i * 3 + j];
        }
    glUniformMatrix3fv(u->ycc_forward, 1, GL_FALSE, yf);
    glUniformMatrix3fv(u->lms_forward, 1, GL_FALSE, lf);
    glUniform3fv(u->offset, 1, params->offset);
    glUniform1i(u->affine, params->affine);
}

/* a row-major 3x3 matrix into a mat3 uniform (GLSL matrices are column-major) */
static void set_matrix(GLint location, const float m[9])
{
    float t[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            t[j * 3 + i] = m[i * 3 + j];
    glUniformMatrix3fv(location, 1, GL_FALSE, t);
}

/* the uniforms of DRAWN_OVER (passes 4 and 8): the inverse matrices, the codes' largest */
static void set_inverse(GLint ycc, GLint lms, GLint code_max,
                        const struct dvbridge_source_params *params)
{
    set_matrix(ycc, params->ycc_inverse);
    set_matrix(lms, params->lms_inverse);
    glUniform1i(code_max, params->code_max);
}

/* Hades: the IPT tunnel (dvbridge_source.h, dvbridge_ipt.h) */
bool dvbridge_source_ipt_setup(struct dvbridge_source_params *ipt,
                               const struct dvbridge_source_params *src)
{
    if (!ipt || !src || src->bits != 12)
        return false;
    static const int ycc[9] = DVBRIDGE_IPT_YCC, lms[9] = DVBRIDGE_IPT_LMS,
                     lms2020[9] = DVBRIDGE_LMS_2020;
    static const unsigned offsets[3] = DVBRIDGE_IPT_OFFSETS;
    double yccm[9], yccinv[9], l[9], linv[9], l2020[9], l2020inv[9], forward[9], inverse[9];
    for (int i = 0; i < 9; ++i) {
        yccm[i] = ycc[i] / 8192.0;
        l[i] = lms[i] / 16384.0;
        l2020[i] = lms2020[i] / 16384.0;
    }
    if (!invert3(yccm, yccinv) || !invert3(l, linv) || !invert3(l2020, l2020inv))
        return false;
    /* as dvbridge_source_setup() makes them for an RPU of profile 5 */
    *ipt = *src;
    multiply3(l2020inv, l, forward);
    multiply3(linv, l2020, inverse);
    for (int i = 0; i < 9; ++i) {
        ipt->ycc_forward[i] = (float)yccm[i];
        ipt->ycc_inverse[i] = (float)yccinv[i];
        ipt->lms_forward[i] = (float)forward[i];
        ipt->lms_inverse[i] = (float)inverse[i];
    }
    for (int i = 0; i < 3; ++i) {
        ipt->offset[i] = (float)(offsets[i] / (double)(1 << 28));
        ipt->black[i] = (int)((((int64_t)offsets[i] << 12) + (1 << 27)) >> 28);
    }
    ipt->affine = 0;
    return true;
}

void dvbridge_source_compute_rows(struct dvbridge_source_packer *p, bool use)
{
    if (p)
        p->compute_rows = use;
}

void dvbridge_source_fragment_rows(struct dvbridge_source_packer *p, bool use)
{
    if (p)
        p->fragment_rows = use;
}

bool dvbridge_source_compute_rows_usable(const struct dvbridge_source_packer *p)
{
    return p && p->rows_compute && !p->compute_failed;
}

bool dvbridge_source_rows_computed(const struct dvbridge_source_packer *p)
{
    return p && p->rows_made && p->rows_computed;
}

bool dvbridge_source_can_ipt(const struct dvbridge_source_packer *p)
{
    return p && p->ipt_luma_program && p->ipt_rows_program;
}

/* Hades: SMPTE ST 2084 in double precision, for the tables of pass 9: the EOTF of e in [0, 1], and the
 * OETF of y >= 0 (beyond 1 as well: an LMS of the tunnel can exceed 1 slightly) */
#define PQ_M1 (2610.0 / 16384.0)
#define PQ_M2 (2523.0 / 4096.0 * 128.0)
#define PQ_C1 (3424.0 / 4096.0)
#define PQ_C2 (2413.0 / 4096.0 * 32.0)
#define PQ_C3 (2392.0 / 4096.0 * 32.0)
static double pq_eotf(double e)
{
    const double p = pow(e, 1.0 / PQ_M2);
    return pow(fmax(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}

static double pq_oetf(double y)
{
    const double p = pow(y, PQ_M1);
    return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2);
}

/* f on [x0, x1] as the quadratic through its ends and its middle: f(x0 + t (x1 - x0)) ~ a + t (c1 +
 * t c2) */
static void quadratic(double (*f)(double), double x0, double x1, double q[3])
{
    const double a = f(x0), m = f((x0 + x1) / 2), b = f(x1);
    q[0] = a;
    q[1] = 4 * m - 3 * a - b;
    q[2] = 2 * (a + b) - 4 * m;
}

/* Hades: the PQ tables of pass 9, once (see the comment above IPT_HEAD): eotf_table, 256 x 32 RGBA32F,
 * a cell (Y at its start, c1, c2, 0) for each of 1/4096 of [2^-6, 1] (cells 64 to 4095) and each 1/256
 * of an octave of [2^-22, 2^-6) (4096 on), cell 0 Y = 0 (below 2^-22); oetf_table, 256 x 64 RGBA32F, a
 * cell (L' at its start as hi + lo, c1, c2) for each 1/128 of an octave of [2^-126, 2), and in cell
 * 16383 PQ(0). Cell 0 of eotf_table is all 0 and the quadratic of cell 16383 of oetf_table is 0
 * (c1 = c2 = 0): eotf1() and oetf1() take t from the bits of any value, also of one that they read
 * from those cells, where t then counts for nothing (the same values as with t = 0, with fewer
 * instructions: no select of t in the shader); checked here, the tables are not made otherwise */
static bool ipt_tables(struct dvbridge_source_packer *p)
{
    if (p->ipt_eotf && p->ipt_oetf)
        return true;
    float *e = calloc((size_t)256 * 32 * 4, sizeof(float));
    float *o = calloc((size_t)256 * 64 * 4, sizeof(float));
    bool ok = e && o;
    for (int j = 64; ok && j < 8192; ++j) {
        double x0, x1, q[3];
        if (j < 4096) {
            x0 = j / 4096.0;
            x1 = (j + 1) / 4096.0;
        } else {
            const double s = ldexp(1.0, ((j - 4096) >> 8) - 22);
            x0 = s * (1.0 + ((j - 4096) & 255) / 256.0);
            x1 = x0 + s / 256.0;
        }
        quadratic(pq_eotf, x0, x1, q);
        for (int i = 0; i < 3; ++i)
            e[4 * j + i] = (float)q[i];
    }
    for (int k = 0; ok && k < 16256; ++k) {
        const double s = ldexp(1.0, (k >> 7) - 126);
        const double x0 = s * (1.0 + (k & 127) / 128.0);
        double q[3];
        quadratic(pq_oetf, x0, x0 + s / 128.0, q);
        o[4 * k] = (float)q[0];
        o[4 * k + 1] = (float)(q[0] - (double)o[4 * k]);
        o[4 * k + 2] = (float)q[1];
        o[4 * k + 3] = (float)q[2];
    }
    if (ok) {
        const double z = pq_oetf(0.0);
        o[4 * 16383] = (float)z;
        o[4 * 16383 + 1] = (float)(z - (double)o[4 * 16383]);
    }
    /* (the two cells that the lookups count on to make t count for nothing: without them, no
     * tables, and the picture goes without the tunnel) */
    ok = ok && e[0] == 0.0f && e[1] == 0.0f && e[2] == 0.0f && o[4 * 16383 + 2] == 0.0f &&
         o[4 * 16383 + 3] == 0.0f;
    /* (the pixel store as it is by default, from no buffer, for the uploads; then as it was) */
    GLint unpack_buffer = 0, row_length = 0, skip_rows = 0, skip_pixels = 0, alignment = 4;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skip_pixels);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    for (int i = 0; ok && i < 2; ++i) {
        GLuint *t = i ? &p->ipt_oetf : &p->ipt_eotf;
        glGenTextures(1, t);
        glBindTexture(GL_TEXTURE_2D, *t);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 256, i ? 64 : 32);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, i ? 64 : 32, GL_RGBA, GL_FLOAT, i ? o : e);
        ok = glGetError() == GL_NO_ERROR;
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buffer);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, skip_pixels);
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    free(e);
    free(o);
    if (!ok) {
        glDeleteTextures(1, &p->ipt_eotf);
        glDeleteTextures(1, &p->ipt_oetf);
        p->ipt_eotf = p->ipt_oetf = 0;
    }
    return ok;
}

bool dvbridge_source_to_ipt(struct dvbridge_source_packer *p,
                            const struct dvbridge_source_params *src, unsigned luma, int width,
                            int height, int x, int y, const unsigned margins[4],
                            unsigned *ipt_luma)
{
    if (ipt_luma)
        *ipt_luma = 0;
    if (!picture_fits(p, src, width, height, x, y, margins) || src->bits != 12 || !luma ||
        !ipt_luma || !dvbridge_source_can_ipt(p) || !rows_of(p, width, height, x, y, margins) ||
        p->rows_ipt)
        return false;
    /* the active picture in the picture, and its pairs (those whose even pixel is in it, as pass 2) */
    const int x0 = (int)margins[0], x1 = 3840 - (int)margins[1];
    const int y0 = (int)margins[2], y1 = 2160 - (int)margins[3];
    const int a = (x0 > x ? x0 : x) - x, b = (x1 < x + width ? x1 : x + width) - x;
    const int c = (y0 > y ? y0 : y) - y, d = (y1 < y + height ? y1 : y + height) - y;
    const int first_pair = (a + 1) / 2, last_pair = (b + 1) / 2 - 1;
    if (a >= b || c >= d || first_pair > last_pair)
        return false;
    /* YCCtoRGB of the RPU; the T of the RPU (linear BT.2020 RGB for profiles 7 and 8, the LMS of
     * profile 5 without its crosstalk) to the LMS of the tunnel without its crosstalk, through the
     * RPU's own RGBtoLMS (Hades: so that a picture of profile 5 goes from the matrices of its RPU to
     * those of the tunnel, as a licensed core sends it); and the inverse of YCCtoRGB of the tunnel
     * (row-major here, set_matrix() transposes) */
    static const int ycc[9] = DVBRIDGE_IPT_YCC, lms[9] = DVBRIDGE_IPT_LMS;
    double yccm[9], yccinv[9], l[9], linv[9], lsrc[9], to_lms[9];
    for (int i = 0; i < 9; ++i) {
        yccm[i] = ycc[i] / 8192.0;
        l[i] = lms[i] / 16384.0;
        lsrc[i] = src->lms_rpu[i] / 16384.0;
    }
    if (!invert3(yccm, yccinv) || !invert3(l, linv))
        return false;
    multiply3(linv, lsrc, to_lms);
    float to_lmsf[9], to_iptf[9];
    for (int i = 0; i < 9; ++i) {
        to_lmsf[i] = (float)to_lms[i];
        to_iptf[i] = (float)yccinv[i];
    }
    struct dvbridge_gl_state state;
    begin(p, &state);
    if (!ipt_tables(p))
        return end(&state, false);
    const int cw = (width + 1) / 2, half = (height + 1) / 2;
    /* Hades: by the compute form (9c) where the compute forms are asked for and it was made; where it
     * fails (a GL error), the codes are made again by 9a and 9b at once, and 9c is not tried again on
     * this GPU */
    bool compute = p->compute_rows && p->ipt_compute && !p->ipt_compute_failed;
    for (;;) {
        for (int k = 0; k < (compute ? 1 : 2); ++k) {
            const struct ipt_uniforms *u = compute ? &p->ic : k ? &p->ir : &p->il;
            /* (both textures made, that of the fragment pass k bound last; 9c writes both) */
            struct texture *into = k ? &p->ipt_rows : &p->ipt_luma;
            struct texture *other = k ? &p->ipt_luma : &p->ipt_rows;
            if (!target(other, k ? GL_R32F : GL_RGBA16UI, k ? width : cw, k ? height : half) ||
                !target(into, k ? GL_RGBA16UI : GL_R32F, k ? cw : width, k ? half : height))
                return end(&state, false);
            glUseProgram(compute ? p->ipt_compute : k ? p->ipt_rows_program : p->ipt_luma_program);
            bind(p, 0, luma);
            bind(p, 1, p->chroma.texture);
            glUniform1i(u->luma, 0);
            glUniform1i(u->rows, 1);
            set_matrix(u->ycc_src, src->ycc_forward);
            set_matrix(u->to_lms, to_lmsf);
            set_matrix(u->to_ipt, to_iptf);
            glUniform3fv(u->off_src, 1, src->offset);
            glUniform4i(u->active, a, c, b, d);
            glUniform2i(u->pairs, first_pair, last_pair);
            bind(p, 2, p->ipt_eotf);
            bind(p, 3, p->ipt_oetf);
            glUniform1i(u->eotf, 2);
            glUniform1i(u->oetf, 3);
            if (!compute) {
                if (k)
                    glUniform1i(p->ir_rows, height);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                continue;
            }
            glUniform1i(p->ic_rows, height);
            glUniform3i(p->ic_size, cw, half, width);
            /* (as 2c: what the GPU did before done first, the codes written for the passes that
             * sample them) */
            glMemoryBarrier(GL_ALL_BARRIER_BITS);
            glBindImageTexture(0, p->ipt_luma.texture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
            glBindImageTexture(1, p->ipt_rows.texture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16UI);
            glDispatchCompute((GLuint)((cw + IPT_GROUP - 1) / IPT_GROUP),
                              (GLuint)((half + IPT_GROUP - 1) / IPT_GROUP), 1);
            glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                            GL_FRAMEBUFFER_BARRIER_BIT);
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
            glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16UI);
        }
        if (!compute || glGetError() == GL_NO_ERROR)
            break;
        p->ipt_compute_failed = true;
        compute = false;
        fprintf(stderr, "DV source transport: the compute form of pass 9 failed on this GPU; the "
                        "codes of the IPT tunnel are made by its fragment passes\n");
    }
    p->ipt_computed = compute;
    const bool ok = end(&state, true);
    if (ok) {
        p->rows_ipt = true;
        *ipt_luma = p->ipt_luma.texture;
    }
    return ok;
}

bool dvbridge_source_ipt_compute_usable(const struct dvbridge_source_packer *p)
{
    return p && p->ipt_compute && !p->ipt_compute_failed;
}

bool dvbridge_source_ipt_computed(const struct dvbridge_source_packer *p)
{
    return p && p->rows_ipt && p->ipt_computed;
}

/* Hades: the tiles of what is drawn over, on unit 3, and how a pass takes them (tiles_mode) */
static void set_tiles(struct dvbridge_source_packer *p, GLint tiles, GLint mode, int how)
{
    /* (Hades: those that 7c made where the cache took this frame's picture, else those of 7) */
    bind(p, 3, how ? p->tiles_texture : 0);
    glUniform1i(tiles, 3);
    glUniform1i(mode, how);
}

/* Hades: the vertices that passes 3 and 4 draw (TILED_VERTEX): the triangle over the raster, or
 * a quad for each tile */
static GLsizei tiled_vertices(int how)
{
    return how ? 6 * DRAWN_COLUMNS * DRAWN_ROWS : 3;
}

void dvbridge_source_drawn(struct dvbridge_source_packer *p, unsigned gui, int width, int height)
{
    if (!p)
        return;
    const bool known = gui && width > 0 && height > 0 && width <= 16384 && height <= 16384;
    p->gui = known ? gui : 0;
    p->gui_w = known ? width : 0;
    p->gui_h = known ? height : 0;
}

void dvbridge_source_gui_in_place(struct dvbridge_source_packer *p, float peak, float gamma)
{
    if (!p)
        return;
    /* Hades: a tone curve that Kodi's composite does not take is not composited here: the caller
     * composites the GUI (as for any peak that is not asked) */
    const bool curve = gamma == 0.0f || (gamma >= 1.0f && gamma <= 3.0f);
    p->inplace_asked = curve && isfinite(peak) && peak > 0.0f && peak <= 1.0f ? peak : 0.0f;
    p->inplace_gamma_asked = curve ? gamma : 0.0f;
}

bool dvbridge_source_can_gui_in_place(const struct dvbridge_source_packer *p)
{
    return p && p->pack_gui && !p->inplace_failed;
}

bool dvbridge_source_gui_in_placed(const struct dvbridge_source_packer *p)
{
    return p && p->inplace;
}

unsigned dvbridge_source_gui_placed(const struct dvbridge_source_packer *p)
{
    return p && p->inplace ? p->inplace_gui : 0;
}

_Static_assert(DVBRIDGE_SOURCE_TILE == DRAWN_TILE && DVBRIDGE_SOURCE_TILE_COLUMNS == DRAWN_COLUMNS &&
                   DVBRIDGE_SOURCE_TILE_ROWS == DRAWN_ROWS,
               "the tile mask of dvbridge_source.h is that of the passes");

bool dvbridge_source_tiles_request(struct dvbridge_source_packer *p, unsigned serial)
{
    /* (the tiles of this picture: made by dvbridge_source_picture(), and still those of it) */
    if (!p || !p->tiles_mode || !p->tiles_texture || p->tr_fence)
        return false;
    const size_t bytes = (size_t)DRAWN_COLUMNS * DRAWN_ROWS * 4;
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    GLint pack = 0, alignment = 4;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    bool ok = true;
    if (!p->tr_framebuffer)
        glGenFramebuffers(1, &p->tr_framebuffer);
    if (!p->tr_buffer) {
        glGenBuffers(1, &p->tr_buffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, p->tr_buffer);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)bytes, NULL, GL_STREAM_READ);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, p->tr_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->tiles_texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        ok = false;
    if (ok) {
        /* (RGBA and unsigned bytes: what every implementation reads from an 8-bit target; the tiles
         * of the passes are R8 or RGBA8, the flag in red) */
        glBindBuffer(GL_PIXEL_PACK_BUFFER, p->tr_buffer);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, DRAWN_COLUMNS, DRAWN_ROWS, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        p->tr_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
        glPixelStorei(GL_PACK_ALIGNMENT, alignment);
        ok = p->tr_fence && glGetError() == GL_NO_ERROR;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    dvbridge_gl_state_restore(&state);
    if (!ok) {
        if (p->tr_fence)
            glDeleteSync(p->tr_fence);
        p->tr_fence = NULL;
        dvbridge_gl_drain_errors();
        return false;
    }
    p->tr_serial = serial;
    return true;
}

int dvbridge_source_tiles_poll(struct dvbridge_source_packer *p, uint8_t *mask, unsigned *serial)
{
    if (!p || !p->tr_fence)
        return -1;
    /* (not waited for: a read that is not done is asked again next time) */
    const GLenum waited = glClientWaitSync(p->tr_fence, 0, 0);
    if (waited == GL_TIMEOUT_EXPIRED)
        return 0;
    glDeleteSync(p->tr_fence);
    p->tr_fence = NULL;
    if (waited != GL_ALREADY_SIGNALED && waited != GL_CONDITION_SATISFIED)
        return -1;
    GLint pack = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, p->tr_buffer);
    const uint8_t *d = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
                                        (GLsizeiptr)DRAWN_COLUMNS * DRAWN_ROWS * 4, GL_MAP_READ_BIT);
    if (d && mask) {
        for (unsigned i = 0; i < DRAWN_COLUMNS * DRAWN_ROWS; ++i)
            mask[i] = d[4 * i] > 127;
    }
    if (d)
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    if (!d)
        return -1;
    if (serial)
        *serial = p->tr_serial;
    return 1;
}

void dvbridge_source_forget(struct dvbridge_source_packer *p)
{
    if (!p)
        return;
    p->inplace = false;
    p->inplace_asked = 0.0f;
    p->gui = 0;
    p->tiles_mode = 0;
    p->picture_level = 0;
    /* (Hades: and the cache, which this frame does not take) */
    p->drawn_key = 0;
    p->cache_frame = false;
}

void dvbridge_source_black_lift(struct dvbridge_source_packer *p, unsigned lift)
{
    if (p)
        p->lift = lift < DVBRIDGE_BLACK_LIFT_MAX ? lift : DVBRIDGE_BLACK_LIFT_MAX;
}

void dvbridge_source_brighter(struct dvbridge_source_packer *p, const unsigned codes[3])
{
    if (!p)
        return;
    for (int i = 0; i < 3; ++i)
        p->bright[i] = codes && codes[2] > codes[1] ? codes[i] : 0u;
}

void dvbridge_source_gui_cache(struct dvbridge_source_packer *p, bool use)
{
    if (!p)
        return;
    p->cache_wanted = use;
    if (!use)
        p->key_valid = false; /* (what it holds is not kept up to date while it is off) */
}

bool dvbridge_source_gui_cache_usable(const struct dvbridge_source_packer *p)
{
    return p && p->cache_usable;
}

void dvbridge_source_drawn_key(struct dvbridge_source_packer *p, uint64_t key)
{
    if (p)
        p->drawn_key = key;
}

void dvbridge_source_gui_cache_check(struct dvbridge_source_packer *p, bool check)
{
    if (p)
        p->cache_check = check;
}

bool dvbridge_source_gui_cache_tiles(struct dvbridge_source_packer *p, unsigned counts[4])
{
    if (!p || !counts || !p->stats_valid)
        return false;
    memcpy(counts, p->stats, sizeof(p->stats));
    return true;
}

/* Hades: the state of the cache cleared: no tile holds kept bytes */
static void cache_clear(struct dvbridge_source_packer *p)
{
    for (int i = 0; i < 2; ++i)
        if (target(&p->state[i], GL_R8, DRAWN_COLUMNS, DRAWN_ROWS)) {
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }
}

/* Hades: the level that draw_picture() draws the picture of a frame with the GUI at, as it chooses
 * it (but for a target that cannot be made: see make_cached_tiles()) */
static int predicted_level(const struct dvbridge_source_packer *p,
                           const struct dvbridge_source_params *params)
{
    if (params->affine || p->gui_level < 1 || !p->picture_corr)
        return 0;
    return p->gui_level >= 2 && p->picture_flag ? 2 : 1;
}

/* Hades: passes 6c, 6p and 7c (the GUI cache, dvbridge_source.h), in place of 6 and 7: false where
 * they could not be made (then the cache is no longer used, and 6 and 7 are drawn) */
static bool make_cached_tiles(struct dvbridge_source_packer *p,
                              const struct dvbridge_source_params *params)
{
    struct cache_key key;
    memset(&key, 0, sizeof(key));
    key.params = *params;
    key.level = predicted_level(p, params);
    key.gui_w = p->gui_w;
    key.gui_h = p->gui_h;
    key.composite = p->drawn_key;
    key.lift = p->lift;
    memcpy(key.bright, p->bright, sizeof(key.bright));
    /* the copy of the GUI texture that its texels are compared with, of its size (made: every texel
     * transparent, which no opaque texel is) */
    const bool fresh = !p->gui_prev.texture || p->gui_prev.w != p->gui_w || p->gui_prev.h != p->gui_h;
    if (!target(&p->gui_prev, GL_RGBA8, p->gui_w, p->gui_h))
        return false;
    if (fresh) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    if (fresh || !p->key_valid || memcmp(&key, &p->key, sizeof(key))) {
        cache_clear(p);
        memcpy(&p->key, &key, sizeof(key)); /* (its padding too: memset above) */
        p->key_valid = true;
    }
    const int qw = (p->gui_w + 3) / 4, qh = (p->gui_h + 3) / 4;
    const int gw = (qw + 3) / 4, gh = (qh + 3) / 4;
    /* 6c */
    if (!target(&p->blocks_quarter, GL_RGBA8, qw, qh))
        return false;
    glUseProgram(p->blocks_program);
    bind(p, 0, p->gui);
    bind(p, 1, p->gui_prev.texture);
    glUniform1i(p->bk.gui, 0);
    glUniform1i(p->bk.prev, 1);
    glUniform2i(p->bk.size, p->gui_w, p->gui_h);
    glUniform1i(p->bk.from_gui, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!target(&p->blocks, GL_RGBA8, gw, gh))
        return false;
    bind(p, 0, p->blocks_quarter.texture);
    bind(p, 1, 0);
    glUniform2i(p->bk.size, qw, qh);
    glUniform1i(p->bk.from_gui, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    /* 6p: the blocks that changed, into the copy */
    if (!target(&p->gui_prev, GL_RGBA8, p->gui_w, p->gui_h))
        return false;
    glUseProgram(p->prev_program);
    bind(p, 0, p->blocks.texture);
    bind(p, 1, p->gui);
    glUniform1i(p->pv.tiles, 0);
    glUniform1i(p->pv_gui, 1);
    glUniform2i(p->pv.size, p->gui_w, p->gui_h);
    glDrawArrays(GL_TRIANGLES, 0, 6 * gw * gh);
    /* 7c, into the tiles and the other state */
    const int next = 1 - p->state_now;
    if (!target(&p->ctiles, GL_RGBA8, DRAWN_COLUMNS, DRAWN_ROWS) ||
        !target(&p->state[next], GL_R8, DRAWN_COLUMNS, DRAWN_ROWS) ||
        !target(&p->state[p->state_now], GL_R8, DRAWN_COLUMNS, DRAWN_ROWS))
        return false;
    if (!p->decide_fbo[next])
        glGenFramebuffers(1, &p->decide_fbo[next]);
    glBindFramebuffer(GL_FRAMEBUFFER, p->decide_fbo[next]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->ctiles.texture, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           p->state[next].texture, 0);
    static const GLenum BUFFERS[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, BUFFERS);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return false;
    glViewport(0, 0, DRAWN_COLUMNS, DRAWN_ROWS);
    glUseProgram(p->decide_program);
    bind(p, 0, p->blocks.texture);
    bind(p, 1, p->state[p->state_now].texture);
    glUniform1i(p->dc_tiles, 0);
    glUniform1i(p->dc_state, 1);
    glUniform2i(p->dc_size, p->gui_w, p->gui_h);
    glUniform1i(p->dc_allowed, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    bind(p, 1, 0);
    if (glGetError() != GL_NO_ERROR)
        return false;
    p->state_now = next;
    p->tiles_texture = p->ctiles.texture;
    return true;
}

/* Hades: passes 6 and 7, for the texture that dvbridge_source_drawn() gave: false where they could
 * not be made (then what is drawn over is not known). Hades: 6c, 6p and 7c where the GUI cache is
 * asked for and the composite's key given (*cached: the tiles hold what 7c decided). */
static bool make_tiles(struct dvbridge_source_packer *p, const struct dvbridge_source_params *params,
                       bool *cached)
{
    *cached = false;
    p->tiles_texture = p->tiles.texture;
    if (!p->drawn_usable || !p->gui)
        return false;
    if (p->cache_wanted && p->cache_usable && !p->drawn_key)
        p->key_valid = false; /* (a composite whose key is not known: what is kept is forgotten) */
    if (p->cache_wanted && p->cache_usable && p->drawn_key) {
        if (make_cached_tiles(p, params)) {
            *cached = true;
            return true;
        }
        /* (the cache is no longer used; 6 and 7 as before, their errors their own) */
        dvbridge_gl_drain_errors();
        p->cache_usable = false;
        p->key_valid = false;
        p->tiles_texture = p->tiles.texture;
        fprintf(stderr, "DV source transport: the passes of the GUI cache failed; the GUI is "
                        "converted at every frame, as before\n");
    }
    /* the GUI texture to a quarter of its size, and that to its tiles (ceil(ceil(n / 4) / 4) is
     * ceil(n / 16)) */
    const int qw = (p->gui_w + 3) / 4, qh = (p->gui_h + 3) / 4;
    const int gw = (qw + 3) / 4, gh = (qh + 3) / 4;
    if (!target(&p->gui_quarter, GL_R8, qw, qh))
        return false;
    glUseProgram(p->gui_tiles_program);
    bind(p, 0, p->gui);
    glUniform1i(p->gt_gui, 0);
    glUniform2i(p->gt_size, p->gui_w, p->gui_h);
    glUniform1i(p->gt_alpha, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!target(&p->gui_tiles, GL_R8, gw, gh))
        return false;
    bind(p, 0, p->gui_quarter.texture);
    glUniform2i(p->gt_size, qw, qh);
    glUniform1i(p->gt_alpha, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!target(&p->tiles, GL_R8, DRAWN_COLUMNS, DRAWN_ROWS))
        return false;
    glUseProgram(p->drawn_program);
    bind(p, 0, p->gui_tiles.texture);
    glUniform1i(p->dr_tiles, 0);
    glUniform2i(p->dr_size, p->gui_w, p->gui_h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    p->tiles_texture = p->tiles.texture;
    return glGetError() == GL_NO_ERROR;
}

/* Hades: a framebuffer of pass 3 with a second target, bound: the texture of the picture of
 * framebuffer (bound, and checked by the caller) and second (made of format if it is not). False,
 * with framebuffer bound again, where it cannot be made. */
static bool second_target(unsigned framebuffer, struct texture *second, GLenum format, GLuint *fbo)
{
    GLint kind = 0, picture = 0, level = -1;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
    if (kind == GL_TEXTURE) {
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                              GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &picture);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                              GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &level);
    }
    bool ok = framebuffer && kind == GL_TEXTURE && picture > 0 && level == 0 &&
              target(second, format, 3840, 2160);
    if (ok) {
        if (!*fbo)
            glGenFramebuffers(1, fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, (GLuint)picture,
                               0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, second->texture,
                               0);
        static const GLenum BUFFERS[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, BUFFERS);
        ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
             glGetError() == GL_NO_ERROR;
    }
    if (!ok) {
        dvbridge_gl_drain_errors();
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    }
    glViewport(0, 0, 3840, 2160);
    return ok;
}

/* ... of PICTURE_CORR, with the corrections */
static bool corrections_target(struct dvbridge_source_packer *p, unsigned framebuffer)
{
    return second_target(framebuffer, &p->corrections, GL_RGBA32F, &p->corrections_fbo);
}

/* ... of PICTURE_FLAG, with the flags of the simplified rounding */
static bool flags_target(struct dvbridge_source_packer *p, unsigned framebuffer)
{
    return second_target(framebuffer, &p->flags, GL_R8, &p->flags_fbo);
}

/* pass 3 into framebuffer: how 0 everywhere, 1 in the tiles, 2 outside them. Hades: at the level
 * of the conversion under the GUI asked for (level), or the highest below it that can be drawn:
 * *drawn (0: the picture alone, as before; 1, with the corrections, PICTURE_CORR; 2, with the
 * flags of the simplified rounding, PICTURE_FLAG) */
static bool draw_picture(struct dvbridge_source_packer *p,
                         const struct dvbridge_source_params *params, unsigned luma, int width,
                         int height, int x, int y, const unsigned margins[4], unsigned framebuffer,
                         int how, int level, int *drawn)
{
    *drawn = 0;
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLint red = 0, alpha = 0, type = 0;
    glGetIntegerv(GL_RED_BITS, &red);
    glGetIntegerv(GL_ALPHA_BITS, &alpha);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
    /* 32-bit floats: the alpha of 2 and its 2 - a are exact */
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || red != 32 ||
        alpha != 32 || type != GL_FLOAT)
        return false;
    glViewport(0, 0, 3840, 2160);
    /* Hades: where pass 8 will convert what is drawn over the picture and a level is asked for, the
     * picture with the flags of the simplified rounding (level 2) or with its corrections (level 1),
     * where their programs were made and their target can be; else the picture alone */
    if (!params->affine && level >= 1 && p->picture_corr) {
        if (level >= 2 && p->picture_flag && flags_target(p, framebuffer)) {
            glUseProgram(p->picture_flag);
            set_common(p, &p->fc, params, luma, width, height, x, y, margins);
            set_tiles(p, p->f_more.tiles, p->f_more.mode, how);
            glUniform1i(p->f_more.flip, 0);
            glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(how));
            *drawn = 2;
            return true;
        }
    }
    if (!params->affine && level >= 1 && p->picture_corr && corrections_target(p, framebuffer)) {
        glUseProgram(p->picture_corr);
        set_common(p, &p->rc, params, luma, width, height, x, y, margins);
        set_tiles(p, p->r_more.tiles, p->r_more.mode, how);
        glUniform1i(p->r_more.flip, 0);
        set_matrix(p->r_more.ycc_inverse, params->ycc_inverse);
        set_matrix(p->r_more.lms_inverse, params->lms_inverse);
        glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(how));
        *drawn = 1;
        return true;
    }
    glUseProgram(p->picture);
    set_common(p, &p->cc, params, luma, width, height, x, y, margins);
    set_tiles(p, p->cc_tiles, p->cc_mode, how);
    glUniform1i(p->cc_flip, 0);
    glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(how));
    return true;
}

bool dvbridge_source_picture(struct dvbridge_source_packer *p,
                             const struct dvbridge_source_params *params, unsigned luma, int width,
                             int height, int x, int y, const unsigned margins[4],
                             unsigned framebuffer)
{
    /* Hades: (the GUI read in place is asked for this picture only) */
    const float inplace = p ? p->inplace_asked : 0.0f;
    const float inplace_gamma = p ? p->inplace_gamma_asked : 0.0f;
    if (p) {
        p->tiles_mode = 0;
        p->picture_level = 0;
        p->cache_frame = false;
        p->inplace = false;
        p->inplace_asked = 0.0f;
    }
    if (!picture_fits(p, params, width, height, x, y, margins) || !luma || !framebuffer ||
        !rows_of(p, width, height, x, y, margins)) {
        if (p) {
            p->gui = 0;
            p->drawn_key = 0;
        }
        return false;
    }
    struct dvbridge_gl_state state;
    begin(p, &state);
    /* Hades: in the tiles that what is drawn over may reach, where that is known; the whole
     * picture where it is not, or where the tiles could not be made (whose GL errors are then not
     * the picture's). Hades: with the GUI cache, not in the tiles copied from it (unless check). */
    bool cached = false;
    const int how = make_tiles(p, params, &cached) ? 1 : 0;
    const unsigned gui = p->gui;
    p->gui = 0;
    p->drawn_key = 0;
    if (!how)
        dvbridge_gl_drain_errors();
    /* Hades: Kodi's GUI read in place by pass 4 (PACK_GUI): pass 3 is not drawn, and the caller does
     * not composite the GUI (dvbridge_source_gui_in_placed()); in the tiles that it may reach, or
     * over the whole raster where they could not be made. Not with the GUI cache, which reads the
     * picture of pass 3 with the GUI composited over it. */
    if (inplace > 0.0f && gui && params->affine && !cached && p->pack_gui && !p->inplace_failed) {
        if (!end(&state, true))
            return false;
        p->inplace = true;
        p->inplace_gui = gui;
        p->inplace_peak = inplace;
        p->inplace_gamma = inplace_gamma;
        p->tiles_mode = how;
        return true;
    }
    int level = 0;
    const bool drawn = draw_picture(p, params, luma, width, height, x, y, margins, framebuffer,
                                    how && cached && !p->cache_check ? 4 : how, p->gui_level,
                                    &level);
    /* Hades: a picture drawn at another level than the one the cache's key holds (its target could
     * not be made): its tiles copied are drawn too, and this frame does not take the cache, whose
     * bytes are forgotten */
    bool whole = true;
    if (drawn && cached && level != p->key.level) {
        int again = 0;
        if (!p->cache_check)
            whole = draw_picture(p, params, luma, width, height, x, y, margins, framebuffer, 9, level,
                                 &again) && again == level;
        cached = false;
        p->key_valid = false;
    }
    if (!end(&state, drawn && whole))
        return false;
    p->tiles_mode = how;
    p->picture_level = level;
    p->cache_frame = cached;
    p->cache_level = level;
    return true;
}

bool dvbridge_source_complete(struct dvbridge_source_packer *p,
                              const struct dvbridge_source_params *params, unsigned luma, int width,
                              int height, int x, int y, const unsigned margins[4],
                              unsigned framebuffer)
{
    /* Hades: a picture whose GUI was to be read in place has no pass 3 at all: drawn whole now,
     * and the GUI is composited over it by the caller, as before (dvbridge_source_gui_in_placed()) */
    if (p && p->inplace) {
        p->inplace = false;
        p->tiles_mode = 0;
        p->picture_level = 0;
        p->cache_frame = false;
        if (!picture_fits(p, params, width, height, x, y, margins) || !luma || !framebuffer ||
            !rows_of(p, width, height, x, y, margins))
            return false;
        struct dvbridge_gl_state whole;
        begin(p, &whole);
        int level = 0;
        const bool drawn = draw_picture(p, params, luma, width, height, x, y, margins, framebuffer,
                                        0, p->gui_level, &level);
        p->picture_level = drawn ? level : 0;
        return end(&whole, drawn);
    }
    if (!p || !p->tiles_mode)
        return true;
    if (!picture_fits(p, params, width, height, x, y, margins) || !luma || !framebuffer ||
        !rows_of(p, width, height, x, y, margins))
        return false;
    struct dvbridge_gl_state state;
    begin(p, &state);
    /* (Hades: the rest at the level the picture was drawn at. Hades: with the GUI cache, the tiles
     * copied from it too, where they were not drawn, and this frame does not take it: something else
     * is drawn over the picture) */
    int level = 0;
    const int rest = p->cache_frame && !p->cache_check ? 5 : 2;
    p->cache_frame = false;
    if (!draw_picture(p, params, luma, width, height, x, y, margins, framebuffer, rest,
                      p->picture_level, &level)) {
        p->picture_level = 0;
        return end(&state, false);
    }
    /* Hades: what pass 3 writes for pass 8 is wherever pass 8 reads it only where both draws wrote
     * it at one level; else pass 8 takes nothing from pass 3 (level 0) */
    if (level != p->picture_level)
        p->picture_level = 0;
    if (!end(&state, true))
        return false;
    p->tiles_mode = 0;
    return true;
}

/* the framebuffer of the transport bound; whether it is one: linear, 8 bits a component, no multisampling */
static bool transport_target(unsigned framebuffer)
{
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLint red = 0, green = 0, blue = 0, samples = 0, encoding = 0;
    glGetIntegerv(GL_RED_BITS, &red);
    glGetIntegerv(GL_GREEN_BITS, &green);
    glGetIntegerv(GL_BLUE_BITS, &blue);
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK,
                                          GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && red == 8 && green == 8 &&
           blue == 8 && samples <= 1 && encoding == GL_LINEAR;
}

bool dvbridge_source_can_own_luma(const struct dvbridge_source_packer *p)
{
    return p && p->own[0][0].program && !p->own_failed;
}

void dvbridge_source_leave_luma(struct dvbridge_source_packer *p, bool leave)
{
    if (p)
        p->leave_luma = leave;
}

bool dvbridge_source_pack_own(struct dvbridge_source_packer *p, const struct dvbridge_source_params *params,
                              const struct dvbridge_source_codes *codes, int width, int height, int x, int y,
                              const unsigned margins[4], unsigned framebuffer, const uint32_t packets[512],
                              unsigned count, bool flip_y)
{
    if (p) {
        p->pairs_missed = false;
        p->drawn_level = 0;
        p->stats_valid = false;
        p->cache_frame = false;
        p->inplace = false;
    }
    if (!dvbridge_source_can_own_luma(p) || !picture_fits(p, params, width, height, x, y, margins) ||
        !packets || !count || count > 16 || !rows_of(p, width, height, x, y, margins) ||
        (codes ? !codes->base || !codes->table : !p->luma_left))
        return false;
    const int form = !codes ? p->few_left ? 3 : 2 : codes->layer ? 1 : 0;
    struct dvbridge_gl_state state;
    begin(p, &state);
    if (!transport_target(framebuffer))
        return end(&state, false);
    glViewport(0, 0, 3840, 2160);
    bind(p, 0, codes ? codes->base : form == 3 ? p->few_luma.texture : p->luma_columns.texture);
    bind(p, 1, p->rows_ipt ? p->ipt_rows.texture : p->chroma.texture);
    bind(p, 2, codes ? codes->table : form == 3 ? p->few_table[1] : p->tables[1]);
    if (form == 1)
        bind(p, 3, codes->layer);
    int active[4], inside[4];
    active_rect(active, width, height, x, y, margins);
    memcpy(inside, active, sizeof(inside));
    inside[0] += inside[0] & 1;
    inside[1] = larger(inside[1], (int)((count * 3072 + 3839) / 3840)); /* the rows of the metadata */
    if (flip_y) { /* as the framebuffer has them */
        const int top = inside[1];
        inside[1] = 2160 - inside[3];
        inside[3] = 2160 - top;
    }
    const bool inner = inside[0] < inside[2] && inside[1] < inside[3] && !p->lift && !p->bright[2];
    for (int i = 0; i < 1 + inner; ++i) {
        const struct own_program *u = &p->own[form][i];
        glUseProgram(u->program);
        glUniform1i(u->luma, 0);
        glUniform1i(u->chroma, 1);
        glUniform1i(u->table, 2);
        if (codes) {
            glUniform1f(u->base_scale, codes->base_scale);
            glUniform1i(u->base_max, codes->base_max);
            glUniform1i(u->layer, 3);
        } else {
            glUniform1i(u->last, form == 3 ? (p->luma_left - 1) >> 2 : p->luma_left - 1);
            glUniform1i(u->code_max, params->code_max);
        }
        if (i) {
            glUniform3i(u->place, -x, flip_y ? 2159 - y : -y, flip_y ? -1 : 1);
            draw_part(inside[0], inside[1], inside[2], inside[3]);
            break;
        }
        glUniform4i(u->picture, x, y, width, height);
        glUniform4iv(u->active, 1, active);
        glUniform3i(u->black, params->black[0], params->black[1], params->black[2]);
        glUniform4uiv(u->words, 128, packets);
        glUniform1ui(u->count, count);
        glUniform1ui(u->flip, flip_y);
        glUniform1ui(u->lift, p->lift);
        glUniform3ui(u->bright, p->bright[0], p->bright[1], p->bright[2]);
        if (!inner) {
            glDrawArrays(GL_TRIANGLES, 0, 3);
            break;
        }
        glEnable(GL_SCISSOR_TEST);
        draw_around(3840, 2160, inside[0], inside[1], inside[2], inside[3]);
    }
    const bool ok = glGetError() == GL_NO_ERROR;
    if (!ok) {
        dvbridge_gl_drain_errors();
        p->own_failed = true;
        fprintf(stderr, "DV source transport: the packing that makes its own luma failed; the luma of this "
                        "frame and of those after it is drawn in a pass of its own\n");
    }
    return end(&state, ok);
}

bool dvbridge_source_pack(struct dvbridge_source_packer *p,
                          const struct dvbridge_source_params *params, unsigned luma, int width,
                          int height, int x, int y, unsigned layer, const unsigned margins[4],
                          unsigned framebuffer, const uint32_t packets[512], unsigned count,
                          bool flip_y)
{
    if (p) {
        p->pairs_missed = false;
        p->drawn_level = 0;
        p->stats_valid = false;
    }
    /* Hades: the GUI cache, where this frame's picture took it (and is packed with what was drawn
     * over it): its tiles copied are not packed, those packed into it are, into it */
    const bool cached = p && p->cache_frame && layer && p->tiles_mode && count <= 16 &&
                        p->picture_level == p->cache_level;
    if (p)
        p->cache_frame = false;
    if (!picture_fits(p, params, width, height, x, y, margins) || !luma || !packets || !count ||
        count > 16 || !rows_of(p, width, height, x, y, margins))
        return false;
    struct dvbridge_gl_state state;
    begin(p, &state);
    if (!transport_target(framebuffer))
        return end(&state, false);
    /* Hades: pass 8, where decoding is not affine and something was drawn over the picture, in the
     * tiles that it may reach (or over the whole raster): the pixels drawn over converted back once
     * each. Where it is not drawn, pass 4 converts them itself (the same codes, more slowly). */
    bool pairs = false;
    if (layer && !params->affine && p->pairs_program) {
        const int pairs_how = p->tiles_mode ? (cached && !p->cache_check ? 4 : 1) : 0;
        if (target(&p->pairs, GL_RGBA16UI, 1920, 2160)) {
            /* Hades: at the level pass 3 drew the picture at */
            const int level = p->picture_level;
            if (level == 2 && p->pairs_simple) {
                glUseProgram(p->pairs_simple);
                set_common(p, &p->sc, params, luma, width, height, x, y, margins);
                bind(p, 2, layer);
                glUniform1i(p->s_more.drawn, 2);
                set_tiles(p, p->s_more.tiles, p->s_more.mode, pairs_how);
                glUniform1i(p->s_more.flip, 0);
                set_inverse(p->s_more.ycc_inverse, p->s_more.lms_inverse, p->s_more.code_max, params);
                bind(p, 5, p->flags.texture);
                glUniform1i(p->s_more.flags, 5);
            } else if (level == 1 && p->pairs_corr) {
                glUseProgram(p->pairs_corr);
                set_common(p, &p->q1c, params, luma, width, height, x, y, margins);
                bind(p, 2, layer);
                glUniform1i(p->q1.drawn, 2);
                set_tiles(p, p->q1.tiles, p->q1.mode, pairs_how);
                glUniform1i(p->q1.flip, 0);
                set_inverse(p->q1.ycc_inverse, p->q1.lms_inverse, p->q1.code_max, params);
                glUniform1i(p->q1.apart, 0);
                bind(p, 5, p->corrections.texture);
                glUniform1i(p->q1.corrections, 5);
            } else {
                glUseProgram(p->pairs_program);
                set_common(p, &p->qc, params, luma, width, height, x, y, margins);
                bind(p, 2, layer);
                glUniform1i(p->q.drawn, 2);
                set_tiles(p, p->q.tiles, p->q.mode, pairs_how);
                glUniform1i(p->q.flip, 0);
                set_inverse(p->q.ycc_inverse, p->q.lms_inverse, p->q.code_max, params);
                glUniform1i(p->q.apart, 0);
            }
            glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(pairs_how));
            pairs = glGetError() == GL_NO_ERROR;
            if (pairs && ((level == 2 && p->pairs_simple) || (level == 1 && p->pairs_corr)))
                p->drawn_level = level;
        }
        if (!pairs)
            dvbridge_gl_drain_errors();
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    }
    p->pairs_missed = layer && !params->affine && !pairs;
    /* Hades: the GUI read in place: composited here from its texture (PACK_GUI), in the tiles that it
     * may reach (or over the whole raster where they were not made) */
    if (p->inplace && layer && params->affine) {
        p->inplace = false;
        glViewport(0, 0, 3840, 2160);
        glUseProgram(p->pack_gui);
        set_common(p, &p->gc, params, luma, width, height, x, y, margins);
        /* (the texture's own filter, as Kodi's composite samples it: no sampler object) */
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, p->inplace_gui);
        glBindSampler(2, 0);
        glUniform1i(p->g.gui, 2);
        glUniform1f(p->g.peak, p->inplace_peak);
        glUniform1f(p->g.gamma, p->inplace_gamma);
        glUniform1i(p->g.has_layer, 1);
        const int how = p->tiles_mode ? 3 : 0;
        set_tiles(p, p->g.tiles, p->g.mode, how);
        glUniform1i(p->g.tflip, flip_y);
        set_inverse(p->g.ycc_inverse, p->g.lms_inverse, p->g.code_max, params);
        glUniform4uiv(p->g.words, 128, packets);
        glUniform1ui(p->g.count, count);
        glUniform1ui(p->g.flip, flip_y);
        glUniform1ui(p->g.lift, p->lift);
        glUniform3ui(p->g.bright, p->bright[0], p->bright[1], p->bright[2]);
        glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(how));
        const bool ok = glGetError() == GL_NO_ERROR;
        if (!ok) {
            dvbridge_gl_drain_errors();
            p->inplace_failed = true;
            fprintf(stderr, "DV source transport: the packing that reads the GUI in place failed; the "
                            "GUI is composited over the picture from the next frame on\n");
        }
        return end(&state, ok);
    }
    p->inplace = false;
    /* Hades: PACK_PAIRS with the codes of pass 8; PACK, as it was, for every other frame */
    const struct pack_uniforms *u = pairs ? &p->w : &p->u;
    glViewport(0, 0, 3840, 2160);
    glUseProgram(pairs ? p->pack_pairs : p->pack);
    set_common(p, pairs ? &p->wc : &p->pc, params, luma, width, height, x, y, margins);
    bind(p, 2, layer);
    glUniform1i(u->drawn, 2);
    glUniform1i(u->has_layer, layer != 0);
    if (pairs) {
        bind(p, 4, p->pairs.texture);
        glUniform1i(p->w_more.pairs, 4);
        glUniform1i(p->w_more.pairs_made, 1);
    }
    /* Hades: the picture drawn over is read in the tiles that what is drawn over may reach: all the
     * tiles drawn, each knowing whether something may be drawn over it. Hades: with the GUI cache,
     * all but those copied from it or packed into it */
    const int how = layer && p->tiles_mode ? (cached ? 6 : 3) : 0;
    const GLint tiles_mode = pairs ? p->w_more.mode : p->pc_mode;
    const GLint tiles_flip = pairs ? p->w_more.flip : p->pc_flip;
    set_tiles(p, pairs ? p->w_more.tiles : p->pc_tiles, tiles_mode, how);
    glUniform1i(tiles_flip, flip_y);
    set_inverse(u->ycc_inverse, u->lms_inverse, u->code_max, params);
    glUniform4uiv(u->words, 128, packets);
    glUniform1ui(u->count, count);
    glUniform1ui(u->flip, flip_y);
    glUniform1ui(u->lift, p->lift);
    glUniform3ui(u->bright, p->bright[0], p->bright[1], p->bright[2]);
    glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(how));
    if (!cached)
        return end(&state, true);
    /* Hades: the tiles packed into the cache, by the same program with the same uniforms, the rows
     * of the raster the right way up (a pixel's bytes do not depend on where they are written) */
    bool ok = glGetError() == GL_NO_ERROR && target(&p->cache, GL_RGBA8, 3840, 2160);
    if (ok) {
        glUniform1i(tiles_mode, 7);
        glUniform1i(tiles_flip, 0);
        glUniform1ui(u->flip, 0);
        glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(7));
        /* (the check: the tiles copied packed again, into a texture of their own) */
        if (p->cache_check && target(&p->again, GL_RGBA8, 3840, 2160)) {
            glUniform1i(tiles_mode, 9);
            glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(9));
        }
        /* 9: whether the pixels of the tiles packed into it were opaque, and the state after them */
        ok = glGetError() == GL_NO_ERROR &&
             target(&p->opaque_quarter, GL_R8, 3840 / 4, 2160 / 4);
    }
    if (ok) {
        glUseProgram(p->opaque_program);
        bind(p, 2, layer);
        glUniform1i(p->op_drawn, 2);
        set_tiles(p, p->op_tiles, p->op_mode, 7);
        glUniform1i(p->op_flip, 0);
        glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(7));
        const int next = 1 - p->state_now;
        ok = target(&p->state[next], GL_R8, DRAWN_COLUMNS, DRAWN_ROWS);
        if (ok) {
            glUseProgram(p->state_program);
            bind(p, 0, p->opaque_quarter.texture);
            bind(p, 1, p->state[p->state_now].texture);
            bind(p, 3, p->tiles_texture);
            glUniform1i(p->st_quarter, 0);
            glUniform1i(p->st_state, 1);
            glUniform1i(p->st_tiles, 3);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            ok = glGetError() == GL_NO_ERROR;
            if (ok)
                p->state_now = next;
        }
    }
    /* 10: the bytes of the tiles copied or packed into the cache, into the framebuffer */
    if (ok) {
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glViewport(0, 0, 3840, 2160);
        glUseProgram(p->copy_program);
        bind(p, 0, p->cache.texture);
        glUniform1i(p->cp_cache, 0);
        glUniform1ui(p->cp_flip, flip_y);
        set_tiles(p, p->cp_tiles, p->cp_mode, 8);
        glUniform1i(p->cp_tflip, flip_y);
        glDrawArrays(GL_TRIANGLES, 0, tiled_vertices(8));
        ok = glGetError() == GL_NO_ERROR;
    }
    /* (the check, and what the tiles were: read back, for the check only) */
    if (ok && p->cache_check && p->again.texture && target(&p->differ, GL_R8, DRAWN_COLUMNS, DRAWN_ROWS)) {
        glUseProgram(p->check_program);
        bind(p, 0, p->cache.texture);
        bind(p, 1, p->again.texture);
        bind(p, 3, p->tiles_texture);
        glUniform1i(p->ck_cache, 0);
        glUniform1i(p->ck_again, 1);
        glUniform1i(p->ck_tiles, 3);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        uint8_t *differ = malloc(DRAWN_COLUMNS * DRAWN_ROWS * 4);
        uint8_t *tiles = malloc(DRAWN_COLUMNS * DRAWN_ROWS * 4);
        if (differ && tiles) {
            GLint alignment = 4, pack_buffer = 0;
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, DRAWN_COLUMNS, DRAWN_ROWS, GL_RGBA, GL_UNSIGNED_BYTE, differ);
            glBindFramebuffer(GL_FRAMEBUFFER, p->ctiles.framebuffer);
            glReadPixels(0, 0, DRAWN_COLUMNS, DRAWN_ROWS, GL_RGBA, GL_UNSIGNED_BYTE, tiles);
            glPixelStorei(GL_PACK_ALIGNMENT, alignment);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
            memset(p->stats, 0, sizeof(p->stats));
            for (int i = 0; i < DRAWN_COLUMNS * DRAWN_ROWS; ++i) {
                p->stats[0] += tiles[i * 4 + 1] >= 128;
                p->stats[1] += tiles[i * 4 + 2] >= 128;
                p->stats[2] += differ[i * 4] >= 128;
            }
            p->stats[3] = 1;
            p->stats_valid = glGetError() == GL_NO_ERROR;
        }
        free(differ);
        free(tiles);
    }
    if (!ok) {
        /* (the tiles not packed: the frame is not, and nothing more is kept) */
        dvbridge_gl_drain_errors();
        p->key_valid = false;
        p->cache_usable = false;
        fprintf(stderr, "DV source transport: the passes of the GUI cache failed; the GUI is "
                        "converted at every frame, as before\n");
        return end(&state, false);
    }
    return end(&state, true);
}

/* Hades: (for tests) what the tiles of the last pack that took the cache were, read back from the
 * tiles of 7c (copied, packed into it) without the check's count */
bool dvbridge_source_gui_cache_read(struct dvbridge_source_packer *p, unsigned counts[2])
{
    if (!p || !counts || !p->ctiles.texture)
        return false;
    uint8_t *tiles = malloc(DRAWN_COLUMNS * DRAWN_ROWS * 4);
    if (!tiles)
        return false;
    GLint previous = 0, alignment = 4;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glBindFramebuffer(GL_FRAMEBUFFER, p->ctiles.framebuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, DRAWN_COLUMNS, DRAWN_ROWS, GL_RGBA, GL_UNSIGNED_BYTE, tiles);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)previous);
    counts[0] = counts[1] = 0;
    for (int i = 0; i < DRAWN_COLUMNS * DRAWN_ROWS; ++i) {
        counts[0] += tiles[i * 4 + 1] >= 128;
        counts[1] += tiles[i * 4 + 2] >= 128;
    }
    free(tiles);
    return glGetError() == GL_NO_ERROR;
}

bool dvbridge_source_pairs_missed(const struct dvbridge_source_packer *p)
{
    return p && p->pairs_missed;
}

void dvbridge_source_gui_level(struct dvbridge_source_packer *p, int level)
{
    if (p)
        p->gui_level = level < 0 ? 0 : level > 2 ? 2 : level;
}

int dvbridge_source_gui_top(const struct dvbridge_source_packer *p)
{
    if (!p || !p->pairs_program || !p->pairs_corr)
        return 0;
    return p->pairs_simple ? 2 : 1;
}

int dvbridge_source_gui_drawn(const struct dvbridge_source_packer *p)
{
    return p ? p->drawn_level : 0;
}

void dvbridge_source_gui_release(struct dvbridge_source_packer *p)
{
    if (!p)
        return;
    glDeleteFramebuffers(1, &p->corrections_fbo);
    glDeleteFramebuffers(1, &p->flags_fbo);
    p->corrections_fbo = p->flags_fbo = 0;
    texture_destroy(&p->corrections);
    texture_destroy(&p->flags);
    p->picture_level = 0;
}

void dvbridge_source_gui_targets(const struct dvbridge_source_packer *p, unsigned names[2])
{
    names[0] = p ? p->corrections.texture : 0;
    names[1] = p ? p->flags.texture : 0;
}

/* Hades: gui: the GUI texture that the packer of the converted transport composites (COVER_GUI);
 * 0: the picture has what was drawn over it (COVER) */
static bool cover(struct dvbridge_source_packer *p, unsigned layer, unsigned gui,
                  const unsigned margins[4], unsigned *edges)
{
    /* Hades: (the GUI read in place: there is no picture with the GUI composited over it to read;
     * 3.0.1: its texture is, dvbridge_source_cover_gui()) */
    if (p && p->inplace && !gui)
        return false;
    if (!p || !layer || !margins || !edges || margins[0] + margins[1] >= 3840 ||
        margins[2] + margins[3] >= 2160 || (gui && !p->cover_gui))
        return false;
    *edges = 0;
    const int x0 = (int)margins[0], x1 = 3840 - (int)margins[1];
    const int y0 = (int)margins[2], y1 = 2160 - (int)margins[3];
    const int points = 3840 * y0 + 3840 * (2160 - y1) + (x0 + 3840 - x1) * (y1 - y0);
    if (!points)
        return true; /* no bars */
    struct dvbridge_gl_state state;
    begin(p, &state);
    /* (what dvbridge_gl_state does not keep, and the read back takes: tightly packed rows into
     * client memory, not into a buffer) */
    GLint alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0, pack_buffer = 0;
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    if (!target(&p->cover_quarter, GL_RGBA8, 3840 / 4, 2160 / 4))
        return end(&state, false);
    /* every texel is written, in both draws: nothing to clear, nothing blended */
    if (gui) {
        glUseProgram(p->cover_gui);
        bind(p, 0, layer);
        glUniform1i(p->cg_drawn, 0);
        glUniform4i(p->cg_active, x0, y0, x1, y1);
        glUniform1i(p->cg_alone, p->inplace);
        /* (the texture's own filter, as Kodi's composite samples it: no sampler object) */
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, gui);
        glBindSampler(1, 0);
        glUniform1i(p->cg_gui, 1);
        glActiveTexture(GL_TEXTURE0);
    } else {
        glUseProgram(p->cover);
        bind(p, 0, layer);
        glUniform1i(p->cover_drawn, 0);
        glUniform4i(p->cover_active, x0, y0, x1, y1);
        set_tiles(p, p->cv_tiles, p->cv_mode, p->tiles_mode);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!target(&p->edges, GL_RGBA8, COVER_COLUMNS, COVER_ROWS))
        return end(&state, false);
    glUseProgram(p->cover_blocks);
    bind(p, 0, p->cover_quarter.texture);
    glUniform1i(p->cover_quads, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glReadPixels(0, 0, COVER_COLUMNS, COVER_ROWS, GL_RGBA, GL_UNSIGNED_BYTE, p->cover_read);
    for (size_t t = 0; t < sizeof(p->cover_read); t += 4)
        for (int i = 0; i < 4; ++i)
            *edges |= (p->cover_read[t + i] >= 128 ? 1u : 0u) << i;
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buffer);
    return end(&state, true);
}

bool dvbridge_source_cover(struct dvbridge_source_packer *p, unsigned layer,
                           const unsigned margins[4], unsigned *edges)
{
    return cover(p, layer, 0, margins, edges);
}

bool dvbridge_source_cover_gui(struct dvbridge_source_packer *p, unsigned layer, unsigned gui,
                               const unsigned margins[4], unsigned *edges)
{
    return gui && cover(p, layer, gui, margins, edges);
}

void dvbridge_source_cover_reach(const struct dvbridge_source_packer *p, const unsigned margins[4],
                                 unsigned reach[4])
{
    for (int i = 0; i < 4; ++i)
        reach[i] = 0;
    if (!p || !margins)
        return;
    int top = 2160, bottom = 0;
    for (int y = 0; y < COVER_ROWS; ++y)
        for (int x = 0; x < COVER_COLUMNS; ++x) {
            const uint8_t *t = p->cover_read + 4 * (y * COVER_COLUMNS + x);
            if (t[2] >= 128 && y * COVER_BLOCK < top)
                top = y * COVER_BLOCK;
            if (t[3] >= 128)
                bottom = (y + 1) * COVER_BLOCK;
        }
    if (top < (int)margins[2])
        reach[2] = margins[2] - (unsigned)top;
    if (bottom > 2160 - (int)margins[3])
        reach[3] = (unsigned)bottom - (2160 - margins[3]);
}

bool dvbridge_source_can_cover_gui(const struct dvbridge_source_packer *p)
{
    return p && p->cover_gui_exact;
}

bool dvbridge_source_can_cover_placed(const struct dvbridge_source_packer *p)
{
    return p && p->cover_gui;
}
