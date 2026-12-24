/*
 *  From the Dolby Vision module (dvbridge) of CroqueMr's Dolby Vision fork of LibreELEC
 *  (kodi-9990-native-dv, and kodi-9993-fel-presentation-pairing of R0.2.1-opt1), whose author
 *  offers his original contributions under GPL-2.0-or-later (CB1/docs/GPL2-MIGRATION.md and
 *  ADAPTER-MIGRATION.md of github.com/CroqueMr/libreelec-x86-DV).
 *  Changes: Copyright (C) 2026 Hades.
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_FEL_H
#define DVBRIDGE_FEL_H
#include <libavcodec/avcodec.h>
#include <stdbool.h>

struct dvbridge_fel;
/* Single decoder-thread owner. Returned frames retain their hardware surface. */
struct dvbridge_fel *dvbridge_fel_create(const AVCodecParameters *parameters, AVRational time_base);
void dvbridge_fel_destroy(struct dvbridge_fel *fel);
void dvbridge_fel_reset(struct dvbridge_fel *fel);
/* picture: the base layer produced a picture in this call (after a failed open, the decoder is
 * opened again after a number of base pictures). */
bool dvbridge_fel_device(struct dvbridge_fel *fel, AVBufferRef *device, bool picture);
bool dvbridge_fel_submit(struct dvbridge_fel *fel, const AVPacket *packet);
bool dvbridge_fel_drain(struct dvbridge_fel *fel);
/* 1: exact pair, 0: need input, 2: discard preroll, -1: missing pair / failure,
 * 3 (Hades): the enhancement access unit of this base picture was not decoded because its RPU says
 * that the layer carries no residual (MEL, dvbridge_mel.h): the picture goes out without the layer,
 * and nothing of it changes. The frame has no picture; it carries, as side data, what the decoder
 * would have attached to the enhancement picture: the RPU of its access unit as coded, with the
 * metadata of that RPU (from the base picture that brought it, dvbridge_fel_base_metadata()), for
 * dvbridge_fel_layer_metadata(). 0 is also the answer while that base picture is still to come.
 * 4 (Hades): such a frame for a base picture that needs its layer, whose enhancement access unit
 * was not decoded: its RPU can carry a residual and the layer, not decoded, waited for its next
 * random-access picture to start at again, or it is a leading picture of the one it started at,
 * whose picture does not come. It goes out without the layer, as with 2, with that metadata.
 * Also, where the answer would be 2, for a base picture whose enhancement access unit the module
 * knows (the stream gave its time, or it was given to the decoder, or its place was known once
 * the layer started): with the RPU of that access unit, as coded, and the metadata that the base
 * decoder made of it (dvbridge_fel_base_metadata()). So a base picture that goes out without its
 * enhancement picture has the metadata it has with it, also where the layers are coded in
 * different picture order and the RPU carried with the base picture is the one of another
 * picture. 0 is also the answer while that access unit, or the base picture that brought its
 * RPU, may still come (dvbridge_fel_base_picture()); 2, with the RPU carried with the base
 * picture, where the module does not know it.
 * Hades: exact to the unit of the time base; in a stream that gives the times of its
 * enhancement pictures (DVBRIDGE_FEL_LAYER_TIME), to the half millisecond that a time may lose
 * on its way here. In such a stream 2 is also the answer for a base picture whose enhancement
 * picture was not decoded (the decoder gives its pictures in the order of their times, so one
 * of a later time that waits says so), and for one of the time that stands for 0 when two base
 * packets had it (dvbridge_fel_time_zero(): what a reader makes of the times before the start
 * of a file): the layer goes on, the picture goes out without it.
 * The frame of an exact pair carries, as side data, the Dolby Vision metadata of the access unit
 * of the enhancement picture, with the RPU as coded when that access unit had one. */
int dvbridge_fel_take(struct dvbridge_fel *fel, int64_t pts, AVFrame **frame);
/* Hades: whether a base picture takes the Dolby Vision metadata that the enhancement picture
 * it is paired with brings. An RPU travels in the access unit of an enhancement picture and is
 * the metadata of that picture. FFmpeg's base-layer decoder attaches it to the base picture of
 * the same packet, which is another picture when the two layers are coded in different picture
 * order. The base picture takes it when the enhancement picture has an RPU of its own and that
 * is not the RPU the base picture came with (base_rpu, as coded; NULL when it had none of its
 * own). This compares the coded RPUs. To choose the final reading, including
 * mappings inherited from earlier packets, use dvbridge_fel_picture_metadata().
 * coded, parsed: the RPU of the enhancement picture as coded and as parsed, or NULL when it has
 * none of its own. */
