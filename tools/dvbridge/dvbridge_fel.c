/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Split and hardware-decode the enhancement layer; pair surfaces by exact presentation time. */
#include "dvbridge_fel.h"
#include "dvbridge_mel.h"
#include <libavcodec/bsf.h>
#include <libavutil/dict.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mathematics.h>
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
/* Hades: in a stream that gives the times of its enhancement access units, more of them without
 * one than UNTIMED_MAX, with never UNTIMED_CLEAR in a row that have one in between: the stream is
 * paired by picture order from then on. A few are holes in the layer; many are a stream that
 * times only some of its access units, which picture order pairs and times do not. Only those
 * count that picture order would pair: the packet has its own time, and the stream says nothing
 * of the time of its enhancement access unit. */
#define UNTIMED_MAX 8
#define UNTIMED_CLEAR 240
/* Seconds between the presentation times of the two layers of a packet; more is no time
 * (CDVLayerMerge::MAX_LAYER_APART). */
#define LAYER_APART_MAX 10
/* The times of this many base packets are kept, to know a time that two of them had. */
#define BASE_TIMES_MAX MAP_MAX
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

/* Hades: an RPU as coded, without its unit header and the zero bytes after it (rpu_length()) */
struct dvbridge_fel_rpu {
    uint8_t *data;
    size_t size;
};
/* the base pictures whose metadata is kept for a picture whose enhancement access unit is not
 * decoded (dvbridge_fel_base_metadata()): more than the base decoder holds back, and than the
 * pictures between an access unit and the base picture it is presented with */
#define RING_MAX 32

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
    /* Hades: DVBRIDGE_FEL_LAYER_TIME. The time that the stream gave each queued access unit,
     * and whether the pictures are paired by those times. */
    int64_t packet_time[QUEUE_MAX];
    bool timed;
    bool order_only;   /* too many access units came without a time: by picture order for good */
    int64_t tolerance; /* of a time that was converted on its way here */
    int64_t apart_max; /* LAYER_APART_MAX in the time base */
    unsigned untimed;  /* access units without a time while timed: not decoded */
    unsigned untimed_recent, timed_run; /* for UNTIMED_MAX and UNTIMED_CLEAR */
    /* The times of the last base packets, and whether two of them had the time that stands for
     * 0 (dvbridge_fel_time_zero()): a time that two packets had is not the time of one
     * picture. */
    int64_t base_pts[BASE_TIMES_MAX];
    unsigned next_base_pts;
    int64_t zero;
    bool zero_twice;
    /* base pictures that went out without the layer by an answer 2 of dvbridge_fel_take() that
     * only a stream paired by its times gets: their enhancement picture was not decoded, or
     * their time was not theirs alone */
    unsigned passed_missing, passed_ambiguous;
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
    /* Hades: the layer is not decoded while the RPUs say that it carries no residual (MEL;
     * dvbridge_mel.h). The RPU of each base packet is read as the base decoder reads it
     * (base_length_size: its framing, as unit_length_size()), and each enhancement access unit
     * that is queued has a verdict (packet_need) and the RPU that the enhancement decoder would
     * attach to its picture, as coded (packet_rpu). One that is not decoded leaves a mark of its
     * time with that RPU (skipped), which answers for its base picture (dvbridge_fel_take()) with
     * what the base decoder made of the same RPU (ring: the RPUs of the last base pictures, as
     * coded, with their metadata; dvbridge_fel_base_metadata()). */
    int base_length_size;
    struct dvbridge_rpu_nlq rpu;
    struct dvbridge_layer_need need;
    uint8_t packet_need[QUEUE_MAX];
    struct dvbridge_fel_rpu packet_rpu[QUEUE_MAX];
    struct { int64_t pts; uint8_t need; struct dvbridge_fel_rpu rpu; } skipped[MAP_MAX];
    unsigned num_skipped;
    struct { struct dvbridge_fel_rpu coded; AVBufferRef *parsed; } ring[RING_MAX];
    unsigned next_ring;
    /* fed: the decoder was given access units since it was opened or flushed; stopping: it was
     * given its end, so that it gives what it holds before the layer stops being decoded;
     * stopped: and it has given it all; resume: the next access unit that is decoded starts the
     * layer again */
    bool fed, stopping, stopped, resume;
    bool marked; /* a mark was made since the layer last started */
    unsigned not_needed, wanted;  /* base pictures that went out with a mark, by its kind */
    unsigned decoded, not_decoded; /* enhancement access units given to the decoder, and not */
};

