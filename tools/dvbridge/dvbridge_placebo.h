/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVBRIDGE_PLACEBO_H
#define DVBRIDGE_PLACEBO_H
#include <stdbool.h>
#include <stddef.h>
#include <libplacebo/colorspace.h>

struct dvbridge_color {
    struct pl_color_space color;
    struct pl_color_repr repr;
    struct pl_dovi_metadata dovi;
};

/* Hades: what an HDR10 output says of a picture reconstructed with this metadata, which is the
 * picture as it was mastered. From the level 6 block when the metadata has one. Without it, the
 * luminance range of the source as the metadata gives it, and the light levels not known.
 * Every value fits the 16 bits it has in the HDMI infoframe. */
struct dvbridge_hdr10_static {
    bool level6;            /* taken from a level 6 block */
    unsigned max_luminance; /* of the mastering display, cd/m2: 1 to 10000 */
    unsigned min_luminance; /* ... in 0.0001 cd/m2: at most 65535 */
    unsigned max_cll;       /* cd/m2, at most 10000; 0: not known */
    unsigned max_fall;      /* cd/m2, at most max_cll when that is known; 0: not known */
};
bool dvbridge_hdr10_static(struct dvbridge_hdr10_static *out, const void *metadata, size_t bytes);

/* Output owns its mapping; do not copy it without rebinding repr.dovi.
 * Hades: metadata without extension blocks (no display management) is mapped too: the picture can
 * be reconstructed, and only native output needs those blocks (dvbridge_dv_readable()).
 * A FEL picture (NLQ active) without its paired enhancement layer is refused, unless
 * residual_omitted is given (Hades): it is then mapped with the base-layer reshaping alone and
 * *residual_omitted is set, for a caller that counts such pictures while the decoder
 * resynchronizes the layer. */
bool dvbridge_map_color(struct dvbridge_color *out, const void *metadata,
                       size_t bytes, bool enhancement_layer_paired, bool *residual_omitted);
#endif
