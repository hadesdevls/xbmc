/* SPDX-License-Identifier: GPL-3.0-or-later */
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
/* 1: exact pair, 0: need input, 2: discard preroll, -1: missing pair / failure.
 * The frame of an exact pair carries, as side data, the Dolby Vision metadata of the access unit
 * of the enhancement picture, with the RPU as coded when that access unit had one. */
int dvbridge_fel_take(struct dvbridge_fel *fel, int64_t pts, AVFrame **frame);
/* Hades: whether a base picture takes the Dolby Vision metadata that the enhancement picture
 * it is paired with brings. An RPU travels in the access unit of an enhancement picture and is
 * the metadata of that picture. FFmpeg's base-layer decoder attaches it to the base picture of
 * the same packet, which is another picture when the two layers are coded in different picture
 * order. The base picture takes it when the enhancement picture has an RPU of its own and that
 * is not the RPU the base picture came with (base_rpu, as coded; NULL when it had none of its
 * own). The same RPU changes nothing: that is every picture of a stream whose layers share
 * their picture order.
 * coded, parsed: the RPU of the enhancement picture as coded and as parsed, or NULL when it has
 * none of its own. */
bool dvbridge_fel_layer_metadata(const AVFrame *enhancement, const uint8_t *base_rpu,
                                 size_t base_size, const AVFrameSideData **coded,
                                 const AVFrameSideData **parsed);
bool dvbridge_fel_failed(const struct dvbridge_fel *fel);
/* Decoder reached EOF and no enhancement surface remains to pair. */
bool dvbridge_fel_exhausted(const struct dvbridge_fel *fel);
/* Why the enhancement layer failed (static string), for the log. */
const char *dvbridge_fel_reason(const struct dvbridge_fel *fel);
/* Enhancement packets discarded while waiting for a random-access point since the last reset. */
unsigned dvbridge_fel_preroll_packets(const struct dvbridge_fel *fel);
/* Enhancement pictures whose picture order differed from the base picture carrying them, and
 * the time of the first one (stream time base of the codec). */
unsigned dvbridge_fel_order_mismatches(const struct dvbridge_fel *fel, int64_t *first_pts);
#endif
