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
/* Pack transport bytes with isolated GL state; never apply ordinary RGB color processing. */
#include "dvbridge_gl_pack.h"
#include <GLES3/gl31.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void dvbridge_gl_drain_errors(void)
{
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
}

/* Hades: a program of the packer and the locations of its uniforms (gui, gui_peak, gui_gamma: the
 * program with Kodi's GUI composited, DVBRIDGE_PACK_GUI; -1 in the other one; Hades: black_lift, brighter) */
struct pack_program {
    GLuint program;
    GLint input, words, count, flip, gui, peak, gamma, lift, bright;
};

struct dvbridge_gl_packer {
    struct pack_program main;
    GLuint vao, sampler;
    bool quad;
    /* Hades: the program that composites Kodi's GUI as it packs
     * (dvbridge_gl_pack_no_metadata_gui(), dvbridge_gl_pack_gui()); gui_failed: a pack with it failed on this GPU (never
     * used again) */
    struct pack_program gui;
    bool gui_failed;
    /* Hades: the black lifted by dvbridge_gl_pack() (dvbridge_gl_packer_black_lift()) */
    unsigned lift;
    /* Hades: the curve of more brightness of dvbridge_gl_pack() (dvbridge_gl_packer_brighter()) */
    unsigned bright[3];
    /* Hades: the raster that it packs: 3840x2160, or 1920x1080 (dvbridge_gl_packer_create_1080()) */
    int width, height;
};

/* Hades: the raster of 1920x1080 (DVBRIDGE_RASTER_1080: pack_gles300.frag and EOS_FRAGMENT) */
static const char RASTER_1080[] = "#define DVBRIDGE_RASTER_1080 1\n";

/* first: lines in place of the first line of the source, its #version. define: lines after it, NULL for
 * none. quiet: a shader that does not compile is not reported (one that is tried and has a fallback). */
