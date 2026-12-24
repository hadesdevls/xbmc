/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_measure.h. */
#include "dvbridge_measure.h"

#include "dvbridge_gl_pack.h"

#include <GLES3/gl3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 8

static const char VERTEX[] = "#version 300 es\n"
                             "void main() {\n"
                             "  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
                             "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
                             "}\n";

/* The block (2x2 pixels) of block column c and block row r: the means of its R'G'B' (BT.2020, from 10-bit limited
 * range YCbCr, each pixel's components clamped to [0, 1] before the mean, as l1stats.py and framestats.c), max and
 * min of them. P010: the 10 bits are the top of 16. The chroma sample of a 4:2:0 block is the block's own. */
/* Hades: an HLG picture sent as Dolby Vision (dvbridge_measure_submit_ex()) is measured as the
   picture that goes
 * out: the HLG signal of a pixel taken to ST 2084 as libplacebo does it for a display of 1000 cd/m2
 * whose black
 * is below PL_COLOR_HDR_BLACK (pl_shader_linearize() for HLG: the inverse OETF of BT.2100 / ARIB
 * STD-B67 and
 * the OOTF, the system gamma 1.2 at that peak; pl_shader_delinearize() for PQ). A signal that is
 * not HLG is
 * used as it is. */
#define HLG_TO_PQ                                                                                              \
    "float hlg_e(float s) {\n"                                                                                \
    "  return s > 0.5 ? (exp((s - 0.55991073) / 0.17883277) + 0.28466892) / 12.0 : s * s / 3.0;\n"            \
    "}\n"                                                                                                     \
    "vec3 pq_of(vec3 nits) {\n"                                                                               \
    "  vec3 y = pow(nits / 10000.0, vec3(0.1593017578125));\n"                                                \
    "  return pow((vec3(0.8359375) + 18.8515625 * y) / (vec3(1.0) + 18.6875 * y), vec3(78.84375));\n"         \
    "}\n"                                                                                                     \
    "vec3 hlg_to_pq(vec3 s) {\n"                                                                              \
    "  vec3 e = vec3(hlg_e(s.r), hlg_e(s.g), hlg_e(s.b));\n"                                                  \
    "  float ys = dot(vec3(0.2627, 0.6780, 0.0593), e);\n"                                                    \
    "  return pq_of(1000.0 * pow(max(ys, 0.0), 0.2) * e);\n"                                                  \
    "}\n"

#define BLOCK                                                                                                  \
    HLG_TO_PQ                                                                                                  \
    "float code(float v) { return floor(v * 65535.0 / 64.0 + 0.5); }\n"                                      \
    "vec3 rgb(float y, vec2 c) {\n"                                                                           \
    "  float yn = (y - 64.0) / 876.0;\n"                                                                      \
    "  vec2 p = (c - 512.0) / 896.0;\n"                                                                       \
    "  vec3 s = clamp(vec3(yn + 1.4746 * p.y, yn - (0.0593 * 1.8814 / 0.6780) * p.x - (0.2627 * 1.4746 / 0.6780) " \
    "* p.y, yn + 1.8814 * p.x), 0.0, 1.0);\n"                                                                 \
    "  return hlg != 0 ? hlg_to_pq(s) : s;\n"                                                                 \
    "}\n"                                                                                                     \
    "vec2 block(int c, int r) {\n"                                                                            \
    "  vec2 ch = texelFetch(chroma, ivec2(c, r), 0).rg;\n"                                                    \
    "  ch = vec2(code(ch.x), code(ch.y));\n"                                                                  \
    "  vec3 m = rgb(code(texelFetch(luma, ivec2(2 * c, 2 * r), 0).r), ch)\n"                                  \
    "         + rgb(code(texelFetch(luma, ivec2(2 * c + 1, 2 * r), 0).r), ch)\n"                              \
    "         + rgb(code(texelFetch(luma, ivec2(2 * c, 2 * r + 1), 0).r), ch)\n"                              \
    "         + rgb(code(texelFetch(luma, ivec2(2 * c + 1, 2 * r + 1), 0).r), ch);\n"                         \
    "  m *= 0.25;\n"                                                                                          \
    "  return vec2(max(m.r, max(m.g, m.b)), min(m.r, min(m.g, m.b)));\n"                                      \
    "}\n"

