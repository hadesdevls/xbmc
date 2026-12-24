/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_lut.h"

#include "dvbridge_clf.h"

#include <libplacebo/shaders/custom.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------- the text */

struct text {
    const char *at, *end;
};

static void say(char *why, size_t why_size, const char *fmt, ...)
{
    if (!why || !why_size)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, why_size, fmt, ap);
    va_end(ap);
    dvbridge_lut_plain(why);
}

static bool blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

/* the next line, without the spaces at either end; false at the end of the text */
static bool next_line(struct text *t, struct text *line, int *number)
{
    if (t->at >= t->end)
        return false;
    const char *eol = memchr(t->at, '\n', (size_t)(t->end - t->at));
    const char *stop = eol ? eol : t->end;
    line->at = t->at;
    line->end = stop;
    t->at = eol ? eol + 1 : t->end;
    while (line->at < line->end && blank(*line->at))
        ++line->at;
    while (line->end > line->at && blank(line->end[-1]))
        --line->end;
    ++*number;
    return true;
}

static void skip_blanks(struct text *t)
{
    while (t->at < t->end && blank(*t->at))
        ++t->at;
}

/* A number as the C locale writes it (sign, digits, a point, digits, an exponent), whatever the locale of the
 * process: the digits taken as an integer and scaled by a power of ten, each step rounded once */
static bool number(struct text *t, double *out)
{
    skip_blanks(t);
    const char *p = t->at;
    bool negative = false;
    if (p < t->end && (*p == '-' || *p == '+'))
        negative = *p++ == '-';
    uint64_t mantissa = 0;
    int scale = 0, digits = 0, kept = 0;
    while (p < t->end && *p >= '0' && *p <= '9') {
        if (kept < 18) {
            mantissa = mantissa * 10 + (uint64_t)(*p - '0');
            kept += mantissa != 0;
        } else {
            ++scale;
        }
        ++p;
        ++digits;
    }
    if (p < t->end && *p == '.') {
        ++p;
        while (p < t->end && *p >= '0' && *p <= '9') {
            if (kept < 18) {
                mantissa = mantissa * 10 + (uint64_t)(*p - '0');
                kept += mantissa != 0;
                --scale;
            }
            ++p;
            ++digits;
        }
    }
    if (!digits)
        return false;
    if (p < t->end && (*p == 'e' || *p == 'E')) {
        const char *q = p + 1;
        bool down = false;
        if (q < t->end && (*q == '-' || *q == '+'))
            down = *q++ == '-';
        int e = 0, ed = 0;
        while (q < t->end && *q >= '0' && *q <= '9' && e < 1000) {
            e = e * 10 + (*q++ - '0');
            ++ed;
        }
        if (!ed)
            return false;
        scale += down ? -e : e;
        p = q;
    }
    /* the end of the number: a space or the end of the line */
    if (p < t->end && !blank(*p))
        return false;
    double v = (double)mantissa;
    if (scale < 0) {
        double d = 1.0;
        for (int i = 0; i < -scale && i < 400; ++i)
            d *= 10.0;
        v /= d;
    } else {
        for (int i = 0; i < scale && i < 400; ++i)
            v *= 10.0;
    }
    *out = negative ? -v : v;
    t->at = p;
    return isfinite(*out);
}

/* a whole number (no point, no exponent) */
static bool integer(struct text *t, long *out)
{
    skip_blanks(t);
    const char *p = t->at;
    if (p >= t->end || *p < '0' || *p > '9')
        return false;
    long v = 0;
    while (p < t->end && *p >= '0' && *p <= '9') {
        if (v > 100000000L)
            return false;
        v = v * 10 + (*p++ - '0');
    }
    if (p < t->end && !blank(*p))
        return false;
    *out = v;
    t->at = p;
    return true;
}

static bool at_end(struct text *t)
{
    skip_blanks(t);
    return t->at >= t->end;
}

/* the keyword at the start of a line (letters, digits and _), and the line after it */
static bool keyword(const struct text *line, const char *name, struct text *rest)
{
    const size_t n = strlen(name);
    if ((size_t)(line->end - line->at) < n || memcmp(line->at, name, n))
        return false;
    if (line->at + n < line->end && !blank(line->at[n]))
        return false;
    rest->at = line->at + n;
    rest->end = line->end;
    return true;
}