static GLuint compile(GLenum type, const char *source, const char *first, const char *define, bool quiet)
{
    if (!source)
        return 0;
    if (define && !first)
        first = "#version 300 es\n";
    const char *line = strchr(source, '\n');
    if (first && (!line || strncmp(source, "#version", 8)))
        return 0;
    GLuint shader = glCreateShader(type);
    if (define) {
        const char *parts[3] = {first, define, line + 1};
        glShaderSource(shader, 3, parts, NULL);
    } else if (first) {
        const char *parts[2] = {first, line + 1};
        glShaderSource(shader, 2, parts, NULL);
    } else {
        glShaderSource(shader, 1, &source, NULL);
    }
    glCompileShader(shader);
    GLint ok;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        if (!quiet)
            fprintf(stderr, "DV transport shader: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

/* Hades: the vertex array and the exact sampler that a pass draws with. Made with the errors of
 * earlier GL work cleared (bounded), and checked: an object that was not made (a name of 0, or an
 * error raised) is not used, and the packer or copier is not made either, instead of drawing later
 * with the default vertex array or with the filtering of the texture. */
static bool make_objects(GLuint *vao, GLuint *sampler)
{
    dvbridge_gl_drain_errors();
    glGenVertexArrays(1, vao);
    glGenSamplers(1, sampler);
    if (*sampler) {
        glSamplerParameteri(*sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glSamplerParameteri(*sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glSamplerParameteri(*sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(*sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    const bool made = glGetError() == GL_NO_ERROR && *vao && *sampler;
    if (!made)
        fprintf(stderr, "DV transport: vertex array %u or sampler %u not made\n", *vao, *sampler);
    return made;
}

/* Hades: whether fragment shaders have the quad operations of GL_KHR_shader_subgroup, asked as
 * dvbridge_render.c asks it for the direct way. */
bool dvbridge_gl_fragment_quad(void)
{
    GLint extensions = 0;
    bool listed = false;
    glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
    for (GLint i = 0; i < extensions && !listed; ++i) {
        const char *name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        listed = name && !strcmp(name, "GL_KHR_shader_subgroup");
    }
    GLint size = 0, stages = 0, features = 0;
    if (listed) {
        glGetIntegerv(0x9532 /* GL_SUBGROUP_SIZE_KHR */, &size);
        glGetIntegerv(0x9533 /* GL_SUBGROUP_SUPPORTED_STAGES_KHR */, &stages);
        glGetIntegerv(0x9534 /* GL_SUBGROUP_SUPPORTED_FEATURES_KHR */, &features);
    }
    /* (errors of these queries are not left for libplacebo, which takes any it finds as its own) */
    dvbridge_gl_drain_errors();
    return size >= 4 && size <= 128 && !(size & (size - 1)) && (stages & GL_FRAGMENT_SHADER_BIT) &&
           (features & 0x81) == 0x81; /* basic and quad */
}

/* quad: both stages as ESSL 3.10 (the version that the subgroup extensions need in Mesa; shaders
 * of two ES versions do not link), and the fragment shader with DVBRIDGE_PACK_QUAD. Hades: gui:
 * the fragment shader with DVBRIDGE_PACK_GUI as well (Kodi's GUI composited as it packs), and its
 * uniforms. Quiet where it has a fallback (the form with quad operations, or the GUI's program).
 * Hades: define: the fragment shader's lines for its raster (RASTER_1080), NULL for 3840x2160. */
static bool build_program(struct pack_program *p, const char *vertex, const char *fragment,
                          bool quad, bool gui, const char *define)
{
    static const char version[] = "#version 310 es\n";
    static const char prelude[] = "#version 310 es\n"
                                  "#extension GL_KHR_shader_subgroup_basic : require\n"
                                  "#extension GL_KHR_shader_subgroup_quad : require\n"
                                  "#define DVBRIDGE_PACK_QUAD 1\n";
    static const char gui_version[] = "#version 300 es\n"
                                      "#define DVBRIDGE_PACK_GUI 1\n";
    static const char gui_prelude[] = "#version 310 es\n"
                                      "#extension GL_KHR_shader_subgroup_basic : require\n"
                                      "#extension GL_KHR_shader_subgroup_quad : require\n"
                                      "#define DVBRIDGE_PACK_QUAD 1\n"
                                      "#define DVBRIDGE_PACK_GUI 1\n";
    const char *first = gui ? (quad ? gui_prelude : gui_version) : (quad ? prelude : NULL);
    GLuint vs = compile(GL_VERTEX_SHADER, vertex, quad ? version : NULL, NULL, quad || gui);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fragment, first, define, quad || gui);
    if (!vs || !fs) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        return false;
    }
    p->program = glCreateProgram();
    glAttachShader(p->program, vs);
    glAttachShader(p->program, fs);
    glLinkProgram(p->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked;
    glGetProgramiv(p->program, GL_LINK_STATUS, &linked);
    p->input = glGetUniformLocation(p->program, "pq_input");
    p->words = glGetUniformLocation(p->program, "metadata_words");
    p->count = glGetUniformLocation(p->program, "packet_count");
    p->flip = glGetUniformLocation(p->program, "flip_y");
    p->gui = gui ? glGetUniformLocation(p->program, "gui") : -1;
    p->peak = gui ? glGetUniformLocation(p->program, "gui_peak") : -1;
    p->gamma = gui ? glGetUniformLocation(p->program, "gui_gamma") : -1;
    p->lift = glGetUniformLocation(p->program, "black_lift");
    p->bright = glGetUniformLocation(p->program, "brighter");
    if (!linked || p->input < 0 || p->words < 0 || p->count < 0 || p->flip < 0 || p->lift < 0 || p->bright < 0 ||
        (gui && (p->gui < 0 || p->peak < 0 || p->gamma < 0))) {
        glDeleteProgram(p->program);
        p->program = 0;
        return false;
    }
    return true;
}

/* Hades: gui: the program that composites Kodi's GUI as well; small: of 1920x1080 */
static struct dvbridge_gl_packer *create_packer(const char *vertex, const char *fragment,
                                                bool allow_quad, bool gui, bool small)
{
    struct dvbridge_gl_packer *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    const char *define = small ? RASTER_1080 : NULL;
    p->width = small ? 1920 : 3840;
    p->height = small ? 1080 : 2160;
    /* Hades: the fragment shader takes the even pixel of a pair from the invocation next to it
     * where it can (DVBRIDGE_PACK_QUAD), and fetches it otherwise: the same bytes. Where that
     * does not compile or link, the shaders are made as they are written. Either program, and
     * the vertex array and sampler it draws with (make_objects()), or no packer. */
    p->quad = allow_quad && dvbridge_gl_fragment_quad() &&
              build_program(&p->main, vertex, fragment, true, false, define);
    if ((!p->quad && !build_program(&p->main, vertex, fragment, false, false, define)) ||
        !make_objects(&p->vao, &p->sampler)) {
        dvbridge_gl_packer_destroy(p);
        return NULL;
    }
    /* Hades: and the program that composites Kodi's GUI as it packs, only in the form with quad
     * operations: there each pixel composites the GUI once and the odd pixel of a pair takes its
     * even pixel's colour from the quad. Without them the odd pixel composites its even pixel's GUI
     * again, and on the software bridge that form measured slower than the composite and the
     * packing where a GUI stays still (a seek bar over a tenth of the raster: 24.1 against 17.5 ms;
     * the player information over 40 %: 28.5 against 23.0 ms), the same bytes; every GPU in the
     * logs of Hades' users packs with them. Where it is not made, the GUI is composited over the
     * picture first, as before (dvbridge_gl_packer_gui()). Its errors are not left for
     * libplacebo. */
    if (gui && p->quad && !build_program(&p->gui, vertex, fragment, true, true, define))
        p->gui.program = 0;
    dvbridge_gl_drain_errors();
    return p;
}

struct dvbridge_gl_packer *dvbridge_gl_packer_create(const char *vertex, const char *fragment)
{
    return create_packer(vertex, fragment, true, true, false);
}

struct dvbridge_gl_packer *dvbridge_gl_packer_create_1080(const char *vertex, const char *fragment)
{
    return create_packer(vertex, fragment, true, true, true);
}

static bool raster_of(const struct dvbridge_gl_packer *p, int width, int height)
{
    return p && width == p->width && height == p->height;
}

struct dvbridge_gl_packer *dvbridge_gl_packer_create_plain(const char *vertex, const char *fragment)
{
    /* (never with quad operations, so never the program that composites the GUI either: the
     * packer of a check of the bytes never packs a frame with a GUI) */
    return create_packer(vertex, fragment, false, false, false);
}

void dvbridge_gl_packer_destroy(struct dvbridge_gl_packer *p)
{
    if (!p)
        return;
    glDeleteVertexArrays(1, &p->vao);
    glDeleteSamplers(1, &p->sampler);
    glDeleteProgram(p->main.program);
    glDeleteProgram(p->gui.program);
    free(p);
}

bool dvbridge_gl_packer_quad(const struct dvbridge_gl_packer *p)
{
    return p && p->quad;
}

bool dvbridge_gl_packer_gui(const struct dvbridge_gl_packer *p)
{
    return p && p->gui.program && !p->gui_failed;
}

struct dvbridge_gl_copier {
    GLuint vao, sampler;
    /* Hades: the thresholds of the dither into 255 levels (dvbridge_gl_blue_noise()); 0: none, rounded */
    GLuint noise;
    /* Hades: the bits of the codes that a floating-point target becomes (dvbridge_gl_copier_code_bits()) */
    int code_bits;
    /* Hades: the copy that sharpens (dvbridge_gl_copier_sharpen()): a program of its own, made with the first
     * picture that asks for it, so that a copy without it is the one there was */
    struct copy_program {
        GLuint program;
        GLint picture, flip_height, levels, limited, shift, noise_unit, dither, sharpen, bounds, range;
    } plain, sharp;
    bool sharp_failed;
    bool headroom;    /* dvbridge_gl_copier_headroom() */
    float sharpen[4]; /* its strength and the weights of the luma */
    float levels;     /* dvbridge_gl_copier_levels() */
    unsigned reader; /* Hades: the framebuffer that a picture kept in the form of the output is read by */
};

void dvbridge_gl_blue_noise(float out[DVBRIDGE_GL_NOISE * DVBRIDGE_GL_NOISE])
{
    enum { S = DVBRIDGE_GL_NOISE, N = S * S };
    static float kernel[N], energy[N];
    static unsigned char on[N], first[N];
    static int rank[N];
    const float sigma = 1.9f;
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            const int dx = x < S - x ? x : S - x, dy = y < S - y ? y : S - y;
            kernel[y * S + x] = expf(-(float)(dx * dx + dy * dy) / (2.0f * sigma * sigma));
        }
    memset(energy, 0, sizeof(energy));
    memset(on, 0, sizeof(on));
#define NOISE_PUT(i, sign)                                                                         \
    do {                                                                                           \
        const int px_ = (i) % S, py_ = (i) / S;                                                    \
        on[i] = (sign) > 0;                                                                        \
        for (int q_ = 0; q_ < N; ++q_)                                                             \
            energy[q_] += (sign) * kernel[(((q_ / S) - py_ + S) % S) * S + ((q_ % S) - px_ + S) % S]; \
    } while (0)
    /* a fixed start: a tenth of the texels, by a linear congruential generator */
    unsigned lcg = 12345u;
    int ones = 0;
    while (ones < N / 10) {
        lcg = lcg * 1664525u + 1013904223u;
        const int i = (int)((lcg >> 8) % N);
        if (!on[i]) {
            NOISE_PUT(i, 1.0f);
            ++ones;
        }
    }
    /* the tightest cluster moved to the largest void until they are the same texel */
    for (int guard = 0; guard < N; ++guard) {
        int c = -1, v = -1;
        for (int i = 0; i < N; ++i)
            if (on[i] && (c < 0 || energy[i] > energy[c]))
                c = i;
        NOISE_PUT(c, -1.0f);
        for (int i = 0; i < N; ++i)
            if (!on[i] && (v < 0 || energy[i] < energy[v]))
                v = i;
        NOISE_PUT(v, 1.0f);
        if (v == c)
            break;
    }
    memcpy(first, on, sizeof(on));
    float start[N];
    memcpy(start, energy, sizeof(energy));
    /* the ranks below: the tightest cluster taken out, one after the other */
    for (int r = ones - 1; r >= 0; --r) {
        int c = -1;
        for (int i = 0; i < N; ++i)
            if (on[i] && (c < 0 || energy[i] > energy[c]))
                c = i;
        NOISE_PUT(c, -1.0f);
        rank[c] = r;
    }
    /* the ranks above: from the start, the largest void filled, one after the other */
    memcpy(on, first, sizeof(on));
    memcpy(energy, start, sizeof(energy));
    for (int r = ones; r < N; ++r) {
        int v = -1;
        for (int i = 0; i < N; ++i)
            if (!on[i] && (v < 0 || energy[i] < energy[v]))
                v = i;
        NOISE_PUT(v, 1.0f);
        rank[v] = r;
    }
#undef NOISE_PUT
    for (int i = 0; i < N; ++i)
        out[i] = ((float)rank[i] + 0.5f) / (float)N;
}

static const char COPY_VERTEX[] =
    "#version 300 es\n"
    "void main()\n"
    "{\n"
    "    vec2 position = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* levels: the highest code of a fixed-point target of up to 12 bits; 0.0 for a floating-point
 * one, and for more bits than a float keeps apart, which get the values as they are. The level
 * is written 1/256 of a step above its value. A framebuffer that rounds what it is given makes
 * that level of it, and so does one that cuts it off, also the one that makes 10 bits by
 * dropping six of 16, whose steps are a little narrower (a software renderer does that: written
 * 1/64 of a step above their value, the levels from 1015 on came out one too high there).
 * Hades: the limited range is that of the target's depth: 16 to 235 times 2^(n - 8) of 2^n - 1
 * (64 to 940 of 1023 at 10 bits, 16 to 235 of 255 at 8). The range of 10 bits was taken for all,
 * which put the white of an 8-bit target at 234 and its black at 16, the white 1 code low. A
 * 10-bit target, and a floating-point one, get what they always got; a floating-point one whose
 * link has 8 or 12 bits gets the range of those (limited: those bits, else 1). */
static const char COPY_FRAGMENT[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform highp sampler2D picture;\n"
    "uniform int flip_height;\n"
    "uniform float levels;\n"
    "uniform int limited;\n"
    "uniform highp sampler2D noise;\n"
    "uniform int dither;\n"
    "uniform ivec2 shift;\n"
    "uniform vec2 range;\n"  /* the least and the most of a value (dvbridge_gl_copier_headroom()) */
    "out vec4 color;\n"
    DVBRIDGE_GL_COPY_FORM_GLSL
    "#ifdef SHARPEN\n"
    "uniform vec4 sharpen;\n"  /* the strength, and the weights of the luma */
    "uniform ivec4 bounds;\n"  /* the first and the last column and row of the picture */
    "vec3 at(ivec2 p)\n"
    "{\n"
    "    return clamp(texelFetch(picture, clamp(p, bounds.xy, bounds.zw), 0).rgb, range.x, range.y);\n"
    "}\n"
    /* The luma of the pixel taken away from the mean of the 3 x 3 around it (a Gaussian of sigma 1), by the
     * strength; under the level of grain (NOISE) less and less, and never out of what those nine pixels have,
     * so that an edge gets no line beside it that the picture did not have. The colour moves as the luma does,
     * the same amount in the three. */
    "vec3 sharpened(ivec2 p, vec3 c)\n"
    "{\n"
    "    const float NOISE = 1.5 / 255.0;\n"
    "    float y = dot(c, sharpen.yzw), low = y, high = y, mean = y;\n"
    "    for (int j = -1; j <= 1; ++j)\n"
    "        for (int i = -1; i <= 1; ++i) {\n"
    "            int far = i * i + j * j;\n"
    "            if (far == 0)\n"
    "                continue;\n"
    "            float q = dot(at(p + ivec2(i, j)), sharpen.yzw);\n"
    "            low = min(low, q);\n"
    "            high = max(high, q);\n"
    "            mean += q * (far == 1 ? 0.60653066 : 0.36787944);\n"
    "        }\n"
    "    float d = y - mean / 4.8976400;\n"
    "    d *= clamp((abs(d) - 0.5 * NOISE) / (1.5 * NOISE), 0.0, 1.0);\n"
    "    return clamp(c + (clamp(y + sharpen.x * d, low, high) - y), range.x, range.y);\n"
    "}\n"
    "#endif\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_height > 0)\n"
    "        p.y = flip_height - 1 - p.y;\n"
    "    p -= shift;\n"
    "    vec3 c = clamp(texelFetch(picture, p, 0).rgb, range.x, range.y);\n"
    "#ifdef SHARPEN\n"
    "    c = sharpened(p, c);\n"
    "#endif\n"
    "    float threshold = 0.5;\n"
    "    if (levels > 0.0 && dither != 0)\n"
    "        threshold = texelFetch(noise, ivec2(gl_FragCoord.xy) & 63, 0).r;\n"
    "    color = vec4(dvbridge_copy_form(c, levels, limited, threshold), 1.0);\n"
    "}\n";

void dvbridge_gl_copier_code_bits(struct dvbridge_gl_copier *c, int bits)
{
    if (c)
        c->code_bits = bits == 8 || bits == 12 ? bits : 0;
}

void dvbridge_gl_copier_headroom(struct dvbridge_gl_copier *c, bool on)
{
    if (c)
        c->headroom = on;
}

void dvbridge_gl_copier_levels(struct dvbridge_gl_copier *c, float levels)
{
    if (c)
        c->levels = levels > 0.0f ? levels : 0.0f;
}

void dvbridge_gl_copier_sharpen(struct dvbridge_gl_copier *c, float strength, const float luma[3])
{
    if (!c)
        return;
    c->sharpen[0] = luma && strength > 0.0f ? (strength < 1.0f ? strength : 1.0f) : 0.0f;
    for (int i = 0; i < 3 && luma; ++i)
        c->sharpen[1 + i] = luma[i];
}

bool dvbridge_gl_copier_sharpens(const struct dvbridge_gl_copier *c)
{
    return c && c->sharpen[0] > 0.0f && !c->sharp_failed;
}

/* the program of the copy, or the one that sharpens */
static bool make_copy_program(struct copy_program *p, bool sharp)
{
    GLuint vs = compile(GL_VERTEX_SHADER, COPY_VERTEX, NULL, NULL, false);
    GLuint fs = compile(GL_FRAGMENT_SHADER, COPY_FRAGMENT,
                        sharp ? "#version 300 es\n#define SHARPEN\n" : NULL, NULL, false);
    if (!vs || !fs) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        return false;
    }
    p->program = glCreateProgram();
    glAttachShader(p->program, vs);
    glAttachShader(p->program, fs);
    glLinkProgram(p->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked;
    glGetProgramiv(p->program, GL_LINK_STATUS, &linked);
    p->picture = glGetUniformLocation(p->program, "picture");
    p->flip_height = glGetUniformLocation(p->program, "flip_height");
    p->levels = glGetUniformLocation(p->program, "levels");
    p->limited = glGetUniformLocation(p->program, "limited");
    p->noise_unit = glGetUniformLocation(p->program, "noise");
    p->dither = glGetUniformLocation(p->program, "dither");
    p->shift = glGetUniformLocation(p->program, "shift");
    p->sharpen = glGetUniformLocation(p->program, "sharpen");
    p->bounds = glGetUniformLocation(p->program, "bounds");
    p->range = glGetUniformLocation(p->program, "range");
    if (linked && p->picture >= 0 && p->flip_height >= 0 && p->levels >= 0 && p->limited >= 0 &&
        p->noise_unit >= 0 && p->dither >= 0 && p->shift >= 0 && p->range >= 0 &&
        (!sharp || (p->sharpen >= 0 && p->bounds >= 0)))
        return true;
    glDeleteProgram(p->program);
    memset(p, 0, sizeof(*p));
    return false;
}

struct dvbridge_gl_copier *dvbridge_gl_copier_create(void)
{
    struct dvbridge_gl_copier *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    if (!make_copy_program(&c->plain, false) || !make_objects(&c->vao, &c->sampler)) {
        dvbridge_gl_copier_destroy(c);
        return NULL;
    }
    /* Hades: the thresholds of the dither, in a texture of their own (without it the copy rounds, as
     * before) */
    static float thresholds[DVBRIDGE_GL_NOISE * DVBRIDGE_GL_NOISE];
    static bool made;
    if (!made) {
        dvbridge_gl_blue_noise(thresholds);
        made = true;
    }
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    dvbridge_gl_drain_errors();
    glGenTextures(1, &c->noise);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, c->noise);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, DVBRIDGE_GL_NOISE, DVBRIDGE_GL_NOISE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, DVBRIDGE_GL_NOISE, DVBRIDGE_GL_NOISE, GL_RED, GL_FLOAT,
                    thresholds);
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &c->noise);
        c->noise = 0;
    }
    dvbridge_gl_state_restore(&state);
    return c;
}

void dvbridge_gl_copier_destroy(struct dvbridge_gl_copier *c)
{
    if (!c)
        return;
    glDeleteVertexArrays(1, &c->vao);
    glDeleteSamplers(1, &c->sampler);
    glDeleteProgram(c->plain.program);
    glDeleteProgram(c->sharp.program);
    if (c->noise)
        glDeleteTextures(1, &c->noise);
    if (c->reader)
        glDeleteFramebuffers(1, &c->reader);
    free(c);
}

static const GLenum STATE_CAPS[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST,
    GL_DITHER, GL_CULL_FACE, GL_RASTERIZER_DISCARD, GL_SAMPLE_ALPHA_TO_COVERAGE,
    GL_SAMPLE_COVERAGE};
_Static_assert(sizeof(STATE_CAPS) / sizeof(*STATE_CAPS) ==
                   sizeof(((struct dvbridge_gl_state *)0)->enabled),
               "one flag for each capability");

void dvbridge_gl_state_save(struct dvbridge_gl_state *s)
{
    GLboolean mask[4];
    glGetIntegerv(GL_CURRENT_PROGRAM, &s->program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s->vertex_array);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s->array_buffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s->draw_framebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &s->read_framebuffer);
    glGetIntegerv(GL_VIEWPORT, s->viewport);
    glGetIntegerv(GL_SCISSOR_BOX, s->scissor);
    glGetIntegerv(GL_BLEND_SRC_RGB, &s->blend[0]);
    glGetIntegerv(GL_BLEND_DST_RGB, &s->blend[1]);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &s->blend[2]);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &s->blend[3]);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &s->unpack_alignment);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    for (int i = 0; i < 4; ++i)
        s->mask[i] = mask[i];
    glGetIntegerv(GL_ACTIVE_TEXTURE, &s->active_texture);
    for (int unit = 0; unit < DVBRIDGE_GL_STATE_UNITS; ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &s->texture[unit]);
        glGetIntegerv(GL_SAMPLER_BINDING, &s->sampler[unit]);
    }
    glActiveTexture(s->active_texture);
    for (unsigned i = 0; i < sizeof(STATE_CAPS) / sizeof(*STATE_CAPS); ++i)
        s->enabled[i] = glIsEnabled(STATE_CAPS[i]);
}