#define HEAD                                                                                                   \
    "#version 300 es\n"                                                                                       \
    "precision highp float;\n"                                                                                \
    "precision highp int;\n"                                                                                  \
    "precision highp sampler2D;\n"                                                                            \
    "uniform sampler2D luma;\n"                                                                               \
    "uniform sampler2D chroma;\n"                                                                             \
    "uniform ivec4 geo; /* blocks_w, blocks_h, the window's first and end block columns */\n"                 \
    "uniform int hlg; /* the picture is HLG, measured as ST 2084 (HLG sent as Dolby Vision) */\n"             \
    "out vec4 o;\n"

/* rows: fragment (band b, block row r) */
static const char ROWS[] = HEAD BLOCK
    "void main() {\n"
    "  int b = int(gl_FragCoord.x), r = int(gl_FragCoord.y);\n"
    "  int c0 = b * geo.x / 16, c1 = (b + 1) * geo.x / 16;\n"
    "  float mx = 0.0, s = 0.0, mn = 2.0, all = 0.0;\n"
    "  for (int c = c0; c < c1; ++c) {\n"
    "    vec2 v = block(c, r);\n"
    "    all = max(all, v.x);\n"
    "    if (c >= geo.z && c < geo.w) { mx = max(mx, v.x); s += v.x; mn = min(mn, v.y); }\n"
    "  }\n"
    "  o = vec4(mx, s, mn, all);\n"
    "}\n";

/* columns: fragment (block column c, j): the max of maxRGB of the row bands 4 j .. 4 j + 3 */
static const char COLUMNS[] = HEAD BLOCK
    "float band(int c, int k) {\n"
    "  int r0 = k * geo.y / 8, r1 = (k + 1) * geo.y / 8;\n"
    "  float all = 0.0;\n"
    "  for (int r = r0; r < r1; ++r) all = max(all, block(c, r).x);\n"
    "  return all;\n"
    "}\n"
    "void main() {\n"
    "  int c = int(gl_FragCoord.x), j = int(gl_FragCoord.y);\n"
    "  o = vec4(band(c, 4 * j), band(c, 4 * j + 1), band(c, 4 * j + 2), band(c, 4 * j + 3));\n"
    "}\n";

struct slot {
    bool busy;
    GLuint textures[2], framebuffers[2], buffers[2];
    GLsync fence;
    int blocks_w, blocks_h, window[2];
    double pts;
    uint64_t tag;
    unsigned order;
};

