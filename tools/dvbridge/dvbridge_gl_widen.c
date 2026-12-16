/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: an 8-bit 4:2:0 picture widened into the same picture in P010 (dvbridge_gl_widen.h). */
#include "dvbridge_gl_widen.h"
#include <GLES3/gl3.h>
#include <string.h>

/* GL_EXT_texture_norm16, as dvbridge_gl_frame_import() names them */
#define WIDEN_R16 0x822A
#define WIDEN_RG16 0x822C

static const char WIDEN_VERTEX[] = "#version 300 es\n"
                                   "void main() {\n"
                                   "  vec2 p = vec2(float((gl_VertexID & 1) << 2) - 1.0,\n"
                                   "                float((gl_VertexID & 2) << 1) - 1.0);\n"
                                   "  gl_Position = vec4(p, 0.0, 1.0);\n"
                                   "}\n";

/* each code v of the plane (its sample, v / 255) as the 16-bit code 256 v = (v << 2) << 6, a quarter of a step above
 * it so that the conversion to 16 bits gives that code whether it rounds or truncates */
static const char WIDEN_FRAGMENT[] = "#version 300 es\n"
                                     "precision highp float;\n"
                                     "precision highp int;\n"
                                     "uniform highp sampler2D plane;\n"
                                     "out highp vec4 color;\n"
                                     "void main() {\n"
                                     "  vec2 v = round(texelFetch(plane, ivec2(gl_FragCoord.xy), 0).rg * 255.0);\n"
                                     "  color = vec4((v * 256.0 + 0.25) / 65535.0, 0.0, 1.0);\n"
                                     "}\n";

static void drain_errors(void)
{
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
}

static GLuint shader(GLenum type, const char *source)
{
    GLuint s = glCreateShader(type);
    if (!s)
        return 0;
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    GLint ok = GL_FALSE;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static bool make_program(struct dvbridge_gl_widen *w)
{
    if (w->program)
        return true;
    if (w->failed)
        return false;
    GLuint vs = shader(GL_VERTEX_SHADER, WIDEN_VERTEX);
    GLuint fs = shader(GL_FRAGMENT_SHADER, WIDEN_FRAGMENT);
    GLuint p = vs && fs ? glCreateProgram() : 0;
    GLint ok = GL_FALSE;
    if (p) {
        glAttachShader(p, vs);
        glAttachShader(p, fs);
        glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
    }
    if (vs)
        glDeleteShader(vs);
    if (fs)
        glDeleteShader(fs);
    if (ok != GL_TRUE) {
        if (p)
            glDeleteProgram(p);
        w->failed = true;
        return false;
    }
    w->program = p;
    w->sampler = glGetUniformLocation(p, "plane");
    glGenVertexArrays(1, &w->vao);
    glGenFramebuffers(1, &w->framebuffer);
    if (w->sampler < 0 || !w->vao || !w->framebuffer || glGetError() != GL_NO_ERROR) {
        dvbridge_gl_widen_free(w);
        w->failed = true;
        return false;
    }
    return true;
}

void dvbridge_gl_widened_free(struct dvbridge_gl_widened *t)
{
    if (!t)
        return;
    for (int i = 0; i < 2; ++i)
        if (t->textures[i])
            glDeleteTextures(1, &t->textures[i]);
    memset(t, 0, sizeof(*t));
}

void dvbridge_gl_widen_free(struct dvbridge_gl_widen *w)
{
    if (!w)
        return;
    if (w->program)
        glDeleteProgram(w->program);
    if (w->vao)
        glDeleteVertexArrays(1, &w->vao);
    if (w->framebuffer)
        glDeleteFramebuffers(1, &w->framebuffer);
    memset(w, 0, sizeof(*w));
}

/* the GL state that the pass changes, as the caller had it */
struct kept {
    GLint draw_fb, read_fb, program, vao, active, texture, viewport[4];
    GLboolean mask[4], blend, scissor, dither, depth, stencil, cull, discard;
};

static void keep(struct kept *k)
{
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &k->draw_fb);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &k->read_fb);
    glGetIntegerv(GL_CURRENT_PROGRAM, &k->program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &k->vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &k->active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &k->texture);
    glGetIntegerv(GL_VIEWPORT, k->viewport);
    glGetBooleanv(GL_COLOR_WRITEMASK, k->mask);
    k->blend = glIsEnabled(GL_BLEND);
    k->scissor = glIsEnabled(GL_SCISSOR_TEST);
    k->dither = glIsEnabled(GL_DITHER);
    k->depth = glIsEnabled(GL_DEPTH_TEST);
    k->stencil = glIsEnabled(GL_STENCIL_TEST);
    k->cull = glIsEnabled(GL_CULL_FACE);
    k->discard = glIsEnabled(GL_RASTERIZER_DISCARD);
}