bool dvbridge_fel_layer_metadata(const AVFrame *enhancement, const uint8_t *base_rpu,
                                 size_t base_size, const AVFrameSideData **coded,
                                 const AVFrameSideData **parsed);
/* The final choice also takes the base decoder's reading for this picture. */
bool dvbridge_fel_picture_metadata(const struct dvbridge_fel *f, const AVFrame *enhancement,
                                   const uint8_t *base_rpu, size_t base_size,
                                   const uint8_t *base_metadata, size_t metadata_size,
                                   const AVFrameSideData **coded, const AVFrameSideData **parsed);
bool dvbridge_fel_failed(const struct dvbridge_fel *fel);
/* Decoder reached EOF and no enhancement surface remains to pair. */
bool dvbridge_fel_exhausted(const struct dvbridge_fel *fel);
/* Why the enhancement layer failed, for the log: a static string, or (Hades) one of the module's own that stays until
 * the module is next reset or destroyed. */
const char *dvbridge_fel_reason(const struct dvbridge_fel *fel);
/* Hades: the surfaces of the enhancement layer. Each picture its decoder makes holds a surface of the pool of that
 * decoder until nothing holds the picture any more: the decoder (its reference pictures, and those it has not given
 * yet), the module's queue (pictures that wait for their base pictures) and the pictures on their way to the screen
 * with their base pictures (the renderer holds a few). A fixed pool whose surfaces are all held has none for the next
 * picture, which then cannot be decoded: the module says so (dvbridge_fel_reason(): "no free surface for the
 * enhancement layer: ..."), and the layer starts again as after any failure. The most surfaces any pool of the layer
 * may have (nvidia-vaapi-driver's limit for a decoder context).
 * The pool is a fixed one of DVBRIDGE_FEL_SURFACES_MAX with nvidia-vaapi-driver, and one that grows as surfaces are
 * needed with any other driver; either way an enhancement access unit is not decoded while the layer holds
 * DVBRIDGE_FEL_SURFACES_MAX surfaces (DVBRIDGE_FEL_WAITS_FOR_SURFACES): it waits, as when the module's queue is full,
 * until a picture gives one back. So the renderer's cache of the images of the layer's surfaces (dvbridge_dmabuf.c)
 * has room for every surface of the layer. */
#define DVBRIDGE_FEL_SURFACES_MAX 32
#define DVBRIDGE_FEL_WAITS_FOR_SURFACES 1
struct dvbridge_fel_surfaces {
    unsigned live;      /* held now */
    unsigned peak;      /* held at most at once, since the stream was opened */
    unsigned pool;      /* the size of the fixed pool of the decoder; 0 for a pool that grows as surfaces are
                           needed, or none yet */
    unsigned none_free; /* pictures of the layer that found no free surface */
    unsigned uncounted; /* pictures whose surface could not be counted (live and peak are low by as many) */
    unsigned limit;     /* the most the layer holds: an access unit waits while it holds as many */
    unsigned waits;     /* access units that waited for a surface to be given back */
    unsigned synced;    /* calls to vaSyncSurface before reuse that took more than 0.1 ms */
};
void dvbridge_fel_surface_counts(const struct dvbridge_fel *fel, struct dvbridge_fel_surfaces *out);
/* Status counts are separate from elapsed time. Preserve the layout of dvbridge_fel_surfaces. */
struct dvbridge_fel_sync {
    unsigned decode_errors;
    unsigned other_errors;
    int last_other;
};
void dvbridge_fel_sync_counts(const struct dvbridge_fel *fel, struct dvbridge_fel_sync *out);
/* Enhancement packets discarded while waiting for a random-access point since the last reset. */
unsigned dvbridge_fel_preroll_packets(const struct dvbridge_fel *fel);
/* Enhancement pictures whose picture order differed from the base picture carrying them, and
 * the time of the first one (stream time base of the codec). */
