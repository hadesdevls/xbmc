/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "dvbridge_lut_glsl.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* what every text with a curve or a table begins with */
static const char TABLES[] =
    "#if __VERSION__ >= 300\n"
    "#define KODI_CHAIN_TEXTURE texture\n"
    "#elif defined(GL_FRAGMENT_PRECISION_HIGH)\n"
    "#define KODI_CHAIN_TEXTURE texture2D\n"
    "#else\n"
    "#error \"the tables are read and interpolated in highp, which this GPU does not have in a fragment shader\"\n"
    "#endif\n"
    "// size: 1 / width, 1 / height and width of the texture; at: the first row, the points, the slices a row\n"
    "highp vec3 KodiChainTexel(highp sampler2D pack, highp vec4 size, highp float x, highp float y)\n"
    "{\n"
    "  return KODI_CHAIN_TEXTURE(pack, (vec2(x, y) + 0.5) * size.xy).rgb;\n"
    "}\n"
    "highp vec3 KodiChainCurveAt(highp sampler2D pack, highp vec4 size, highp vec4 at, highp float i)\n"
    "{\n"
    "  highp float row = floor((i + 0.5) / size.z);\n"
    "  return KodiChainTexel(pack, size, i - row * size.z, at.x + row);\n"
    "}\n"
    "highp vec3 KodiChainCurve(highp sampler2D pack, highp vec4 size, highp vec4 at, highp vec3 c)\n"
    "{\n"
    "  highp vec3 p = clamp(c, 0.0, 1.0) * (at.y - 1.0);\n"
    "  highp vec3 i = min(floor(p), vec3(at.y - 2.0));\n"
    "  highp vec3 f = p - i;\n"
    "  return vec3(mix(KodiChainCurveAt(pack, size, at, i.r).r, KodiChainCurveAt(pack, size, at, i.r + 1.0).r, f.r),\n"
    "              mix(KodiChainCurveAt(pack, size, at, i.g).g, KodiChainCurveAt(pack, size, at, i.g + 1.0).g, f.g),\n"
    "              mix(KodiChainCurveAt(pack, size, at, i.b).b, KodiChainCurveAt(pack, size, at, i.b + 1.0).b, f.b));\n"
    "}\n"
    "highp vec3 KodiChainPoint(highp sampler2D pack, highp vec4 size, highp vec4 at, highp vec3 i)\n"
    "{\n"
    "  highp float row = floor((i.b + 0.5) / at.z);\n"
    "  return KodiChainTexel(pack, size, (i.b - row * at.z) * at.y + i.r, at.x + row * at.y + i.g);\n"
    "}\n"
    "highp vec3 KodiChainTrilinear(highp sampler2D pack, highp vec4 size, highp vec4 at, highp vec3 c)\n"
    "{\n"
    "  highp vec3 p = clamp(c, 0.0, 1.0) * (at.y - 1.0);\n"
    "  highp vec3 i = min(floor(p), vec3(at.y - 2.0));\n"
    "  highp vec3 f = p - i;\n"
    "  highp vec2 k = vec2(0.0, 1.0);\n"
    "  return mix(mix(mix(KodiChainPoint(pack, size, at, i), KodiChainPoint(pack, size, at, i + k.yxx), f.r),\n"
    "                 mix(KodiChainPoint(pack, size, at, i + k.xyx), KodiChainPoint(pack, size, at, i + k.yyx), f.r), f.g),\n"
    "             mix(mix(KodiChainPoint(pack, size, at, i + k.xxy), KodiChainPoint(pack, size, at, i + k.yxy), f.r),\n"
    "                 mix(KodiChainPoint(pack, size, at, i + k.xyy), KodiChainPoint(pack, size, at, i + k.yyy), f.r), f.g),\n"
    "             f.b);\n"
    "}\n"
    "highp vec3 KodiChainTetra(highp sampler2D pack, highp vec4 size, highp vec4 at, highp vec3 c)\n"
    "{\n"
    "  highp vec3 p = clamp(c, 0.0, 1.0) * (at.y - 1.0);\n"
    "  highp vec3 i = min(floor(p), vec3(at.y - 2.0));\n"
    "  highp vec3 f = p - i;\n"
    "  // the axis that is furthest first, and the one that is least far last (of two as far, either)\n"
    "  highp vec3 first = f.r >= f.g ? (f.r >= f.b ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 0.0, 1.0))\n"
    "                                : (f.g >= f.b ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0));\n"
    "  highp vec3 last = f.r >= f.g ? (f.g >= f.b ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0))\n"
    "                               : (f.r >= f.b ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0));\n"
    "  highp float a = dot(f, first);\n"
    "  highp float z = dot(f, last);\n"
    "  highp float m = f.r + f.g + f.b - a - z;\n"
    "  return (1.0 - a) * KodiChainPoint(pack, size, at, i) + (a - m) * KodiChainPoint(pack, size, at, i + first) +\n"
    "         (m - z) * KodiChainPoint(pack, size, at, i + vec3(1.0) - last) + z * KodiChainPoint(pack, size, at, i + vec3(1.0));\n"
    "}\n";