static void set_enabled(GLenum cap, GLboolean on)
{
    if (on)
        glEnable(cap);
    else
        glDisable(cap);
}

static void restore(const struct kept *k)
{
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)k->draw_fb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)k->read_fb);
    glUseProgram((GLuint)k->program);
    glBindVertexArray((GLuint)k->vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)k->texture);
    glActiveTexture((GLenum)k->active);
    glViewport(k->viewport[0], k->viewport[1], k->viewport[2], k->viewport[3]);
    glColorMask(k->mask[0], k->mask[1], k->mask[2], k->mask[3]);
    set_enabled(GL_BLEND, k->blend);
    set_enabled(GL_SCISSOR_TEST, k->scissor);
    set_enabled(GL_DITHER, k->dither);
    set_enabled(GL_DEPTH_TEST, k->depth);
    set_enabled(GL_STENCIL_TEST, k->stencil);
    set_enabled(GL_CULL_FACE, k->cull);
    set_enabled(GL_RASTERIZER_DISCARD, k->discard);
}

bool dvbridge_gl_widen_nv12(struct dvbridge_gl_widen *w, struct dvbridge_gl_widened *t, int width, int height,
                            const struct dvbridge_gl_plane in[3], struct dvbridge_gl_plane out[3])
{
    if (!out)
        return false;
    memset(out, 0, 3 * sizeof(*out));
    if (!w || !t || !in || width <= 0 || height <= 0)
        return false;
    const int widths[2] = {width, (width + 1) / 2}, heights[2] = {height, (height + 1) / 2};
    for (int i = 0; i < 2; ++i)
        if (!in[i].texture || in[i].width != widths[i] || in[i].height != heights[i])
            return false;
    drain_errors();
    struct kept k;
    keep(&k);
    bool ok = make_program(w);
    for (int i = 0; i < 2 && ok; ++i) {
        const unsigned format = i ? WIDEN_RG16 : WIDEN_R16;
        if (!t->textures[i] || t->widths[i] != widths[i] || t->heights[i] != heights[i]) {
            if (t->textures[i])
                glDeleteTextures(1, &t->textures[i]);
            t->textures[i] = 0;
            glGenTextures(1, &t->textures[i]);
            glBindTexture(GL_TEXTURE_2D, t->textures[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, format, widths[i], heights[i]);
            /* as the planes of a surface are (libplacebo sets the sampling of each texture it reads itself) */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            t->widths[i] = widths[i];
            t->heights[i] = heights[i];
            ok = glGetError() == GL_NO_ERROR;
            if (!ok)
                break;
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, w->framebuffer);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->textures[i], 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            ok = false;
            break;
        }
        glUseProgram(w->program);
        glBindVertexArray(w->vao);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, in[i].texture);
        glUniform1i(w->sampler, 0);
        glViewport(0, 0, widths[i], heights[i]);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DITHER);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_RASTERIZER_DISCARD);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        ok = glGetError() == GL_NO_ERROR;
    }
    restore(&k);
    if (!ok)
        return false;
    for (int i = 0; i < 2; ++i)
        out[i] = (struct dvbridge_gl_plane){t->textures[i], widths[i], heights[i]};
    return true;
}
