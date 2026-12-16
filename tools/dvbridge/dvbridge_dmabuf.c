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
/* Import validated VAAPI DMA-BUF planes without copying decoded video to the CPU. */
#include "dvbridge_limits.h"
#include "dvbridge_dmabuf.h"
#include "dvbridge_fel.h"
#include "dvbridge_gl_pack.h"
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libdrm/drm_fourcc.h>
#include <libavutil/pixdesc.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Reason of the last failed import, for diagnostics only. */
static char last_error[192];

const char *dvbridge_dmabuf_last_error(void)
{
    return last_error;
}

static void fourcc_name(char out[5], uint32_t fourcc)
{
    for (int i = 0; i < 4; ++i) {
        char c = (char)((fourcc >> (8 * i)) & 0xff);
        out[i] = c >= 32 && c < 127 ? c : '?';
    }
    out[4] = 0;
}

static void describe_layout(const AVDRMFrameDescriptor *desc)
{
    char format0[5] = "none", format1[5] = "none";
    if (desc && desc->nb_layers > 0)
        fourcc_name(format0, desc->layers[0].format);
    if (desc && desc->nb_layers > 1)
        fourcc_name(format1, desc->layers[1].format);
    snprintf(last_error, sizeof(last_error),
             "p010-layout layers=%d objects=%d format0=%s format1=%s modifier=0x%llx",
             desc ? desc->nb_layers : -1, desc ? desc->nb_objects : -1, format0, format1,
             desc && desc->nb_objects > 0 ? (unsigned long long)desc->objects[0].format_modifier : 0ULL);
}

/* Hades: two sizes that are not the same thing. A picture is imported up to the size of the
 * transport that it goes out in (3840x2160, dvbridge_dmabuf_import_cached()); the surfaces of the
 * decoder's pool that hold it (hw_frames_ctx, at least the size of the picture) can be larger,
 * aligned to the blocks of the codec, so the layout of a surface is checked up to 4096x2304, as in
 * the fork's first version. Written as two numbers each, they looked like two limits for the same
 * picture. The images are made at the picture's size (make_planes()), not the surface's: what of the
 * surface is outside the picture is not part of any texture. */
#define DVBRIDGE_DMABUF_PICTURE_MAX_WIDTH DVBRIDGE_SOURCE_MAX_WIDTH
#define DVBRIDGE_DMABUF_PICTURE_MAX_HEIGHT DVBRIDGE_SOURCE_MAX_HEIGHT
#define DVBRIDGE_DMABUF_SURFACE_MAX_WIDTH 4096
#define DVBRIDGE_DMABUF_SURFACE_MAX_HEIGHT 2304

/*
 * Check of a P010 surface that a VAAPI decoder exported as DRM PRIME, before
 * it is imported.
 *
 * P010 (drm_fourcc.h): a plane of 16-bit luma samples and an interleaved CbCr
 * plane subsampled 2x2, 16 bits per component. Exported here as two layers of
 * one plane each:
 *   layer 0, luma:   DRM_FORMAT_R16    ([15:0] R, one 16-bit component, 2 bytes);
 *   layer 1, chroma: DRM_FORMAT_GR1616 or DRM_FORMAT_RG1616 ([31:0] two 16-bit
 *                    components, 4 bytes); drivers differ in the component
 *                    order they declare, and both are accepted.
 * Field names are those of AVDRMFrameDescriptor (libavutil/hwcontext_drm.h).
 *
 * Returns true only when the descriptor has that shape and every plane the two
 * layers use lies inside its object. Reads the descriptor only: no side
 * effects, no logging.
 */

