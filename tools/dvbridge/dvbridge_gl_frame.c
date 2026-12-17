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
/* Map native decoded planes to renderer textures while preserving layout and bit depth. */
#include "dvbridge_limits.h"
#include "dvbridge_gl_frame.h"
#include <GLES3/gl3.h>
#include <libplacebo/utils/libav.h>
#include <string.h>

void dvbridge_gl_frame_release(struct dvbridge_gl_frame *frame)
{
    if (!frame)
        return;
    for (int i = 0; i < frame->frame.num_planes; ++i)
        pl_tex_destroy(frame->gpu, &frame->frame.planes[i].texture);
    memset(frame, 0, sizeof(*frame));
}

bool dvbridge_gl_frame_import(struct dvbridge_gl_frame *out, pl_gpu gpu,
                             enum dvbridge_gl_layout layout, int width, int height,
                             const struct dvbridge_gl_plane planes[3],
                             enum AVChromaLocation chroma_location)
{
    if (!out || !gpu || !planes || width <= 0 || width > DVBRIDGE_SOURCE_MAX_WIDTH ||
        height <= 0 || height > DVBRIDGE_SOURCE_MAX_HEIGHT)
        return false;
    /* Refuse to overwrite live wrappers. Initialize to zero before first import. */
    if (out->gpu)
        return false;
    int depth, shift, storage;
    bool planar = false, subsampled = true;
    switch (layout) {
    case DVBRIDGE_NV12: depth = storage = 8; shift = 0; break;
    case DVBRIDGE_P010: depth = 10; storage = 16; shift = 6; break;
    case DVBRIDGE_P012: depth = 12; storage = 16; shift = 4; break;
    case DVBRIDGE_P016: depth = storage = 16; shift = 0; break;
    case DVBRIDGE_YUV420P10: depth = 10; storage = 16; shift = 0; planar = true; break;
    case DVBRIDGE_YUV420P: depth = storage = 8; shift = 0; planar = true; break;
    case DVBRIDGE_YUV444P10:
        depth = 10; storage = 16; shift = 0; planar = true; subsampled = false; break;
    default: return false;
    }
    struct dvbridge_gl_frame candidate = {.gpu = gpu};
    candidate.frame.num_planes = planar ? 3 : 2;
    candidate.frame.crop = (pl_rect2df){0, 0, width, height};
    candidate.frame.repr.bits = (struct pl_bit_encoding){
        .sample_depth = storage, .color_depth = depth, .bit_shift = shift};
    /* Hades: each plane in a texture of its own size in the picture, not a larger one. A texture larger than
     * its picture (a surface of a decoder's pool, aligned to the blocks of the codec) holds rows and columns
     * that are not of the picture, and every pass that reads at an edge of it read them: the composer of ETSI
     * GS CCM 001 and libplacebo's scalers replicate the edge of the texture, where the clause and the picture
     * have their last sample; and an enhancement layer whose texture was not half the base layer's was
     * composed by libplacebo's reshaping instead. Measured on Mesa's zink with fidbench, both layers in
     * textures 64 samples wider and 8 taller than their pictures: the transport of every picture changed,
     * the source transport, the converted one and the reshaping, at 4K and at 1080p. The layers that Kodi
     * imports are of their pictures' sizes (CVaapi2Texture::Import(), dvbridge_dmabuf.c); anything else is
     * not imported. */
    for (int i = 0; i < candidate.frame.num_planes; ++i) {
        int pw = i && subsampled ? (width + 1) / 2 : width;
        int ph = i && subsampled ? (height + 1) / 2 : height;
        if (!planes[i].texture || planes[i].width != pw || planes[i].height != ph)
            goto fail;
        int components = !planar && i == 1 ? 2 : 1;
        int format = storage == 8 ? (components == 2 ? GL_RG8 : GL_R8) :
                                   (components == 2 ? 0x822C : 0x822A); /* RG16/R16 */
        struct pl_plane *plane = &candidate.frame.planes[i];
        plane->texture = pl_opengl_wrap(gpu, pl_opengl_wrap_params(
            .texture = planes[i].texture, .target = GL_TEXTURE_2D,
            .iformat = format, .width = pw, .height = ph));
        if (!plane->texture || !plane->texture->params.sampleable)
            goto fail;
        plane->components = components;
        plane->component_mapping[0] = i;
        if (components == 2)
            plane->component_mapping[1] = 2;
    }
    /* Hades: the place of the chroma samples, as an offset of the subsampled planes (libplacebo
     * takes them centred without one). A plane that is not subsampled (4:4:4) gets none. The
     * chroma planes of an enhancement layer get theirs from the base layer when the two are
     * drawn (align_layer_chroma() in dvbridge_render.c). */
    pl_frame_set_chroma_location(&candidate.frame, pl_chroma_from_av(chroma_location));
    *out = candidate;
    return true;
fail:
    dvbridge_gl_frame_release(&candidate);
    return false;
}