static bool starts_alpha(const struct text *line)
{
    const char c = *line->at;
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static uint64_t fnv1a(const void *bytes, size_t size, uint64_t h)
{
    const uint8_t *p = bytes;
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

/* ---------------------------------------------------------------------------------------------- the LUT */

static struct dvbridge_lut *make(int size, enum dvbridge_lut_format format)
{
    struct dvbridge_lut *lut = calloc(1, sizeof(*lut));
    const size_t n = (size_t)size * size * size * 3;
    if (!lut || !(lut->data = malloc(n * sizeof(float)))) {
        free(lut);
        return NULL;
    }
    lut->size = size;
    lut->format = format;
    lut->pl.size[0] = lut->pl.size[1] = lut->pl.size[2] = size;
    lut->pl.data = lut->data;
    lut->in = lut->out = (struct dvbridge_lut_range){0.0f, 255.0f};
    return lut;
}

void dvbridge_lut_free(struct dvbridge_lut **lut)
{
    if (!lut || !*lut)
        return;
    /* (Hades: and the steps after it, those of a .clf) */
    dvbridge_lut_free(&(*lut)->next);
    free((*lut)->data);
    free((*lut)->curve);
    free(*lut);
    *lut = NULL;
}

/* Hades: the 3D table of a LUT that is a 1D LUT alone: the identity of 2 points a side (its corners), which the
 * tetrahedral interpolation gives back */
static struct dvbridge_lut *make_identity(enum dvbridge_lut_format format)
{
    struct dvbridge_lut *lut = make(2, format);
    if (!lut)
        return NULL;
    for (int b = 0; b < 2; ++b)
        for (int g = 0; g < 2; ++g)
            for (int r = 0; r < 2; ++r) {
                float *to = lut->data + ((size_t)(b * 2 + g) * 2 + r) * 3;
                to[0] = (float)r;
                to[1] = (float)g;
                to[2] = (float)b;
            }
    lut->curve_only = true;
    return lut;
}

static void finish(struct dvbridge_lut *lut, const void *bytes, size_t size)
{
    /* the signature of the table (libplacebo makes it again when it changes): the file's bytes and its format */
    uint64_t h = fnv1a(bytes, size, 0xcbf29ce484222325ULL);
    h = fnv1a(&lut->format, sizeof(lut->format), h);
    lut->pl.signature = h ? h : 1;
}

struct dvbridge_lut *dvbridge_lut_step_table(int size)
{
    return size >= 2 && size <= DVBRIDGE_LUT_MAX_SIZE ? make(size, DVBRIDGE_LUT_NONE) : NULL;
}

bool dvbridge_lut_number(const char *at, const char *end, double *out)
{
    struct text t = {at, end};
    return number(&t, out) && t.at == t.end;
}

struct dvbridge_lut *dvbridge_lut_step_curve(int points)
{
    struct dvbridge_lut *lut = calloc(1, sizeof(*lut));
    if (!lut || points < 2 || points > DVBRIDGE_LUT_MAX_CURVE ||
        !(lut->curve = calloc((size_t)points * 3, sizeof(float)))) {
        free(lut);
        return NULL;
    }
    lut->curve_size = points;
    lut->curve_only = lut->curve_alone = true;
    lut->in = lut->out = (struct dvbridge_lut_range){0.0f, 255.0f};
    return lut;
}

void dvbridge_lut_step_sign(struct dvbridge_lut *lut)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    if (lut->curve)
        h = fnv1a(lut->curve, (size_t)lut->curve_size * 3 * sizeof(float), h);
    if (lut->data)
        h = fnv1a(lut->data, (size_t)lut->size * lut->size * lut->size * 3 * sizeof(float), h);
    if (lut->math)
        h = fnv1a(lut->math, strlen(lut->math), h);
    lut->pl.signature = h ? h : 1;
}

struct dvbridge_lut *dvbridge_lut_step_math(const char *math, void (*at)(const float (*values)[4], double c[3]),
                                            int values)
{
    struct dvbridge_lut *lut = values <= DVBRIDGE_LUT_VALUES ? calloc(1, sizeof(*lut)) : NULL;
    if (!lut)
        return NULL;
    lut->math = math;
    lut->math_at = at;
    /* (two at least: libplacebo declares one alone as a vec4, not as an array) */
    lut->value_count = values < 2 ? 2 : values;
    lut->in = lut->out = (struct dvbridge_lut_range){0.0f, 255.0f};
    dvbridge_lut_step_sign(lut);
    return lut;
}

/* a value of the output: finite, and not far outside [0, 1] (a LUT gives a signal; a little outside it is held
 * within it after the LUT) */
static bool sane(double v)
{
    return isfinite(v) && v >= -1.0 && v <= 2.0;
}

/* ----------------------------------------------------------------------------------------------- .cube */

static struct dvbridge_lut *parse_cube(const char *bytes, size_t size, struct dvbridge_lut_range range,
                                       char *why, size_t ws)
{
    struct text t = {bytes, bytes + size}, line, rest;
    /* n: LUT_3D_SIZE; n1: LUT_1D_SIZE (Hades: a 1D LUT alone, or Resolve's shaper before the 3D LUT, its values
     * first) */
    int number_of_line = 0, n = 0, n1 = 0;
    size_t values = 0, want = 0, want1 = 0;
    struct dvbridge_lut *lut = NULL;
    char title[128] = "";
    bool data = false, says_full = false;
    while (next_line(&t, &line, &number_of_line)) {
        if (line.at == line.end || *line.at == '#') {
            const size_t len = (size_t)(line.end - line.at);
            says_full = says_full || (len == sizeof(DVBRIDGE_LUT_FULL_RANGE) - 1 && !memcmp(line.at, DVBRIDGE_LUT_FULL_RANGE, len));
            continue;
        }
        if (starts_alpha(&line)) {
            if (data) {
                say(why, ws, "a keyword after the values (line %d)", number_of_line);
                goto fail;
            }
            double a, b, c;
            long l;
            if (keyword(&line, "TITLE", &rest)) {
                skip_blanks(&rest);
                size_t len = (size_t)(rest.end - rest.at);
                const char *s = rest.at;
                if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
                    ++s;
                    len -= 2;
                }
                if (len >= sizeof(title))
                    len = sizeof(title) - 1;
                memcpy(title, s, len);
                title[len] = '\0';
            } else if (keyword(&line, "LUT_3D_SIZE", &rest)) {
                if (n) {
                    say(why, ws, "LUT_3D_SIZE given twice (line %d)", number_of_line);
                    goto fail;
                }
                if (!integer(&rest, &l) || !at_end(&rest) || l < 2 || l > DVBRIDGE_LUT_MAX_SIZE) {
                    say(why, ws, "LUT_3D_SIZE is not a size from 2 to %d (line %d)", DVBRIDGE_LUT_MAX_SIZE,
                        number_of_line);
                    goto fail;
                }
                n = (int)l;
            } else if (keyword(&line, "LUT_1D_SIZE", &rest)) {
                if (n1) {
                    say(why, ws, "LUT_1D_SIZE given twice (line %d)", number_of_line);
                    goto fail;
                }
                if (!integer(&rest, &l) || !at_end(&rest) || l < 2 || l > DVBRIDGE_LUT_MAX_CURVE) {
                    say(why, ws, "LUT_1D_SIZE is not a size from 2 to %d (line %d)", DVBRIDGE_LUT_MAX_CURVE,
                        number_of_line);
                    goto fail;
                }
                n1 = (int)l;
            } else if (keyword(&line, "LUT_1D_INPUT_RANGE", &rest)) {
                if (!number(&rest, &a) || !number(&rest, &b) || !at_end(&rest) || a != 0.0 || b != 1.0) {
                    say(why, ws, "LUT_1D_INPUT_RANGE is not 0 1 (line %d): only LUTs of the domain [0, 1] are read",
                        number_of_line);
                    goto fail;
                }
            } else if (keyword(&line, "DOMAIN_MIN", &rest)) {
                if (!number(&rest, &a) || !number(&rest, &b) || !number(&rest, &c) || !at_end(&rest) || a != 0.0 ||
                    b != 0.0 || c != 0.0) {
                    say(why, ws, "DOMAIN_MIN is not 0 0 0 (line %d): only LUTs of the domain [0, 1] are read",
                        number_of_line);
                    goto fail;
                }
            } else if (keyword(&line, "DOMAIN_MAX", &rest)) {
                if (!number(&rest, &a) || !number(&rest, &b) || !number(&rest, &c) || !at_end(&rest) || a != 1.0 ||
                    b != 1.0 || c != 1.0) {
                    say(why, ws, "DOMAIN_MAX is not 1 1 1 (line %d): only LUTs of the domain [0, 1] are read",
                        number_of_line);
                    goto fail;
                }
            } else if (keyword(&line, "LUT_3D_INPUT_RANGE", &rest)) {
                if (!number(&rest, &a) || !number(&rest, &b) || !at_end(&rest) || a != 0.0 || b != 1.0) {
                    say(why, ws, "LUT_3D_INPUT_RANGE is not 0 1 (line %d): only LUTs of the domain [0, 1] are read",
                        number_of_line);
                    goto fail;
                }
            } else {
                const char *e = line.at;
                while (e < line.end && !blank(*e))
                    ++e;
                say(why, ws, "the keyword %.*s is not one that is read (line %d)", (int)(e - line.at > 40 ? 40 : e - line.at),
                    line.at, number_of_line);
                goto fail;
            }
            continue;
        }
        /* a line of values */
        if (!n && !n1) {
            say(why, ws, "values before LUT_3D_SIZE or LUT_1D_SIZE (line %d)", number_of_line);
            goto fail;
        }
        if (!lut) {
            /* (Hades: a 1D LUT alone has the identity for its 3D table) */
            lut = n ? make(n, DVBRIDGE_LUT_CUBE) : make_identity(DVBRIDGE_LUT_CUBE);
            if (lut && n1)
                lut->curve = malloc((size_t)n1 * 3 * sizeof(float));
            if (!lut || (n1 && !lut->curve)) {
                say(why, ws, "no memory for a LUT of %d points a side", n ? n : n1);
                goto fail;
            }
            lut->curve_size = n1;
            want1 = (size_t)n1;
            want = want1 + (n ? (size_t)n * n * n : 0);
            data = true;
        }
        if (values >= want) {
            say(why, ws, "more lines of values than %s says (line %d)",
                n && n1 ? "LUT_1D_SIZE and LUT_3D_SIZE" : n ? "LUT_3D_SIZE" : "LUT_1D_SIZE", number_of_line);
            goto fail;
        }
        double v[3];
        if (!number(&line, &v[0]) || !number(&line, &v[1]) || !number(&line, &v[2]) || !at_end(&line)) {
            say(why, ws, "line %d is not three numbers", number_of_line);
            goto fail;
        }
        for (int c = 0; c < 3; ++c) {
            if (!sane(v[c])) {
                say(why, ws, "a value far outside [0, 1] (line %d)", number_of_line);
                goto fail;
            }
            /* (Hades: the 1D LUT's values first, then the 3D table's) red fastest, as libplacebo's table */
            if (values < want1)
                lut->curve[values * 3 + (size_t)c] = (float)v[c];
            else
                lut->data[(values - want1) * 3 + (size_t)c] = (float)v[c];
        }
        ++values;
    }
    if (!n && !n1) {
        say(why, ws, "no LUT_3D_SIZE nor LUT_1D_SIZE");
        goto fail;
    }
    /* (the LUT is made at the first of them) */
    if (!lut) {
        say(why, ws, "no lines of values");
        goto fail;
    }
    if (values != want) {
        if (n1 && n)
            say(why, ws, "%zu lines of values where LUT_1D_SIZE %d and LUT_3D_SIZE %d say %zu", values, n1, n, want);
        else if (n1)
            say(why, ws, "%zu lines of values where LUT_1D_SIZE %d says %zu", values, n1, want);
        else
            say(why, ws, "%zu lines of values where LUT_3D_SIZE %d says %zu", values, n, want);
        goto fail;
    }
    lut->in = lut->out = says_full ? (struct dvbridge_lut_range){0.0f, 255.0f} : range;
    lut->range_declared = says_full;
    snprintf(lut->title, sizeof(lut->title), "%s", title);
    finish(lut, bytes, size);
    return lut;
fail:
    dvbridge_lut_free(&lut);
    return NULL;
}

