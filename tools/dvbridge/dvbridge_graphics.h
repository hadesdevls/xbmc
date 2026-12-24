/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_GRAPHICS_H
#define DVBRIDGE_GRAPHICS_H
/* Hades: the Dolby Vision metadata of a frame of graphics alone, without a picture: Kodi's menus sent in the
 * Dolby Vision transport while no video plays (videoscreen.hadesdvmenus). The frame is the GUI, an SDR picture
 * (sRGB, BT.709) made PQ in BT.2020 with its white at white_nits, as Kodi composes its GUI over HDR video (the
 * same LUTs, GuiCompositeShaderGLES), over black. It goes out in the converted transport (BT.2020 YCbCr, limited
 * range, 12 bits: dvbridge_dv_metadata() with source false), with metadata that describe that static picture and
 * nothing else (ETSI GS CCM 001 V1.1.1, 6.2):
 *  - the colour of the header: that of the converted transport, written by the serializer (BT.2020 YCbCr in
 *    limited range at 12 bits, PQ, the RGB to LMS of BT.2020): the representation the frame is packed in;
 *  - the source display (source_min_PQ, source_max_PQ; ST 2086 in 6.2.2): the display the GUI is made for. Its
 *    white is the GUI's white, at least 100 cd/m2 (L1_MAX_PQ_MIN_VALUE of dovi_tool for content mapping v2.9,
 *    PQ code 2081: SDR's reference white); its black is that of the GUI, 0 cd/m2, written as dovi_tool and
 *    dvbridge_profile81_metadata() write a black of at most 0.001 cd/m2: code 7;
 *  - one level 1 block: CCM 001 6.2.2 infers a missing one from the source display (min_PQ = source_min_PQ,
 *    max_PQ = source_max_PQ, avg_PQ = (source_min_PQ + source_max_PQ) / 2). The serializer needs one, and that is
 *    what is written: the range the GUI can take, and nothing measured. The average is then kept within what
 *    dovi_tool keeps a level 1 block of content mapping v2.9 within (819 to max - 1);
 *  - the level 5 block of the whole raster, which the serializer makes (offsets 0);
 *  - no trims (level 2), no level 4, no content mapping v4.0 blocks: the GUI has no grade for a target display.
 * The same bytes for every frame of the same white: the display maps the menus the same way whatever they show.
 * Level 6 (the static metadata, which the tunnel does not carry) has the source display and no MaxCLL/MaxFALL. */
#include <stdbool.h>
#include <stddef.h>

#include <libavutil/dovi_meta.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The whites the GUI can have: hadesguiwhite from 25 to 300 % of 203 cd/m2 */
#define DVBRIDGE_GRAPHICS_WHITE_MIN 50.75
#define DVBRIDGE_GRAPHICS_WHITE_MAX 609.0

/* What dvbridge_graphics_metadata() writes, as 12-bit PQ codes (code12(), as the rest of the bridge: x 4095) */
struct dvbridge_graphics_range {
    unsigned source_min, source_max;
    unsigned min, max, avg; /* the level 1 block */
    unsigned white;         /* PQ code of the GUI's white itself */
    /* an SDR video expanded to HDR under the GUI (dvbridge_graphics_range_expanded()): the knee of its curve and the
     * top that the GUI's white goes to (dvbridge_brighter_code(y, knee, white, top) of dvbridge_gl_pack.h); 0 0: none */
    unsigned knee, top;
};

/* false for a white outside [DVBRIDGE_GRAPHICS_WHITE_MIN, DVBRIDGE_GRAPHICS_WHITE_MAX] (or not finite) */
bool dvbridge_graphics_range_of(double white_nits, struct dvbridge_graphics_range *range);

/* The metadata (av_free() them; *size their bytes), a profile 8.1 RPU as dvbridge_profile81_metadata() makes it
 * (an identity mapping, which nothing composes: the frame is drawn by the caller), with scene_refresh_flag as
 * given: 1 for the first frame of graphics with these metadata. NULL where dvbridge_graphics_range_of() is false. */
AVDOVIMetadata *dvbridge_graphics_metadata(double white_nits, bool scene_refresh, size_t *size);

/* Hades: the frame of graphics with an SDR video under the GUI that is expanded to HDR, a choice that is not the most
 * faithful (videoscreen.hadesdvsdrexpand). The video is converted as the GUI is (its white at the GUI's white), and
 * its luma is then taken up by the curve of more brightness of a scene whose brightest is the GUI's white and whose
 * average is that of the level 1 block above (dvbridge_brighter_curve_of() of dvbridge_gl_pack.h; midtones: the
 * mid-tones too), on a display whose peak is peak_pq (12-bit PQ; 0: not known); the GUI drawn over it is not. The
 * metadata then describe that picture: the source display from black to the top T (the display the expanded picture
 * is made for), and the level 1 block above taken through the curve (the minimum and the average as the pixels are,
 * the maximum T). false for a white that dvbridge_graphics_range_of() refuses; where the curve takes nothing up, the
 * range of dvbridge_graphics_range_of() (top 0) and why in *why (NULL where it does). */
bool dvbridge_graphics_range_expanded(double white_nits, bool midtones, unsigned peak_pq,
                                      struct dvbridge_graphics_range *range, const char **why);
/* Hades: the same, with the curve's shape: where it starts (start, cd/m2) and the percent of its rise held back
 * (held), as dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h takes them; 0, 0: the range of
 * dvbridge_graphics_range_expanded(), bit for bit */
#define DVBRIDGE_GRAPHICS_RANGE_SHAPED 1
bool dvbridge_graphics_range_expanded_shaped(double white_nits, bool midtones, int start, int held, unsigned peak_pq,
                                             struct dvbridge_graphics_range *range, const char **why);

/* Hades: the 12-bit PQ code of a luminance (cd/m2, within 0 to 10000), as the codes of a range are made: the peak of
 * the display that an SDR video under the GUI is expanded to in Dolby Vision Low-Latency (the peak of its target) */
unsigned dvbridge_graphics_pq_code(double nits);

/* ... the metadata of a range of dvbridge_graphics_range_of() or dvbridge_graphics_range_expanded() for that white
 * (dvbridge_graphics_metadata() is this with the range of dvbridge_graphics_range_of()) */
AVDOVIMetadata *dvbridge_graphics_metadata_of(const struct dvbridge_graphics_range *range, double white_nits,
                                              bool scene_refresh, size_t *size);

#ifdef __cplusplus
}
#endif
#endif