static bool plain(const struct dvbridge_lut *lut)
{
    return lut && !lut->next && !lut->math && !lut->curve_alone && !lut->trilinear && !lut->open;
}

bool dvbridge_lut_glsl_plain_file(const struct dvbridge_lut_chain *chain)
{
    return chain && plain(chain->part[DVBRIDGE_LUT_PART_FILE]);
}

bool dvbridge_lut_glsl_only_plain_file(const struct dvbridge_lut_chain *chain)
{
    return dvbridge_lut_glsl_plain_file(chain) && !chain->part[DVBRIDGE_LUT_PART_COLOUR] &&
           !chain->part[DVBRIDGE_LUT_PART_FINE] && !chain->part[DVBRIDGE_LUT_PART_GREYS];
}

/* (a file of a 1D LUT alone has an identity after it, which is nothing) */
static bool curved(const struct dvbridge_lut *lut)
{
    return lut->curve_alone || (lut->curve && lut->curve_only);
}

/* (a text that grows; one that did not fit in memory stays NULL) */
struct text {
    char *at;
    size_t length, size;
    bool failed;
};

__attribute__((format(printf, 2, 3))) static void say(struct text *t, const char *format, ...)
{
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (n >= 0 && !t->failed && t->length + (size_t)n + 1 > t->size) {
        const size_t size = 2 * (t->length + (size_t)n + 1);
        char *more = realloc(t->at, size);
        t->failed = !more;
        if (more) {
            t->at = more;
            t->size = size;
        }
    }
    if (n >= 0 && !t->failed) {
        vsnprintf(t->at + t->length, t->size - t->length, format, again);
        t->length += (size_t)n;
    }
    va_end(again);
}

/* the arithmetic of a step, its "$" the name of its values */
static void say_math(struct text *t, const char *math, const char *values)
{
    for (const char *next; (next = strchr(math, '$')); math = next + 1)
        say(t, "%.*s%s", (int)(next - math), math, values);
    say(t, "%s", math);
}

static bool full(struct dvbridge_lut_range r)
{
    return r.lo == 0.0f && r.hi == 255.0f;
}

