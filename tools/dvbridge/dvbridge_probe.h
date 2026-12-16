/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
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
    /* Hades: bl_bit_depth_minus8 + 8, the bit depth of the base layer that the RPU is made for */
    unsigned bl_bit_depth;
};

/* data: an access unit framed with a length of length_size bytes before each unit (an hvcC
 * record), or with start codes (0). out is all zeros when the access unit has no RPU, or one whose
 * header cannot be read. */
void dvbridge_rpu_probe_packet(const uint8_t *data, size_t size, int length_size,
                               struct dvbridge_rpu_probe *out);

/* Hades: the same of the RPU of an AV1 temporal unit: data is the payload of its ITU-T T.35
 * metadata of Dolby after the provider oriented code 0x00000800 (KODI::UTILS::AV1::
 * DolbyVisionRpuPayload()), the EMDF container that ff_dovi_rpu_parse() takes for profile 10. Its
 * header is read as that of HEVC; layer is never set (an AV1 stream has no enhancement layer), and
 * profile is FFmpeg's guess for HEVC, of which profile 10 is the AV1 form of 5 and 8
 * (CDVLayerMerge::RecordFromAv1Rpu()). out is all zeros where it has no RPU that can be read. */
void dvbridge_rpu_probe_av1(const uint8_t *data, size_t size, struct dvbridge_rpu_probe *out);

/* Hades: for the video library (CDVDFileInfo): what the RPUs of the access units of a profile 7
 * stream say of the residual of their pictures, read as the bridge reads them before it decodes
 * the enhancement layer (dvbridge_rpu_nlq_packet(), dvbridge_mel.h), with the mappings that the
 * RPUs before sent and later ones use again. Nothing is decoded. */
struct dvbridge_residual_probe;

struct dvbridge_residual_counts {
    unsigned packets;     /* access units given */
    unsigned no_residual; /* RPUs whose picture has no residual (MEL, or the residual disabled) */
    unsigned residual;    /* RPUs whose picture can carry one (FEL) */
    unsigned unread;      /* RPUs that could not be read: the bridge takes them as ones that can */
};

/* extradata: the stream's (an hvcC record frames each unit with a length; else start codes).
 * NULL where it cannot be allocated. */
struct dvbridge_residual_probe *dvbridge_residual_probe_create(const uint8_t *extradata,
                                                               size_t size);
void dvbridge_residual_probe_destroy(struct dvbridge_residual_probe *probe);
/* data: one access unit of the stream, in decoding order (after a seek, from where it went on) */
void dvbridge_residual_probe_packet(struct dvbridge_residual_probe *probe, const uint8_t *data,
                                    size_t size);
struct dvbridge_residual_counts
dvbridge_residual_probe_counts(const struct dvbridge_residual_probe *probe);

#ifdef __cplusplus
}
#endif
#endif