/* Hades: whether two times are the same but for what a time may lose on its way here. */
static bool same_time(int64_t a, int64_t b, int64_t tolerance)
{
    return (a > b ? (uint64_t)a - (uint64_t)b : (uint64_t)b - (uint64_t)a) <= (uint64_t)tolerance;
}

/* Hades: the times of the base packets that have come are forgotten. zero_too: also that any
 * of them had the time that stands for 0; else one that had it counts on, and so does that two
 * had it (dvbridge_fel_base_flushed()). */
static void forget_base_times(struct dvbridge_fel *f, bool zero_too)
{
    bool zero = false;
    for (unsigned i = 0; i < BASE_TIMES_MAX; ++i) {
        zero |= f->base_pts[i] != AV_NOPTS_VALUE &&
                same_time(f->base_pts[i], f->zero, f->tolerance);
        f->base_pts[i] = AV_NOPTS_VALUE;
    }
    f->next_base_pts = 0;
    if (zero_too)
        f->zero_twice = false;
    else if (zero)
        f->base_pts[f->next_base_pts++] = f->zero;
}

/* Hades: takes the time of a base packet among those of the last ones, and returns whether one of
 * them had it. When it is the time that stands for 0, that is remembered (zero_twice). */
static bool note_base_time(struct dvbridge_fel *f, int64_t pts)
{
    if (pts == AV_NOPTS_VALUE)
        return false;
    bool again = false;
    for (unsigned i = 0; i < BASE_TIMES_MAX && !again; ++i)
        again = f->base_pts[i] != AV_NOPTS_VALUE && same_time(pts, f->base_pts[i], f->tolerance);
    f->base_pts[f->next_base_pts++ % BASE_TIMES_MAX] = pts;
    if (again && same_time(pts, f->zero, f->tolerance))
        f->zero_twice = true;
    return again;
}

/* A decimal number of at most max; *text is left at what follows it. */
static bool parse_number(const char **text, int64_t max, int64_t *value)
{
    const char *p = *text;
    int64_t v = 0;
    if (*p < '0' || *p > '9')
        return false;
    for (; *p >= '0' && *p <= '9'; ++p) {
        if (v > (max - (*p - '0')) / 10)
            return false;
        v = v * 10 + (*p - '0');
    }
    *text = p;
    *value = v;
    return true;
}

/* "<difference> <numerator> <denominator>": decimal, one space between them, nothing else. */
static bool parse_layer_time(const char *text, int64_t *difference, AVRational *base)
{
    int64_t magnitude, num, den;
    const bool negative = *text == '-';
    if (negative)
        ++text;
    if (!parse_number(&text, INT64_MAX, &magnitude) || *text != ' ')
        return false;
    ++text;
    if (!parse_number(&text, INT_MAX, &num) || *text != ' ')
        return false;
    ++text;
    if (!parse_number(&text, INT_MAX, &den) || *text || !num || !den)
        return false;
    *difference = negative ? -magnitude : magnitude;
    *base = (AVRational){(int)num, (int)den};
    return true;
}

/* Hades: the presentation time of the enhancement access unit of a packet, when the stream
 * gives it (DVBRIDGE_FEL_LAYER_TIME); AV_NOPTS_VALUE otherwise.
 * said: the packet has the entry, whatever is in it: the stream times this access unit. When
 * the time is not usable (DVBRIDGE_FEL_LAYER_TIME_UNUSABLE), the access unit is a hole in the
 * layer and no sign of a stream that leaves the times of its access units out. */
