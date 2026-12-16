/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_dvplus_gl.h. */
#include "dvbridge_dvplus_gl.h"

#include "dvbridge_gl_pack.h"

#include <GLES3/gl3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 4

static const char VERTEX[] = "#version 300 es\n"
                             "void main() {\n"
                             "  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
                             "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                             "}\n";

/* fragment (i, j): the sample of grid column i of grid row j, the pixel at the middle of its cell (integer arithmetic:
 * the same pixel as (i + 1/2) w / columns, floored), of its R'G'B' within [0, 1]: maxRGB as a 16-bit code in two
 * bytes, and its luminance (BT.2020, of the linear R, G and B: SMPTE ST 2084 each way) as a 16-bit code of PQ in two
 * more */
static const char FRAGMENT[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "precision highp sampler2D;\n"
    "uniform sampler2D picture;\n"
    "uniform ivec4 place; /* x, y, w, h */\n"
    "uniform ivec2 grid;  /* columns, rows */\n"
    "out vec4 o;\n"
    "const float M1 = 2610.0 / 16384.0, M2 = 2523.0 / 4096.0 * 128.0, C1 = 3424.0 / 4096.0,\n"
    "            C2 = 2413.0 / 4096.0 * 32.0, C3 = 2392.0 / 4096.0 * 32.0;\n"
    "vec3 linear_of(vec3 e) {\n"
    "  vec3 p = pow(e, vec3(1.0 / M2));\n"
    "  return pow(max(p - C1, 0.0) / (C2 - C3 * p), vec3(1.0 / M1));\n"
    "}\n"
    "float pq_of(float y) {\n"
    "  float p = pow(clamp(y, 0.0, 1.0), M1);\n"
    "  return pow((C1 + C2 * p) / (1.0 + C3 * p), M2);\n"
    "}\n"
    "vec2 bytes_of(float v) {\n"
    "  float code = floor(clamp(v, 0.0, 1.0) * 65535.0 + 0.5);\n"
    "  float hi = floor(code / 256.0);\n"
    "  return vec2(hi, code - hi * 256.0) / 255.0;\n"
    "}\n"
    "void main() {\n"
    "  int i = int(gl_FragCoord.x), j = int(gl_FragCoord.y);\n"
    "  ivec2 at = ivec2(place.x + (2 * i + 1) * place.z / (2 * grid.x), place.y + (2 * j + 1) * place.w / (2 * grid.y));\n"
    "  vec3 c = clamp(texelFetch(picture, at, 0).rgb, 0.0, 1.0);\n"
    "  float y = dot(linear_of(c), vec3(0.2627, 0.6780, 0.0593));\n"
    "  o = vec4(bytes_of(max(c.r, max(c.g, c.b))), bytes_of(pq_of(y)));\n"
    "}\n";

struct slot {
    bool busy;
    GLuint texture, framebuffer, buffer;
    GLsync fence;
    int columns, rows;
    double pts;
    unsigned order;
};

struct dvbridge_dvplus_gl {
    GLuint program, vertex_array, sampler;
    GLint picture, place, grid;
    struct slot slots[SLOTS];
    unsigned next_order;
    uint16_t *codes;
    size_t codes_size;
};

static GLuint compile(GLenum type, const char *source)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "dvbridge_dvplus_gl: shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

void dvbridge_dvplus_gl_grid(int w, int h, int *columns, int *rows)
{
    int c = w < DVBRIDGE_DVPLUS_GL_COLUMNS ? w : DVBRIDGE_DVPLUS_GL_COLUMNS;
    c &= ~1;
    if (c < 2)
        c = 2;
    int r = (int)(((long long)c * h * 2 + w) / (2LL * w)); /* round(c h / w) */
    if (r < 1)
        r = 1;
    if (r > h)
        r = h;
    *columns = c;
    *rows = r;
}

static void slot_free(struct slot *s)
{
    if (s->fence)
        glDeleteSync(s->fence);
    glDeleteFramebuffers(1, &s->framebuffer);
    glDeleteTextures(1, &s->texture);
    glDeleteBuffers(1, &s->buffer);
    memset(s, 0, sizeof(*s));
}

struct dvbridge_dvplus_gl *dvbridge_dvplus_gl_create(void)
{
    struct dvbridge_dvplus_gl *g = calloc(1, sizeof(*g));
    if (!g)
        return NULL;
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    GLuint v = compile(GL_VERTEX_SHADER, VERTEX), f = compile(GL_FRAGMENT_SHADER, FRAGMENT);
    if (v && f) {
        g->program = glCreateProgram();
        glAttachShader(g->program, v);
        glAttachShader(g->program, f);
        glLinkProgram(g->program);
        GLint ok = 0;
        glGetProgramiv(g->program, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(g->program);
            g->program = 0;
        }
    }
    glDeleteShader(v);
    glDeleteShader(f);
    if (g->program) {
        g->picture = glGetUniformLocation(g->program, "picture");
        g->place = glGetUniformLocation(g->program, "place");
        g->grid = glGetUniformLocation(g->program, "grid");
    }
    glGenVertexArrays(1, &g->vertex_array);
    /* (texelFetch reads the base level; a sampler of its own makes the texture complete whatever its filters) */
    glGenSamplers(1, &g->sampler);
    if (g->sampler) {
        glSamplerParameteri(g->sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glSamplerParameteri(g->sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    const bool ok = g->program && g->vertex_array && g->sampler && glGetError() == GL_NO_ERROR;
    dvbridge_gl_state_restore(&state);
    if (!ok) {
        dvbridge_dvplus_gl_destroy(g);
        return NULL;
    }
    return g;
}

void dvbridge_dvplus_gl_destroy(struct dvbridge_dvplus_gl *g)
{
    if (!g)
        return;
    for (int i = 0; i < SLOTS; ++i)
        slot_free(&g->slots[i]);
    glDeleteProgram(g->program);
    glDeleteVertexArrays(1, &g->vertex_array);
    glDeleteSamplers(1, &g->sampler);
    free(g->codes);
    free(g);
}

void dvbridge_dvplus_gl_reset(struct dvbridge_dvplus_gl *g)
{
    if (!g)
        return;
    for (int i = 0; i < SLOTS; ++i)
        if (g->slots[i].busy) {
            glDeleteSync(g->slots[i].fence);
            g->slots[i].fence = 0;
            g->slots[i].busy = false;
        }
}

static bool slot_make(struct slot *s, int columns, int rows)
{
    if (s->texture && s->columns == columns && s->rows == rows)
        return true;
    slot_free(s);
    glGenTextures(1, &s->texture);
    glGenFramebuffers(1, &s->framebuffer);
    glGenBuffers(1, &s->buffer);
    glBindTexture(GL_TEXTURE_2D, s->texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, columns, rows);
    glBindFramebuffer(GL_FRAMEBUFFER, s->framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        slot_free(s);
        return false;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffer);
    glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)columns * rows * 4, NULL, GL_STREAM_READ);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    s->columns = columns;
    s->rows = rows;
    return glGetError() == GL_NO_ERROR;
}

bool dvbridge_dvplus_gl_submit(struct dvbridge_dvplus_gl *g, unsigned texture, int width, int height, int x, int y,
                               int w, int h, double pts)
{
    if (!g || !texture || w < 2 || h < 1 || x < 0 || y < 0 || x + w > width || y + h > height || width > 16384 ||
        height > 16384)
        return false;
    struct slot *s = NULL;
    for (int i = 0; i < SLOTS && !s; ++i)
        if (!g->slots[i].busy)
            s = &g->slots[i];
    if (!s)
        return false;
    int columns, rows;
    dvbridge_dvplus_gl_grid(w, h, &columns, &rows);
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    GLint pack = 0, pack_alignment = 4;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
    dvbridge_gl_drain_errors();
    bool ok = slot_make(s, columns, rows);
    if (ok) {
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);
        glDisable(GL_RASTERIZER_DISCARD);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBindVertexArray(g->vertex_array);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glBindSampler(0, g->sampler);
        glUseProgram(g->program);
        glUniform1i(g->picture, 0);
        glUniform4i(g->place, x, y, w, h);
        glUniform2i(g->grid, columns, rows);
        glBindFramebuffer(GL_FRAMEBUFFER, s->framebuffer);
        glViewport(0, 0, columns, rows);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffer);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, columns, rows, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        s->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
        ok = s->fence && glGetError() == GL_NO_ERROR;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment);
    dvbridge_gl_state_restore(&state);
    if (!ok) {
        if (s->fence)
            glDeleteSync(s->fence);
        s->fence = 0;
        return false;
    }
    s->busy = true;
    s->pts = pts;
    s->order = g->next_order++;
    return true;
}