struct dvbridge_measure {
    GLuint programs[2], vertex_array;
    GLint geo[2], luma[2], chroma[2], hlg[2];
    struct slot slots[SLOTS];
    unsigned next_order;
    float *columns; /* (the column values in the order dvbridge_measured_raw has them) */
    size_t columns_size;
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
        fprintf(stderr, "dvbridge_measure: shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint program(const char *fragment)
{
    GLuint v = compile(GL_VERTEX_SHADER, VERTEX), f = compile(GL_FRAGMENT_SHADER, fragment);
    GLuint p = v && f ? glCreateProgram() : 0;
    if (p) {
        glAttachShader(p, v);
        glAttachShader(p, f);
        glLinkProgram(p);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(p);
            p = 0;
        }
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

static void slot_free(struct slot *s)
{
    if (s->fence)
        glDeleteSync(s->fence);
    glDeleteFramebuffers(2, s->framebuffers);
    glDeleteTextures(2, s->textures);
    glDeleteBuffers(2, s->buffers);
    memset(s, 0, sizeof(*s));
}

struct dvbridge_measure *dvbridge_measure_create(void)
{
    struct dvbridge_measure *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    m->programs[0] = program(ROWS);
    m->programs[1] = program(COLUMNS);
    for (int i = 0; i < 2; ++i)
        if (m->programs[i]) {
            m->geo[i] = glGetUniformLocation(m->programs[i], "geo");
            m->luma[i] = glGetUniformLocation(m->programs[i], "luma");
            m->chroma[i] = glGetUniformLocation(m->programs[i], "chroma");
            m->hlg[i] = glGetUniformLocation(m->programs[i], "hlg");
        }
    glGenVertexArrays(1, &m->vertex_array);
    dvbridge_gl_state_restore(&state);
    if (!m->programs[0] || !m->programs[1] || !m->vertex_array) {
        dvbridge_measure_destroy(m);
        return NULL;
    }
    return m;
}

void dvbridge_measure_destroy(struct dvbridge_measure *m)
{
    if (!m)
        return;
    for (int i = 0; i < SLOTS; ++i)
        slot_free(&m->slots[i]);
    glDeleteProgram(m->programs[0]);
    glDeleteProgram(m->programs[1]);
    glDeleteVertexArrays(1, &m->vertex_array);
    free(m->columns);
    free(m);
}

void dvbridge_measure_reset(struct dvbridge_measure *m)
{
    if (!m)
        return;
    for (int i = 0; i < SLOTS; ++i)
        if (m->slots[i].busy) {
            glDeleteSync(m->slots[i].fence);
            m->slots[i].fence = 0;
            m->slots[i].busy = false;
        }
}

/* the targets and read back buffers of a slot, for a picture of these blocks */
static bool slot_make(struct slot *s, int bw, int bh)
{
    if (s->textures[0] && s->blocks_w == bw && s->blocks_h == bh)
        return true;
    slot_free(s);
    const int size[2][2] = {{DVBRIDGE_MEASURED_BANDS, bh}, {bw, DVBRIDGE_MEASURED_COLUMN_BANDS / 4}};
    glGenTextures(2, s->textures);
    glGenFramebuffers(2, s->framebuffers);
    glGenBuffers(2, s->buffers);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, s->textures[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, size[i][0], size[i][1]);
        glBindFramebuffer(GL_FRAMEBUFFER, s->framebuffers[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->textures[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            slot_free(s);
            return false;
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffers[i]);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)size[i][0] * size[i][1] * 16, NULL, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    s->blocks_w = bw;
    s->blocks_h = bh;
    return glGetError() == GL_NO_ERROR;
}

bool dvbridge_measure_submit(struct dvbridge_measure *m, unsigned luma, unsigned chroma, int width, int height,
                             const int window[2], double pts, uint64_t tag)
{
    return dvbridge_measure_submit_ex(m, luma, chroma, width, height, window, pts, tag, false);
}

bool dvbridge_measure_submit_ex(struct dvbridge_measure *m, unsigned luma, unsigned chroma, int width, int height,
                                const int window[2], double pts, uint64_t tag, bool hlg)
{
    if (!m || !luma || !chroma || width < 2 * DVBRIDGE_MEASURED_BANDS || height < 2 * DVBRIDGE_MEASURED_ROW_GROUPS ||
        width > 4096 || height > 2304 || !window || window[0] < 0 || window[1] > width / 2 || window[0] >= window[1])
        return false;
    struct slot *s = NULL;
    for (int i = 0; i < SLOTS && !s; ++i)
        if (!m->slots[i].busy)
            s = &m->slots[i];
    if (!s)
        return false;
    const int bw = width / 2, bh = height / 2;
    struct dvbridge_gl_state state;
    dvbridge_gl_state_save(&state);
    GLint pack = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    GLint pack_alignment = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
    dvbridge_gl_drain_errors();
    bool ok = slot_make(s, bw, bh);
    if (ok) {
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);
        glDisable(GL_RASTERIZER_DISCARD);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBindVertexArray(m->vertex_array);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, luma);
        glBindSampler(0, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, chroma);
        glBindSampler(1, 0);
        const int size[2][2] = {{DVBRIDGE_MEASURED_BANDS, bh}, {bw, DVBRIDGE_MEASURED_COLUMN_BANDS / 4}};
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        for (int i = 0; i < 2; ++i) {
            glUseProgram(m->programs[i]);
            glUniform1i(m->luma[i], 0);
            glUniform1i(m->chroma[i], 1);
            glUniform4i(m->geo[i], bw, bh, window[0], window[1]);
            glUniform1i(m->hlg[i], hlg ? 1 : 0);
            glBindFramebuffer(GL_FRAMEBUFFER, s->framebuffers[i]);
            glViewport(0, 0, size[i][0], size[i][1]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffers[i]);
            glReadPixels(0, 0, size[i][0], size[i][1], GL_RGBA, GL_FLOAT, NULL);
        }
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
    s->window[0] = window[0];
    s->window[1] = window[1];
    s->pts = pts;
    s->tag = tag;
    s->order = m->next_order++;
    return true;
}

unsigned dvbridge_measure_collect(struct dvbridge_measure *m,
                                  void (*done)(const struct dvbridge_measured_raw *raw, uint64_t tag, void *context),
                                  void *context)
{
    if (!m)
        return 0;
    for (;;) {
        struct slot *s = NULL;
        for (int i = 0; i < SLOTS; ++i)
            if (m->slots[i].busy && (!s || (int)(m->slots[i].order - s->order) < 0))
                s = &m->slots[i];
        if (!s)
            return 0;
        const GLenum wait = glClientWaitSync(s->fence, 0, 0);
        if (wait != GL_ALREADY_SIGNALED && wait != GL_CONDITION_SATISFIED) {
            if (wait == GL_WAIT_FAILED) {
                /* (a fence that cannot be waited on: given up) */
                glDeleteSync(s->fence);
                s->fence = 0;
                s->busy = false;
                continue;
            }
            unsigned in_flight = 0;
            for (int i = 0; i < SLOTS; ++i)
                in_flight += m->slots[i].busy;
            return in_flight;
        }
        glDeleteSync(s->fence);
        s->fence = 0;
        s->busy = false;
        GLint pack = 0;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
        const size_t rows_size = (size_t)DVBRIDGE_MEASURED_BANDS * s->blocks_h * 16;
        const size_t columns_size = (size_t)s->blocks_w * (DVBRIDGE_MEASURED_COLUMN_BANDS / 4) * 16;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffers[0]);
        const float *rows = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)rows_size, GL_MAP_READ_BIT);
        if (rows) {
            /* the rows as they are (r * bands + b) * 4; the columns from (j * bw + c) * 4 + k to c * 8 + 4 j + k */
            const size_t need = (size_t)s->blocks_w * DVBRIDGE_MEASURED_COLUMN_BANDS * sizeof(float);
            float *kept = malloc(rows_size);
            if (kept)
                memcpy(kept, rows, rows_size);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            if (m->columns_size < need) {
                free(m->columns);
                m->columns = malloc(need);
                m->columns_size = m->columns ? need : 0;
            }
            glBindBuffer(GL_PIXEL_PACK_BUFFER, s->buffers[1]);
            const float *cols = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)columns_size, GL_MAP_READ_BIT);
            if (cols && kept && m->columns) {
                for (int j = 0; j < DVBRIDGE_MEASURED_COLUMN_BANDS / 4; ++j)
                    for (int c = 0; c < s->blocks_w; ++c)
                        for (int k = 0; k < 4; ++k)
                            m->columns[(size_t)c * DVBRIDGE_MEASURED_COLUMN_BANDS + 4 * j + k] =
                                cols[((size_t)j * s->blocks_w + c) * 4 + k];
                glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
                const struct dvbridge_measured_raw raw = {
                    .pts = s->pts, .blocks_w = s->blocks_w, .blocks_h = s->blocks_h,
                    .window = {s->window[0], s->window[1]}, .rows = kept, .columns = m->columns};
                glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
                done(&raw, s->tag, context);
            } else if (cols)
                glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            free(kept);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    }
}