/* ------------------------------------------------------------------------------------------------ .3dl */

static struct dvbridge_lut *parse_3dl(const char *bytes, size_t size, struct dvbridge_lut_range range,
                                      char *why, size_t ws)
{
    struct text t = {bytes, bytes + size}, line, rest;
    int number_of_line = 0, n = 0, mesh_in = 0, mesh_out = 0;
    long shaper[DVBRIDGE_LUT_MAX_SIZE + 1];
    uint32_t *raw = NULL;
    size_t values = 0, want = 0;
    struct dvbridge_lut *lut = NULL;
    while (next_line(&t, &line, &number_of_line)) {
        if (line.at == line.end || *line.at == '#')
            continue;
        /* (Lustre's header line, which starts with a digit) */
        if (!n && keyword(&line, "3DMESH", &rest) && at_end(&rest))
            continue;
        if (starts_alpha(&line)) {
            long a, b;
            if (keyword(&line, "Mesh", &rest) && integer(&rest, &a) && integer(&rest, &b) && at_end(&rest) &&
                a >= 1 && a <= 8 && b >= 8 && b <= 16 && !n) {
                mesh_in = (int)a;
                mesh_out = (int)b;
                continue;
            }
            say(why, ws, "line %d is no line of a .3dl that is read", number_of_line);
            goto fail;
        }
        if (!n) {
            /* the shaper: the input codes of the grid */
            int count = 0;
            long v;
            while (!at_end(&line)) {
                if (count > DVBRIDGE_LUT_MAX_SIZE || !integer(&line, &v)) {
                    say(why, ws, "the first line of values (line %d) is not the input codes of a grid of 2 to %d "
                        "points", number_of_line, DVBRIDGE_LUT_MAX_SIZE);
                    goto fail;
                }
                shaper[count++] = v;
            }
            if (count < 2 || count > DVBRIDGE_LUT_MAX_SIZE || shaper[0] != 0) {
                say(why, ws, "the shaper line (line %d) is not a grid of 2 to %d points from 0", number_of_line,
                    DVBRIDGE_LUT_MAX_SIZE);
                goto fail;
            }
            if (mesh_in && count != (1 << mesh_in) + 1) {
                say(why, ws, "the shaper line has %d points where Mesh %d says %d", count, mesh_in,
                    (1 << mesh_in) + 1);
                goto fail;
            }
            n = count;
            const long top = shaper[n - 1];
            bool uniform = top > 0;
            for (int i = 0; i < n && uniform; ++i)
                uniform = shaper[i] == lround((double)i * (double)top / (n - 1));
            /* Nuke's and Flame's: codes i 2^bits / (N - 1), the last one the maximum (0, 64, ..., 960, 1023) */
            bool two = false;
            if (!uniform && n > 2 && ((top + 1) & top) == 0 && (top + 1) % (n - 1) == 0) {
                const long step = (top + 1) / (n - 1);
                two = step > 1; /* with a step of 1 the last two points are the same, and nothing is between them */
                for (int i = 0; i < n - 1 && two; ++i)
                    two = shaper[i] == (long)i * step;
            }
            if (!uniform && !two) {
                say(why, ws, "the shaper line (line %d) is neither a uniform grid nor Nuke's (0, 64, ..., 1023): "
                    "such a .3dl is not read", number_of_line);
                goto fail;
            }
            lut = make(n, DVBRIDGE_LUT_3DL);
            want = (size_t)n * n * n;
            raw = malloc(want * 3 * sizeof(uint32_t));
            if (!lut || !raw) {
                say(why, ws, "no memory for a LUT of %d points a side", n);
                goto fail;
            }
            if (two) {
                lut->shaper_two = true;
                lut->shaper_knee = (float)((double)shaper[n - 2] / (double)top);
            }
            continue;
        }
        if (values >= want) {
            say(why, ws, "more lines of values than the shaper's %d points a side make (line %d)", n,
                number_of_line);
            goto fail;
        }
        long v[3];
        if (!integer(&line, &v[0]) || !integer(&line, &v[1]) || !integer(&line, &v[2]) || !at_end(&line) ||
            v[0] > 65535 || v[1] > 65535 || v[2] > 65535) {
            say(why, ws, "line %d is not three whole numbers from 0 to 65535", number_of_line);
            goto fail;
        }
        for (int c = 0; c < 3; ++c)
            raw[values * 3 + (size_t)c] = (uint32_t)v[c];
        ++values;
    }
    if (!n) {
        say(why, ws, "no shaper line");
        goto fail;
    }
    if (values != want) {
        say(why, ws, "%zu lines of values where the shaper's %d points a side make %zu", values, n, want);
        goto fail;
    }
    /* the depth of the output: Mesh's, else the smallest that holds the largest value */
    uint32_t largest = 0;
    for (size_t i = 0; i < want * 3; ++i)
        largest = raw[i] > largest ? raw[i] : largest;
    int bits = mesh_out;
    if (!bits) {
        static const int depths[4] = {10, 12, 14, 16};
        for (int i = 0; i < 4 && !bits; ++i)
            if (largest <= (1u << depths[i]) - 1)
                bits = depths[i];
    }
    if (largest > (1u << bits) - 1) {
        say(why, ws, "a value of %u above the %d bits of Mesh", largest, bits);
        goto fail;
    }
    const double scale = (double)((1u << bits) - 1);
    /* blue fastest in the file (red, green, blue nested), red fastest in the table */
    for (int r = 0; r < n; ++r)
        for (int g = 0; g < n; ++g)
            for (int b = 0; b < n; ++b) {
                const size_t from = ((size_t)r * n + g) * n + b, to = ((size_t)b * n + g) * n + r;
                for (int c = 0; c < 3; ++c)
                    lut->data[to * 3 + (size_t)c] = (float)(raw[from * 3 + (size_t)c] / scale);
            }
    free(raw);
    lut->out_bits = bits;
    lut->in = lut->out = range;
    finish(lut, bytes, size);
    return lut;
fail:
    free(raw);
    dvbridge_lut_free(&lut);
    return NULL;
}

/* ------------------------------------------------------------------------------------------------- .cal */

/* the next word of a CGATS line (a "string" without its quotes); false at the end of the line */
static bool word(struct text *t, struct text *w)
{
    skip_blanks(t);
    if (t->at >= t->end)
        return false;
    if (*t->at == '"') {
        const char *close = memchr(t->at + 1, '"', (size_t)(t->end - t->at - 1));
        if (!close)
            return false;
        w->at = t->at + 1;
        w->end = close;
        t->at = close + 1;
        return true;
    }
    w->at = t->at;
    while (t->at < t->end && !blank(*t->at))
        ++t->at;
    w->end = t->at;
    return true;
}

static bool is(const struct text *w, const char *s)
{
    const size_t n = strlen(s);
    return (size_t)(w->end - w->at) == n && !memcmp(w->at, s, n);
}

/* the names of the fields of a CGATS table on a line, up to END_DATA_FORMAT (which ends *in_format); where RGB_I,
 * RGB_R, RGB_G and RGB_B are among them; false past 64 fields */
static bool field_names(struct text *t, bool *in_format, int *fields, int *at_i, int *at_r, int *at_g, int *at_b)
{
    struct text w;
    while (word(t, &w)) {
        if (is(&w, "END_DATA_FORMAT")) {
            *in_format = false;
            return true;
        }
        if (*fields >= 64)
            return false;
        *at_i = is(&w, "RGB_I") ? *fields : *at_i;
        *at_r = is(&w, "RGB_R") ? *fields : *at_r;
        *at_g = is(&w, "RGB_G") ? *fields : *at_g;
        *at_b = is(&w, "RGB_B") ? *fields : *at_b;
        ++*fields;
    }
    return true;
}