bool dvbridge_dmabuf_validate_p010(const AVDRMFrameDescriptor *desc, int width, int height)
{
    /* 1. A descriptor, and a size in luma samples within the largest surface (4096 x 2304). */
    if (desc == NULL)
        return false;
    if (width < 1 || width > DVBRIDGE_DMABUF_SURFACE_MAX_WIDTH || height < 1 || height > DVBRIDGE_DMABUF_SURFACE_MAX_HEIGHT)
        return false;

    /* 2. Exactly two layers, and between 1 and AV_DRM_MAX_PLANES objects. */
    if (desc->nb_layers != 2)
        return false;
    if (desc->nb_objects < 1 || desc->nb_objects > AV_DRM_MAX_PLANES)
        return false;

    /* Layer 0 (luma) is checked fully, then layer 1 (chroma). */
    for (int l = 0; l < 2; l++) {
        const AVDRMLayerDescriptor *layer = &desc->layers[l];

        /* 3. One plane, the expected format, and an object index in range. */
        if (layer->nb_planes != 1)
            return false;
        if (l == 0) {
            if (layer->format != DRM_FORMAT_R16)
                return false;
        } else {
            if (layer->format != DRM_FORMAT_GR1616 &&
                layer->format != DRM_FORMAT_RG1616)
                return false;
        }

        const AVDRMPlaneDescriptor *plane = &layer->planes[0];
        if (plane->object_index < 0 || plane->object_index >= desc->nb_objects)
            return false;

        const AVDRMObjectDescriptor *object = &desc->objects[plane->object_index];

        /*
         * The plane's row in bytes and its number of rows, in 64-bit unsigned
         * arithmetic:
         *   luma:   width samples of R16 (2 bytes each), height rows;
         *   chroma: ceil(width / 2) samples of a two-component 16-bit format
         *           (4 bytes each), ceil(height / 2) rows (2x2 subsampling).
         */
        const uint64_t w = (uint64_t)width;
        const uint64_t h = (uint64_t)height;
        const uint64_t row_bytes = (l == 0) ? w * 2u : ((w + 1u) / 2u) * 4u;
        const uint64_t rows = (l == 0) ? h : (h + 1u) / 2u;

        /* 4. The object and where the plane sits in it. */
        if (object->fd < 0)
            return false;
        if (plane->offset < 0 || plane->offset > INT_MAX)
            return false;
        if (plane->pitch <= 0 || plane->pitch > INT_MAX)
            return false;

        /* Both are now known to be within 0..INT_MAX (pitch at least 1). */
        const uint64_t offset = (uint64_t)plane->offset;
        const uint64_t pitch = (uint64_t)plane->pitch;
        const uint64_t size = (uint64_t)object->size;

        if (pitch < row_bytes)
            return false;
        if (offset >= size)
            return false;

        /*
         * Only a linear layout tells its extent this way: the last row starts
         * (rows - 1) pitches after the offset and is row_bytes long. A tiled
         * layout is not checked. No overflow: offset <= INT_MAX, rows - 1 <=
         * 2303, pitch <= INT_MAX and row_bytes <= 8192 keep the sum below 2^43.
         */
        if (object->format_modifier == DRM_FORMAT_MOD_LINEAR) {
            if (offset + (rows - 1u) * pitch + row_bytes > size)
                return false;
        }
    }

    return true;
}

/* The EGL entry points that an import uses, and the display it imports into. */
struct egl_entry {
    EGLDisplay display;
    PFNEGLCREATEIMAGEKHRPROC create;
    PFNEGLDESTROYIMAGEKHRPROC destroy;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind;
    bool modifiers;
};

static void delete_planes(EGLDisplay display, PFNEGLDESTROYIMAGEKHRPROC destroy,
                          EGLImage images[2], struct dvbridge_gl_plane planes[3])
{
    for (int i = 0; i < 2; ++i) {
        if (planes[i].texture)
            glDeleteTextures(1, &planes[i].texture);
        if (images[i] && destroy)
            destroy(display, images[i]);
        planes[i] = (struct dvbridge_gl_plane){0};
        images[i] = NULL;
    }
}

/* The two planes of a mapped surface as EGL images and textures, of the picture's size (picture_width x
 * picture_height, at the top left of the surface; the surface's own layout, its pitch and the offset of each
 * plane, as the descriptor gives it). On failure nothing is left.
 * Hades: they were of the size of the surface of the decoder's pool, which can be larger than the picture
 * (a stream coded at 1920x1088 and cropped to 1080 rows): the rows and columns past the picture were then
 * part of the textures, and every pass that reads a sample at an edge of the picture read them (filters
 * that replicate the edge of a texture, libplacebo's scalers). The renderer's import takes a texture of
 * the picture's size alone (dvbridge_gl_frame_import()); Kodi imports the base layer so already
 * (CVaapi2Texture::Import()). */