char *dvbridge_lut_glsl_text(const struct dvbridge_lut_chain *chain)
{
    if (dvbridge_lut_chain_empty(chain) || dvbridge_lut_glsl_only_plain_file(chain))
        return NULL;
    struct text t = {0};
    bool tables = false;
    say(&t, "%s", "");
    if (!dvbridge_lut_glsl_plain_file(chain))
        say(&t, "uniform highp vec4 m_lut3dSignal;\n");
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p) {
        int s = 0;
        bool sampler = false;
        for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next, ++s) {
            char name[32];
            if (s >= DVBRIDGE_LUT_STEPS)
                t.failed = true;
            if (p == DVBRIDGE_LUT_PART_FILE && dvbridge_lut_glsl_plain_file(chain))
                break;
            if (lut->math) {
                snprintf(name, sizeof(name), "m_chainValues%d_%d", p, s);
                say(&t, "uniform highp vec4 %s[%d];\nvoid KodiChainStep%d_%d(inout highp vec3 c)\n{\n", name,
                    lut->value_count, p, s);
                say_math(&t, lut->math, name);
                say(&t, "%s}\n", lut->open ? "" : "c = clamp(c, 0.0, 1.0);\n");
                continue;
            }
            if (!tables)
                say(&t, "%s", TABLES);
            tables = true;
            if (!sampler)
                say(&t, "uniform highp sampler2D m_chainPack%d;\nuniform highp vec4 m_chainSize%d;\n", p, p);
            sampler = true;
            say(&t, "uniform highp vec4 m_chainAt%d_%d;\n", p, s);
            const bool ranged = !full(lut->in) || !full(lut->out);
            if (ranged)
                say(&t, "uniform highp vec4 m_chainRange%d_%d;\n", p, s);
            say(&t, "void KodiChainStep%d_%d(inout highp vec3 c)\n{\n", p, s);
            if (ranged)
                say(&t, "  c = c * m_chainRange%d_%d.x + m_chainRange%d_%d.y;\n", p, s, p, s);
            say(&t, "  c = %s(m_chainPack%d, m_chainSize%d, m_chainAt%d_%d, c);\n",
                curved(lut) ? "KodiChainCurve" : lut->trilinear ? "KodiChainTrilinear" : "KodiChainTetra", p, p,
                p, s);
            if (ranged)
                say(&t, "  c = c * m_chainRange%d_%d.z + m_chainRange%d_%d.w;\n", p, s, p, s);
            say(&t, "%s}\n", lut->open ? "" : "  c = clamp(c, 0.0, 1.0);\n");
        }
    }
    /* (as KodiLut3d(): what an output of limited range has below its black and above its white goes on beside it) */
    say(&t, "highp vec3 KodiLutChain(highp vec3 signal)\n"
            "{\n"
            "  if (m_lut3dSignal.z < 0.5)\n"
            "    return signal;\n"
            "  highp vec3 full = (signal - vec3(m_lut3dSignal.y)) / m_lut3dSignal.x;\n"
            "  highp vec3 c = clamp(full, 0.0, 1.0);\n"
            "  highp vec3 beyond = m_lut3dSignal.x < 1.0 ? full - c : vec3(0.0);\n");
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p) {
        int s = 0;
        /* (to compare, the display's correction alone is left out: the colour that the film is given is the picture) */
        if (p == DVBRIDGE_LUT_PART_COLOUR + 1)
            say(&t, "  if (gl_FragCoord.x >= m_lut3dSignal.w)\n  {\n");
        if (p == DVBRIDGE_LUT_PART_FILE && dvbridge_lut_glsl_plain_file(chain))
            say(&t, "    c = clamp((KodiLut3d(c * m_lut3dSignal.x + vec3(m_lut3dSignal.y)) - vec3(m_lut3dSignal.y)) /\n"
                    "              m_lut3dSignal.x, 0.0, 1.0);\n");
        else
            for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next, ++s)
                say(&t, "    KodiChainStep%d_%d(c);\n", p, s);
    }
    say(&t, "  }\n"
            "  return (c + beyond) * m_lut3dSignal.x + vec3(m_lut3dSignal.y);\n"
            "}\n");
    if (t.failed) {
        free(t.at);
        return NULL;
    }
    return t.at;
}

uint64_t dvbridge_lut_glsl_shape(const struct dvbridge_lut_chain *chain)
{
    if (dvbridge_lut_chain_empty(chain) || dvbridge_lut_glsl_only_plain_file(chain))
        return 0;
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p) {
        h = (h ^ (uint64_t)(p + 1)) * 0x100000001b3ULL;
        for (const struct dvbridge_lut *lut = chain->part[p]; lut; lut = lut->next) {
            const bool file = p == DVBRIDGE_LUT_PART_FILE && plain(lut);
            const uint64_t kind = file                                  ? 1u + (lut->curve != NULL)
                                  : lut->math                           ? 16u + (uint64_t)lut->value_count
                                  : curved(lut)                    ? 3u
                                  : lut->trilinear                      ? 4u
                                                                        : 5u;
            h = (h ^ kind) * 0x100000001b3ULL;
            h = (h ^ (uint64_t)(uintptr_t)lut->math) * 0x100000001b3ULL;
            h = (h ^ (uint64_t)(2u * lut->open + (!file && (!full(lut->in) || !full(lut->out))))) * 0x100000001b3ULL;
        }
    }
    return h ? h : 1;
}