/*
 * ArgyllCMS's .cal (doc/cal_format.html of ArgyllCMS): CGATS.5 text, its identifier CAL; the keywords DEVICE_CLASS
 * (here "DISPLAY": the curves of a display's video card) and COLOR_REP ("RGB"); the table of NUMBER_OF_SETS sets,
 * each on its line, of the fields BEGIN_DATA_FORMAT names (RGB_I, the input, and RGB_R, RGB_G, RGB_B, the output of
 * each channel, all within 0 to 1). Other keywords are left out, as the format says; the first table is the
 * calibration (others are of the device).
 */
static struct dvbridge_lut *parse_cal(const char *bytes, size_t size, char *why, size_t ws)
{
    struct text t = {bytes, bytes + size}, line, w;
    int number_of_line = 0, sets = 0, fields = 0;
    int at_i = -1, at_r = -1, at_g = -1, at_b = -1;
    bool identified = false, display = false, rgb = false, in_format = false, in_data = false, tv = false;
    size_t values = 0;
    struct dvbridge_lut *lut = NULL;
    while (next_line(&t, &line, &number_of_line)) {
        if (line.at == line.end || *line.at == '#')
            continue;
        struct text rest = line;
        if (!identified) {
            if (!word(&rest, &w) || !is(&w, "CAL")) {
                say(why, ws, "a .cal whose first line is not CAL (ArgyllCMS's calibration)");
                goto fail;
            }
            identified = true;
            continue;
        }
        if (in_format) {
            /* the names of the fields, on one line or more */
            if (!field_names(&rest, &in_format, &fields, &at_i, &at_r, &at_g, &at_b)) {
                say(why, ws, "more than 64 fields in the .cal (line %d)", number_of_line);
                goto fail;
            }
            continue;
        }
        if (in_data) {
            if (word(&rest, &w) && is(&w, "END_DATA")) {
                if ((int)values != sets) {
                    say(why, ws, "%zu sets of values where NUMBER_OF_SETS says %d", values, sets);
                    goto fail;
                }
                /* (the first table is the calibration; what follows is not read) */
                break;
            }
            if ((int)values >= sets) {
                say(why, ws, "more sets of values than NUMBER_OF_SETS %d says (line %d)", sets, number_of_line);
                goto fail;
            }
            rest = line;
            double v[64];
            for (int k = 0; k < fields; ++k)
                if (!number(&rest, &v[k])) {
                    say(why, ws, "line %d is not the %d numbers of a set", number_of_line, fields);
                    goto fail;
                }
            if (!at_end(&rest)) {
                say(why, ws, "line %d is not the %d numbers of a set", number_of_line, fields);
                goto fail;
            }
            /* the input on a uniform grid from 0 to 1 (within the six places a .cal writes, and a tenth of a step) */
            const double grid = (double)values / (double)(sets - 1);
            const double near = fmin(1e-5, 0.1 / (double)(sets - 1));
            if (fabs(v[at_i] - grid) > near) {
                say(why, ws, "RGB_I of line %d is %.9g where a uniform grid of %d points has %.9g: such a .cal is not "
                    "read", number_of_line, v[at_i], sets, grid);
                goto fail;
            }
            const int at[3] = {at_r, at_g, at_b};
            for (int c = 0; c < 3; ++c) {
                if (!(v[at[c]] >= 0.0 && v[at[c]] <= 1.0)) {
                    say(why, ws, "a value outside [0, 1] (line %d)", number_of_line);
                    goto fail;
                }
                lut->curve[values * 3 + (size_t)c] = (float)v[at[c]];
            }
            ++values;
            continue;
        }
        if (!word(&rest, &w))
            continue;
        struct text value;
        if (is(&w, "DEVICE_CLASS")) {
            if (!word(&rest, &value) || !is(&value, "DISPLAY")) {
                say(why, ws, "a .cal of another device than a display (DEVICE_CLASS, line %d)", number_of_line);
                goto fail;
            }
            display = true;
        } else if (is(&w, "COLOR_REP")) {
            if (!word(&rest, &value) || !is(&value, "RGB")) {
                say(why, ws, "a .cal of other colours than RGB (COLOR_REP, line %d)", number_of_line);
                goto fail;
            }
            rgb = true;
        } else if (is(&w, "TV_OUTPUT_ENCODING")) {
            tv = word(&rest, &value) && is(&value, "YES");
        } else if (is(&w, "NUMBER_OF_SETS")) {
            long l;
            if (sets || !integer(&rest, &l) || !at_end(&rest) || l < 2 || l > DVBRIDGE_LUT_MAX_CURVE) {
                say(why, ws, "NUMBER_OF_SETS is not a number of points from 2 to %d (line %d)", DVBRIDGE_LUT_MAX_CURVE,
                    number_of_line);
                goto fail;
            }
            sets = (int)l;
        } else if (is(&w, "BEGIN_DATA_FORMAT")) {
            if (fields) {
                say(why, ws, "BEGIN_DATA_FORMAT given twice (line %d)", number_of_line);
                goto fail;
            }
            in_format = true;
            /* (the names may follow on the same line) */
            if (!field_names(&rest, &in_format, &fields, &at_i, &at_r, &at_g, &at_b)) {
                say(why, ws, "more than 64 fields in the .cal (line %d)", number_of_line);
                goto fail;
            }
        } else if (is(&w, "BEGIN_DATA")) {
            if (!display || !rgb) {
                say(why, ws, "a .cal that does not say it is of an RGB display (DEVICE_CLASS \"DISPLAY\", COLOR_REP "
                    "\"RGB\")");
                goto fail;
            }
            if (at_i < 0 || at_r < 0 || at_g < 0 || at_b < 0) {
                say(why, ws, "a .cal without the fields RGB_I, RGB_R, RGB_G and RGB_B");
                goto fail;
            }
            if (!sets) {
                say(why, ws, "a .cal without NUMBER_OF_SETS");
                goto fail;
            }
            lut = make_identity(DVBRIDGE_LUT_CAL);
            if (lut)
                lut->curve = malloc((size_t)sets * 3 * sizeof(float));
            if (!lut || !lut->curve) {
                say(why, ws, "no memory for a 1D LUT of %d points", sets);
                goto fail;
            }
            lut->curve_size = sets;
            in_data = true;
        }
        /* (any other keyword: left out, as the format says) */
    }
    if (!identified) {
        say(why, ws, "an empty .cal");
        goto fail;
    }
    if (!lut || (int)values != sets) {
        say(why, ws, "a .cal without its table of values (BEGIN_DATA ... END_DATA)");
        goto fail;
    }
    /* the values of the device in full range (never encoded in the file), as the video card takes them */
    lut->range_declared = true;
    lut->tv_encoding = tv;
    lut->signal = DVBRIDGE_LUT_SIGNAL_UNKNOWN;
    lut->gamut = DVBRIDGE_LUT_GAMUT_UNKNOWN;
    finish(lut, bytes, size);
    return lut;
fail:
    dvbridge_lut_free(&lut);
    return NULL;
}

/* ---------------------------------------------------------------------------------------------- madVR */

#define MADVR_HEADER 96

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool near_xy(const double a[8], const double b[8])
{
    for (int i = 0; i < 8; ++i)
        if (fabs(a[i] - b[i]) > 0.002)
            return false;
    return true;
}

static bool has_word(const struct text *t, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = t->at; p + n <= t->end; ++p) {
        bool same = true;
        for (size_t i = 0; i < n && same; ++i) {
            char c = p[i];
            if (c >= 'a' && c <= 'z')
                c = (char)(c - 'a' + 'A');
            same = c == word[i];
        }
        if (same)
            return true;
    }
    return false;
}