void dvbridge_gl_state_restore(const struct dvbridge_gl_state *s)
{
    for (unsigned i = 0; i < sizeof(STATE_CAPS) / sizeof(*STATE_CAPS); ++i) {
        if (s->enabled[i])
            glEnable(STATE_CAPS[i]);
        else
            glDisable(STATE_CAPS[i]);
    }
    for (int unit = 0; unit < DVBRIDGE_GL_STATE_UNITS; ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, s->texture[unit]);
        glBindSampler(unit, s->sampler[unit]);
    }
    glActiveTexture(s->active_texture);
    glColorMask(s->mask[0], s->mask[1], s->mask[2], s->mask[3]);
    glBlendFuncSeparate(s->blend[0], s->blend[1], s->blend[2], s->blend[3]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, s->unpack_alignment);
    glScissor(s->scissor[0], s->scissor[1], s->scissor[2], s->scissor[3]);
    glViewport(s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->draw_framebuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s->read_framebuffer);
    glBindVertexArray(s->vertex_array);
    glBindBuffer(GL_ARRAY_BUFFER, s->array_buffer);
    glUseProgram(s->program);
}

bool dvbridge_gl_copy(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer,
                     int width, int height, int x, int y, int w, int h, bool flip, bool limited)
{
    const struct dvbridge_gl_rect picture = {x, y, w, h};
    return dvbridge_gl_copy_area(c, texture, framebuffer, width, height, &picture, &picture, flip,
                                 limited);
}