static int64_t layer_time(const struct dvbridge_fel *f, const AVPacket *packet, bool *said)
{
    size_t size = 0;
    AVDictionary *dictionary = NULL;
    int64_t time = AV_NOPTS_VALUE;
    *said = false;
    if (f->order_only)
        return time;
    const uint8_t *data = av_packet_get_side_data(packet, AV_PKT_DATA_STRINGS_METADATA, &size);
    if (data && av_packet_unpack_dictionary(data, size, &dictionary) >= 0) {
        const AVDictionaryEntry *entry = av_dict_get(dictionary, DVBRIDGE_FEL_LAYER_TIME, NULL, 0);
        int64_t difference;
        AVRational base;
        *said = entry != NULL;
        if (entry && packet->pts != AV_NOPTS_VALUE &&
            parse_layer_time(entry->value, &difference, &base)) {
            /* av_rescale_q() gives INT64_MIN for what does not fit */
            int64_t apart = av_rescale_q(difference, base, f->time_base);
            if (apart >= -f->apart_max && apart <= f->apart_max &&
                (apart >= 0 ? packet->pts <= INT64_MAX - apart : packet->pts >= INT64_MIN - apart))
                time = packet->pts + apart;
        }
    }
    av_dict_free(&dictionary);
    return time;
}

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

/* Hades: the metadata of the last base pictures, forgotten */
static void forget_ring(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < RING_MAX; ++i) {
        av_freep(&f->ring[i].coded.data);
        f->ring[i].coded.size = 0;
        av_buffer_unref(&f->ring[i].parsed);
    }
    f->next_ring = 0;
}

static void clear_queues(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < f->num_packets; ++i) {
        av_packet_free(&f->packets[i]);
        av_freep(&f->packet_rpu[i].data);
    }
    for (unsigned i = 0; i < f->num_skipped; ++i)
        av_freep(&f->skipped[i].rpu.data);
    for (unsigned i = 0; i < f->num_frames; ++i)
        av_frame_free(&f->frames[i]);
    f->num_packets = f->num_frames = 0;
    f->packet_bytes = 0;
    f->failed = f->draining = f->sent_eof = f->eof = false;
    f->num_times = 0;
    f->reason = NULL;
    f->num_skipped = 0;
    f->fed = f->stopping = f->stopped = f->resume = f->marked = false;
}

void dvbridge_fel_reset(struct dvbridge_fel *f)
{
    if (!f)
        return;
    clear_queues(f);
    f->synchronizing = true;
    f->anchor_pts = AV_NOPTS_VALUE;
    f->preroll_packets = 0;
    forget_base_times(f, false);
    /* Hades: the layer starts again at a random-access picture, decoded or not by its RPU */
    dvbridge_layer_need_restart(&f->need);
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
    forget_ring(f);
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
    f->tolerance = av_rescale_q(1, (AVRational){1, 2000}, time_base); /* half a millisecond */
    f->apart_max = av_rescale_q(LAYER_APART_MAX, (AVRational){1, 1}, time_base);
    if (f->apart_max < 0) /* a time base in which it does not fit */
        f->apart_max = INT64_MAX;
    forget_base_times(f, true);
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
    /* Hades: the framing of the base packets, which the filter and the base decoder read from
     * the same configuration */
    f->base_length_size = unit_length_size(p->extradata, p->extradata_size);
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
            /* Hades: the end that was given because the layer stops being decoded is not the
             * end of the layer */
            if (result == AVERROR_EOF && f->stopping)
                f->stopped = true;
            else if (result == AVERROR_EOF)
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
        /* Hades: by times from the stream, the same but for what a time may lose on its way */
        for (unsigned i = 0; i < f->num_frames; ++i) {
            if (same_time(f->frames[i]->pts, frame->pts, f->timed ? f->tolerance : 0)) {
                av_frame_free(&frame);
                f->reason = "two enhancement pictures have the same time";
                return false;
            }
        }
        f->frames[f->num_frames++] = frame;
    }
    return true;
}

