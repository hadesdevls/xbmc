/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: see dvbridge_upscale.h. */
#include "dvbridge_upscale.h"

#include <libplacebo/shaders/custom.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const FILES_RAVU[] = {"ravu-lite-ar-r4.hook", NULL};
static const char *const FILES_FSRCNNX8[] = {"FSRCNNX_x2_8-0-4-1.glsl", NULL};
static const char *const FILES_FSRCNNX16[] = {"FSRCNNX_x2_16-0-4-1.glsl", NULL};
static const char *const FILES_AIUPSCALE[] = {"AiUpscale_Fast_2x_Photo.glsl", NULL};
static const char *const FILES_AIUPSCALE_LINEART[] = {"AiUpscale_Fast_2x_LineArt.glsl", NULL};
static const char *const FILES_ARTCNN[] = {"ArtCNN_C4F16.glsl", NULL};
static const char *const FILES_ACNET[] = {"acnet_f8b8.glsl", NULL};
static const char *const FILES_NONE[] = {NULL};

/* the largest of the files is 397 kB: anything over 2 MB is not one of them */
#define FILE_MAX (2L * 1024 * 1024)

const char *dvbridge_upscale_name(int method)
{
    switch (method) {
    case DVBRIDGE_UPSCALE_OFF: return "off (Kodi's scaling)";
    case DVBRIDGE_UPSCALE_RAVU: return "RAVU lite (r4)";
    case DVBRIDGE_UPSCALE_FSRCNNX8: return "FSRCNNX x2 (8-0-4-1)";
    case DVBRIDGE_UPSCALE_FSRCNNX16: return "FSRCNNX x2 (16-0-4-1)";
    case DVBRIDGE_UPSCALE_AIUPSCALE: return "AiUpscale Fast 2x (Photo)";
    case DVBRIDGE_UPSCALE_AIUPSCALE_LINEART: return "AiUpscale Fast 2x (LineArt)";
    case DVBRIDGE_UPSCALE_ARTCNN: return "ArtCNN C4F16";
    case DVBRIDGE_UPSCALE_ACNET: return "ACNet f8b8";
    default: return NULL;
    }
}

const char *const *dvbridge_upscale_files(int method)
{
    switch (method) {
    case DVBRIDGE_UPSCALE_RAVU: return FILES_RAVU;
    case DVBRIDGE_UPSCALE_FSRCNNX8: return FILES_FSRCNNX8;
    case DVBRIDGE_UPSCALE_FSRCNNX16: return FILES_FSRCNNX16;
    case DVBRIDGE_UPSCALE_AIUPSCALE: return FILES_AIUPSCALE;
    case DVBRIDGE_UPSCALE_AIUPSCALE_LINEART: return FILES_AIUPSCALE_LINEART;
    case DVBRIDGE_UPSCALE_ARTCNN: return FILES_ARTCNN;
    case DVBRIDGE_UPSCALE_ACNET: return FILES_ACNET;
    default: return FILES_NONE;
    }
}

void dvbridge_upscale_free(struct dvbridge_upscaler *u)
{
    if (!u)
        return;
    for (int i = 0; i < u->num_hooks; ++i)
        pl_mpv_user_shader_destroy(&u->hooks[i]);
    *u = (struct dvbridge_upscaler){0};
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long n = ftell(f);
        if (n > 0 && n < FILE_MAX && fseek(f, 0, SEEK_SET) == 0) {
            buf = malloc((size_t)n + 1);
            if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
                buf[n] = 0;
                *len = (size_t)n;
            } else {
                free(buf);
                buf = NULL;
            }
        }
    }
    fclose(f);
    return buf;
}

bool dvbridge_upscale_load(struct dvbridge_upscaler *u, pl_gpu gpu, int method, const char *dir, char *why,
                           size_t why_len)
{
    if (!u)
        return false;
    *u = (struct dvbridge_upscaler){0};
    if (why && why_len)
        why[0] = 0;
    if (method == DVBRIDGE_UPSCALE_OFF)
        return true;
    if (!dvbridge_upscale_name(method) || !gpu || !dir) {
        if (why && why_len)
            snprintf(why, why_len, "unknown upscaler %d, or no GPU or folder", method);
        return false;
    }
    const char *const *files = dvbridge_upscale_files(method);
    for (int i = 0; files[i]; ++i) {
        if (u->num_hooks >= DVBRIDGE_UPSCALE_HOOKS) {
            if (why && why_len)
                snprintf(why, why_len, "too many shader files");
            dvbridge_upscale_free(u);
            return false;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        size_t len = 0;
        char *text = read_file(path, &len);
        const bool read = text != NULL;
        const struct pl_hook *hook = text ? pl_mpv_user_shader_parse(gpu, text, len) : NULL;
        free(text);
        if (!hook) {
            if (why && why_len)
                snprintf(why, why_len, "%s %s", path,
                         read ? "could not be read by libplacebo as an mpv shader" : "could not be read");
            dvbridge_upscale_free(u);
            return false;
        }
        u->hooks[u->num_hooks++] = hook;
    }
    u->method = method;
    return true;
}