/* Hades: a rectangle of at least a pixel within a framebuffer of that size */
static bool rect_within(const struct dvbridge_gl_rect *r, int width, int height)
{
    return r && r->width >= 1 && r->height >= 1 && r->x >= 0 && r->y >= 0 &&
           r->x <= width - r->width && r->y <= height - r->height;
}

/* Hades: the value that the copy writes for 0 (COPY_FRAGMENT, with the same levels and range, and
 * the same 1/256 of a step above the level, for a framebuffer that cuts off what it is given) */
static float copy_black(float levels, int limited)
{
    float black = 0.0f;
    if (limited && levels > 0.0f && levels != 1023.0f)
        black = 16.0f * ((levels + 1.0f) / 256.0f) / levels;
    else if (limited > 1)
        black = (float)(16 << (limited - 8)) / (float)((256 << (limited - 8)) - 1);
    else if (limited)
        black = 64.0f / 1023.0f;
    if (levels > 0.0f)
        black = (floorf(black * levels + 0.5f) + 0.00390625f) / levels;
    return black;
}

/* Hades: the levels of the framebuffer bound for drawing, as a copy quantizes to them
 * (dvbridge_gl_copy_levels()), or -1 */
static int bound_levels(unsigned framebuffer)
{
    const GLenum attachment = framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK;
    GLint red = 0, green = 0, blue = 0, samples = 0, type = 0, encoding = 0;
    glGetIntegerv(GL_RED_BITS, &red);
    glGetIntegerv(GL_GREEN_BITS, &green);
    glGetIntegerv(GL_BLUE_BITS, &blue);
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    const bool floating = type == GL_FLOAT;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError() ||
        (!floating && type != GL_UNSIGNED_NORMALIZED) || red != green || red != blue ||
        red < 8 || red > 16 || samples > 1 || encoding != GL_LINEAR)
        return -1;
    return floating || red > 12 ? 0 : (int)((1u << red) - 1);
}

