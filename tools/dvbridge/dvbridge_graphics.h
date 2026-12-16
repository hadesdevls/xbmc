/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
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
};

/* false for a white outside [DVBRIDGE_GRAPHICS_WHITE_MIN, DVBRIDGE_GRAPHICS_WHITE_MAX] (or not finite) */
bool dvbridge_graphics_range_of(double white_nits, struct dvbridge_graphics_range *range);

/* The metadata (av_free() them; *size their bytes), a profile 8.1 RPU as dvbridge_profile81_metadata() makes it
 * (an identity mapping, which nothing composes: the frame is drawn by the caller), with scene_refresh_flag as
 * given: 1 for the first frame of graphics with these metadata. NULL where dvbridge_graphics_range_of() is false. */
AVDOVIMetadata *dvbridge_graphics_metadata(double white_nits, bool scene_refresh, size_t *size);

#ifdef __cplusplus
}
#endif
#endif