static struct dvbridge_lut *parse_madvr(const uint8_t *bytes, size_t size, char *why, size_t ws)
{
    if (size < MADVR_HEADER || memcmp(bytes, "3DLT", 4)) {
        say(why, ws, "not a madVR 3DLUT (no 3DLT header)");
        return NULL;
    }
    const uint32_t version = le32(bytes + 4);
    const uint32_t in_bits[3] = {le32(bytes + 48), le32(bytes + 52), le32(bytes + 56)};
    const uint32_t in_encoding = le32(bytes + 60), out_bits = le32(bytes + 64), out_encoding = le32(bytes + 68);
    const uint32_t params_at = le32(bytes + 72), params_size = le32(bytes + 76);
    const uint32_t lut_at = le32(bytes + 80), compression = le32(bytes + 84);
    const uint32_t stored = le32(bytes + 88), whole = le32(bytes + 92);
    if (version != 1 || compression != 0 || in_encoding != 0 || out_encoding != 0 || out_bits != 16) {
        say(why, ws, "a madVR 3DLUT of another kind (version %u, compression %u, input encoding %u, output "
            "encoding %u, output %u bits): only version 1, uncompressed, RGB, 16-bit output is read",
            version, compression, in_encoding, out_encoding, out_bits);
        return NULL;
    }
    if (in_bits[0] != in_bits[1] || in_bits[0] != in_bits[2] || in_bits[0] < 1 || in_bits[0] > 8) {
        say(why, ws, "a madVR 3DLUT whose input depths are %u, %u and %u: only one depth of 1 to 8 bits is read",
            in_bits[0], in_bits[1], in_bits[2]);
        return NULL;
    }
    const int n = 1 << in_bits[0];
    const size_t want = (size_t)n * n * n * 3 * 2;
    if (stored != want || whole != want || lut_at < MADVR_HEADER || lut_at > size || size - lut_at < want ||
        (params_size && (params_at < MADVR_HEADER || params_at > size || size - params_at < params_size))) {
        say(why, ws, "a madVR 3DLUT whose sizes do not hold (%u points a side, the table %u of %zu bytes at %u, "
            "the parameters %u bytes at %u, the file %zu bytes)", n, stored, want, lut_at, params_size, params_at,
            size);
        return NULL;
    }
    struct dvbridge_lut *lut = make(n, DVBRIDGE_LUT_MADVR);
    if (!lut) {
        say(why, ws, "no memory for a LUT of %d points a side", n);
        return NULL;
    }
    /* as Kodi's CColorManager::Load3dLut() reads it: red slowest and blue fastest, each sample blue, green, red;
     * red fastest in the table */
    const uint8_t *p = bytes + lut_at;
    for (int r = 0; r < n; ++r)
        for (int g = 0; g < n; ++g)
            for (int b = 0; b < n; ++b, p += 6) {
                float *to = lut->data + (((size_t)b * n + g) * n + r) * 3;
                to[0] = (float)((p[4] | p[5] << 8) / 65535.0);
                to[1] = (float)((p[2] | p[3] << 8) / 65535.0);
                to[2] = (float)((p[0] | p[1] << 8) / 65535.0);
            }
    lut->out_bits = 16;
    /* video levels, as madVR and Kodi take a madVR LUT, where its parameters say no other */
    lut->in = lut->out = (struct dvbridge_lut_range){16.0f, 235.0f};
    struct text params = {(const char *)bytes + params_at, (const char *)bytes + params_at + params_size}, line, rest;
    int number_of_line = 0;
    while (params_size && next_line(&params, &line, &number_of_line)) {
        double a, b, xy[8];
        /* (a range of less than one code has no width once it is a float) */
        if (keyword(&line, "Input_Range", &rest) && number(&rest, &a) && number(&rest, &b) && a >= 0 && b <= 255 &&
            b - a >= 1) {
            lut->in = (struct dvbridge_lut_range){(float)a, (float)b};
            lut->range_declared = true;
        } else if (keyword(&line, "Output_Range", &rest) && number(&rest, &a) && number(&rest, &b) && a >= 0 &&
                   b <= 255 && b - a >= 1) {
            lut->out = (struct dvbridge_lut_range){(float)a, (float)b};
            lut->range_declared = true;
        } else if (keyword(&line, "Input_Primaries", &rest)) {
            int k = 0;
            while (k < 8 && number(&rest, &xy[k]))
                ++k;
            static const double bt709[8] = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
            static const double p3[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
            static const double bt2020[8] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
            if (k == 8)
                lut->gamut = near_xy(xy, bt709) ? DVBRIDGE_LUT_GAMUT_BT709
                             : near_xy(xy, p3)  ? DVBRIDGE_LUT_GAMUT_P3_D65
                             : near_xy(xy, bt2020) ? DVBRIDGE_LUT_GAMUT_BT2020
                                                   : DVBRIDGE_LUT_GAMUT_UNKNOWN;
        } else if (keyword(&line, "Input_Transfer_Function", &rest)) {
            lut->signal = has_word(&rest, "PQ") || has_word(&rest, "2084") ? DVBRIDGE_LUT_SIGNAL_PQ
                          : has_word(&rest, "HLG")                         ? DVBRIDGE_LUT_SIGNAL_HLG
                                                                           : DVBRIDGE_LUT_SIGNAL_SDR;
        }
    }
    finish(lut, bytes, size);
    return lut;
}

/* ---------------------------------------------------------------------------------------------- parse */

static bool ends_with(const char *name, const char *ext)
{
    const size_t n = name ? strlen(name) : 0, e = strlen(ext);
    if (n < e)
        return false;
    for (size_t i = 0; i < e; ++i) {
        char c = name[n - e + i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != ext[i])
            return false;
    }
    return true;
}

struct dvbridge_lut *dvbridge_lut_parse(const void *bytes, size_t size, const char *name,
                                        struct dvbridge_lut_range range, char *why, size_t why_size)
{
    say(why, why_size, "%s", "");
    if (!bytes || !size) {
        say(why, why_size, "the file is empty");
        return NULL;
    }
    if (size > DVBRIDGE_LUT_MAX_BYTES) {
        say(why, why_size, "the file is larger than %zu MB", DVBRIDGE_LUT_MAX_BYTES >> 20);
        return NULL;
    }
    if (!(range.lo >= 0.0f && range.hi <= 255.0f && range.hi > range.lo)) {
        say(why, why_size, "no range of the LUT's values");
        return NULL;
    }
    if (size >= 4 && !memcmp(bytes, "3DLT", 4))
        return parse_madvr(bytes, size, why, why_size);
    if (ends_with(name, ".3dlut")) {
        say(why, why_size, "a .3dlut without the header of madVR's format (3DLT)");
        return NULL;
    }
    /* a text: no zero byte in it */
    if (memchr(bytes, '\0', size)) {
        say(why, why_size, "not a LUT of text (.cube, .3dl) nor of madVR's format");
        return NULL;
    }
    if (ends_with(name, ".3dl"))
        return parse_3dl(bytes, size, range, why, why_size);
    if (ends_with(name, ".cube"))
        return parse_cube(bytes, size, range, why, why_size);
    if (ends_with(name, ".cal"))
        return parse_cal(bytes, size, why, why_size);
    if (ends_with(name, ".clf"))
        return dvbridge_clf_parse(bytes, size, why, why_size);
    say(why, why_size, "the name of the file ends in neither .cube, .3dl, .3dlut, .cal nor .clf");
    return NULL;
}

const char *dvbridge_lut_format_name(enum dvbridge_lut_format format)
{
    switch (format) {
    case DVBRIDGE_LUT_CUBE: return ".cube";
    case DVBRIDGE_LUT_3DL: return ".3dl";
    case DVBRIDGE_LUT_MADVR: return "madVR 3DLUT";
    case DVBRIDGE_LUT_CAL: return ".cal";
    case DVBRIDGE_LUT_CLF: return ".clf";
    default: return "none";
    }
}

const char *dvbridge_lut_signal_name(enum dvbridge_lut_signal signal)
{
    switch (signal) {
    case DVBRIDGE_LUT_SIGNAL_SDR: return "SDR";
    case DVBRIDGE_LUT_SIGNAL_PQ: return "PQ";
    case DVBRIDGE_LUT_SIGNAL_HLG: return "HLG";
    default: return "not said";
    }
}

const char *dvbridge_lut_gamut_name(enum dvbridge_lut_gamut gamut)
{
    switch (gamut) {
    case DVBRIDGE_LUT_GAMUT_BT709: return "BT.709";
    case DVBRIDGE_LUT_GAMUT_P3_D65: return "DCI-P3 (D65)";
    case DVBRIDGE_LUT_GAMUT_BT2020: return "BT.2020";
    default: return "not said";
    }
}

void dvbridge_lut_point(const struct dvbridge_lut *lut, int r, int g, int b, float rgb[3])
{
    const size_t at = (((size_t)b * lut->size + g) * lut->size + r) * 3;
    rgb[0] = lut->data[at];
    rgb[1] = lut->data[at + 1];
    rgb[2] = lut->data[at + 2];
}

/* Hades: a value between the points of a curve, held at its ends */
static double curve_at(const struct dvbridge_lut *lut, int c, double v)
{
    v = fmin(fmax(v, 0.0), 1.0) * (lut->curve_size - 1);
    const int k = (int)fmin(v, lut->curve_size - 2);
    const double a = (double)lut->curve[3 * k + c], b = (double)lut->curve[3 * k + 3 + c];
    return a + (b - a) * (v - k);
}

/* Hades: a step of a chain in double precision, of its file's range and back */
static void step_at(const struct dvbridge_lut *lut, double c[3])
{
    if (lut->math) {
        lut->math_at(lut->values, c);
    } else if (lut->curve_alone || lut->trilinear || lut->open) {
        const double lo = (double)lut->in.lo, in = (double)(lut->in.hi - lut->in.lo);
        const double olo = (double)lut->out.lo, out = (double)(lut->out.hi - lut->out.lo);
        double v[3];
        for (int i = 0; i < 3; i++) {
            v[i] = (lo + c[i] * in) / 255.0;
            if (lut->curve)
                v[i] = curve_at(lut, i, v[i]);
        }
        if (!lut->curve_alone) {
            const double last = lut->size - 1;
            int at[3];
            double f[3], sum[3] = {0.0, 0.0, 0.0};
            for (int i = 0; i < 3; i++) {
                v[i] = fmin(fmax(v[i], 0.0), 1.0) * last;
                at[i] = (int)fmin(v[i], last - 1.0);
                f[i] = v[i] - at[i];
            }
            for (int k = 0; k < 8; k++) {
                float point[3];
                const int b[3] = {k & 1, (k >> 1) & 1, k >> 2};
                double w;
                if (lut->trilinear) {
                    w = (b[0] ? f[0] : 1.0 - f[0]) * (b[1] ? f[1] : 1.0 - f[1]) * (b[2] ? f[2] : 1.0 - f[2]);
                } else {
                    /* (tetrahedra: a corner weighs as far as its axes go beyond those it does not take) */
                    double with = 1.0, without = 0.0;
                    for (int i = 0; i < 3; i++) {
                        if (b[i])
                            with = fmin(with, f[i]);
                        else
                            without = fmax(without, f[i]);
                    }
                    w = fmax(with - without, 0.0);
                }
                if (w <= 0.0)
                    continue;
                dvbridge_lut_point(lut, at[0] + b[0], at[1] + b[1], at[2] + b[2], point);
                for (int i = 0; i < 3; i++)
                    sum[i] += w * (double)point[i];
            }
            memcpy(v, sum, sizeof(v));
        }
        for (int i = 0; i < 3; i++)
            c[i] = (v[i] * 255.0 - olo) / out;
    } else {
        const float in[3] = {(float)c[0], (float)c[1], (float)c[2]};
        float out[3];
        dvbridge_lut_at(lut, in, out);
        for (int i = 0; i < 3; i++)
            c[i] = (double)out[i];
    }
    for (int i = 0; i < 3 && !lut->open; i++)
        c[i] = fmin(fmax(c[i], 0.0), 1.0);
}

void dvbridge_lut_chain_at(const struct dvbridge_lut_chain *chain, const double in[3], double out[3])
{
    memcpy(out, in, 3 * sizeof(*out));
    for (int p = 0; chain && p < DVBRIDGE_LUT_PARTS; p++)
        for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next)
            step_at(lut, out);
}