int dvbridge_gl_copy_levels(unsigned framebuffer)
{
    dvbridge_gl_drain_errors();
    GLint bound = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const int levels = bound_levels(framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
    return levels;
}

bool dvbridge_gl_copier_form(const struct dvbridge_gl_copier *c, int held, bool limited,
                             struct dvbridge_gl_copy_form *form)
{
    if (!c || held < 0)
        return false;
    /* Hades: fewer levels than those of the framebuffer, dithered (dvbridge_gl_copier_levels()) */
    const bool fewer = c->levels > 0.0f && !limited && c->levels < (float)held;
    form->levels = fewer ? c->levels : (float)held;
    form->range = !limited ? 0 : held == 0 && c->code_bits ? c->code_bits : 1;
    /* Hades: the dither into 255 levels, or into fewer than there are */
    form->noise = held == 255 || fewer ? c->noise : 0;
    return !dvbridge_gl_copier_sharpens(c);
}

bool dvbridge_gl_copy_area(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer,
                          int width, int height, const struct dvbridge_gl_rect *picture,
                          const struct dvbridge_gl_rect *area, bool flip, bool limited)
{
    return dvbridge_gl_copy_moved(c, texture, framebuffer, width, height, picture, area, 0, 0, flip,
                                  limited);
}

/* Hades: the kind and the bits of the channels of the framebuffer bound at that point */
static bool same_channels(void)
{
    static const GLenum names[] = {GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE,
                                   GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE};
    GLint draw = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        GLint kept = -1, window = -2;
        glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, names[i], &kept);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, draw ? GL_COLOR_ATTACHMENT0 : GL_BACK, names[i],
                                              &window);
        if (kept != window)
            return false;
    }
    return glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* (put: the form that the texture holds the picture in, NULL: the values that the program of the copy writes) */
