/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Split and hardware-decode the enhancement layer; pair surfaces by exact presentation time. */
#include "dvbridge_fel.h"
#include <libavcodec/bsf.h>
#include <libavutil/hwcontext.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define QUEUE_MAX 32
#define PACKET_BYTES_MAX (64u * 1024u * 1024u)
#define MAP_MAX (QUEUE_MAX * 2)
/* nvidia-vaapi-driver gives a decoder context at most 32 surfaces and fails the decode of any
 * further surface for the rest of the context; a larger pool is never used safely. */
#define SURFACES_MAX 32
/* Base pictures between two attempts to open an enhancement decoder that failed to open. */
#define OPEN_RETRY_PICTURES 240
/* Independently coded layers can have different decode
 * order and IDR boundaries. Use FFmpeg's HEVC parser rather than assigning
 * the BL packet timestamp blindly to the encapsulated EL access unit. */
struct picture_order {
    AVCodecParserContext *parser;
    AVCodecContext *context;
    int64_t offset, maximum;
    bool seen;
};

static bool picture_identity(struct picture_order *order, const AVPacket *packet, int64_t *identity)
{
    uint8_t *output;
    int output_size;
    order->parser->output_picture_number = INT_MIN;
    int used = av_parser_parse2(order->parser, order->context, &output, &output_size,
                               packet->data, packet->size, packet->pts, packet->dts, packet->pos);
    int poc = order->parser->output_picture_number;
    if (used != packet->size || output_size <= 0 || poc == INT_MIN)
        return false;
    if (order->seen && poc == 0 && order->parser->key_frame == 1) {
        if (order->maximum == INT64_MAX)
            return false;
        order->offset = order->maximum + 1;
    }
    if (poc > 0 && order->offset > INT64_MAX - poc)
        return false;
    *identity = order->offset + poc;
    if (!order->seen || *identity > order->maximum)
        order->maximum = *identity;
    order->seen = true;
    return true;
}

/* HEVC unit type of a Dolby Vision RPU */
#define RPU_UNIT 62

/* As dovi_split frames what it gives: a length of this many bytes before every unit when the
 * enhancement layer has an hvcC configuration, start codes (0) otherwise. */
static int unit_length_size(const uint8_t *data, int size)
{
    return data && size >= 23 && data[0] == 1 ? (data[21] & 3) + 1 : 0;
}

/* Whether a split packet holds a unit of the enhancement layer, that is, any unit but an RPU. */
static bool has_layer_unit(const AVPacket *packet, int length_size)
{
    const uint8_t *data = packet->data, *end = data + packet->size;
    if (length_size) {
        while (end - data > length_size) {
            size_t length = 0;
            for (int i = 0; i < length_size; ++i)
                length = length << 8 | *data++;
            if (!length || length > (size_t)(end - data))
                return true; /* damaged: for the parser to judge, as before */
            if ((data[0] >> 1 & 0x3f) != RPU_UNIT)
                return true;
            data += length;
        }
        return false;
    }
    /* The filter writes 00 00 00 01 before every unit, and no unit contains that. */
    for (; end - data >= 5; ++data)
        if (!data[0] && !data[1] && !data[2] && data[3] == 1 &&
            (data[4] >> 1 & 0x3f) != RPU_UNIT)
            return true;
    return false;
}

/* An RPU as coded, without the zero bytes that may follow a unit in a byte stream. */
static size_t rpu_length(const uint8_t *data, size_t size)
{
    while (size && !data[size - 1])
        --size;
    return size;
}

bool dvbridge_fel_layer_metadata(const AVFrame *enhancement, const uint8_t *base_rpu,
                                 size_t base_size, const AVFrameSideData **coded,
                                 const AVFrameSideData **parsed)
{
    *coded = *parsed = NULL;
    if (!enhancement)
        return false;
    const AVFrameSideData *c = av_frame_get_side_data(enhancement, AV_FRAME_DATA_DOVI_RPU_BUFFER);
    const AVFrameSideData *p = av_frame_get_side_data(enhancement, AV_FRAME_DATA_DOVI_METADATA);
    /* FFmpeg attaches the last parsed RPU again to a picture whose access unit carried none,
     * without the coded one: that is not an RPU of this picture. */
    if (!c || !p)
        return false;
    *coded = c;
    *parsed = p;
    size_t own = base_rpu ? rpu_length(base_rpu, base_size) : 0;
    size_t layer = rpu_length(c->data, c->size);
    return own != layer || (own && memcmp(base_rpu, c->data, own) != 0);
}

