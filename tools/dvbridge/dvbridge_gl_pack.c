/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pack transport bytes with isolated GL state; never apply ordinary RGB color processing. */
#include "dvbridge_gl_pack.h"
#include <GLES3/gl31.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct dvbridge_gl_packer {
    GLuint program, vao, sampler;
    GLint input, words, count, flip;
    bool quad;
};

/* first: lines in place of the first line of the source, its #version. quiet: a shader that does
 * not compile is not reported (one that is tried and has a fallback). */
static GLuint compile(GLenum type, const char *source, const char *first, bool quiet)
{
    if (!source)
        return 0;
    const char *line = strchr(source, '\n');
    if (first && (!line || strncmp(source, "#version", 8)))
        return 0;
    GLuint shader = glCreateShader(type);
    if (first) {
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
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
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
static bool fragment_quad(void)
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
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
    return size >= 4 && size <= 128 && !(size & (size - 1)) && (stages & GL_FRAGMENT_SHADER_BIT) &&
           (features & 0x81) == 0x81; /* basic and quad */
}

/* quad: both stages as ESSL 3.10 (the version that the subgroup extensions need in Mesa; shaders
 * of two ES versions do not link), and the fragment shader with DVBRIDGE_PACK_QUAD */
static bool build_program(struct dvbridge_gl_packer *p, const char *vertex, const char *fragment,
                          bool quad)
{
    static const char version[] = "#version 310 es\n";
    static const char prelude[] = "#version 310 es\n"
                                  "#extension GL_KHR_shader_subgroup_basic : require\n"
                                  "#extension GL_KHR_shader_subgroup_quad : require\n"
                                  "#define DVBRIDGE_PACK_QUAD 1\n";
    GLuint vs = compile(GL_VERTEX_SHADER, vertex, quad ? version : NULL, quad);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fragment, quad ? prelude : NULL, quad);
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
    if (!linked || p->input < 0 || p->words < 0 || p->count < 0 || p->flip < 0) {
        glDeleteProgram(p->program);
        p->program = 0;
        return false;
    }
    return true;
}

static struct dvbridge_gl_packer *create_packer(const char *vertex, const char *fragment,
                                                bool allow_quad)
{
    struct dvbridge_gl_packer *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    /* Hades: the fragment shader takes the even pixel of a pair from the invocation next to it
     * where it can (DVBRIDGE_PACK_QUAD), and fetches it otherwise: the same bytes. Where that
     * does not compile or link, the shaders are made as they are written. Either program, and
     * the vertex array and sampler it draws with (make_objects()), or no packer. */
    p->quad = allow_quad && fragment_quad() && build_program(p, vertex, fragment, true);
    if ((!p->quad && !build_program(p, vertex, fragment, false)) ||
        !make_objects(&p->vao, &p->sampler)) {
        dvbridge_gl_packer_destroy(p);
        return NULL;
    }
    return p;
}

struct dvbridge_gl_packer *dvbridge_gl_packer_create(const char *vertex, const char *fragment)
{
    return create_packer(vertex, fragment, true);
}

struct dvbridge_gl_packer *dvbridge_gl_packer_create_plain(const char *vertex, const char *fragment)
{
    return create_packer(vertex, fragment, false);
}

void dvbridge_gl_packer_destroy(struct dvbridge_gl_packer *p)
{
    if (!p)
        return;
    glDeleteVertexArrays(1, &p->vao);
    glDeleteSamplers(1, &p->sampler);
    glDeleteProgram(p->program);
    free(p);
}

bool dvbridge_gl_packer_quad(const struct dvbridge_gl_packer *p)
{
    return p && p->quad;
}

struct dvbridge_gl_copier {
    GLuint program, vao, sampler;
    GLint picture, flip_height, levels, limited;
};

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
 * 10-bit target, and a floating-point one, get what they always got. */