static bool copy_into(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer,
                      int width, int height, const struct dvbridge_gl_rect *from,
                      const struct dvbridge_gl_rect *area, int dx, int dy, bool flip,
                      bool limited, const struct dvbridge_gl_copy_form *put)
{
    if (!c || !texture || width < 1 || height < 1 || !rect_within(from, width, height) ||
        !rect_within(area, width, height))
        return false;
    /* Hades: where the picture goes, moved (dx, dy) from its place in the texture */
    const struct dvbridge_gl_rect moved = {from->x + dx, from->y + dy, from->width, from->height};
    const struct dvbridge_gl_rect *picture = &moved;
    if (!rect_within(picture, width, height))
        return false;
    /* the part of the picture within the area, and the bands of the area around it (above and
     * below it across the area, then left and right of it) */
    const int x0 = picture->x > area->x ? picture->x : area->x;
    const int y0 = picture->y > area->y ? picture->y : area->y;
    const int x1 = picture->x + picture->width < area->x + area->width
                       ? picture->x + picture->width
                       : area->x + area->width;
    const int y1 = picture->y + picture->height < area->y + area->height
                       ? picture->y + picture->height
                       : area->y + area->height;
    const bool shown = x1 > x0 && y1 > y0;
    struct dvbridge_gl_rect bands[4];
    int count = 0;
    if (!shown)
        bands[count++] = *area;
    else {
        const int right = area->x + area->width, bottom = area->y + area->height;
        if (y0 > area->y)
            bands[count++] = (struct dvbridge_gl_rect){area->x, area->y, area->width, y0 - area->y};
        if (bottom > y1)
            bands[count++] = (struct dvbridge_gl_rect){area->x, y1, area->width, bottom - y1};
        if (x0 > area->x)
            bands[count++] = (struct dvbridge_gl_rect){area->x, y0, x0 - area->x, y1 - y0};
        if (right > x1)
            bands[count++] = (struct dvbridge_gl_rect){x1, y0, right - x1, y1 - y0};
    }
    dvbridge_gl_drain_errors();
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    GLfloat clear[4] = {0};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    for (unsigned i = 0; i < sizeof(STATE_CAPS) / sizeof(*STATE_CAPS); ++i)
        glDisable(STATE_CAPS[i]);
    glActiveTexture(GL_TEXTURE0);
    bool ok = false;
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    /* what the framebuffer holds: fixed-point levels, or floating-point values */
    const int held = bound_levels(framebuffer);
    if (held < 0)
        goto restore;
    glViewport(0, 0, width, height);
    glEnable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    struct dvbridge_gl_copy_form form = {0};
    if (put)
        form = *put;
    else
        (void)dvbridge_gl_copier_form(c, held, limited, &form);
    /* Hades: the bands of the area that the picture does not cover, black */
    if (count) {
        const float black = copy_black(form.levels, form.range);
        glClearColor(black, black, black, 1.0f);
        for (int i = 0; i < count; ++i) {
            glScissor(bands[i].x, flip ? height - bands[i].y - bands[i].height : bands[i].y,
                      bands[i].width, bands[i].height);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    if (shown && put) {
        /* Hades: the pixels as they are */
        const int y = flip ? height - y1 : y0;
        if (!c->reader)
            glGenFramebuffers(1, &c->reader);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, c->reader);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        const bool same = same_channels();
        if (same) {
            glScissor(x0, y, x1 - x0, y1 - y0);
            glBlitFramebuffer(x0, y, x1, y + y1 - y0, x0, y, x1, y + y1 - y0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        if (!same)
            goto restore;
    } else if (shown) {
        glScissor(x0, flip ? height - y1 : y0, x1 - x0, y1 - y0);
        /* Hades: sharpened, by a program made with the first picture that asks for it; a GPU that does not
         * make it copies the pictures as they are */
        if (dvbridge_gl_copier_sharpens(c) && !c->sharp.program && !make_copy_program(&c->sharp, true)) {
            c->sharp_failed = true;
            fprintf(stderr, "Sharpness: the shader could not be made on this GPU; the pictures are not sharpened\n");
        }
        const bool sharp = dvbridge_gl_copier_sharpens(c);
        const struct copy_program *program = sharp ? &c->sharp : &c->plain;
        glUseProgram(program->program);
        if (sharp) {
            glUniform4fv(program->sharpen, 1, c->sharpen);
            glUniform4i(program->bounds, from->x, from->y, from->x + from->width - 1,
                        from->y + from->height - 1);
        }
        glBindVertexArray(c->vao);
        glBindSampler(0, c->sampler);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform1i(program->picture, 0);
        glUniform1i(program->flip_height, flip ? height : 0);
        glUniform1f(program->levels, form.levels);
        glUniform1i(program->limited, form.range);
        /* Hades: above white and below black, where the range has a place for them */
        const bool beyond = c->headroom && form.range;
        glUniform2f(program->range, beyond ? DVBRIDGE_HEADROOM_LOW : 0.0f, beyond ? DVBRIDGE_HEADROOM_HIGH : 1.0f);
        /* Hades: the texel of each pixel, from where the picture was moved (from the top left: down
         * is up in a flipped framebuffer, as the picture's rows are read there) */
        glUniform2i(program->shift, dx, dy);
        /* Hades: the dither into 255 levels, with the thresholds on unit 1 (read with texelFetch) */
        glUniform1i(program->dither, form.noise != 0);
        glUniform1i(program->noise_unit, 1);
        glActiveTexture(GL_TEXTURE1);
        glBindSampler(1, 0);
        glBindTexture(GL_TEXTURE_2D, form.noise);
        glActiveTexture(GL_TEXTURE0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    ok = glGetError() == GL_NO_ERROR;
restore:
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    dvbridge_gl_state_restore(&state);
    return ok && glGetError() == GL_NO_ERROR;
}

bool dvbridge_gl_copy_moved(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer,
                           int width, int height, const struct dvbridge_gl_rect *from,
                           const struct dvbridge_gl_rect *area, int dx, int dy, bool flip,
                           bool limited)
{
    return copy_into(c, texture, framebuffer, width, height, from, area, dx, dy, flip, limited, NULL);
}

bool dvbridge_gl_copier_put(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer, int width,
                            int height, const struct dvbridge_gl_rect *picture, const struct dvbridge_gl_rect *area,
                            bool flip, const struct dvbridge_gl_copy_form *form)
{
    return form && copy_into(c, texture, framebuffer, width, height, picture, area, 0, 0, flip, false, form);
}

static bool pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer, int width,
                 int height, const uint32_t packets[512], unsigned count, bool flip,
                 const struct pack_program *program, unsigned gui, float peak, float gamma,
                 unsigned lift, const unsigned *bright);

bool dvbridge_gl_pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer,
                     int width, int height, const uint32_t packets[512], unsigned count, bool flip)
{
    /* (16 packets of 32 words: dvbridge_packets()) */
    if (!raster_of(p, width, height) || !texture || !packets || !count || count > 16)
        return false;
    return pack(p, texture, framebuffer, width, height, packets, count, flip, &p->main, 0, 0.0f,
                0.0f, p->lift, p->bright);
}

void dvbridge_gl_packer_black_lift(struct dvbridge_gl_packer *p, unsigned lift)
{
    if (p)
        p->lift = lift < DVBRIDGE_BLACK_LIFT_MAX ? lift : DVBRIDGE_BLACK_LIFT_MAX;
}

void dvbridge_gl_packer_brighter(struct dvbridge_gl_packer *p, const unsigned codes[3])
{
    if (!p)
        return;
    for (int i = 0; i < 3; ++i)
        p->bright[i] = codes && codes[2] > codes[1] ? codes[i] : 0u;
}

bool dvbridge_gl_pack_no_metadata(struct dvbridge_gl_packer *p, unsigned texture,
                                  unsigned framebuffer, int width, int height, bool flip)
{
    static const uint32_t none[512];
    if (!raster_of(p, width, height) || !texture)
        return false;
    return pack(p, texture, framebuffer, width, height, none, 0, flip, &p->main, 0, 0.0f, 0.0f, 0u, NULL);
}

bool dvbridge_gl_pack_gui_curve(float peak, float gamma)
{
    /* (the GUI white within PQ, and a tone curve that Kodi's composite takes:
     * CGuiCompositeShaderGLES::ValidGamma()) */
    return isfinite(peak) && peak > 0.0f && peak <= 1.0f &&
           (gamma == 0.0f || (gamma >= 1.0f && gamma <= 3.0f));
}

/* Hades: (a GPU that cannot pack so once is not asked again: the GUI is composited over the picture
 * first, as before, from the next frame on) */
static bool gui_packed(struct dvbridge_gl_packer *p, bool ok)
{
    if (!ok) {
        p->gui_failed = true;
        fprintf(stderr, "DV transport: the packing that composites the GUI failed; the GUI is "
                        "composited over the picture from the next frame on\n");
    }
    return ok;
}

bool dvbridge_gl_pack_no_metadata_gui(struct dvbridge_gl_packer *p, unsigned texture, unsigned gui,
                                      float peak, float gamma, unsigned framebuffer, int width,
                                      int height, bool flip)
{
    static const uint32_t none[512];
    if (!dvbridge_gl_packer_gui(p) || !texture || !gui || !raster_of(p, width, height) ||
        !dvbridge_gl_pack_gui_curve(peak, gamma))
        return false;
    return gui_packed(p, pack(p, texture, framebuffer, width, height, none, 0, flip, &p->gui, gui,
                              peak, gamma, 0u, NULL));
}

bool dvbridge_gl_pack_gui(struct dvbridge_gl_packer *p, unsigned texture, unsigned gui, float peak,
                          float gamma, unsigned framebuffer, int width, int height,
                          const uint32_t packets[512], unsigned count, bool flip)
{
    /* (16 packets of 32 words, as dvbridge_gl_pack(); the black lifted and more brightness as it
     * takes them, after the composite, as it takes them from a picture with the GUI composited into
     * it) */
    if (!dvbridge_gl_packer_gui(p) || !texture || !gui || !packets || !count || count > 16 ||
        !raster_of(p, width, height) || !dvbridge_gl_pack_gui_curve(peak, gamma))
        return false;
    return gui_packed(p, pack(p, texture, framebuffer, width, height, packets, count, flip, &p->gui,
                              gui, peak, gamma, p->lift, p->bright));
}

/* Hades: program: the main one, or the one that composites Kodi's GUI from its texture gui (unit
 * 1, with the texture's own filter, as Kodi's composite samples it: no sampler object), its white
 * peak and its tone curve gamma; lift: the black lifted (dvbridge_gl_packer_black_lift(), 0: not); bright: the
 * curve of more brightness (dvbridge_gl_packer_brighter(), NULL: none) */
static bool pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer, int width,
                 int height, const uint32_t packets[512], unsigned count, bool flip,
                 const struct pack_program *program, unsigned gui, float peak, float gamma,
                 unsigned lift, const unsigned *bright)
{
    /* Errors left by earlier, unrelated GL work are not ours: clear them (bounded), so that the
     * checks below see only what the pack raised. */
    dvbridge_gl_drain_errors();
    /* Hades: the state that the pack changes, kept and put back as the copier and the source
     * transport keep it (dvbridge_gl_state_save()). It kept its own part of it, the same part:
     * program, vertex array, framebuffers, viewport, colour mask, the texture and sampler of unit
     * 0, the active unit and the capabilities. */
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    for (unsigned i = 0; i < sizeof(STATE_CAPS) / sizeof(*STATE_CAPS); ++i)
        glDisable(STATE_CAPS[i]);
    glActiveTexture(GL_TEXTURE0);
    bool ok = false;
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLint red, green, blue, samples, encoding;
    glGetIntegerv(GL_RED_BITS, &red);
    glGetIntegerv(GL_GREEN_BITS, &green);
    glGetIntegerv(GL_BLUE_BITS, &blue);
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
        framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        red != 8 || green != 8 || blue != 8 || samples > 1 || encoding != GL_LINEAR)
        goto restore;
    glViewport(0, 0, width, height);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(program->program);
    glBindVertexArray(p->vao);
    // libplacebo-owned textures use sampler objects and need not have usable
    // default texture filtering (e.g. mipmaps may be absent). Own our exact
    // non-mipmapped sampler without mutating the borrowed texture's state.
    glBindSampler(0, p->sampler);
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(program->input, 0);
    glUniform4uiv(program->words, 128, packets);
    glUniform1ui(program->count, count);
    glUniform1ui(program->flip, flip);
    glUniform1ui(program->lift, lift);
    glUniform3ui(program->bright, bright ? bright[0] : 0u, bright ? bright[1] : 0u, bright ? bright[2] : 0u);
    if (program->gui >= 0) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, gui);
        glBindSampler(1, 0);
        glUniform1i(program->gui, 1);
        glUniform1f(program->peak, peak);
        glUniform1f(program->gamma, gamma);
        glActiveTexture(GL_TEXTURE0);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ok = glGetError() == GL_NO_ERROR;
restore:
    dvbridge_gl_state_restore(&state);
    return ok && glGetError() == GL_NO_ERROR;
}