struct dvbridge_fel {
    AVBSFContext *split;
    int layer_length_size; /* unit_length_size() of the packets split gives */
    AVCodecContext *decoder;
    AVPacket *packets[QUEUE_MAX];
    AVFrame *frames[QUEUE_MAX];
    unsigned num_packets, num_frames;
    size_t packet_bytes;
    bool opened, failed, draining, sent_eof, eof;
    struct picture_order base_order, enhancement_order;
    int64_t packet_order[QUEUE_MAX];
    struct { int64_t order, pts; } times[MAP_MAX];
    unsigned num_times;
    bool synchronizing;
    int64_t anchor_pts;
    unsigned preroll_packets;
    const char *reason; /* why the enhancement layer failed, for the log */
    unsigned order_mismatches; /* EL pictures whose order differs from the carrying BL picture */
    int64_t first_mismatch_pts;
    AVRational time_base;
    unsigned open_wait; /* base pictures to wait before opening the decoder again */
};

static enum AVPixelFormat hardware_format(AVCodecContext *ctx, const enum AVPixelFormat *formats)
{
    bool found = false;
    for (; *formats != AV_PIX_FMT_NONE; ++formats)
        found |= *formats == AV_PIX_FMT_VAAPI;
    if (!found || !ctx->hw_device_ctx)
        return AV_PIX_FMT_NONE;
    AVBufferRef *frames = NULL;
    if (avcodec_get_hw_frames_parameters(ctx, ctx->hw_device_ctx, AV_PIX_FMT_VAAPI, &frames) < 0)
        return AV_PIX_FMT_NONE;
    AVHWFramesContext *hw = (void *)frames->data;
    hw->initial_pool_size += QUEUE_MAX + 4;
    if (hw->initial_pool_size > SURFACES_MAX)
        hw->initial_pool_size = SURFACES_MAX; /* an exhausted pool fails a decode: resynchronized */
    if (av_hwframe_ctx_init(frames) < 0) {
        av_buffer_unref(&frames);
        return AV_PIX_FMT_NONE;
    }
    av_buffer_unref(&ctx->hw_frames_ctx);
    ctx->hw_frames_ctx = frames;
    return AV_PIX_FMT_VAAPI;
}

static void clear_queues(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < f->num_packets; ++i)
        av_packet_free(&f->packets[i]);
    for (unsigned i = 0; i < f->num_frames; ++i)
        av_frame_free(&f->frames[i]);
    f->num_packets = f->num_frames = 0;
    f->packet_bytes = 0;
    f->failed = f->draining = f->sent_eof = f->eof = false;
    f->num_times = 0;
    f->reason = NULL;
}

void dvbridge_fel_reset(struct dvbridge_fel *f)
{
    if (!f)
        return;
    clear_queues(f);
    f->synchronizing = true;
    f->anchor_pts = AV_NOPTS_VALUE;
    f->preroll_packets = 0;
    struct picture_order *orders[] = {&f->base_order, &f->enhancement_order};
    for (unsigned i = 0; i < 2; ++i) {
        struct picture_order *order = orders[i];
        av_parser_close(order->parser);
        order->parser = av_parser_init(AV_CODEC_ID_HEVC);
        if (order->parser)
            order->parser->flags = PARSER_FLAG_COMPLETE_FRAMES;
        else
            f->failed = true;
        order->offset = order->maximum = 0;
        order->seen = false;
    }
    if (f->split)
        av_bsf_flush(f->split);
    if (f->opened)
        avcodec_flush_buffers(f->decoder);
}

void dvbridge_fel_destroy(struct dvbridge_fel *f)
{
    if (!f)
        return;
    clear_queues(f);
    av_parser_close(f->base_order.parser);
    av_parser_close(f->enhancement_order.parser);
    avcodec_free_context(&f->base_order.context);
    avcodec_free_context(&f->enhancement_order.context);
    avcodec_free_context(&f->decoder);
    av_bsf_free(&f->split);
    free(f);
}