static const char COPY_FRAGMENT[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform highp sampler2D picture;\n"
    "uniform int flip_height;\n"
    "uniform float levels;\n"
    "uniform int limited;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_height > 0)\n"
    "        p.y = flip_height - 1 - p.y;\n"
    "    vec3 c = clamp(texelFetch(picture, p, 0).rgb, 0.0, 1.0);\n"
    "    float step8 = (levels + 1.0) / 256.0;\n"
    "    if (limited != 0 && levels > 0.0 && levels != 1023.0)\n"
    "        c = (c * (219.0 * step8) + 16.0 * step8) / levels;\n"
    "    else if (limited != 0)\n"
    "        c = (c * 876.0 + 64.0) / 1023.0;\n"
    "    if (levels > 0.0)\n"
    "        c = (floor(c * levels + 0.5) + 0.00390625) / levels;\n"
    "    color = vec4(c, 1.0);\n"
    "}\n";

struct dvbridge_gl_copier *dvbridge_gl_copier_create(void)
{
    GLuint vs = compile(GL_VERTEX_SHADER, COPY_VERTEX, NULL, false);
    GLuint fs = compile(GL_FRAGMENT_SHADER, COPY_FRAGMENT, NULL, false);
    struct dvbridge_gl_copier *c = vs && fs ? calloc(1, sizeof(*c)) : NULL;
    if (!c) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        return NULL;
    }
    c->program = glCreateProgram();
    glAttachShader(c->program, vs);
    glAttachShader(c->program, fs);
    glLinkProgram(c->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked;
    glGetProgramiv(c->program, GL_LINK_STATUS, &linked);
    c->picture = glGetUniformLocation(c->program, "picture");
    c->flip_height = glGetUniformLocation(c->program, "flip_height");
    c->levels = glGetUniformLocation(c->program, "levels");
    c->limited = glGetUniformLocation(c->program, "limited");
    if (!linked || c->picture < 0 || c->flip_height < 0 || c->levels < 0 || c->limited < 0 ||
        !make_objects(&c->vao, &c->sampler)) {
        dvbridge_gl_copier_destroy(c);
        return NULL;
    }
    return c;
}

void dvbridge_gl_copier_destroy(struct dvbridge_gl_copier *c)
{
    if (!c)
        return;
    glDeleteVertexArrays(1, &c->vao);
    glDeleteSamplers(1, &c->sampler);
    glDeleteProgram(c->program);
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
static float copy_black(float levels, bool limited)
{
    float black = 0.0f;
    if (limited && levels > 0.0f && levels != 1023.0f)
        black = 16.0f * ((levels + 1.0f) / 256.0f) / levels;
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
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
    GLint bound = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const int levels = bound_levels(framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
    return levels;
}

bool dvbridge_gl_copy_area(struct dvbridge_gl_copier *c, unsigned texture, unsigned framebuffer,
                          int width, int height, const struct dvbridge_gl_rect *picture,
                          const struct dvbridge_gl_rect *area, bool flip, bool limited)
{
    if (!c || !texture || width < 1 || height < 1 || !rect_within(picture, width, height) ||
        !rect_within(area, width, height))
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
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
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
    const float levels = (float)held;
    /* Hades: the bands of the area that the picture does not cover, black */
    if (count) {
        const float black = copy_black(levels, limited);
        glClearColor(black, black, black, 1.0f);
        for (int i = 0; i < count; ++i) {
            glScissor(bands[i].x, flip ? height - bands[i].y - bands[i].height : bands[i].y,
                      bands[i].width, bands[i].height);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    if (shown) {
        glScissor(x0, flip ? height - y1 : y0, x1 - x0, y1 - y0);
        glUseProgram(c->program);
        glBindVertexArray(c->vao);
        glBindSampler(0, c->sampler);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUniform1i(c->picture, 0);
        glUniform1i(c->flip_height, flip ? height : 0);
        glUniform1f(c->levels, levels);
        glUniform1i(c->limited, limited);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    ok = glGetError() == GL_NO_ERROR;
restore:
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    dvbridge_gl_state_restore(&state);
    return ok && glGetError() == GL_NO_ERROR;
}

static bool pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer, int width,
                 int height, const uint32_t packets[512], unsigned count, bool flip);

bool dvbridge_gl_pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer,
                     int width, int height, const uint32_t packets[512], unsigned count, bool flip)
{
    /* (16 packets of 32 words: dvbridge_packets()) */
    if (!p || !texture || !packets || !count || count > 16 || width != 3840 || height != 2160)
        return false;
    return pack(p, texture, framebuffer, width, height, packets, count, flip);
}

bool dvbridge_gl_pack_no_metadata(struct dvbridge_gl_packer *p, unsigned texture,
                                  unsigned framebuffer, int width, int height, bool flip)
{
    static const uint32_t none[512];
    if (!p || !texture || width != 3840 || height != 2160)
        return false;
    return pack(p, texture, framebuffer, width, height, none, 0, flip);
}

static bool pack(struct dvbridge_gl_packer *p, unsigned texture, unsigned framebuffer, int width,
                 int height, const uint32_t packets[512], unsigned count, bool flip)
{
    /* Errors left by earlier, unrelated GL work are not ours: clear them (bounded), so that the
     * checks below see only what the pack raised. */
    for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i)
        ;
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
    glUseProgram(p->program);
    glBindVertexArray(p->vao);
    // libplacebo-owned textures use sampler objects and need not have usable
    // default texture filtering (e.g. mipmaps may be absent). Own our exact
    // non-mipmapped sampler without mutating the borrowed texture's state.
    glBindSampler(0, p->sampler);
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(p->input, 0);
    glUniform4uiv(p->words, 128, packets);
    glUniform1ui(p->count, count);
    glUniform1ui(p->flip, flip);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ok = glGetError() == GL_NO_ERROR;
restore:
    dvbridge_gl_state_restore(&state);
    return ok && glGetError() == GL_NO_ERROR;
}

/* Hades: the fragment shader of dvbridge_gl_eos_draw(): pack_gles300.frag with the codes of black
 * in place of a picture */
static const char EOS_FRAGMENT[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform uvec4 metadata_words[128];\n"
    "uniform uint packet_count;\n"
    "uniform uint flip_y;\n"
    "uniform uvec3 black;\n"
    "out vec4 color;\n"
    "uint parity(uint value)\n"
    "{\n"
    "    value ^= value >> 16u;\n"
    "    value ^= value >> 8u;\n"
    "    value ^= value >> 4u;\n"
    "    value ^= value >> 2u;\n"
    "    value ^= value >> 1u;\n"
    "    return value & 1u;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    if (flip_y != 0u) p.y = 2159 - p.y;\n"
    "    uint y = black.x;\n"
    "    uint c = (p.x & 1) == 0 ? black.y : black.z;\n"
    "    uint index = uint(p.y * 3840 + p.x);\n"
    "    uint packet = index / 3072u;\n"
    "    if (packet < packet_count)\n"
    "    {\n"
    "        uint bit = index % 1024u;\n"
    "        uint word = packet * 32u + bit / 32u;\n"
    "        uint value = (metadata_words[word / 4u][int(word % 4u)] >> (31u - bit % 32u)) & 1u;\n"
    "        c = (c & 4094u) | (value ^ parity(c >> 1u) ^ parity(y));\n"
    "    }\n"
    "    float b = float((y & 15u) | ((c & 15u) << 4u));\n"
    "    color = vec4(float(c >> 4u), float(y >> 4u), b, 255.0) / 255.0;\n"
    "}\n";

struct dvbridge_gl_eos {
    GLuint program, vao;
    GLint words, count, flip, black;
};

struct dvbridge_gl_eos *dvbridge_gl_eos_create(void)
{
    GLuint vs = compile(GL_VERTEX_SHADER, COPY_VERTEX, NULL, false);
    GLuint fs = compile(GL_FRAGMENT_SHADER, EOS_FRAGMENT, NULL, false);
    struct dvbridge_gl_eos *e = vs && fs ? calloc(1, sizeof(*e)) : NULL;
    if (!e) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        return NULL;
    }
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
    if (!e || !packets || !black || !count || count > 16 || width != 3840 || height != 2160)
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