bool dvbridge_lut_chain_empty(const struct dvbridge_lut_chain *chain)
{
    for (int p = 0; chain && p < DVBRIDGE_LUT_PARTS; p++)
        if (chain->part[p])
            return false;
    return true;
}

uint64_t dvbridge_lut_chain_signature(const struct dvbridge_lut_chain *chain)
{
    if (dvbridge_lut_chain_empty(chain))
        return 0;
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; p++) {
        h = fnv1a(&p, sizeof(p), h);
        for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next) {
            h = fnv1a(&lut->pl.signature, sizeof(lut->pl.signature), h);
            h = fnv1a(lut->values, (size_t)lut->value_count * sizeof(lut->values[0]), h);
        }
    }
    return h ? h : 1;
}

void dvbridge_lut_at(const struct dvbridge_lut *lut, const float in[3], float out[3])
{
    /* (Hades: a step that is no table of a file, or the first of several) */
    if (lut->math || lut->curve_alone || lut->trilinear || lut->next) {
        double c[3] = {(double)in[0], (double)in[1], (double)in[2]};
        for (; lut; lut = lut->next)
            step_at(lut, c);
        for (int i = 0; i < 3; i++)
            out[i] = (float)fmin(fmax(c[i], 0.0), 1.0);
        return;
    }
    const float last = (float)(lut->size - 1);
    float f[3];
    int i[3], order[3] = {0, 1, 2};
    for (int c = 0; c < 3; c++) {
        float v = (lut->in.lo + in[c] * (lut->in.hi - lut->in.lo)) / 255.0f;
        v = fminf(fmaxf(v, 0.0f), 1.0f);
        if (lut->shaper_two) {
            const float knee = lut->shaper_knee, steps = last - 1.0f;
            v = (v > knee ? steps + (v - knee) / (1.0f - knee) : v * steps / knee) / last;
        }
        if (lut->curve && lut->curve_size >= 2) {
            const float at = v * (float)(lut->curve_size - 1);
            const int k = (int)fminf(at, (float)(lut->curve_size - 2));
            const float a = lut->curve[3 * k + c], b = lut->curve[3 * k + 3 + c];
            v = fminf(fmaxf(a + (b - a) * (at - (float)k), 0.0f), 1.0f);
        }
        v *= last;
        i[c] = (int)fminf(v, last - 1.0f);
        f[c] = v - (float)i[c];
    }
    /* the tetrahedron of the cell: from its first point to its last one, the axis that is furthest first */
    for (int a = 0; a < 2; a++)
        for (int b = 0; b < 2 - a; b++)
            if (f[order[b]] < f[order[b + 1]]) {
                const int t = order[b];
                order[b] = order[b + 1];
                order[b + 1] = t;
            }
    float before = 1.0f, point[3];
    out[0] = out[1] = out[2] = 0.0f;
    for (int a = 0; a <= 3; a++) {
        const float here = a < 3 ? f[order[a]] : 0.0f;
        dvbridge_lut_point(lut, i[0], i[1], i[2], point);
        for (int c = 0; c < 3; c++)
            out[c] += (before - here) * point[c];
        before = here;
        if (a < 3)
            i[order[a]]++;
    }
    for (int c = 0; c < 3; c++)
        out[c] = fminf(fmaxf((out[c] * 255.0f - lut->out.lo) / (lut->out.hi - lut->out.lo), 0.0f), 1.0f);
}

/* The luma (BT.709's weights) that a grey of the signal in full range comes out with */
static float grey_out(const struct dvbridge_lut *lut, float v)
{
    float out[3];
    dvbridge_lut_at(lut, (const float[3]){v, v, v}, out);
    return 0.2126f * out[0] + 0.7152f * out[1] + 0.0722f * out[2];
}

bool dvbridge_lut_shows(const struct dvbridge_lut *lut, char *why, size_t why_size)
{
    if (!lut || (!lut->data && !lut->curve && !lut->math))
        return false;
    /* (black, a grey of 60 % and white. Far under what any calibration does: a display as dim as a projector in HDR keeps
     * half of the signal for its white) */
    const float black = grey_out(lut, 0.0f), grey = grey_out(lut, 0.6f), white = grey_out(lut, 1.0f);
    if (white - black >= 0.2f && grey - black >= 0.05f && white - grey > -0.02f)
        return true;
    say(why, why_size, "no picture would be seen through it: black comes out at %.0f %%, a grey of 60 %% at %.0f %% and "
        "white at %.0f %%", 100.0 * (double)black, 100.0 * (double)grey, 100.0 * (double)white);
    return false;
}

