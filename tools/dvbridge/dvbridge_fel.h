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
 * packets afterwards says here where that 0 has gone, before the packets that have it. The
 * times of the base packets before a change are forgotten: they were on another scale. */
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
#endif