static bool make_planes(const struct egl_entry *egl, const AVDRMFrameDescriptor *desc, int picture_width,
                        int picture_height, EGLImage images[2], struct dvbridge_gl_plane planes[3])
{
    for (int i = 0; i < 2; ++i) {
        const AVDRMLayerDescriptor *layer = &desc->layers[i];
        const AVDRMPlaneDescriptor *plane = &layer->planes[0];
        const AVDRMObjectDescriptor *object = &desc->objects[plane->object_index];
        int width = i ? (picture_width + 1) / 2 : picture_width;
        int height = i ? (picture_height + 1) / 2 : picture_height;
        if (object->format_modifier != DRM_FORMAT_MOD_INVALID &&
            object->format_modifier != DRM_FORMAT_MOD_LINEAR && !egl->modifiers) {
            snprintf(last_error, sizeof(last_error), "modifier=0x%llx without EGL_EXT_image_dma_buf_import_modifiers",
                     (unsigned long long)object->format_modifier);
            goto fail;
        }
        EGLint attrs[24] = {
            EGL_WIDTH, width, EGL_HEIGHT, height, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)layer->format,
            EGL_DMA_BUF_PLANE0_FD_EXT, object->fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)plane->offset,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)plane->pitch, EGL_NONE};
        if (egl->modifiers && object->format_modifier != DRM_FORMAT_MOD_INVALID) {
            attrs[12] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
            attrs[13] = (EGLint)(object->format_modifier & UINT32_MAX);
            attrs[14] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
            attrs[15] = (EGLint)(object->format_modifier >> 32);
            attrs[16] = EGL_NONE;
        }
        images[i] = egl->create(egl->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
        if (!images[i]) {
            snprintf(last_error, sizeof(last_error), "egl-image plane=%d egl_error=0x%x", i, (unsigned)eglGetError());
            goto fail;
        }
        /* Errors left by earlier, unrelated GL work are not ours: clear them (bounded), so that
         * the check below sees only what this import raised. */
        dvbridge_gl_drain_errors();
        GLint previous;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        glGenTextures(1, &planes[i].texture);
        glBindTexture(GL_TEXTURE_2D, planes[i].texture);
        egl->bind(GL_TEXTURE_2D, images[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, previous);
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) {
            snprintf(last_error, sizeof(last_error), "gl-texture plane=%d gl_error=0x%x", i, (unsigned)error);
            goto fail;
        }
        planes[i].width = width;
        planes[i].height = height;
    }
    return true;
fail:
    delete_planes(egl->display, egl->destroy, images, planes);
    return false;
}

void dvbridge_dmabuf_release(struct dvbridge_dmabuf *frame)
{
    if (!frame)
        return;
    if (!frame->cached) {
        PFNEGLDESTROYIMAGEKHRPROC destroy = (void *)eglGetProcAddress("eglDestroyImageKHR");
        delete_planes(frame->display, destroy, frame->images, frame->planes);
    }
    av_frame_free(&frame->mapping);
    memset(frame, 0, sizeof(*frame));
}

/* Hades: what tells one surface from another: its memory (the device and inode of each dma-buf,
 * which stay the same for as long as that memory exists and are not given to other memory
 * meanwhile) and everything else that the import passes to EGL. */
struct surface_identity {
    int nb_objects;
    unsigned long long dev[AV_DRM_MAX_PLANES], ino[AV_DRM_MAX_PLANES];
    unsigned long long size[AV_DRM_MAX_PLANES], modifier[AV_DRM_MAX_PLANES];
    unsigned long long format[2], object[2], offset[2], pitch[2];
    int width, height;
};

/* Hades: as many as the surfaces that the enhancement layer holds at most (dvbridge_fel.h), whose pool may grow as
 * they are needed: the cache keeps the images of every one of them */
#define CACHE_ENTRIES DVBRIDGE_FEL_SURFACES_MAX