/* ---------------------------------------------------------------------------------------------- shader */

static bool full(struct dvbridge_lut_range r)
{
    return r.lo == 0.0f && r.hi == 255.0f;
}

void dvbridge_lut_state_destroy(pl_gpu gpu, struct dvbridge_lut_state *state)
{
    if (!state)
        return;
    pl_shader_obj_destroy(&state->table);
    if (gpu)
        pl_tex_destroy(gpu, &state->curve);
    state->curve = NULL;
    state->curve_signature = 0;
    if (gpu)
        pl_tex_destroy(gpu, &state->cube);
    state->cube = NULL;
    state->cube_signature = 0;
}

void dvbridge_lut_chain_state_destroy(pl_gpu gpu, struct dvbridge_lut_chain_state *state)
{
    for (int p = 0; state && p < DVBRIDGE_LUT_PARTS; p++)
        for (int s = 0; s < DVBRIDGE_LUT_STEPS; s++)
            dvbridge_lut_state_destroy(gpu, &state->step[p][s]);
}

/* Hades: the texture of a LUT's 1D LUT (its points in rows of DVBRIDGE_LUT_CURVE_ROW, RGBA of 32-bit floats, read at
 * the centres of its texels), made again only for another LUT */
static bool curve_texture(pl_gpu gpu, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state)
{
    if (state->curve && state->curve_signature == lut->pl.signature)
        return true;
    pl_tex_destroy(gpu, &state->curve);
    state->curve_signature = 0;
    const int n = lut->curve_size, w = n < DVBRIDGE_LUT_CURVE_ROW ? n : DVBRIDGE_LUT_CURVE_ROW;
    const int h = (n + w - 1) / w;
    pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_FLOAT, 4, 32, 32, PL_FMT_CAP_SAMPLEABLE);
    float *rgba = fmt ? calloc((size_t)w * (size_t)h * 4, sizeof(float)) : NULL;
    if (!rgba)
        return false;
    for (int i = 0; i < n; ++i)
        memcpy(rgba + (size_t)i * 4, lut->curve + (size_t)i * 3, 3 * sizeof(float));
    state->curve = pl_tex_create(gpu, pl_tex_params(.w = w, .h = h, .format = fmt, .sampleable = true,
                                                     .initial_data = rgba, .debug_tag = PL_DEBUG_TAG));
    free(rgba);
    if (!state->curve)
        return false;
    state->curve_signature = lut->pl.signature;
    return true;
}

/* Hades: a LUT's 1D LUT on the signal at the input of its 3D table, each channel by its curve, linearly between its
 * two points around it */
static bool curve_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state,
                         const char *name)
{
    if (!gpu || !curve_texture(gpu, lut, state))
        return false;
    const int n = lut->curve_size, w = n < DVBRIDGE_LUT_CURVE_ROW ? n : DVBRIDGE_LUT_CURVE_ROW;
    char body[1280];
    snprintf(body, sizeof(body),
             "{\n"
             "    vec3 lut_p = clamp(color.rgb, 0.0, 1.0) * vec3(%d.0);\n"
             "    ivec3 lut_i = ivec3(min(floor(lut_p), vec3(%d.0)));\n"
             "    vec3 lut_f = lut_p - vec3(lut_i);\n"
             "    ivec3 lut_j = lut_i + ivec3(1);\n"
             "    color.r = mix(texelFetch(%s, ivec2(lut_i.r %% %d, lut_i.r / %d), 0).r,\n"
             "                  texelFetch(%s, ivec2(lut_j.r %% %d, lut_j.r / %d), 0).r, lut_f.r);\n"
             "    color.g = mix(texelFetch(%s, ivec2(lut_i.g %% %d, lut_i.g / %d), 0).g,\n"
             "                  texelFetch(%s, ivec2(lut_j.g %% %d, lut_j.g / %d), 0).g, lut_f.g);\n"
             "    color.b = mix(texelFetch(%s, ivec2(lut_i.b %% %d, lut_i.b / %d), 0).b,\n"
             "                  texelFetch(%s, ivec2(lut_j.b %% %d, lut_j.b / %d), 0).b, lut_f.b);\n"
             "}\n",
             n - 1, n - 2, name, w, w, name, w, w, name, w, w, name, w, w, name, w, w, name, w, w);
    const struct pl_shader_desc curve = {
        .desc = {.name = name, .type = PL_DESC_SAMPLED_TEX},
        .binding = {.object = state->curve, .sample_mode = PL_TEX_SAMPLE_NEAREST}};
    return pl_shader_custom(sh, &(struct pl_custom_shader){
                                    .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR, .body = body,
                                    .descriptors = &curve, .num_descriptors = 1,
                                    .description = "1D LUT before the 3D LUT"});
}

/* Hades: a step's table interpolated between the eight points of the cube around the colour (what a .clf asks for where
 * it does not ask for tetrahedra): the table as a 3D texture of 32-bit floats, read at the centres of its texels */
static bool cube_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state,
                        const char *name)
{
    if (!gpu)
        return false;
    const int n = lut->size;
    if (!state->cube || state->cube_signature != lut->pl.signature) {
        pl_tex_destroy(gpu, &state->cube);
        state->cube_signature = 0;
        const size_t points = (size_t)n * n * n;
        pl_fmt fmt = pl_find_fmt(gpu, PL_FMT_FLOAT, 4, 32, 32, PL_FMT_CAP_SAMPLEABLE);
        float *rgba = fmt ? calloc(points * 4, sizeof(float)) : NULL;
        if (!rgba)
            return false;
        for (size_t i = 0; i < points; ++i)
            memcpy(rgba + i * 4, lut->data + i * 3, 3 * sizeof(float));
        state->cube = pl_tex_create(gpu, pl_tex_params(.w = n, .h = n, .d = n, .format = fmt, .sampleable = true,
                                                        .initial_data = rgba, .debug_tag = PL_DEBUG_TAG));
        free(rgba);
        if (!state->cube)
            return false;
        state->cube_signature = lut->pl.signature;
    }
    char body[1280];
    snprintf(body, sizeof(body),
             "{\n"
             "    vec3 lut_p = clamp(color.rgb, 0.0, 1.0) * vec3(%d.0);\n"
             "    ivec3 lut_i = ivec3(min(floor(lut_p), vec3(%d.0)));\n"
             "    vec3 lut_f = lut_p - vec3(lut_i);\n"
             "    color.rgb = mix(mix(mix(texelFetch(%s, lut_i, 0).rgb, texelFetch(%s, lut_i + ivec3(1, 0, 0), 0).rgb, lut_f.r),\n"
             "                        mix(texelFetch(%s, lut_i + ivec3(0, 1, 0), 0).rgb,\n"
             "                            texelFetch(%s, lut_i + ivec3(1, 1, 0), 0).rgb, lut_f.r), lut_f.g),\n"
             "                    mix(mix(texelFetch(%s, lut_i + ivec3(0, 0, 1), 0).rgb,\n"
             "                            texelFetch(%s, lut_i + ivec3(1, 0, 1), 0).rgb, lut_f.r),\n"
             "                        mix(texelFetch(%s, lut_i + ivec3(0, 1, 1), 0).rgb,\n"
             "                            texelFetch(%s, lut_i + ivec3(1, 1, 1), 0).rgb, lut_f.r), lut_f.g), lut_f.b);\n"
             "}\n",
             n - 1, n - 2, name, name, name, name, name, name, name, name);
    const struct pl_shader_desc cube = {
        .desc = {.name = name, .type = PL_DESC_SAMPLED_TEX},
        .binding = {.object = state->cube, .sample_mode = PL_TEX_SAMPLE_NEAREST}};
    return pl_shader_custom(sh, &(struct pl_custom_shader){
                                    .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR, .body = body,
                                    .descriptors = &cube, .num_descriptors = 1,
                                    .description = "3D LUT between the eight points of the cube"});
}