/* Hades: a mark of the time pts for an access unit that is not decoded, which takes its RPU */
static void add_mark(struct dvbridge_fel *f, int64_t pts, uint8_t need,
                     struct dvbridge_fel_rpu *rpu)
{
    if (f->num_skipped == MAP_MAX) {
        av_freep(&f->skipped[0].rpu.data);
        --f->num_skipped;
        memmove(f->skipped, f->skipped + 1, f->num_skipped * sizeof(*f->skipped));
    }
    f->skipped[f->num_skipped].pts = pts;
    f->skipped[f->num_skipped].need = need;
    f->skipped[f->num_skipped++].rpu = *rpu;
    *rpu = (struct dvbridge_fel_rpu){0};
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
        /* Hades: an access unit that the stream gave its time has it; any other one takes the
         * time of the base picture of its picture order. */
        const bool timed = f->packet_time[0] != AV_NOPTS_VALUE;
        while (!timed && match < f->num_times && f->times[match].order != f->packet_order[0])
            ++match;
        if (!timed && match == f->num_times) {
            if (f->draining) {
                f->reason = "an enhancement picture has no base picture at the end of the stream";
                goto fail;
            }
            break; /* A reference EL picture can precede its corresponding BL. */
        }
        const int64_t pts = timed ? f->packet_time[0] : f->times[match].pts;
        if (f->packet_need[0] != DVBRIDGE_LAYER_DECODE) {
            /* Hades: not decoded (dvbridge_mel.h). What the decoder holds comes out first: it
             * was given access units that come before this random-access picture in decoding
             * order, whose pictures are presented before it, and nothing else will make it give
             * them. Then the access unit leaves the mark of its time. */
            if (f->fed && !f->stopped) {
                if (!f->stopping) {
                    int result = avcodec_send_packet(f->decoder, NULL);
                    if (result == AVERROR(EAGAIN))
                        break;
                    if (result < 0 && result != AVERROR_EOF)
                        goto fail;
                    f->stopping = true;
                }
                if (!receive_frames(f))
                    goto fail;
                if (!f->stopped)
                    break; /* its pictures fill the queue: once they are taken */
            }
            add_mark(f, pts, f->packet_need[0], &f->packet_rpu[0]);
            f->resume = true;
            f->marked = true;
            ++f->not_decoded;
        } else {
            if (f->resume) {
                /* Hades: the layer is decoded again from this random-access picture on. The
                 * decoder starts again (it gave all it held), and a base picture presented before
                 * this one that has no mark of its own goes out without the layer, as before
                 * the picture that a layer starts at after a seek: its leading pictures, which a
                 * decoder that starts at it does not give. */
                if (f->stopping && !f->stopped) {
                    if (!receive_frames(f))
                        goto fail;
                    if (!f->stopped)
                        break;
                }
                if (f->stopping)
                    avcodec_flush_buffers(f->decoder);
                f->fed = f->stopping = f->stopped = f->resume = false;
                f->anchor_pts = timed && pts >= INT64_MIN + f->tolerance ? pts - f->tolerance : pts;
            } else if (f->marked && f->anchor_pts != AV_NOPTS_VALUE && pts < f->anchor_pts &&
                       f->packet_rpu[0].size) {
                /* Hades: a leading picture of the random-access picture that the layer started
                 * again at: it refers to pictures that were not decoded, so its picture does not
                 * come (as after a seek) and it goes out without the layer; with the metadata of
                 * its own access unit (a mark, which answers before that). */
                struct dvbridge_fel_rpu copy = {av_memdup(f->packet_rpu[0].data,
                                                          f->packet_rpu[0].size),
                                                f->packet_rpu[0].size};
                if (copy.data)
                    add_mark(f, pts, DVBRIDGE_LAYER_WANTED, &copy);
            }
            packet->pts = pts;
            packet->dts = AV_NOPTS_VALUE;
            int result = avcodec_send_packet(f->decoder, packet);
            if (result == AVERROR(EAGAIN))
                break;
            if (result < 0)
                goto fail;
            f->fed = true;
            ++f->decoded;
            av_freep(&f->packet_rpu[0].data);
        }
        if (!timed) {
            --f->num_times;
            memmove(f->times + match, f->times + match + 1,
                    (f->num_times - match) * sizeof(*f->times));
        }
        f->packet_bytes -= packet->size;
        av_packet_free(&packet);
        --f->num_packets;
        memmove(f->packets, f->packets + 1, f->num_packets * sizeof(*f->packets));
        memmove(f->packet_order, f->packet_order + 1, f->num_packets * sizeof(*f->packet_order));
        memmove(f->packet_time, f->packet_time + 1, f->num_packets * sizeof(*f->packet_time));
        memmove(f->packet_need, f->packet_need + 1, f->num_packets * sizeof(*f->packet_need));
        memmove(f->packet_rpu, f->packet_rpu + 1, f->num_packets * sizeof(*f->packet_rpu));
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
    if (!f || !packet || packet->size <= 0)
        return false;
    /* Hades: the time of a base packet counts whatever becomes of the packet here (the layer
     * has failed and waits to be started again, is being drained, or fails with this packet):
     * its picture comes out of the base decoder all the same. */
    const bool again = note_base_time(f, packet->pts);
    /* Hades: and so is its RPU read, as the base decoder reads it: what it says of the residual of
     * the enhancement access unit of this packet, with the mappings that earlier RPUs sent */
    const enum dvbridge_rpu_residual rpu =
        dvbridge_rpu_nlq_packet(&f->rpu, packet->data, (size_t)packet->size, f->base_length_size);
    if (f->failed || f->draining)
        return false;
    /* By picture order every base packet needs its time, which an enhancement picture takes.
     * Hades: with times from the stream, a packet without one only leaves its own enhancement
     * access unit without one; its picture has no time to be paired by, which the caller
     * knows. */
    if (packet->pts == AV_NOPTS_VALUE && !f->timed) {
        f->reason = "a base packet has no presentation time";
        goto fail;
    }
    int64_t base_identity = 0;
    /* Hades: from the first packet that brings the time of its enhancement access unit on, the
     * pictures are paired by those times, and nothing is kept, or asked of the base layer, by
     * picture order. A layer that was started by picture order before that packet starts
     * again. */
    bool said;
    const int64_t time = layer_time(f, packet, &said);
    if (time != AV_NOPTS_VALUE && !f->timed) {
        f->timed = true;
        f->num_times = 0;
        if (!f->synchronizing) {
            f->reason = "the stream gives the times of its enhancement pictures from here on";
            goto fail;
        }
    }
    /* Hades: by times, the time of a base picture has to be of that picture alone. One that
     * another of the last base packets had is not. When it is the time that stands for 0, it
     * is what Kodi's demuxer makes of every time in the half second before the start time of
     * a file: no picture of that time is paired from here on, and the layer goes on. Any
     * other time that comes twice says that the times of the stream went back (a splice):
     * what the layer holds is of the times before, some of which come again for other
     * pictures, and it starts again. The times are kept from the first packet on, also while
     * the stream has not given the time of an enhancement access unit yet: two packets of
     * time 0 before that leave it as little the time of one picture. */
    if (again && f->timed && !same_time(packet->pts, f->zero, f->tolerance)) {
        f->reason = "a base packet has the time of an earlier one";
        goto fail;
    }
    if (!f->timed) {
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
    }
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
            (size_t)copy->size > PACKET_BYTES_MAX - f->packet_bytes) {
            av_packet_free(&copy);
            f->reason = "the enhancement queue is full";
            goto fail;
        }
        if (!picture_identity(&f->enhancement_order, copy, &f->packet_order[f->num_packets])) {
            av_packet_free(&copy);
            /* Hades: while the layer waits for a picture to start at, an access unit that cannot
             * be read is one that cannot start it, like any other. After a seek the parser may
             * have the parameter sets of the layer only from its next random-access picture on:
             * a stream of two tracks brings them with those pictures and nowhere else. */
            if (f->synchronizing) {
                f->num_times = 0;
                ++f->preroll_packets;
                continue;
            }
            f->reason = "the picture order of an enhancement picture could not be parsed";
            goto fail;
        }
        if (f->timed && time == AV_NOPTS_VALUE) {
            /* Hades: an access unit without a time in a stream that gives them. It cannot be
             * paired, so it is not decoded: its base picture goes out without the layer, and so
             * do the ones whose enhancement pictures refer to it, which FFmpeg's decoder
             * refuses. Towards pairing by picture order it counts only when picture order
             * would pair it (see UNTIMED_MAX). */
            av_packet_free(&copy);
            ++f->untimed;
            if (packet->pts == AV_NOPTS_VALUE || said)
                continue;
            f->timed_run = 0;
            if (++f->untimed_recent > UNTIMED_MAX) {
                f->timed = false;
                f->order_only = true;
                f->reason = "many enhancement pictures come without their time; the stream is "
                            "paired by picture order from here on";
                goto fail;
            }
            continue;
        }
        if (f->timed && ++f->timed_run >= UNTIMED_CLEAR)
            f->untimed_recent = 0;
        if (f->synchronizing && f->timed) {
            /* Hades: with its time, any random-access picture of the layer starts it: the time
             * says which base picture it belongs to, whatever the picture orders are. What the
             * layer presents before that picture cannot be decoded from it, or is not known to
             * be: those base pictures go out without the layer. */
            if (f->enhancement_order.parser->key_frame != 1) {
                av_packet_free(&copy);
                ++f->preroll_packets;
                continue;
            }
            f->anchor_pts = time < INT64_MIN + f->tolerance ? time : time - f->tolerance;
            f->synchronizing = false;
        }
        else if (f->synchronizing) {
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
        else if (f->timed ? !same_time(time, packet->pts, f->tolerance)
                          : f->packet_order[f->num_packets] != base_identity) {
            /* evidence for the log: the layers are not coded in the same picture order */
            if (!f->order_mismatches++)
                f->first_mismatch_pts = packet->pts;
        }
        /* Hades: whether the access unit is decoded, by its RPU (dvbridge_mel.h); and the RPU that
         * the enhancement decoder takes from it, as FFmpeg's HEVC decoder takes one, for its
         * picture should it not be decoded */
        f->packet_need[f->num_packets] = (uint8_t)dvbridge_layer_need_take(
            &f->need, rpu, f->enhancement_order.parser->key_frame == 1);
        struct dvbridge_rpu_find find = {0};
        dvbridge_rpu_units(copy->data, (size_t)copy->size, f->layer_length_size,
                           dvbridge_rpu_find_unit, &find);
        f->packet_rpu[f->num_packets] = (struct dvbridge_fel_rpu){0};
        if (find.rpu) {
            const size_t size = rpu_length(find.rpu + 2, find.size - 2);
            f->packet_rpu[f->num_packets].data = av_memdup(find.rpu + 2, size);
            if (size && !f->packet_rpu[f->num_packets].data) {
                av_packet_free(&copy);
                goto fail;
            }
            f->packet_rpu[f->num_packets].size = size;
        }
        f->packet_time[f->num_packets] = time;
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

/* Hades: the answer of the mark i for the base picture of time pts, with a frame that carries what
 * the enhancement decoder would have attached to its picture (the RPU of its access unit as coded,
 * and the metadata that the base decoder made of the same RPU, when the access unit had one): 3 for
 * a picture that does not need its layer, 4 for one that does (it goes out without it, as one whose
 * enhancement picture is missing); 0 while that base picture is still to come; -1 for a frame that
 * cannot be made (the mark is dropped, and the picture is asked for as any other). The mark is
 * removed with an answer of 3 or 4. */
static int take_mark(struct dvbridge_fel *f, unsigned i, int64_t pts, AVFrame **frame)
{
    const bool wanted = f->skipped[i].need == DVBRIDGE_LAYER_WANTED;
    const struct dvbridge_fel_rpu *rpu = &f->skipped[i].rpu;
    const AVBufferRef *parsed = NULL;
    for (unsigned k = 0; rpu->size && k < RING_MAX && !parsed; ++k)
        if (f->ring[k].parsed && f->ring[k].coded.size == rpu->size &&
            !memcmp(f->ring[k].coded.data, rpu->data, rpu->size))
            parsed = f->ring[k].parsed;
    if (rpu->size && !parsed)
        return 0;
    AVFrame *mark = av_frame_alloc();
    if (!mark)
        return -1;
    mark->pts = pts;
    if (parsed) {
        AVBufferRef *metadata = av_buffer_ref(parsed);
        AVFrameSideData *coded = av_frame_new_side_data(mark, AV_FRAME_DATA_DOVI_RPU_BUFFER,
                                                        rpu->size);
        if (!metadata || !coded ||
            !av_frame_new_side_data_from_buf(mark, AV_FRAME_DATA_DOVI_METADATA, metadata)) {
            av_buffer_unref(&metadata);
            av_frame_free(&mark);
            return -1;
        }
        memcpy(coded->data, rpu->data, rpu->size);
    }
    ++*(wanted ? &f->wanted : &f->not_needed);
    *frame = mark;
    av_freep(&f->skipped[i].rpu.data);
    --f->num_skipped;
    memmove(f->skipped + i, f->skipped + i + 1, (f->num_skipped - i) * sizeof(*f->skipped));
    return wanted ? 4 : 3;
}

void dvbridge_fel_base_metadata(struct dvbridge_fel *f, const uint8_t *coded, size_t coded_size,
                                const uint8_t *parsed, size_t parsed_size)
{
    if (!f || !coded || !parsed || !parsed_size)
        return;
    const size_t size = rpu_length(coded, coded_size);
    if (!size)
        return;
    /* (the same RPU again: its metadata is there) */
    for (unsigned k = 0; k < RING_MAX; ++k)
        if (f->ring[k].parsed && f->ring[k].coded.size == size &&
            !memcmp(f->ring[k].coded.data, coded, size))
            return;
    const unsigned k = f->next_ring++ % RING_MAX;
    av_freep(&f->ring[k].coded.data);
    av_buffer_unref(&f->ring[k].parsed);
    f->ring[k].coded.size = 0;
    uint8_t *copy = av_memdup(coded, size);
    AVBufferRef *metadata = av_buffer_alloc(parsed_size);
    if (!copy || !metadata) {
        av_free(copy);
        av_buffer_unref(&metadata);
        return;
    }
    memcpy(metadata->data, parsed, parsed_size);
    f->ring[k].coded = (struct dvbridge_fel_rpu){copy, size};
    f->ring[k].parsed = metadata;
}

int dvbridge_fel_take(struct dvbridge_fel *f, int64_t pts, AVFrame **frame)
{
    if (!f || !frame || *frame || pts == AV_NOPTS_VALUE || !pump(f))
        return -1;
    /* Hades: a time that the stream gave was converted on its way here, and so was the time of
     * the base picture, each rounded on its own. Pictures are much farther apart than that. The
     * time that stands for 0, when two base packets had it, is not the time of one picture:
     * what the layer has for it is dropped. */
    const int64_t slack = f->timed ? f->tolerance : 0;
    const bool ambiguous = f->timed && f->zero_twice && same_time(pts, f->zero, f->tolerance);
    /* Hades: the enhancement access unit of this picture was not decoded (dvbridge_mel.h): its
     * mark answers. Base pictures are asked for in the order they are presented, so a mark of an
     * earlier time is one whose picture is not asked for (it could not be paired): dropped. */
    for (unsigned i = 0; !ambiguous && i < f->num_skipped;) {
        const bool same = same_time(f->skipped[i].pts, pts, slack);
        if (!same && f->skipped[i].pts > pts) {
            ++i;
            continue;
        }
        if (same) {
            const int answer = take_mark(f, i, pts, frame);
            if (answer == 0)
                return 0; /* the base picture that brought its RPU is still to come */
            if (answer > 0)
                return answer;
        }
        av_freep(&f->skipped[i].rpu.data);
        --f->num_skipped;
        memmove(f->skipped + i, f->skipped + i + 1, (f->num_skipped - i) * sizeof(*f->skipped));
    }
    if (f->synchronizing || (f->anchor_pts != AV_NOPTS_VALUE && pts < f->anchor_pts))
        return 2; /* Preroll before a recoverable EL picture, not a substitute. */
    for (unsigned i = 0; i < f->num_frames;) {
        AVFrame *candidate = f->frames[i];
        if (candidate->pts > pts && candidate->pts - pts > slack) {
            ++i;
            continue;
        }
        --f->num_frames;
        memmove(f->frames + i, f->frames + i + 1,
                (f->num_frames - i) * sizeof(*f->frames));
        if (!ambiguous && (candidate->pts >= pts || pts - candidate->pts <= slack)) {
            candidate->pts = pts;
            *frame = candidate;
            return 1;
        }
        av_frame_free(&candidate);
    }
    /* A later decoded EL frame does not prove the requested one is missing.
     * Keep bounded lookahead and never substitute a neighbouring surface.
     * Hades: by times from the stream it does. Each access unit went to the decoder with its
     * own time, and the decoder gives its pictures in the order they are presented: one of a
     * later time that waits says that the one asked for was not decoded (its access unit had
     * no time, or refers to one that had none). The base picture goes out without the layer,
     * and the layer goes on. Both are counted, for the log. */
    if (ambiguous) {
        ++f->passed_ambiguous;
        return 2;
    }
    /* Hades: so does a mark of a later time, left by an access unit that came after this one's
     * in the order they are given (the decoder had given all it held before any mark was made) */
    if (f->timed && (f->num_frames || f->num_skipped)) {
        ++f->passed_missing;
        return 2;
    }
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

bool dvbridge_fel_timed(const struct dvbridge_fel *f)
{
    return f && f->timed;
}

unsigned dvbridge_fel_untimed(const struct dvbridge_fel *f)
{
    return f ? f->untimed : 0;
}

void dvbridge_fel_time_zero(struct dvbridge_fel *f, int64_t zero)
{
    if (!f || f->zero == zero)
        return;
    f->zero = zero;
    forget_base_times(f, true);
}

void dvbridge_fel_base_flushed(struct dvbridge_fel *f)
{
    if (!f)
        return;
    forget_base_times(f, true);
    /* Hades: a flushed base decoder forgets the mappings of the RPUs (ff_dovi_ctx_flush()); and
     * the metadata of its pictures is no picture's any more */
    dvbridge_rpu_nlq_forget(&f->rpu);
    forget_ring(f);
}

void dvbridge_fel_layer_skip_counts(const struct dvbridge_fel *f,
                                    struct dvbridge_fel_layer_skip *out)
{
    if (!out)
        return;
    *out = (struct dvbridge_fel_layer_skip){0};
    if (!f)
        return;
    out->not_needed = f->not_needed;
    out->wanted = f->wanted;
    out->decoded = f->decoded;
    out->not_decoded = f->not_decoded;
    out->stops = f->need.stops;
    out->resumes = f->need.resumes;
    out->kept = f->need.kept ? f->need.kept_why : NULL;
}

unsigned dvbridge_fel_passed(const struct dvbridge_fel *f, unsigned *ambiguous)
{
    if (ambiguous)
        *ambiguous = f ? f->passed_ambiguous : 0;
    return f ? f->passed_missing : 0;
}

unsigned dvbridge_fel_order_mismatches(const struct dvbridge_fel *f, int64_t *first_pts)
{
    if (!f)
        return 0;
    if (first_pts)
        *first_pts = f->first_mismatch_pts;
    return f->order_mismatches;
}