struct dvbridge_fel *dvbridge_fel_create(const AVCodecParameters *p, AVRational time_base)
{
    if (!p || p->codec_id != AV_CODEC_ID_HEVC || time_base.num <= 0 || time_base.den <= 0)
        return NULL;
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    if (!codec)
        return NULL;
    struct dvbridge_fel *f = calloc(1, sizeof(*f));
    if (!f)
        return NULL;
    f->synchronizing = true;
    f->anchor_pts = AV_NOPTS_VALUE;
    f->time_base = time_base;
    /* Hades: the RPU stays with the enhancement access unit (el_rpu), and the decoder attaches
     * it to the enhancement picture: it is the metadata of that picture, which is not the base
     * picture of the same packet when the layers are coded in different picture order. */
    if (av_bsf_list_parse_str("dovi_split=mode=el_rpu", &f->split) < 0 ||
        avcodec_parameters_copy(f->split->par_in, p) < 0)
        goto fail;
    f->split->time_base_in = time_base;
    if (av_bsf_init(f->split) < 0)
        goto fail;
    f->layer_length_size = unit_length_size(f->split->par_out->extradata,
                                           f->split->par_out->extradata_size);
    f->decoder = avcodec_alloc_context3(codec);
    if (!f->decoder || avcodec_parameters_to_context(f->decoder, f->split->par_out) < 0)
        goto fail;
    f->decoder->pkt_timebase = time_base;
    f->decoder->get_format = hardware_format;
    f->decoder->thread_count = 1;
    struct picture_order *orders[] = {&f->base_order, &f->enhancement_order};
    const AVCodecParameters *parameters[] = {p, f->split->par_out};
    for (unsigned i = 0; i < 2; ++i) {
        orders[i]->parser = av_parser_init(AV_CODEC_ID_HEVC);
        orders[i]->context = avcodec_alloc_context3(NULL);
        if (!orders[i]->parser || !orders[i]->context ||
            avcodec_parameters_to_context(orders[i]->context, parameters[i]) < 0)
            goto fail;
        orders[i]->parser->flags = PARSER_FLAG_COMPLETE_FRAMES;
    }
    return f;
fail:
    dvbridge_fel_destroy(f);
    return NULL;
}

static bool receive_frames(struct dvbridge_fel *f)
{
    while (f->num_frames < QUEUE_MAX) {
        AVFrame *frame = av_frame_alloc();
        if (!frame)
            return false;
        int result = avcodec_receive_frame(f->decoder, frame);
        if (result < 0) {
            av_frame_free(&frame);
            if (result == AVERROR_EOF)
                f->eof = true;
            return result == AVERROR(EAGAIN) || result == AVERROR_EOF;
        }
        /* This timestamp was mapped from HEVC picture order before decoding,
         * not borrowed from the BL packet carrying this EL access unit. */
        if (frame->pts == AV_NOPTS_VALUE)
            frame->pts = frame->best_effort_timestamp;
        if (frame->format != AV_PIX_FMT_VAAPI || frame->pts == AV_NOPTS_VALUE) {
            av_frame_free(&frame);
            return false;
        }
        for (unsigned i = 0; i < f->num_frames; ++i) {
            if (f->frames[i]->pts == frame->pts) {
                av_frame_free(&frame);
                return false;
            }
        }
        f->frames[f->num_frames++] = frame;
    }
    return true;
}