unsigned dvbridge_fel_order_mismatches(const struct dvbridge_fel *fel, int64_t *first_pts);
/* Hades: the key, in the strings metadata of a packet, of the presentation time of its
 * enhancement access unit: "<difference to the presentation time of the packet> <numerator>
 * <denominator>", the last two being the time base of the difference. A stream that came in two
 * tracks has it (CDVLayerMerge::LAYER_TIME, the same text). Its pictures are paired by that time
 * and not by picture order, and the layer starts at any of its random-access pictures instead
 * of one that both layers share. An access unit without a time in such a stream is not
 * decoded. When the stream says nothing of the time of an access unit whose packet has its own
 * time, again and again, the stream is paired by picture order from then on, which pairs
 * those. */
#define DVBRIDGE_FEL_LAYER_TIME "dvbridge_layer_time"
/* The value for an access unit that has a time which could not be passed on: a hole in the
 * layer, and not a sign of a stream to pair by picture order
 * (CDVLayerMerge::LAYER_TIME_UNUSABLE). */
#define DVBRIDGE_FEL_LAYER_TIME_UNUSABLE "-"
/* The pictures of the stream are being paired by those times. */
bool dvbridge_fel_timed(const struct dvbridge_fel *fel);
/* Enhancement access units that had no time in a stream that gives them. */
unsigned dvbridge_fel_untimed(const struct dvbridge_fel *fel);
/* The time, as the base packets bring it, of what the reader of the stream gives as time 0; it
 * is 0 until this is called. A reader may give 0 for many times (Kodi's does, for every time in
 * the half second before the start time of a file), and a caller that moves the times of the
 * packets afterwards says here where that 0 has gone, before the packets that have it.
 * Hades: it moves them where the times of the stream go back (the next clip of a disc), so that
 * every time after that place is later than all of the ones before it (CDVPairingTime of
 * DVPairingTime.h). The layer goes on through it: the base pictures from before the place are
 * still asked for, by their times. */
void dvbridge_fel_time_zero(struct dvbridge_fel *fel, int64_t zero);
/* The base decoder was flushed (a seek): no picture of a base packet from before it is asked
 * for any more, and what is known of the times of those packets is forgotten.
 * dvbridge_fel_reset() alone does not forget that base packets had the time that stands for 0:
 * when only the layer starts again, for a failure of its own, the pictures of those packets are
 * still to come out of the base decoder, and a time that two of them have is the time of no
 * picture whatever happened to the layer in between. */
void dvbridge_fel_base_flushed(struct dvbridge_fel *fel);
/* Base pictures that dvbridge_fel_take() sent out without the layer in a stream paired by its
 * times: because their enhancement picture was not decoded (the count returned), and because
 * their time was the one that stands for 0 and another base packet had it too (*ambiguous). */
unsigned dvbridge_fel_passed(const struct dvbridge_fel *fel, unsigned *ambiguous);
/* Hades: the enhancement layer is not decoded while the RPUs of the stream say that it carries no
 * residual (MEL; dvbridge_mel.h says when). */
struct dvbridge_fel_layer_skip {
    unsigned not_needed;      /* base pictures that dvbridge_fel_take() answered with 3 */
    unsigned wanted;          /* and with 2, their RPU being one that can carry a residual */
    unsigned decoded;         /* enhancement access units given to the decoder */
    unsigned not_decoded;     /* and not */
    unsigned stops, resumes;  /* times the layer stopped being decoded, and started again */
    const char *kept;         /* why the layer is decoded for good in this stream, or NULL */
};
void dvbridge_fel_layer_skip_counts(const struct dvbridge_fel *fel,
                                    struct dvbridge_fel_layer_skip *out);
/* Hades: a base picture came out of the base decoder with this RPU (as coded: the side data
 * AV_FRAME_DATA_DOVI_RPU_BUFFER) and this metadata parsed from it (AV_FRAME_DATA_DOVI_METADATA):
 * carrier is the original PTS of the packet carrying that RPU. Its enhancement
 * picture can be presented with a different base picture. */
void dvbridge_fel_base_metadata(struct dvbridge_fel *fel, int64_t carrier, const uint8_t *coded,
                                size_t coded_size, const uint8_t *parsed, size_t parsed_size);
/* Hades: a base picture came out of the base decoder, at this time (each one, before
 * dvbridge_fel_base_metadata() for it): the base decoder gives its pictures in the order they are
 * presented, so the module knows which base pictures are still to come. */