/* Hades: the fragment shader of dvbridge_gl_eos_draw(): a frame of black that carries the metadata
 * packets (ETSI GS CCM 001 V1.1.1, clause 6.4), as every form of the transport packs them */
static const char EOS_FRAGMENT[] =
    "#version 300 es\n"
    /* (Hades: the raster of 1920x1080, as in pack_gles300.frag) */
    "#ifdef DVBRIDGE_RASTER_1080\n"
    "#define RASTER_COLUMNS 1920\n"
    "#define RASTER_W 1920u\n"
    "#define RASTER_LAST_ROW 1079\n"
    "#else\n"
    "#define RASTER_COLUMNS 3840\n"
    "#define RASTER_W 3840u\n"
    "#define RASTER_LAST_ROW 2159\n"
    "#endif\n"
    /* EOS: a frame of black that carries HDR DM metadata transmission packets */
    /* (ETSI GS CCM 001 V1.1.1, clause 6.4), sent as 12-bit YCbCr 4:2:2 through an */
    /* RGB888 framebuffer. The functions and the end of main() are the same text as */
    /* CCM_HELPERS and CCM_END of dvbridge_source.c (Hades: but for the black lifted, */
    /* ccm_lift(), and more brightness, ccm_bright(): the black of the end of a video is black). */
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform uvec4 metadata_words[128];\n" /* packet P is words P*32 .. P*32+31; word w is metadata_words[w / 4][w % 4] */
    "uniform uint packet_count;\n" /* how many packets (1 .. 16) */
    "uniform uint flip_y;\n" /* non-zero: framebuffer row r is raster row 2159 - r */
    "uniform uvec3 black;\n" /* codes of black: x luma, y Cb, z Cr */
    "out vec4 color;\n"
    /* (CCM_HELPERS) */
    /* Parity of v: 1 when an odd number of its bits are set (the XOR of all bits). */
    "highp uint ccm_parity(highp uint v)\n"
    "{\n"
    "    v ^= v >> 16u;\n"
    "    v ^= v >> 8u;\n"
    "    v ^= v >> 4u;\n"
    "    v ^= v >> 2u;\n"
    "    v ^= v >> 1u;\n"
    "    return v & 1u;\n"
    "}\n"
    /* Bit b (0 .. 1023) of packet number packet (0-based), in transmission order. */
    /* Clause 6.4.1: the first byte goes first and each byte goes most significant */
    /* bit first, so bit b is bit[m] of byte[n] with b = n*8 + (7 - m). */
    "highp uint ccm_packet_bit(highp uint packet, highp uint b)\n"
    "{\n"
    "    highp uint n = b / 8u;\n" /* byte of the packet, 0 .. 127 */
    "    highp uint m = 7u - (b % 8u);\n" /* bit of that byte, 7 = most significant */
    /* Packet P is words P*32 .. P*32+31; byte n is in word n/4, and the first */
    /* byte of a word is in its bits 31..24, the next in 23..16, and so on. */
    "    highp uint w = packet * 32u + n / 4u;\n"
    "    highp uint word = metadata_words[int(w / 4u)][int(w % 4u)];\n"
    "    highp uint byte_shift = 24u - 8u * (n % 4u);\n"
    "    return (word >> (byte_shift + m)) & 1u;\n"
    "}\n"
    /* The chroma code c of pixel i (raster order, i = 3840*row + column) with the */
    /* metadata bit that clause 6.4 places on that pixel; y is the luma code of the */
    /* same pixel. A pixel that carries no metadata gets c back unchanged. */
    "highp uint ccm_embed_metadata(highp uint i, highp uint y, highp uint c)\n"
    "{\n"
    /* metadata_words holds at most 16 packets of 32 words. */
    "    highp uint count = min(packet_count, 16u);\n"
    /* Clauses 6.4.3 and 6.4.4: packet P takes the 3072 pixels starting at */
    /* P*3072, three consecutive copies of its 1024 bits. Pixels after the */
    /* last packet carry nothing. */
    "    if (i >= count * 3072u)\n"
    "        return c;\n"
    "    highp uint packet = i / 3072u;\n"
    /* Position inside the copy: copies 1, 2 and 3 start at pixels 0, 1024 and */
    /* 2048 of the packet's run and carry the same bits (clause 6.4.3). */
    "    highp uint b = (i % 3072u) % 1024u;\n"
    "    highp uint md_bit = ccm_packet_bit(packet, b);\n"
    /* Clause 6.4.2: the bit is scrambled with the parity of bits 11..1 of this */
    /* chroma sample combined (XOR) with the parity of bits 11..0 of the luma */
    /* sample that follows it in the 4:2:2 stream (table 14: Cb0 Y0 Cr0 Y1 ...), */
    /* which is the luma of the same pixel. */
    "    highp uint scrambled = md_bit ^ ccm_parity((c >> 1u) & 0x7FFu) ^ ccm_parity(y & 0xFFFu);\n"
    /* Clause 6.4.1: the result is the least significant bit of the chroma code. */
    "    return (c & ~1u) | scrambled;\n"
    "}\n"
    /* The framebuffer value of a pixel with 12-bit codes y (luma) and c (chroma): */
    /* HDMI "YCbCr 4:2:2, 12 bits" in RGB888, TMDS channels 0, 1, 2 being the blue, */
    /* green and red components. */
    "highp vec4 ccm_rgb888(highp uint y, highp uint c)\n"
    "{\n"
    "    highp uint r = (c >> 4u) & 0xFFu;\n" /* channel 2: chroma bits 11..4 */
    "    highp uint g = (y >> 4u) & 0xFFu;\n" /* channel 1: luma bits 11..4 */
    "    highp uint b = ((c & 0xFu) << 4u) | (y & 0xFu);\n" /* channel 0: chroma bits 3..0, luma bits 3..0 */
    /* Normalized RGBA8: each 8-bit value v is written as v / 255.0; alpha 255. */
    "    return vec4(float(r) / 255.0, float(g) / 255.0, float(b) / 255.0, 255.0 / 255.0);\n"
    "}\n"
    /* main() */
    "void main()\n"
    "{\n"
    /* The fragment's pixel: (column, framebuffer row). */
    "    ivec2 fb = ivec2(gl_FragCoord.xy);\n"
    /* Raster position, row 0 at the top: with flip_y the framebuffer's rows */
    /* are the raster's upside down (framebuffer row r is raster row 2159 - r). */
    "    ivec2 p = ivec2(fb.x, (flip_y != 0u) ? (RASTER_LAST_ROW - fb.y) : fb.y);\n"
    /* Black: luma black.x; chroma Cb (black.y) on even columns, Cr (black.z) */
    /* on odd ones (clause 6.4.1: Cb for even pixels, Cr for odd pixels). */
    "    uint y = black.x;\n"
    "    uint c = ((p.x & 1) == 0) ? black.y : black.z;\n"
    /* (CCM_END) */
    /* END: the metadata of ETSI GS CCM 001 V1.1.1 clause 6.4, then the pixel bytes. */
    /* Clause 6.4.1: raster-order index of the pixel, i = W*row + column with */
    /* W = 3840 (row 0 at the top). Only a pixel inside the picture's columns */
    /* and rows is indexed; every pixel of a 3840x2160 target is. */
    "    if (p.x >= 0 && p.x < RASTER_COLUMNS && p.y >= 0) {\n"
    "        highp uint ccm_row = uint(p.y);\n"
    "        highp uint ccm_i = ccm_row * RASTER_W + uint(p.x);\n"
    "        c = ccm_embed_metadata(ccm_i, y, c);\n"
    "    }\n"
    "    color = ccm_rgb888(y, c);\n"
    "}\n";