static bool pump(struct dvbridge_fel *f)
{
    if (f->failed)
        return false;
    if (!f->opened)
        return true;
    if (!receive_frames(f))
        goto fail;
    while (f->num_packets && f->num_frames < QUEUE_MAX) {
        AVPacket *packet = f->packets[0];
        unsigned match = 0;
        while (match < f->num_times && f->times[match].order != f->packet_order[0])
            ++match;
        if (match == f->num_times) {
            if (f->draining) {
                f->reason = "an enhancement picture has no base picture at the end of the stream";
                goto fail;
            }
            break; /* A reference EL picture can precede its corresponding BL. */
        }
        packet->pts = f->times[match].pts;
        packet->dts = AV_NOPTS_VALUE;
        int result = avcodec_send_packet(f->decoder, packet);
        if (result == AVERROR(EAGAIN))
            break;
        if (result < 0)
            goto fail;
        --f->num_times;
        memmove(f->times + match, f->times + match + 1,
                (f->num_times - match) * sizeof(*f->times));
        f->packet_bytes -= packet->size;
        av_packet_free(&packet);
        --f->num_packets;
        memmove(f->packets, f->packets + 1, f->num_packets * sizeof(*f->packets));
        memmove(f->packet_order, f->packet_order + 1, f->num_packets * sizeof(*f->packet_order));
        if (!receive_frames(f))
            goto fail;
    }
    if (f->draining && !f->num_packets && !f->sent_eof && f->num_frames < QUEUE_MAX) {
        int result = avcodec_send_packet(f->decoder, NULL);
        if (result != AVERROR(EAGAIN)) {
            if (result < 0 && result != AVERROR_EOF)
                goto fail;
            f->sent_eof = true;
        }
        if (!receive_frames(f))
            goto fail;
    }
    return true;
fail:
    if (!f->reason)
        f->reason = "enhancement decoder error";
    f->failed = true;
    return false;
}

/* A fresh decoder context on the device: a context whose opening failed cannot be opened again. */
static bool open_decoder(struct dvbridge_fel *f, AVBufferRef *device)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    avcodec_free_context(&f->decoder);
    f->decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    if (!f->decoder || avcodec_parameters_to_context(f->decoder, f->split->par_out) < 0)
        return false;
    f->decoder->pkt_timebase = f->time_base;
    f->decoder->get_format = hardware_format;
    f->decoder->thread_count = 1;
    f->decoder->hw_device_ctx = av_buffer_ref(device);
    return f->decoder->hw_device_ctx && avcodec_open2(f->decoder, codec, NULL) >= 0;
}

bool dvbridge_fel_device(struct dvbridge_fel *f, AVBufferRef *device, bool picture)
{
    if (!f || !device || ((AVHWDeviceContext *)device->data)->type != AV_HWDEVICE_TYPE_VAAPI)
        return false;
    if (f->opened && f->decoder->hw_device_ctx && f->decoder->hw_device_ctx->data == device->data)
        return pump(f);
    /* First use, or the base layer's decoder was set up again on another device (a new
     * sequence): the enhancement decoder follows it, from the next common random-access point. */
    if (f->open_wait) {
        if (picture)
            --f->open_wait;
        f->reason = "the enhancement decoder could not be opened";
        f->failed = true;
        return false;
    }
    if (f->opened) {
        dvbridge_fel_reset(f);
        f->opened = false;
    }
    if (!open_decoder(f, device)) {
        f->open_wait = OPEN_RETRY_PICTURES;
        f->reason = "the enhancement decoder could not be opened";
        f->failed = true;
        return false;
    }
    f->opened = true;
    return pump(f);
}