/* Hades: the arithmetic of a step, on its values, which may change from a picture to the next without another shader */
static bool math_shader(pl_shader sh, const struct dvbridge_lut *lut, const char *name)
{
    size_t length = 128, marks = 0;
    for (const char *p = lut->math; *p; ++p)
        marks += *p == '$';
    length += strlen(lut->math) + marks * strlen(name);
    char *body = malloc(length);
    if (!body)
        return false;
    char *to = body + snprintf(body, length, "{\nhighp vec3 c = color.rgb;\n");
    for (const char *p = lut->math; *p; ++p) {
        if (*p == '$')
            to = stpcpy(to, name);
        else
            *to++ = *p;
    }
    snprintf(to, length - (size_t)(to - body), "color.rgb = %s;\n}\n", lut->open ? "c" : "clamp(c, 0.0, 1.0)");
    struct pl_shader_var values = {.var = pl_var_vec4(name), .data = lut->values, .dynamic = true};
    values.var.dim_a = lut->value_count;
    const bool ok = pl_shader_custom(sh, &(struct pl_custom_shader){
                                             .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR, .body = body,
                                             .variables = &values, .num_variables = lut->value_count ? 1 : 0,
                                             .description = "a step of the picture by hand"});
    free(body);
    return ok;
}

static bool one_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state,
                       const char *name)
{
    if (!sh || !lut || !state)
        return false;
    if (lut->math)
        return math_shader(sh, lut, name);
    /* the input of the LUT: its range, then the grid coordinate of a .3dl of Nuke's shaper (the last interval
     * shorter: codes 0 to knee in N - 2 steps, knee to the maximum in one), as the fraction of [0, 1] that
     * libplacebo's table takes. Nothing where the range is full and the grid uniform: the LUT alone. */
    char body[640];
    int at = 0;
    /* Hades: the picture before the LUT, for the part of it that is drawn without it (split) */
    const bool split = state->split > 0.0f;
    if (split && !pl_shader_custom(sh, &(struct pl_custom_shader){
                                           .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                           .header = "vec4 dvbridge_no_lut;\n", .body = "dvbridge_no_lut = color;\n",
                                           .description = "3D LUT: the picture without it"}))
        return false;
    if (!full(lut->in))
        at += snprintf(body + at, sizeof(body) - (size_t)at,
                       "color.rgb = (vec3(%.9g) + vec3(%.9g) * color.rgb) * vec3(%.9g);\n", (double)lut->in.lo,
                       (double)(lut->in.hi - lut->in.lo), 1.0 / 255.0);
    if (lut->shaper_two) {
        const double knee = lut->shaper_knee, steps = lut->size - 2, last = lut->size - 1;
        at += snprintf(body + at, sizeof(body) - (size_t)at,
                       "{\n"
                       "    vec3 lut_u = clamp(color.rgb, 0.0, 1.0);\n"
                       "    vec3 lut_g = mix(lut_u * vec3(%.9g), vec3(%.9g) + (lut_u - vec3(%.9g)) * vec3(%.9g),\n"
                       "                     greaterThan(lut_u, vec3(%.9g)));\n"
                       "    color.rgb = lut_g * vec3(%.9g);\n"
                       "}\n",
                       steps / knee, steps, knee, 1.0 / (1.0 - knee), knee, 1.0 / last);
    }
    if (at && !pl_shader_custom(sh, &(struct pl_custom_shader){
                                        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                        .body = body, .description = "3D LUT: its input"}))
        return false;
    /* Hades: its 1D LUT, where it has one (a shader of its own: without one, the shader of before) */
    if (lut->curve && lut->curve_size >= 2 && !curve_shader(gpu, sh, lut, state, name))
        return false;
    /* (Hades: a step of a chain with its curve alone, or whose table is interpolated in another way) */
    char table[48];
    snprintf(table, sizeof(table), "%s_t", name);
    if (lut->trilinear && !lut->curve_alone && !cube_shader(gpu, sh, lut, state, table))
        return false;
    if (!lut->trilinear && !lut->curve_alone)
        pl_shader_custom_lut(sh, &lut->pl, &state->table);
    if (pl_shader_is_failed(sh))
        return false;
    if (lut->open && full(lut->out))
        return true;
    /* its output: back from its range, held within [0, 1] */
    if (lut->open)
        snprintf(body, sizeof(body), "color.rgb = (color.rgb * vec3(255.0) - vec3(%.9g)) * vec3(%.9g);\n",
                 (double)lut->out.lo, 1.0 / (double)(lut->out.hi - lut->out.lo));
    else if (!full(lut->out))
        snprintf(body, sizeof(body), "color.rgb = clamp((color.rgb * vec3(255.0) - vec3(%.9g)) * vec3(%.9g), 0.0, "
                 "1.0);\n", (double)lut->out.lo, 1.0 / (double)(lut->out.hi - lut->out.lo));
    else
        snprintf(body, sizeof(body), "color.rgb = clamp(color.rgb, 0.0, 1.0);\n");
    if (!pl_shader_custom(sh, &(struct pl_custom_shader){
                                  .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                  .body = body, .description = "3D LUT: its output"}))
        return false;
    if (!split)
        return true;
    struct pl_shader_var column = {.var = pl_var_float("dvbridge_lut_split"), .data = &state->split, .dynamic = true};
    return pl_shader_custom(sh, &(struct pl_custom_shader){
                                    .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                    .body = "if(gl_FragCoord.x < dvbridge_lut_split) color = dvbridge_no_lut;\n",
                                    .variables = &column, .num_variables = 1,
                                    .description = "3D LUT: only on one side of the picture"});
}

bool dvbridge_lut_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut *lut, struct dvbridge_lut_state *state)
{
    return one_shader(gpu, sh, lut, state, "dvbridge_curve");
}

bool dvbridge_lut_chain_shader(pl_gpu gpu, pl_shader sh, const struct dvbridge_lut_chain *chain,
                               struct dvbridge_lut_chain_state *state)
{
    if (!sh || !chain || !state)
        return false;
    /* the 3D LUT alone, as a file of one table or curve gives it: the shader of before there was a chain */
    const struct dvbridge_lut *file = chain->part[DVBRIDGE_LUT_PART_FILE];
    if (file && !file->next && !file->math && !file->curve_alone && !file->trilinear &&
        !chain->part[DVBRIDGE_LUT_PART_COLOUR] && !chain->part[DVBRIDGE_LUT_PART_FINE] &&
        !chain->part[DVBRIDGE_LUT_PART_GREYS]) {
        state->step[DVBRIDGE_LUT_PART_FILE][0].split = state->split;
        return dvbridge_lut_shader(gpu, sh, file, &state->step[DVBRIDGE_LUT_PART_FILE][0]);
    }
    /* the comparison leaves out what the display is corrected with, and keeps the colour that the film is given: that
     * is the picture, and the two sides are to differ in the correction alone */
    const bool split = state->split > 0.0f;
    bool kept = false;
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p) {
        int s = 0;
        for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next, ++s) {
            if (s >= DVBRIDGE_LUT_STEPS)
                return false;
            if (split && !kept && p != DVBRIDGE_LUT_PART_COLOUR) {
                kept = true;
                if (!pl_shader_custom(sh, &(struct pl_custom_shader){
                                              .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                              .header = "vec4 dvbridge_no_chain;\n",
                                              .body = "dvbridge_no_chain = color;\n",
                                              .description = "the picture without the display's correction"}))
                    return false;
            }
            char name[32];
            snprintf(name, sizeof(name), "dvbridge_step_%d_%d", p, s);
            state->step[p][s].split = 0.0f;
            if (!one_shader(gpu, sh, lut, &state->step[p][s], name))
                return false;
        }
    }
    if (!kept)
        return true;
    struct pl_shader_var column = {.var = pl_var_float("dvbridge_chain_split"), .data = &state->split,
                                   .dynamic = true};
    return pl_shader_custom(sh, &(struct pl_custom_shader){
                                    .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
                                    .body = "if(gl_FragCoord.x < dvbridge_chain_split) color = dvbridge_no_chain;\n",
                                    .variables = &column, .num_variables = 1,
                                    .description = "the display's correction only on one side of the picture"});
}