struct dvbridge_gl_eos {
    GLuint program, vao;
    GLint words, count, flip, black;
    int width, height; /* Hades: the raster that it draws */
};

/* Hades: small: of 1920x1080 */
static struct dvbridge_gl_eos *create_eos(bool small)
{
    GLuint vs = compile(GL_VERTEX_SHADER, COPY_VERTEX, NULL, NULL, false);
    GLuint fs = compile(GL_FRAGMENT_SHADER, EOS_FRAGMENT, NULL, small ? RASTER_1080 : NULL, false);
    struct dvbridge_gl_eos *e = vs && fs ? calloc(1, sizeof(*e)) : NULL;
    if (!e) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        return NULL;
    }
    e->width = small ? 1920 : 3840;
    e->height = small ? 1080 : 2160;
    e->program = glCreateProgram();
    glAttachShader(e->program, vs);
    glAttachShader(e->program, fs);
    glLinkProgram(e->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked;
    glGetProgramiv(e->program, GL_LINK_STATUS, &linked);
    e->words = glGetUniformLocation(e->program, "metadata_words");
    e->count = glGetUniformLocation(e->program, "packet_count");
    e->flip = glGetUniformLocation(e->program, "flip_y");
    e->black = glGetUniformLocation(e->program, "black");
    glGenVertexArrays(1, &e->vao);
    if (!linked || e->words < 0 || e->count < 0 || e->flip < 0 || e->black < 0 || !e->vao) {
        dvbridge_gl_eos_destroy(e);
        return NULL;
    }
    return e;
}

struct dvbridge_gl_eos *dvbridge_gl_eos_create(void)
{
    return create_eos(false);
}

struct dvbridge_gl_eos *dvbridge_gl_eos_create_1080(void)
{
    return create_eos(true);
}

void dvbridge_gl_eos_destroy(struct dvbridge_gl_eos *e)
{
    if (!e)
        return;
    glDeleteVertexArrays(1, &e->vao);
    glDeleteProgram(e->program);
    free(e);
}

bool dvbridge_gl_eos_draw(struct dvbridge_gl_eos *e, unsigned framebuffer, int width, int height,
                          const uint32_t packets[512], unsigned count, const unsigned black[3],
                          bool flip)
{
    if (!e || !packets || !black || !count || count > 16 || width != e->width || height != e->height)
        return false;
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    for (unsigned i = 0; i < sizeof(STATE_CAPS) / sizeof(*STATE_CAPS); ++i)
        glDisable(STATE_CAPS[i]);
    bool ok = false;
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLint red, green, blue, samples, encoding;
    glGetIntegerv(GL_RED_BITS, &red);
    glGetIntegerv(GL_GREEN_BITS, &green);
    glGetIntegerv(GL_BLUE_BITS, &blue);
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
        framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK,
        GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        red != 8 || green != 8 || blue != 8 || samples > 1 || encoding != GL_LINEAR)
        goto restore;
    glViewport(0, 0, width, height);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(e->program);
    glBindVertexArray(e->vao);
    glUniform4uiv(e->words, 128, packets);
    glUniform1ui(e->count, count);
    glUniform1ui(e->flip, flip);
    glUniform3ui(e->black, black[0], black[1], black[2]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ok = glGetError() == GL_NO_ERROR;
restore:
    dvbridge_gl_state_restore(&state);
    return ok && glGetError() == GL_NO_ERROR;
}