bool dvbridge_fel_submit(struct dvbridge_fel *f, const AVPacket *packet)
{
    if (!f || !packet || f->failed || f->draining || packet->size <= 0 ||
        packet->pts == AV_NOPTS_VALUE)
        return false;
    int64_t base_identity;
    if (f->num_times == MAP_MAX) {
        f->reason = "too many base pictures wait for their enhancement pictures";
        goto fail;
    }
    if (!picture_identity(&f->base_order, packet, &base_identity)) {
        f->reason = "the base-layer picture order could not be parsed";
        goto fail;
    }
    for (unsigned i = 0; i < f->num_times; ++i)
        if (f->times[i].order == base_identity) {
            f->reason = "two base pictures have the same picture order";
            goto fail;
        }
    f->times[f->num_times].order = base_identity;
    f->times[f->num_times++].pts = packet->pts;
    AVPacket *copy = av_packet_clone(packet);
    if (!copy)
        goto fail;
    int result = av_bsf_send_packet(f->split, copy);
    av_packet_free(&copy);
    if (result < 0)
        goto fail;
    while (true) {
        copy = av_packet_alloc();
        if (!copy)
            goto fail;
        result = av_bsf_receive_packet(f->split, copy);
        if (result < 0) {
            av_packet_free(&copy);
            if (result == AVERROR(EAGAIN))
                return pump(f);
            goto fail;
        }
        /* Hades: an access unit without enhancement units still gives its RPU now. That is
         * no enhancement picture: as when the filter gave nothing for it, its base picture goes
         * out without the layer. */
        if (!has_layer_unit(copy, f->layer_length_size)) {
            av_packet_free(&copy);
            continue;
        }
        if (f->num_packets == QUEUE_MAX || copy->size <= 0 ||
            (size_t)copy->size > PACKET_BYTES_MAX - f->packet_bytes ||
            !picture_identity(&f->enhancement_order, copy, &f->packet_order[f->num_packets])) {
            av_packet_free(&copy);
            f->reason = "the enhancement queue is full or its picture order could not be parsed";
            goto fail;
        }
        if (f->synchronizing) {
            const AVCodecParserContext *bp = f->base_order.parser;
            const AVCodecParserContext *ep = f->enhancement_order.parser;
            bool common_key = bp->key_frame == 1 && ep->key_frame == 1 &&
                              bp->output_picture_number == ep->output_picture_number;
            /* A non-reordered BL gives the IDR packet an unambiguous display
             * time. Never use this shortcut for a BL with reordered pictures. */
            bool el_idr = ep->key_frame == 1 && ep->output_picture_number == 0 &&
                          f->base_order.context->has_b_frames == 0;
            if (!common_key && !el_idr) {
                av_packet_free(&copy);
                f->num_times = 0;
                /* Hades: no bound; the base pictures meanwhile go out without the layer. */
                ++f->preroll_packets;
                continue;
            }
            f->enhancement_order.offset = base_identity - ep->output_picture_number;
            f->enhancement_order.maximum = base_identity;
            f->packet_order[f->num_packets] = base_identity;
            f->anchor_pts = packet->pts;
            f->synchronizing = false;
        }
        else if (f->packet_order[f->num_packets] != base_identity) {
            /* evidence for the log: the layers are not coded in the same picture order */
            if (!f->order_mismatches++)
                f->first_mismatch_pts = packet->pts;
        }
        f->packet_bytes += copy->size;
        f->packets[f->num_packets++] = copy;
    }
fail:
    if (!f->reason)
        f->reason = "the enhancement layer could not be split";
    f->failed = true;
    return false;
}

bool dvbridge_fel_drain(struct dvbridge_fel *f)
{
    if (!f)
        return false;
    /* Hades: nothing of the enhancement layer to drain; the remaining base pictures go out
     * without it (EOF cannot supply the missing random-access picture). */
    if (f->synchronizing)
        return true;
    f->draining = true;
    return pump(f);
}

int dvbridge_fel_take(struct dvbridge_fel *f, int64_t pts, AVFrame **frame)
{
    if (!f || !frame || *frame || pts == AV_NOPTS_VALUE || !pump(f))
        return -1;
    if (f->synchronizing || (f->anchor_pts != AV_NOPTS_VALUE && pts < f->anchor_pts))
        return 2; /* Preroll before a recoverable EL picture, not a substitute. */
    for (unsigned i = 0; i < f->num_frames;) {
        AVFrame *candidate = f->frames[i];
        if (candidate->pts > pts) {
            ++i;
            continue;
        }
        --f->num_frames;
        memmove(f->frames + i, f->frames + i + 1,
                (f->num_frames - i) * sizeof(*f->frames));
        if (candidate->pts == pts) {
            *frame = candidate;
            return 1;
        }
        av_frame_free(&candidate);
    }
    /* A later decoded EL frame does not prove the requested one is missing.
     * Keep bounded lookahead and never substitute a neighbouring surface. */
    return f->eof || f->num_frames == QUEUE_MAX ? -1 : 0;
}

bool dvbridge_fel_failed(const struct dvbridge_fel *f)
{
    return !f || f->failed;
}

bool dvbridge_fel_exhausted(const struct dvbridge_fel *f)
{
    return f && !f->failed && f->eof && !f->num_frames && !f->num_packets;
}

const char *dvbridge_fel_reason(const struct dvbridge_fel *f)
{
    return f && f->reason ? f->reason : "unknown";
}

unsigned dvbridge_fel_preroll_packets(const struct dvbridge_fel *f)
{
    return f ? f->preroll_packets : 0;
}

unsigned dvbridge_fel_order_mismatches(const struct dvbridge_fel *f, int64_t *first_pts)
{
    if (!f)
        return 0;
    if (first_pts)
        *first_pts = f->first_mismatch_pts;
    return f->order_mismatches;
}
