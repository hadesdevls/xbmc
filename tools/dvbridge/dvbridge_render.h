/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVBRIDGE_RENDER_H
#define DVBRIDGE_RENDER_H
#include <libplacebo/renderer.h>
#include "dvbridge_core.h"

struct dvbridge_renderer;
/* log: where libplacebo reports why a render or a GPU object failed (may be NULL). */
struct dvbridge_renderer *dvbridge_renderer_create(pl_gpu gpu, pl_log log);
void dvbridge_renderer_destroy(struct dvbridge_renderer *renderer);
void dvbridge_renderer_reset(struct dvbridge_renderer *renderer);

/* Produces an intermediate PQ RGB image, not a scanout-ready DV frame. */
bool dvbridge_render_rgb(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                        const void *metadata, size_t bytes, double pts, double el_pts,
                        struct dvbridge_geometry geometry);
/* Optional full-raster, overlay-free fast path. The caller owns an exact RGBA8
 * linear target; all other layouts keep the separate full-precision path. */
bool dvbridge_render_packed(struct dvbridge_renderer *renderer, const struct pl_frame *source,
                           const void *metadata, size_t bytes, double pts, double el_pts,
                           struct dvbridge_geometry geometry, pl_tex target, bool flip_y);
pl_tex dvbridge_render_texture(const struct dvbridge_renderer *renderer);
const struct dvbridge_candidate *dvbridge_render_candidate(const struct dvbridge_renderer *renderer);
bool dvbridge_render_commit(struct dvbridge_renderer *renderer);
/* Hades: the last prepared picture is FEL drawn without its residual (no enhancement picture). */
bool dvbridge_render_residual_omitted(const struct dvbridge_renderer *renderer);
/* Hades: what the packed render, or the other one, does with the area outside the active
 * picture. 0: written with the rest (the last render had none, was scaled or was of the other
 * kind, or it is turned off). 1: written before the reconstruction in the last render. 2: no
 * longer written before it by this renderer, because its renders failed with that and not
 * without it. */
int dvbridge_render_early_mask(const struct dvbridge_renderer *renderer, bool packed);
/* Hades: whether the area outside the active picture may be written before the reconstruction
 * (the default). Turned off to measure on hardware what it saves, and by the host test. */
void dvbridge_render_allow_early_mask(struct dvbridge_renderer *renderer, bool allow);
#endif