struct cache_entry {
    bool used;
    unsigned long long last; /* the import that used it last */
    struct surface_identity identity;
    EGLImage images[2];
    struct dvbridge_gl_plane planes[3];
};

struct dvbridge_dmabuf_cache {
    struct egl_entry egl; /* display NULL until the first import */
    const void *pool;     /* the hardware frames context of the frames last imported */
    unsigned long long clock;
    unsigned long reused, made;
    struct cache_entry entries[CACHE_ENTRIES];
};

static bool identify(struct surface_identity *id, const AVDRMFrameDescriptor *desc, int width, int height)
{
    memset(id, 0, sizeof(*id));
    id->nb_objects = desc->nb_objects;
    for (int i = 0; i < desc->nb_objects; ++i) {
        struct stat st;
        if (fstat(desc->objects[i].fd, &st) != 0)
            return false;
        id->dev[i] = (unsigned long long)st.st_dev;
        id->ino[i] = (unsigned long long)st.st_ino;
        id->size[i] = (unsigned long long)desc->objects[i].size;
        id->modifier[i] = (unsigned long long)desc->objects[i].format_modifier;
    }
    for (int i = 0; i < 2; ++i) {
        id->format[i] = desc->layers[i].format;
        id->object[i] = (unsigned long long)desc->layers[i].planes[0].object_index;
        id->offset[i] = (unsigned long long)desc->layers[i].planes[0].offset;
        id->pitch[i] = (unsigned long long)desc->layers[i].planes[0].pitch;
    }
    id->width = width;
    id->height = height;
    return true;
}

static void cache_drop(struct dvbridge_dmabuf_cache *cache, struct cache_entry *entry)
{
    if (entry->used)
        delete_planes(cache->egl.display, cache->egl.destroy, entry->images, entry->planes);
    memset(entry, 0, sizeof(*entry));
}

struct dvbridge_dmabuf_cache *dvbridge_dmabuf_cache_create(void)
{
    return calloc(1, sizeof(struct dvbridge_dmabuf_cache));
}

void dvbridge_dmabuf_cache_clear(struct dvbridge_dmabuf_cache *cache)
{
    if (!cache)
        return;
    for (int i = 0; i < CACHE_ENTRIES; ++i)
        cache_drop(cache, &cache->entries[i]);
    cache->pool = NULL;
}

void dvbridge_dmabuf_cache_destroy(struct dvbridge_dmabuf_cache *cache)
{
    dvbridge_dmabuf_cache_clear(cache);
    free(cache);
}

void dvbridge_dmabuf_cache_counts(const struct dvbridge_dmabuf_cache *cache, unsigned long *reused,
                                  unsigned long *made)
{
    if (reused)
        *reused = cache ? cache->reused : 0;
    if (made)
        *made = cache ? cache->made : 0;
}

bool dvbridge_dmabuf_import(struct dvbridge_dmabuf *out, const AVFrame *source)
{
    return dvbridge_dmabuf_import_cached(NULL, out, source);
}

