/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_PROBE_H
#define DVBRIDGE_PROBE_H
/* Hades: what an access unit says of Dolby Vision before it is decoded. For a stream that no Dolby
 * Vision record declares, and for two tracks that nothing groups, the RPU in the stream is the one
 * thing that does. The RPU is taken as FFmpeg's HEVC decoder takes it (dvbridge_rpu_find_unit():
 * the last unit of type 62 that is not the first one), and its header is read as
 * ff_dovi_rpu_parse() reads it. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct dvbridge_rpu_probe {
    bool rpu;               /* an RPU of type 2 whose header could be read, sequence information
                             * included */
    bool layer;             /* units of the enhancement layer, each in a unit of type 63 (the
                             * one-track form of a dual-layer stream) */
    unsigned rpu_profile;   /* vdr_rpu_profile */
    unsigned vdr_bit_depth; /* vdr_bit_depth_minus8 + 8 */
    bool bl_full_range;     /* bl_video_full_range_flag */
    bool el_resampling;     /* el_spatial_resampling_filter_flag */
    bool residual_disabled; /* disable_residual_flag */
    /* the profile as FFmpeg guesses it from the header (ff_dovi_guess_profile_hevc()): 4, 5, 7 or
     * 8; 0 when it cannot be told */
    unsigned profile;
};

/* data: an access unit framed with a length of length_size bytes before each unit (an hvcC
 * record), or with start codes (0). out is all zeros when the access unit has no RPU, or one whose
 * header cannot be read. */
void dvbridge_rpu_probe_packet(const uint8_t *data, size_t size, int length_size,
                               struct dvbridge_rpu_probe *out);

#ifdef __cplusplus
}
#endif
#endif
