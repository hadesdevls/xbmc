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

/* Hades: the picture for output as HDR10 mapped to the display it goes to, for displays that map
 * HDR10 poorly (projectors above all). Off (the default): the picture as it was mastered, which
 * the display maps; nothing of this is used. On: libplacebo's own tone mapping (the BT.2390 EETF,
 * or its spline) guided scene by scene by the level 1 metadata of the picture (the maximum and the
 * average of the shot, in PQ), and its perceptual gamut mapping, to the peak and the gamut of the
 * display, with nothing above that peak. The black of the source is kept (that of the display is
 * not known). How the tones below the peak change depends on the curve; and libplacebo lowers a
 * whole shot a little when its brightest is above the peak (to a virtual target between the two),
 * more when its average is bright too. The creative trims of the metadata (levels 2 and 8) are not
 * applied: how Dolby's display management applies them is not public. */
enum dvbridge_hdr10_gamut {
    DVBRIDGE_HDR10_GAMUT_BT2020 = 0,
    DVBRIDGE_HDR10_GAMUT_P3_D65 = 1,
    DVBRIDGE_HDR10_GAMUT_BT709 = 2,
};
enum dvbridge_hdr10_curve {
    DVBRIDGE_HDR10_CURVE_SPLINE = 0, /* libplacebo's default tone mapping */
    DVBRIDGE_HDR10_CURVE_BT2390 = 1, /* the EETF of ITU-R BT.2390 */
};
#define DVBRIDGE_HDR10_PEAK_MIN 10.0f
#define DVBRIDGE_HDR10_PEAK_MAX 10000.0f
struct dvbridge_hdr10_mapping {
    bool enabled;
    float peak;                      /* of the display, cd/m2 */
    enum dvbridge_hdr10_gamut gamut; /* of the display, inside the BT.2020 signal */
    enum dvbridge_hdr10_curve curve;
    /* The gamut of the mastering display, when its metadata gives it (the HDR10 metadata of the
     * stream): where the colours of the picture can be at all. CIE 1931 xy of red, green, blue
     * and white. Not known: the BT.2020 of the signal. */
    bool source_known;
    float source_xy[8];
};
/* A mapping that dvbridge_render_hdr10_mapping() takes: off, or on with values it can use. */
bool dvbridge_hdr10_mapping_valid(const struct dvbridge_hdr10_mapping *m);
/* The primaries and white (CIE 1931 xy: red, green, blue, white) of a display gamut. */
bool dvbridge_hdr10_gamut_xy(enum dvbridge_hdr10_gamut gamut, float xy[8]);
/* What an HDR10 output is told of a picture mapped to the display (m on): the display's peak as
 * the maximum of the mastering display and as MaxCLL (nothing brighter is sent), the black of the
 * source as dvbridge_hdr10_static() gives it (black is not mapped), MaxFALL not known (the
 * mapping changes the average of each frame, which is not measured). The primaries to send are
 * those of m->gamut (dvbridge_hdr10_gamut_xy()). False where dvbridge_hdr10_static() is, or for a
 * mapping that is off or not valid. */
bool dvbridge_hdr10_static_mapped(struct dvbridge_hdr10_static *out, const void *metadata,
                                  size_t bytes, const struct dvbridge_hdr10_mapping *m);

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