bool dvbridge_dmabuf_import_cached(struct dvbridge_dmabuf_cache *cache, struct dvbridge_dmabuf *out,
                                   const AVFrame *source)
{
    if (!out || out->mapping || !source || source->format != AV_PIX_FMT_VAAPI ||
        !source->hw_frames_ctx || source->width < 1 || source->height < 1 ||
        source->width > DVBRIDGE_DMABUF_PICTURE_MAX_WIDTH ||
        source->height > DVBRIDGE_DMABUF_PICTURE_MAX_HEIGHT) {
        snprintf(last_error, sizeof(last_error), "frame format=%d size=%dx%d", source ? source->format : -1,
                 source ? source->width : 0, source ? source->height : 0);
        return false;
    }
    struct egl_entry egl;
    EGLDisplay display = eglGetCurrentDisplay();
    if (cache && cache->egl.display && cache->egl.display == display) {
        egl = cache->egl;
    } else {
        egl.create = (void *)eglGetProcAddress("eglCreateImageKHR");
        egl.destroy = (void *)eglGetProcAddress("eglDestroyImageKHR");
        egl.bind = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
        egl.display = display;
        egl.modifiers = false;
    }
    if (!egl.create || !egl.bind || display == EGL_NO_DISPLAY) {
        snprintf(last_error, sizeof(last_error), "egl-entry-points-or-display");
        return false;
    }
    AVHWFramesContext *hw = (void *)source->hw_frames_ctx->data;
    if (hw->sw_format != AV_PIX_FMT_P010 || hw->width < source->width || hw->height < source->height) {
        const char *name = av_get_pix_fmt_name(hw->sw_format);
        snprintf(last_error, sizeof(last_error), "surface sw_format=%s pool=%dx%d frame=%dx%d",
                 name ? name : "unknown", hw->width, hw->height, source->width, source->height);
        return false;
    }
    /* Hades: the picture at the top left of its surface: FFmpeg leaves a crop at the top or the left of a
     * hardware frame to its caller (only the right and bottom ones go into its size), and the images are
     * made from the top left (make_planes()). Such a picture is not imported, as one of another layout. */
    if (source->crop_top || source->crop_left) {
        snprintf(last_error, sizeof(last_error), "frame cropped at the top (%zu) or the left (%zu)",
                 source->crop_top, source->crop_left);
        return false;
    }
    struct dvbridge_dmabuf candidate = {.display = display, .layout = DVBRIDGE_P010};
    candidate.mapping = av_frame_alloc();
    if (!candidate.mapping) {
        snprintf(last_error, sizeof(last_error), "allocation");
        return false;
    }
    candidate.mapping->format = AV_PIX_FMT_DRM_PRIME;
    /* (vaapi: waits for the decoder to finish the surface, then exports it; done for every frame,
     * also when the images of the surface are kept) */
    if (av_hwframe_map(candidate.mapping, source, AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) < 0) {
        snprintf(last_error, sizeof(last_error), "drm-prime-map");
        goto fail;
    }
    const AVDRMFrameDescriptor *desc = (void *)candidate.mapping->data[0];
    if (!dvbridge_dmabuf_validate_p010(desc, hw->width, hw->height)) {
        describe_layout(desc);
        goto fail;
    }
    if (!cache || cache->egl.display != display) {
        const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
        egl.modifiers = extensions && strstr(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
    }
    if (cache) {
        /* Another display (not seen in Kodi, which keeps one): what was made with the one before
         * goes with it. Frames of another pool of surfaces: what the cache holds is of surfaces
         * that are gone or going. */
        if (cache->egl.display != display) {
            dvbridge_dmabuf_cache_clear(cache);
            cache->egl = egl;
        } else if (cache->pool != (const void *)hw) {
            dvbridge_dmabuf_cache_clear(cache);
        }
        cache->pool = hw;
        struct surface_identity identity;
        if (identify(&identity, desc, source->width, source->height)) {
            ++cache->clock;
            struct cache_entry *found = NULL, *room = NULL;
            for (int i = 0; i < CACHE_ENTRIES && !found; ++i) {
                struct cache_entry *entry = &cache->entries[i];
                if (entry->used && !memcmp(&entry->identity, &identity, sizeof(identity)))
                    found = entry;
                else if (!room || (room->used && (!entry->used || entry->last < room->last)))
                    room = entry;
            }
            if (!found) {
                /* the least recently used surface, if every entry has one */
                cache_drop(cache, room);
                if (!make_planes(&egl, desc, source->width, source->height, room->images, room->planes))
                    goto fail;
                room->identity = identity;
                room->used = true;
                found = room;
                ++cache->made;
            } else {
                ++cache->reused;
            }
            found->last = cache->clock;
            memcpy(candidate.planes, found->planes, sizeof(candidate.planes));
            candidate.cached = true;
            *out = candidate;
            last_error[0] = 0;
            return true;
        }
        /* (fstat() of a dma-buf does not fail: if it did, the surface is imported for this frame
         * alone, as without a cache) */
    }
    if (!make_planes(&egl, desc, source->width, source->height, candidate.images, candidate.planes))
        goto fail;
    *out = candidate;
    last_error[0] = 0;
    return true;
fail:
    dvbridge_dmabuf_release(&candidate);
    return false;
}