bool dvbridge_dvplus_gl_wait(struct dvbridge_dvplus_gl *g, double pts, uint64_t timeout)
{
    if (!g)
        return false;
    for (int i = 0; i < SLOTS; ++i) {
        struct slot *s = &g->slots[i];
        if (!s->busy || s->pts != pts || !s->fence)
            continue;
        const GLenum wait = glClientWaitSync(s->fence, GL_SYNC_FLUSH_COMMANDS_BIT, (GLuint64)timeout);
        return wait == GL_ALREADY_SIGNALED || wait == GL_CONDITION_SATISFIED;
    }
    return false;
}

unsigned dvbridge_dvplus_gl_collect(struct dvbridge_dvplus_gl *g,
                                    void (*done)(double pts, const uint16_t *codes, const uint16_t *luminance,
                                                 size_t count, void *context),
                                    void *context)
{
    if (!g)
        return 0;
    for (;;) {
        struct slot *s = NULL;
        for (int i = 0; i < SLOTS; ++i)
            if (g->slots[i].busy && (!s || (int)(g->slots[i].order - s->order) < 0))
                s = &g->slots[i];
        if (!s)
            return 0;
        const GLenum wait = glClientWaitSync(s->fence, 0, 0);
        if (wait != GL_ALREADY_SIGNALED && wait != GL_CONDITION_SATISFIED) {
            if (wait == GL_WAIT_FAILED) {
                glDeleteSync(s->fence);
                s->fence = 0;
                s->busy = false;
                continue;
            }
            unsigned in_flight = 0;
            for (int i = 0; i < SLOTS; ++i)
                in_flight += g->slots[i].busy;
            return in_flight;
        }
        glDeleteSync(s->fence);
        s->fence = 0;
        s->busy = false;
        const size_t count = (size_t)s->columns * s->rows;
        if (g->codes_size < count) {
            free(g->codes);
            /* (maxRGB, then the luminance) */
            g->codes = malloc(2 * count * sizeof(*g->codes));
            g->codes_size = g->codes ? count : 0;
        }
        GLint pack = 0;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffer);
        const uint8_t *bytes = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)count * 4, GL_MAP_READ_BIT);
        bool have = false;
        if (bytes && g->codes) {
            for (size_t i = 0; i < count; ++i) {
                g->codes[i] = (uint16_t)(bytes[4 * i] << 8 | bytes[4 * i + 1]);
                g->codes[count + i] = (uint16_t)(bytes[4 * i + 2] << 8 | bytes[4 * i + 3]);
            }
            have = true;
        }
        if (bytes)
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
        if (have)
            done(s->pts, g->codes, g->codes + count, count, context);
    }
}