bool dvbridge_lut_pack_layout(const struct dvbridge_lut *first, int max_texture_size, struct dvbridge_lut_pack *pack,
                              char *why, size_t why_size)
{
    memset(pack, 0, sizeof(*pack));
    const int width = max_texture_size < DVBRIDGE_LUT_CURVE_ROW ? max_texture_size : DVBRIDGE_LUT_CURVE_ROW;
    int row = 0, widest = 0;
    for (const struct dvbridge_lut *lut = first; lut && pack->steps < DVBRIDGE_LUT_STEPS; lut = lut->next) {
        float *at = pack->step[pack->steps++].at;
        if (lut->math)
            continue;
        const int points = curved(lut) ? lut->curve_size : lut->size;
        /* (as many slices a row as fit) */
        const int cols = curved(lut) ? 0 : width / points < points ? width / points : points;
        const int rows = curved(lut) ? (points + width - 1) / width : cols ? (points + cols - 1) / cols * points : 0;
        const int across = !curved(lut) ? cols * points : points < width ? points : width;
        if (points < 2 || rows < 1 || row + rows > max_texture_size) {
            if (why)
                snprintf(why, why_size, "its tables do not fit in a texture of %d texels a side", max_texture_size);
            memset(pack, 0, sizeof(*pack));
            return false;
        }
        at[0] = (float)row;
        at[1] = (float)points;
        at[2] = (float)cols;
        widest = across > widest ? across : widest;
        row += rows;
        pack->blocks += curved(lut) ? 2 : points;
    }
    pack->width = widest;
    pack->height = row;
    return true;
}

const float *dvbridge_lut_pack_block(const struct dvbridge_lut *first, const struct dvbridge_lut_pack *pack, int i,
                                     int at[4])
{
    int s = 0;
    for (const struct dvbridge_lut *lut = first; lut && s < pack->steps; lut = lut->next, ++s) {
        if (lut->math)
            continue;
        const int y = (int)pack->step[s].at[0], n = (int)pack->step[s].at[1], cols = (int)pack->step[s].at[2];
        if (curved(lut)) {
            /* its full rows, and then the points of the last one */
            const int wide = n < pack->width ? n : pack->width, rows = n / wide, rest = n - rows * wide;
            if (i < 2) {
                at[0] = 0;
                at[1] = i ? y + rows : y;
                at[2] = i ? rest : wide;
                at[3] = i ? rest > 0 : rows;
                return lut->curve + (size_t)(i ? rows : 0) * (size_t)wide * 3;
            }
            i -= 2;
        } else {
            if (i < n) {
                at[0] = i % cols * n;
                at[1] = y + i / cols * n;
                at[2] = at[3] = n;
                return lut->data + (size_t)i * (size_t)n * (size_t)n * 3;
            }
            i -= n;
        }
    }
    at[0] = at[1] = at[2] = at[3] = 0;
    return NULL;
}

void dvbridge_lut_glsl_uniforms(const struct dvbridge_lut_chain *chain,
                                const struct dvbridge_lut_pack pack[DVBRIDGE_LUT_PARTS], dvbridge_lut_glsl_set set,
                                void *user)
{
    if (dvbridge_lut_chain_empty(chain) || dvbridge_lut_glsl_only_plain_file(chain))
        return;
    for (int p = 0; p < DVBRIDGE_LUT_PARTS; ++p) {
        if (p == DVBRIDGE_LUT_PART_FILE && dvbridge_lut_glsl_plain_file(chain))
            continue;
        char name[32];
        int s = 0;
        bool sampler = false;
        for (const struct dvbridge_lut *lut = chain->part[p]; lut && s < DVBRIDGE_LUT_STEPS; lut = lut->next, ++s) {
            if (lut->math) {
                snprintf(name, sizeof(name), "m_chainValues%d_%d", p, s);
                set(user, name, lut->values, lut->value_count, p);
                continue;
            }
            if (!sampler && pack[p].width) {
                const float size[1][4] = {{1.0f / (float)pack[p].width, 1.0f / (float)pack[p].height,
                                           (float)pack[p].width, 0.0f}};
                snprintf(name, sizeof(name), "m_chainPack%d", p);
                set(user, name, NULL, 0, p);
                snprintf(name, sizeof(name), "m_chainSize%d", p);
                set(user, name, size, 1, p);
            }
            sampler = true;
            snprintf(name, sizeof(name), "m_chainAt%d_%d", p, s);
            set(user, name, &pack[p].step[s].at, 1, p);
            if (!full(lut->in) || !full(lut->out)) {
                const float out = lut->out.hi - lut->out.lo;
                const float range[1][4] = {{(lut->in.hi - lut->in.lo) / 255.0f, lut->in.lo / 255.0f, 255.0f / out,
                                            -lut->out.lo / out}};
                snprintf(name, sizeof(name), "m_chainRange%d_%d", p, s);
                set(user, name, range, 1, p);
            }
        }
    }
}
