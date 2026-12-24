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
#ifndef DVBRIDGE_GL_FRAME_H
#define DVBRIDGE_GL_FRAME_H
#include <libavutil/pixfmt.h>
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>

enum dvbridge_gl_layout {
    DVBRIDGE_NV12, DVBRIDGE_P010, DVBRIDGE_P012, DVBRIDGE_P016,
    DVBRIDGE_YUV420P10, DVBRIDGE_YUV444P10,
    /* Hades: three 8-bit planes of 4:2:0 in GL_R8 textures (CLinuxRendererGLES, for the upscalers) */
    DVBRIDGE_YUV420P,
};
struct dvbridge_gl_plane {
    unsigned texture;
    int width, height;
};
struct dvbridge_gl_frame {
    pl_gpu gpu;
    struct pl_frame frame;
};
/* Current GL context required. The decoder retains ownership of all textures.
 * chroma_location: where the samples of the subsampled planes are, as the decoder gives it for
 * the picture (AVFrame::chroma_location); unspecified is taken as "left", the default of HEVC and
 * of libplacebo. Without it the planes were taken as centred between the luma samples, which is
 * not where an HEVC stream has them: half a luma pixel off horizontally, and also vertically for
 * the "top left" of UHD Blu-ray. For an enhancement layer the renderer places the chroma planes on
 * the base layer's chroma grid instead, as Dolby Vision composes the layers. */
#define DVBRIDGE_GL_FRAME_CHROMA 1
bool dvbridge_gl_frame_import(struct dvbridge_gl_frame *out, pl_gpu gpu,
                             enum dvbridge_gl_layout layout, int width, int height,
                             const struct dvbridge_gl_plane planes[3],
                             enum AVChromaLocation chroma_location);
void dvbridge_gl_frame_release(struct dvbridge_gl_frame *frame);
#endif