void dvbridge_fel_base_picture(struct dvbridge_fel *fel, int64_t pts);
/* Hades: the same, saying whether the base picture came with its coded RPU (AV_FRAME_DATA_DOVI_RPU_BUFFER, which
 * FFmpeg attaches only with an RPU it read). One whose packet brought an RPU that the module read as far as its NLQ,
 * and that came without it, says that FFmpeg could not read the rest of that RPU, and forgot every mapping it had:
 * the module's reader forgets them too, and the layer is decoded for good in that stream (dvbridge_mel.h). */
void dvbridge_fel_base_picture_rpu(struct dvbridge_fel *fel, int64_t pts, bool coded);
/* Hades: an enhancement picture that comes without the coded RPU of its access unit (its decoder could not read it,
 * or did not see the earlier RPU whose mapping it uses) takes the base decoder's reading of that RPU
 * (dvbridge_fel_base_metadata()), and dvbridge_fel_take() waits (0) while the base picture that brought it is still
 * to come. For the log: */
#define DVBRIDGE_FEL_RPUS 1
struct dvbridge_fel_rpus {
    unsigned read;            /* RPUs of the base packets that the module read */
    unsigned use_prev;        /* of them, those that use a mapping an earlier one sent */
    unsigned compressed;      /* and those with compressed metadata */
    unsigned layer_from_base; /* paired enhancement pictures that took the base decoder's reading of their RPU */
    unsigned layer_none;      /* ... that could not (it had none): they keep the RPU carried with their base picture */
    unsigned layer_differ;    /* paired pictures whose RPU the two decoders read differently */
    unsigned lost;            /* RPUs that the module read and the base decoder could not */
};
void dvbridge_fel_rpu_counts(const struct dvbridge_fel *fel, struct dvbridge_fel_rpus *out);
/* Hades: for a base picture that goes out without its enhancement picture for a reason of the
 * caller (it is late, the base layer ended, the layer starts again): 1, with a frame such as an
 * answer 4 of dvbridge_fel_take() carries, when the module knows the enhancement access unit of
 * the picture of time pts and the metadata that the base decoder made of its RPU; 0 otherwise. It
 * never waits. */
int dvbridge_fel_layer_rpu(struct dvbridge_fel *fel, int64_t pts, AVFrame **frame);
/* Hades, for the log: base pictures that went out without their enhancement picture with the RPU of
 * their own enhancement access unit (answers 4 of dvbridge_fel_take() that are not of a MEL, and
 * dvbridge_fel_layer_rpu()). */
unsigned dvbridge_fel_own_rpus(const struct dvbridge_fel *fel);
/* Hades, for the log: the times that the layer started, by picture order, at a random-access
 * picture of its own whose place was counted from one of the base layer (where the base layer
 * reorders its pictures, or the two layers do not have theirs in the same packets with the same
 * picture order count). */
unsigned dvbridge_fel_ranked(const struct dvbridge_fel *fel);
/* Hades, for the log: a stream of one track, paired by picture order, whose layer comes some packets after the base
 * pictures of its numbers from a place on (fewer than 0: before them): a file that joined two clips whose layers had
 * not the same number of pictures. The packets it is late by at the last such place; 0 for a stream without one. */
struct dvbridge_fel_lateness {
    unsigned places;   /* where that changes, as far as the stream was played */
    unsigned repeated; /* access units of the layer that repeated a picture, and were passed over */
    int64_t first_pts, last_pts; /* the times of the packets of the first place and of the last one */
};
int dvbridge_fel_late(const struct dvbridge_fel *fel, struct dvbridge_fel_lateness *out);
/* Hades, for the log: what the layer met since it last started to wait for a picture to start at (since the last
 * dvbridge_fel_reset(), with dvbridge_fel_preroll_packets()) */
struct dvbridge_fel_wait {
    unsigned unreadable; /* enhancement access units whose picture order could not be read */
    unsigned layer_keys; /* random-access pictures of the layer */
    unsigned base_keys;  /* by picture order, random-access pictures of the base layer */
    unsigned counted;    /* by picture order, random-access pictures of the layer whose place was counted */
    unsigned given_up;   /* ... and the count given up (a packet without one picture of each layer, a place that
                            could not be read in time) */
};
void dvbridge_fel_wait_counts(const struct dvbridge_fel *fel, struct dvbridge_fel_wait *out);
#endif
