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
/* Split and hardware-decode the enhancement layer; pair surfaces by exact presentation time. */
#include "dvbridge_fel.h"
#include "dvbridge_mel.h"
#include <libavcodec/bsf.h>
#include <libavutil/dict.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/mathematics.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define QUEUE_MAX 32
#define PACKET_BYTES_MAX (64u * 1024u * 1024u)
#define MAP_MAX (QUEUE_MAX * 2)
/* The most surfaces the layer holds (dvbridge_fel.h), and the size of its fixed pool where it has one
 * (fixed_pool_driver()) */
#define SURFACES_MAX DVBRIDGE_FEL_SURFACES_MAX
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
/* A decoded interpretation shared by one or more base pictures. */
struct fel_reading {
    AVBufferRef *parsed;
    size_t size;
    unsigned users;
    uint8_t coded[];
};
/* the base pictures whose metadata is kept for a picture whose enhancement access unit is not
 * decoded (dvbridge_fel_base_metadata()): more than the base decoder holds back, and than the
 * pictures between an access unit and the base picture it is presented with */
#define RING_MAX 32
/* Hades: the RPUs of the enhancement access units whose time is known, kept for their base pictures should those
 * go out without their enhancement picture (dvbridge_fel_take() 4, dvbridge_fel_layer_rpu()) */
#define OWN_MAX MAP_MAX
/* Base packets that a base picture without its enhancement picture waits for, after its own, for the access unit
 * that brings its RPU: when the layers are coded in different picture order, that access unit can come in a later
 * packet than the base picture of its time (one later in the FEL test stream). */
#define OWN_WAIT_PACKETS 2
/* Hades: the place of a random-access picture of the layer, counted from one of the base layer (rank_try()): the
 * identities of the base pictures it reads, and the base packets after the picture of the layer that the count
 * may wait for (until its leading pictures, and the base pictures before its place, have come) */
#define RANK_SPAN 256
#define RANK_WAIT 16
/* the enhancement access units that the layer passes over while it waits for a picture to start at, by picture
 * order: their RPUs, for their base pictures, once the place of the layer is known */
#define EARLY_MAX 64
/* Hades: a layer that comes some packets late, or early (late_at()): the places of a stream where that changes that are
 * kept, the picture orders of the last access units of the layer that a repeated one is looked for in, the most
 * packets the two layers can be apart, and the random-access pictures in a row that have to say so (keys_match()) */
#define LATE_PLACES 16
#define REPEAT_SPAN 16
#define LATE_PACKETS_MAX 4
#define LATE_KEYS 4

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
    /* The filter writes 00 00 00 01 before every unit, and no unit contains that. Hades: found by
     * its 1 (memchr(), as dvbridge_rpu_units()), with a byte after it, at the places a look at
     * every byte finds it. */
    while (end - data >= 5) {
        const uint8_t *one = memchr(data + 3, 1, (size_t)(end - 1 - (data + 3)));
        if (!one)
            return false;
        data = one - 3;
        if (!data[0] && !data[1] && !data[2] && (data[4] >> 1 & 0x3f) != RPU_UNIT)
            return true;
        ++data;
    }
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

/* An access unit of the layer that waits to be given to its decoder (Hades: one entry for what was seven arrays
 * moved by hand, side by side) */
struct queued_au {
    AVPacket *packet;
    int64_t order; /* its picture order: the identity of the base picture it is paired with */
    /* Hades: DVBRIDGE_FEL_LAYER_TIME, the time that the stream gave it, or AV_NOPTS_VALUE; and the time of the base
     * packet that brought it (carrier) */
    int64_t time, carrier;
    /* Hades: whether it is decoded, by its RPU (dvbridge_layer_need_take()); whether its RPU can carry a residual
     * (its own, or the one before it); and the RPU that the enhancement decoder would attach to its picture, as
     * coded (dvbridge_mel.h) */
    uint8_t need;
    bool residual;
    struct dvbridge_fel_rpu rpu;
};

/* Hades: a random-access picture of a layer (keys_match()) */
struct layer_key {
    uint64_t packet;  /* the base packet that brought it, as submitted counts them */
    int64_t pts;      /* and its time */
    int64_t identity; /* as the pictures are paired by it */
    int order;        /* its picture order count */
    int type;         /* its unit type */
};

struct dvbridge_fel {
    AVBSFContext *split;
    int layer_length_size; /* unit_length_size() of the packets split gives */
    AVCodecContext *decoder;
    struct queued_au queue[QUEUE_MAX];
    AVFrame *frames[QUEUE_MAX];
    unsigned num_packets, num_frames;
    size_t packet_bytes;
    bool opened, failed, draining, sent_eof, eof;
    struct picture_order base_order, enhancement_order;
    /* Hades: whether the pictures are paired by the times the stream gives (struct queued_au) */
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
    /* Hades: the time that stood for 0 before, when two packets had it: their pictures may still be in the base
     * decoder; AV_NOPTS_VALUE otherwise (no_one_time()) */
    int64_t zero_before;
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
     * that is queued has a verdict and the RPU that the enhancement decoder would attach to its
     * picture, as coded (struct queued_au: need, rpu). One that is not decoded leaves a mark of its
     * time with that RPU (skipped), which answers for its base picture (dvbridge_fel_take()) with
     * what the base decoder made of the same RPU (ring: the RPUs of the last base pictures, as
     * coded, with their metadata; dvbridge_fel_base_metadata()). */
    int base_length_size;
    struct dvbridge_rpu_nlq rpu;
    struct dvbridge_layer_need need;
    struct { int64_t pts, carrier; uint8_t need; struct dvbridge_fel_rpu rpu; } skipped[MAP_MAX];
    unsigned num_skipped;
    struct { int64_t carrier; struct fel_reading *reading; } ring[RING_MAX];
    unsigned next_ring;
    /* fed: the decoder was given access units since it was opened or flushed; stopping: it was
     * given its end, so that it gives what it holds before the layer stops being decoded;
     * stopped: and it has given it all; resume: the next access unit that is decoded starts the
     * layer again */
    bool fed, stopping, stopped, resume;
    bool marked; /* a mark was made since the layer last started */
    unsigned not_needed, wanted;  /* base pictures that went out with a mark, by its kind */
    unsigned decoded, not_decoded; /* enhancement access units given to the decoder, and not */
    /* Hades: every base picture goes out with the RPU of its own enhancement access unit, also without its
     * enhancement picture. own: the RPU of each access unit whose time is known (it was given to the decoder, or
     * passed over in a stream paired by its times, or placed once the layer started), with the time of the base
     * packet that brought it (carrier), whose base picture the base decoder gives with the same RPU parsed (the
     * ring); a queued access unit has it too (struct queued_au). recent: the last base packets, by when they
     * came (submitted counts them), to know how long a picture may wait for its access unit; last_base: the time
     * of the last base picture the base decoder gave (dvbridge_fel_base_picture()), to know whether a carrier is
     * still to come. */
    struct { int64_t pts, carrier; struct dvbridge_fel_rpu rpu; } own[OWN_MAX];
    unsigned num_own;
    /* (Hades: rpu, whether the packet brought an RPU that the module read as far as its NLQ:
     * dvbridge_fel_base_picture_rpu()) */
    struct { int64_t pts; uint64_t seq; bool rpu; } recent[BASE_TIMES_MAX];
    uint64_t submitted;
    int64_t last_base;
    unsigned own_given; /* base pictures that went out without their enhancement picture, with its RPU */
    /* Hades: by picture order, the layer also starts at a random-access picture that it does not share with the
     * base layer, also where the base layer reorders its pictures: its place is counted from the last
     * random-access picture of the base layer (rank_try()). */
    struct {
        bool valid;              /* a random-access picture of the base layer came, and every packet since then
                                    has had one enhancement picture */
        int64_t base_id;         /* its identity (picture order) */
        unsigned since;          /* base packets after it */
        unsigned base_leading;   /* its leading pictures */
        bool base_leading_done;  /* a picture that is not one came after them */
        uint64_t seen[RANK_SPAN / 64]; /* the identities base_id + i that base pictures from it on had */
        uint64_t step;           /* the greatest common divisor of those i: the step of the picture order
                                    of the base layer (0 while none but its own came) */
        bool pending;            /* a random-access picture of the layer waits for its place: the access units
                                    from it on are queued and not decoded */
        unsigned at;             /* its packet, counted as since */
        int late;                /* late_at() there */
        struct layer_key keys[2]; /* the two random-access pictures, for keys_match() once the layer starts */
        int64_t layer_id;        /* its identity by the layer's own count */
        unsigned layer_leading;
        bool layer_leading_done;
    } rank;
    unsigned ranked; /* times the layer started at a place that was counted */
    /* Hades: how many packets after the base picture of its number each picture of the layer comes, from the packet of
     * time pts on (none before the first place): in the order of the stream, kept over a seek (late_at()). */
    struct { int64_t pts; int late; } places[LATE_PLACES];
    unsigned num_places;
    unsigned late_common; /* random-access pictures shared by a packet while the layer is known to come late */
    unsigned repeated;    /* access units of the layer that repeated a picture, and were passed over */
    /* Hades: the picture orders of the last access units of the layer from its last random-access picture on, in
     * decoding order (repeats_picture()) */
    int recent_order[REPEAT_SPAN];
    unsigned num_recent_order;
    /* Hades: the random-access pictures of each layer that wait for the one of the other, while the layer is paired by
     * picture order, and what the last ones said (keys_match()) */
    struct layer_key keys[2][LATE_KEYS];
    unsigned num_keys[2];
    struct {
        unsigned run;       /* in a row, of the two layers alike and as many packets apart */
        int late;           /* ... these */
        int64_t from;       /* the time of the packet of the first one of the base layer */
        uint64_t last;      /* the packet of the last one */
        uint64_t spacing;   /* from the first one to the second */
        bool varied;        /* another spacing came after it */
    } alike;
    struct dvbridge_fel_wait wait; /* what the layer met while it waited for a picture to start at */
    struct { int64_t identity, carrier; struct dvbridge_fel_rpu rpu; } early[EARLY_MAX];
    unsigned num_early;
    /* Hades: the picture order of an access unit of the layer is read with the parameter sets of the layer: those
     * of its own configuration (layer_config: the stream gives one), or those its access units brought since the
     * parser started (layer_sets). Without them the parser has those of the base layer (dovi_split gives the
     * configuration of the base layer to the layer that has none), with which a picture order count can be read
     * wrong; no count is made of it (rank_try()), nor is an access unit placed by it. */
    bool layer_config;
    unsigned layer_sets; /* 1: a sequence parameter set came, 2: a picture one */
    /* Hades: the surfaces of the layer (counted_buffer(), dvbridge_fel_surface_counts()): the count of those held
     * (struct surface_count, which every picture of the layer holds too), the most held at once, the size of the
     * fixed pool of the decoder (0: one that grows, or none yet), the pictures that found none free, and those whose
     * surface could not be counted. surface_failed: a picture found none free since the layer last started. */
    AVBufferRef *surfaces;
    unsigned surfaces_peak, surfaces_pool, surfaces_none_free, surfaces_uncounted;
    bool surface_failed;
    /* Time spent in reuse checks and errors reported by the driver (sync_reused()). */
    bool sync_reused;
    unsigned surfaces_synced;
    struct dvbridge_fel_sync sync_errors;
    /* the most surfaces the layer may hold (SURFACES_MAX); the access units that waited for one to be given back,
     * and whether the first one queued waits now (pump()) */
    unsigned surface_limit, surface_waits;
    bool surface_waiting;
    /* Hades: the RPU of a paired enhancement picture (own_metadata()): pictures whose decoder did not attach the RPU of
     * their access unit and that took the base decoder's reading of it, those that could not, and those whose RPU the
     * two decoders read differently; and the RPUs that the base decoder could not read and this module did
     * (dvbridge_fel_base_picture_rpu()) */
    unsigned layer_rpu_base, layer_rpu_none, layer_rpu_differ, rpu_lost;
    char reason_text[320]; /* a reason made for this failure (surface_reason()) */
    /* Hades: access units of the layer that a drain passed over, their base packets not having come (pump()) */
    unsigned drain_dropped;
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
    if (zero_too) {
        f->zero_twice = false;
        f->zero_before = AV_NOPTS_VALUE;
    } else if (zero)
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

/* Hades: whether a time is the one that stands for 0 and two base packets had it: in a stream paired by its times it is
 * the time of no picture (dvbridge_fel_time_zero()). */
static bool no_one_time(const struct dvbridge_fel *f, int64_t pts)
{
    return f->timed && ((f->zero_twice && same_time(pts, f->zero, f->tolerance)) ||
                        (f->zero_before != AV_NOPTS_VALUE && same_time(pts, f->zero_before, f->tolerance)));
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

/* Hades: the count of the surfaces of the layer that are held. A picture can be released after the module is gone
 * (the renderer still holds it when the stream closes), so the count is a buffer of its own, which every counted
 * picture holds a reference to. */
struct surface_count {
    atomic_uint live;
};

static unsigned surfaces_live(const struct dvbridge_fel *f)
{
    return f->surfaces ? atomic_load_explicit(&((struct surface_count *)f->surfaces->data)->live,
                                              memory_order_relaxed)
                       : 0;
}

/* Hades: the surface of a picture of the layer goes back to its pool: nothing holds the picture any more */
static void surface_released(void *opaque, uint8_t *data)
{
    AVBufferRef *count = opaque;
    (void)data;
    atomic_fetch_sub_explicit(&((struct surface_count *)count->data)->live, 1, memory_order_relaxed);
    av_buffer_unref(&count);
}

/* Hades: the surface that a picture of the layer takes is the one given back last (FFmpeg's pool hands that one out
 * first, av_buffer_pool_get()). With nvidia-vaapi-driver its last picture can still be on its way into the image of the
 * surface: nvBeginPicture() waits for that copy only when the surface comes from another decoder, and a copy that
 * ends after the next picture began marks that one as copied (vabackend.c), so that the sync of the map of the next
 * picture (dvbridge_dmabuf_import_cached()) can come back before its own copy. A picture of the layer let go without
 * being drawn (after a seek, or one that no base picture took) leaves such a copy behind. The surface is waited for
 * here, before it is decoded into again; that comes back at once where nothing is pending, as for every surface given
 * back after it was drawn (its map synced it). */
static void sync_reused(struct dvbridge_fel *f, const AVCodecContext *ctx, const AVFrame *frame)
{
    const AVHWDeviceContext *d = ctx->hw_device_ctx ? (const AVHWDeviceContext *)ctx->hw_device_ctx->data : NULL;
    const AVVAAPIDeviceContext *va = d && d->type == AV_HWDEVICE_TYPE_VAAPI ? d->hwctx : NULL;
    if (!va || !va->display || frame->format != AV_PIX_FMT_VAAPI)
        return;
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    const VAStatus status = vaSyncSurface(va->display, (VASurfaceID)(uintptr_t)frame->data[3]);
    clock_gettime(CLOCK_MONOTONIC, &b);
    /* A decode error may belong to the previous picture. Timing alone cannot tell what was pending. */
    if (status != VA_STATUS_SUCCESS) {
        if (status == VA_STATUS_ERROR_DECODING_ERROR)
            ++f->sync_errors.decode_errors;
        else {
            ++f->sync_errors.other_errors;
            f->sync_errors.last_other = status;
        }
    }
    if ((long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec) > 100000LL)
        ++f->surfaces_synced;
}

/* Hades: the decoder of the layer takes the surface of each of its pictures here, from the pool of its frames context
 * as it would without this (avcodec_default_get_buffer2()). Each picture carries a reference of its own (opaque_ref,
 * which no other part of this decoder sets) that goes with its buffers wherever the picture is referenced or copied
 * (av_frame_ref(), av_hwframe_map()), and is given back when the last of them is released: when the surface goes back
 * to its pool. So the count is of the surfaces that the decoder, the module's queue and the pictures on their way to
 * the screen hold, at once. A picture for which a fixed pool has no surface left (FFmpeg's vaapi_pool_alloc() gives
 * none while all of them are held), or a pool that grows could not make one, cannot be decoded: that is said
 * (surface_reason()), as it is, instead of a decoder error. */
static int counted_buffer(AVCodecContext *ctx, AVFrame *frame, int flags)
{
    struct dvbridge_fel *f = ctx->opaque;
    const int result = avcodec_default_get_buffer2(ctx, frame, flags);
    if (!f || !f->surfaces)
        return result;
    if (result < 0) {
        ++f->surfaces_none_free;
        f->surface_failed = true;
        return result;
    }
    if (f->sync_reused)
        sync_reused(f, ctx, frame);
    AVBufferRef *count = frame->opaque_ref ? NULL : av_buffer_ref(f->surfaces);
    AVBufferRef *held = count ? av_buffer_create(f->surfaces->data, f->surfaces->size, surface_released, count, 0)
                              : NULL;
    if (!held) {
        av_buffer_unref(&count);
        ++f->surfaces_uncounted;
        return result;
    }
    frame->opaque_ref = held;
    const unsigned live = atomic_fetch_add_explicit(&((struct surface_count *)f->surfaces->data)->live, 1,
                                                    memory_order_relaxed) + 1;
    if (live > f->surfaces_peak)
        f->surfaces_peak = live;
    return result;
}

/* Hades: why the layer stops when one of its pictures found no free surface */
static const char *surface_reason(struct dvbridge_fel *f)
{
    if (f->surfaces_pool)
        snprintf(f->reason_text, sizeof(f->reason_text),
                 "no free surface for the enhancement layer: the fixed pool of %u surfaces of its decoder has %u "
                 "held (%u decoded pictures wait for their base pictures; its decoder and the pictures on their way "
                 "to the screen hold the others)",
                 f->surfaces_pool, surfaces_live(f), f->num_frames);
    else
        snprintf(f->reason_text, sizeof(f->reason_text),
                 "no free surface for the enhancement layer: none could be made with %u held (%u decoded pictures "
                 "wait for their base pictures)",
                 surfaces_live(f), f->num_frames);
    return f->reason_text;
}

void dvbridge_fel_surface_counts(const struct dvbridge_fel *f, struct dvbridge_fel_surfaces *out)
{
    if (!out)
        return;
    *out = (struct dvbridge_fel_surfaces){0};
    if (!f)
        return;
    out->live = surfaces_live(f);
    out->peak = f->surfaces_peak;
    out->pool = f->surfaces_pool;
    out->none_free = f->surfaces_none_free;
    out->uncounted = f->surfaces_uncounted;
    out->limit = f->surface_limit;
    out->waits = f->surface_waits;
    out->synced = f->surfaces_synced;
}

void dvbridge_fel_sync_counts(const struct dvbridge_fel *f, struct dvbridge_fel_sync *out)
{
    if (out)
        *out = f ? f->sync_errors : (struct dvbridge_fel_sync){0};
}

/* Hades: whether the decoder of the layer has a fixed pool of SURFACES_MAX surfaces, by what its VAAPI driver says it
 * is (vaQueryVendorString()).
 * nvidia-vaapi-driver ("VA-API NVDEC driver [direct backend]" or "[egl backend]", vabackend.c) gives a decoder
 * context 32 picture indices, whatever surfaces it is given (nvCreateContext(): 32 when it is given none, never
 * more), and a surface decoded into beyond them takes the index of the one used least recently
 * (acquirePictureIdxLocked()), which can be a reference that a later picture still needs. A fixed pool of 32 never has
 * more surfaces than indices.
 * Any other driver (Mesa's, for AMD; Intel's iHD) takes surfaces as they come: the pool grows as they are needed
 * (FFmpeg's own with VAAPI 1, an initial_pool_size of 0), and the layer has as many as its pictures hold at once,
 * not 32 from the start. A driver that does not say what it is keeps the fixed pool, as before. */
static bool fixed_pool_vendor(const char *vendor)
{
    return !vendor || strstr(vendor, "NVDEC") != NULL;
}

static bool fixed_pool_driver(const AVBufferRef *device)
{
    const AVHWDeviceContext *d = device ? (const AVHWDeviceContext *)device->data : NULL;
    const AVVAAPIDeviceContext *va = d && d->type == AV_HWDEVICE_TYPE_VAAPI ? d->hwctx : NULL;
    return fixed_pool_vendor(va && va->display ? vaQueryVendorString(va->display) : NULL);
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
    /* Hades: a fixed pool of SURFACES_MAX with nvidia-vaapi-driver; with any other driver the pool FFmpeg gives, which
     * with VAAPI 1 grows as surfaces are needed (0). (A libva without VAAPI 1, which LibreELEC does not have, gets a
     * fixed one sized by the references alone: the queue's own come on top, up to SURFACES_MAX, as before.) Either
     * way the layer holds at most SURFACES_MAX (surface_limit, pump()). */
    const bool fixed = fixed_pool_driver(ctx->hw_device_ctx);
    if (fixed)
        hw->initial_pool_size = SURFACES_MAX;
    else if (hw->initial_pool_size > 0)
        hw->initial_pool_size = FFMIN(hw->initial_pool_size + QUEUE_MAX + 4, SURFACES_MAX);
    if (av_hwframe_ctx_init(frames) < 0) {
        av_buffer_unref(&frames);
        return AV_PIX_FMT_NONE;
    }
    /* Hades: (for the log, and for what a picture that finds no surface says) */
    struct dvbridge_fel *f = ctx->opaque;
    if (f) {
        f->surfaces_pool = hw->initial_pool_size > 0 ? (unsigned)hw->initial_pool_size : 0;
        /* (Hades: and its surfaces are synced as they are taken again, sync_reused()) */
        f->sync_reused = fixed;
    }
    av_buffer_unref(&ctx->hw_frames_ctx);
    ctx->hw_frames_ctx = frames;
    return AV_PIX_FMT_VAAPI;
}

/* Equal coded RPUs can still refer to different mappings. On ordinary streams
 * the coded comparison suffices. The reader counts references and compression
 * while examining each packet, before the corresponding picture can be paired. */
bool dvbridge_fel_picture_metadata(const struct dvbridge_fel *f, const AVFrame *enhancement,
                                   const uint8_t *base_rpu, size_t base_size,
                                   const uint8_t *base_metadata, size_t metadata_size,
                                   const AVFrameSideData **coded, const AVFrameSideData **parsed)
{
    if (dvbridge_fel_layer_metadata(enhancement, base_rpu, base_size, coded, parsed))
        return true;
    if (!*parsed || !f || (!f->rpu.use_prev && !f->rpu.compressed))
        return false;
    return !base_metadata || (*parsed)->size != metadata_size ||
           memcmp((*parsed)->data, base_metadata, metadata_size) != 0;
}

/* Keep the reading alive until the last carrier using it leaves the window. */
static void ring_release(struct dvbridge_fel *f, unsigned i)
{
    struct fel_reading *old = f->ring[i].reading;
    if (old && !--old->users) {
        av_buffer_unref(&old->parsed);
        av_free(old);
    }
    f->ring[i].reading = NULL;
}

static void forget_ring(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < RING_MAX; ++i)
        ring_release(f, i);
    f->next_ring = 0;
}

static bool ring_coded(const struct fel_reading *r, const uint8_t *coded, size_t size)
{
    return r && r->size == size && !memcmp(r->coded, coded, size);
}

/* carrier is the PTS copied from the original base packet, not the
 * presentation time calculated for the enhancement picture. No rounding
 * or search for a neighboring timestamp is appropriate here. */
static const AVBufferRef *ring_find(const struct dvbridge_fel *f, const struct dvbridge_fel_rpu *rpu,
                                    int64_t carrier)
{
    if (!rpu->size || carrier == AV_NOPTS_VALUE)
        return NULL;
    /* A demuxer may collapse several packets to its time zero. A dependent
     * RPU with that timestamp no longer identifies a unique interpretation. */
    if ((f->rpu.use_prev || f->rpu.compressed) && no_one_time(f, carrier))
        return NULL;
    for (unsigned i = 0; i < RING_MAX; ++i) {
        const unsigned k = (f->next_ring - i - 1) % RING_MAX;
        if (f->ring[k].carrier != carrier)
            continue;
        const struct fel_reading *r = f->ring[k].reading;
        if (r)
            return ring_coded(r, rpu->data, rpu->size) ? r->parsed : NULL;
    }
    return NULL;
}
/* Hades: a frame without a picture that carries an RPU as coded and as parsed, as the enhancement decoder would
 * have attached them to its picture; NULL when it cannot be made */
static AVFrame *metadata_frame(int64_t pts, const struct dvbridge_fel_rpu *rpu, const AVBufferRef *parsed)
{
    AVFrame *frame = av_frame_alloc();
    if (!frame)
        return NULL;
    frame->pts = pts;
    AVBufferRef *metadata = av_buffer_ref(parsed);
    AVFrameSideData *coded = av_frame_new_side_data(frame, AV_FRAME_DATA_DOVI_RPU_BUFFER, rpu->size);
    if (!metadata || !coded ||
        !av_frame_new_side_data_from_buf(frame, AV_FRAME_DATA_DOVI_METADATA, metadata)) {
        av_buffer_unref(&metadata);
        av_frame_free(&frame);
        return NULL;
    }
    memcpy(coded->data, rpu->data, rpu->size);
    return frame;
}

static void own_remove(struct dvbridge_fel *f, unsigned i)
{
    av_freep(&f->own[i].rpu.data);
    --f->num_own;
    memmove(f->own + i, f->own + i + 1, (f->num_own - i) * sizeof(*f->own));
}

static void own_forget(struct dvbridge_fel *f)
{
    while (f->num_own)
        own_remove(f, f->num_own - 1);
}

/* Hades: the RPU of the enhancement access unit of the base picture of time pts (taken from *rpu, which is left
 * empty; an access unit without an RPU of its own leaves an empty one, which says so). carrier: the time of the
 * base packet that brought it. */
static void own_add(struct dvbridge_fel *f, int64_t pts, int64_t carrier, struct dvbridge_fel_rpu *rpu)
{
    if (pts == AV_NOPTS_VALUE) {
        av_freep(&rpu->data);
        *rpu = (struct dvbridge_fel_rpu){0};
        return;
    }
    unsigned i = 0;
    while (i < f->num_own && f->own[i].pts != pts)
        ++i;
    if (i < f->num_own)
        own_remove(f, i);
    else if (f->num_own == OWN_MAX)
        own_remove(f, 0);
    f->own[f->num_own].pts = pts;
    f->own[f->num_own].carrier = carrier;
    f->own[f->num_own++].rpu = *rpu;
    *rpu = (struct dvbridge_fel_rpu){0};
}

static int own_find(const struct dvbridge_fel *f, int64_t pts, int64_t slack)
{
    for (unsigned i = 0; i < f->num_own; ++i)
        if (same_time(f->own[i].pts, pts, slack))
            return (int)i;
    return -1;
}

/* Base pictures are asked for in the order they are presented: what is kept for an earlier time is of a picture
 * that was asked for, or that is not asked for. */
static void own_drop_before(struct dvbridge_fel *f, int64_t pts, int64_t slack)
{
    for (unsigned i = 0; i < f->num_own;) {
        if (f->own[i].pts < pts && !same_time(f->own[i].pts, pts, slack))
            own_remove(f, i);
        else
            ++i;
    }
}

/* Hades: the base packets that came after the one of time pts; UINT64_MAX when it is not among the last ones */
static uint64_t packets_after(const struct dvbridge_fel *f, int64_t pts, int64_t slack)
{
    for (unsigned i = 0; i < BASE_TIMES_MAX; ++i)
        if (f->recent[i].pts != AV_NOPTS_VALUE && same_time(f->recent[i].pts, pts, slack))
            return f->submitted - f->recent[i].seq;
    return UINT64_MAX;
}

static void early_forget(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < f->num_early; ++i)
        av_freep(&f->early[i].rpu.data);
    f->num_early = 0;
}

/* Hades: an enhancement access unit that the layer passed over by picture order: its identity by the layer's own
 * count, the time of its base packet, and its RPU (taken from *rpu) */
static void early_add(struct dvbridge_fel *f, int64_t identity, int64_t carrier,
                      struct dvbridge_fel_rpu *rpu)
{
    if (f->num_early == EARLY_MAX) {
        av_freep(&f->early[0].rpu.data);
        --f->num_early;
        memmove(f->early, f->early + 1, f->num_early * sizeof(*f->early));
    }
    f->early[f->num_early].identity = identity;
    f->early[f->num_early].carrier = carrier;
    f->early[f->num_early++].rpu = *rpu;
    *rpu = (struct dvbridge_fel_rpu){0};
}

/* Hades: an access unit of the layer whose identity, by picture order, is now that of a base picture: the RPU is
 * kept for the time of that base picture, when it is among those that wait (times) */
static void own_identity(struct dvbridge_fel *f, int64_t identity, int64_t carrier,
                         struct dvbridge_fel_rpu *rpu)
{
    for (unsigned i = 0; i < f->num_times; ++i)
        if (f->times[i].order == identity) {
            own_add(f, f->times[i].pts, carrier, rpu);
            return;
        }
    av_freep(&rpu->data);
    *rpu = (struct dvbridge_fel_rpu){0};
}

/* Hades: the base pictures before the identity at which the layer starts are not asked for by its access units */
static void prune_times(struct dvbridge_fel *f, int64_t identity)
{
    unsigned k = 0;
    for (unsigned i = 0; i < f->num_times; ++i)
        if (f->times[i].order >= identity)
            f->times[k++] = f->times[i];
    f->num_times = k;
}

/* Hades: the unit type of the picture of an access unit (its first unit of the video coding layer), -1 without */
static bool first_picture_unit(const uint8_t *unit, size_t size, void *context)
{
    int *type = context;
    if (size < 2 || (unit[0] >> 1 & 0x3f) >= 32)
        return true;
    *type = unit[0] >> 1 & 0x3f;
    return false;
}

static int picture_type(const uint8_t *data, int size, int length_size)
{
    int type = -1;
    if (data && size > 0)
        dvbridge_rpu_units(data, (size_t)size, length_size, first_picture_unit, &type);
    return type;
}

/* Hades: the parameter sets in an access unit: 1 for a sequence parameter set, 2 for a picture one */
static bool parameter_set_unit(const uint8_t *unit, size_t size, void *context)
{
    unsigned *sets = context;
    const int type = size >= 2 ? unit[0] >> 1 & 0x3f : -1;
    *sets |= (type == 33 ? 1u : 0u) | (type == 34 ? 2u : 0u);
    return true;
}

static bool random_access_type(int type)
{
    return type >= 16 && type <= 23;
}

static bool leading_type(int type)
{
    return type >= 6 && type <= 9;
}

/* Hades: how many packets after the base picture of its number each picture of the layer comes, at the packet of time
 * pts (fewer than 0: before it).
 *
 * One track of two layers has the access unit of the layer that is presented at the place n in the packet n of the
 * decoding order of its own layer, so that both layers count the same pictures from the start of the stream on. A file
 * that joined two clips whose layers had not the same number of pictures does not hold to that from the join on: the
 * layer of every packet is that of another picture. The number of a picture says which one it is, not its packet; and a
 * place that is counted in packets (rank_try()) is off by that difference. */
static int late_at(const struct dvbridge_fel *f, int64_t pts)
{
    int late = 0;
    for (unsigned i = 0; i < f->num_places && f->places[i].pts <= pts; ++i)
        late = f->places[i].late;
    return late;
}

/* Hades: from the packet of time pts on, the layer comes so many packets late; what was known of a later place of the
 * same difference is of the same join, found again from further back */
static void set_late(struct dvbridge_fel *f, int64_t pts, int late)
{
    if (late_at(f, pts) == late)
        return;
    unsigned i = 0;
    while (i < f->num_places && f->places[i].pts < pts)
        ++i;
    unsigned next = i;
    while (next < f->num_places && (f->places[next].pts == pts || f->places[next].late == late))
        ++next;
    if (next == i) {
        if (f->num_places == LATE_PLACES) {
            /* (the first ones give way: a seek that far back counts the layer from there again) */
            memmove(f->places, f->places + 1, (LATE_PLACES - 1) * sizeof(*f->places));
            --f->num_places;
            i -= i > 0;
            next = i;
        }
        memmove(f->places + i + 1, f->places + i, (f->num_places - i) * sizeof(*f->places));
        ++f->num_places;
    } else {
        memmove(f->places + i + 1, f->places + next, (f->num_places - next) * sizeof(*f->places));
        f->num_places -= next - i - 1;
    }
    f->places[i].pts = pts;
    f->places[i].late = late;
}

/* Hades: whether an access unit of the layer has the picture of one that came just before it: a number that its
 * sequence already had, which no stream has (ITU-T H.265, 8.3.1). type: its unit type; order: its picture order count.
 * Looked for from the last random-access picture on: those start the count again, or can. */
static bool repeats_picture(struct dvbridge_fel *f, int type, int order)
{
    if (random_access_type(type))
        f->num_recent_order = 0;
    for (unsigned i = 0; i < f->num_recent_order; ++i)
        if (f->recent_order[i] == order)
            return true;
    if (f->num_recent_order == REPEAT_SPAN)
        memmove(f->recent_order, f->recent_order + 1, (--f->num_recent_order) * sizeof(*f->recent_order));
    f->recent_order[f->num_recent_order++] = order;
    return false;
}

static void keys_forget(struct dvbridge_fel *f)
{
    f->num_keys[0] = f->num_keys[1] = 0;
    f->alike.run = 0;
}

static void keys_pop(struct dvbridge_fel *f, unsigned layer)
{
    --f->num_keys[layer];
    memmove(f->keys[layer], f->keys[layer] + 1, f->num_keys[layer] * sizeof(**f->keys));
}

/* Hades: a random-access picture of a layer (0 the base, 1 the enhancement layer) while the pictures are paired by
 * picture order. False when what the last ones say is that the layers are paired a picture or more apart.
 *
 * Two layers that were coded together have their random-access pictures at the same pictures, with the same numbers
 * and unit types. Where the layer comes late, those of the layer come that many packets after those of the base layer,
 * at every one of them, wherever the encoder put them; but a layer that was started at a place counted in packets, or
 * after a sequence of fewer or more pictures than that of the base layer, has another identity than the same picture of
 * the base layer. LATE_KEYS of them in a row say so, and only where they are not all as far from each other: two layers
 * that were not coded together can each have one every so many pictures, some apart from the other's by chance, and
 * their numbers alike. One that has no counterpart, or another number, says that they were not coded together. */
static bool keys_match(struct dvbridge_fel *f, unsigned layer, struct layer_key key)
{
    if (f->num_keys[layer] == LATE_KEYS) {
        keys_pop(f, layer);
        f->alike.run = 0;
    }
    f->keys[layer][f->num_keys[layer]++] = key;
    while (f->num_keys[0] && f->num_keys[1]) {
        const struct layer_key b = f->keys[0][0], e = f->keys[1][0];
        const int64_t late = (int64_t)(e.packet - b.packet);
        if (b.type != e.type || b.order != e.order || late > LATE_PACKETS_MAX || late < -LATE_PACKETS_MAX) {
            f->alike.run = 0;
            if (late >= 0)
                keys_pop(f, 0);
            if (late <= 0)
                keys_pop(f, 1);
            continue;
        }
        keys_pop(f, 0);
        keys_pop(f, 1);
        if (b.identity == e.identity) { /* (paired with each other) */
            f->alike.run = 0;
            continue;
        }
        if (!f->alike.run || f->alike.late != late) {
            f->alike.run = 1;
            f->alike.late = (int)late;
            f->alike.from = b.pts;
            f->alike.spacing = 0;
            f->alike.varied = false;
        } else {
            const uint64_t spacing = b.packet - f->alike.last;
            if (!f->alike.spacing)
                f->alike.spacing = spacing;
            else if (spacing != f->alike.spacing)
                f->alike.varied = true;
            ++f->alike.run;
        }
        f->alike.last = b.packet;
        if (f->alike.run >= LATE_KEYS && f->alike.varied) {
            /* (once a place: a layer that started where it is known to come that late, and still is apart, would not
             * be helped by another start) */
            const bool known = f->alike.late && late_at(f, f->alike.from) == f->alike.late;
            set_late(f, f->alike.from, f->alike.late);
            f->alike.run = 0;
            if (!known)
                return false;
        }
    }
    return true;
}

/* Hades: the RPU of a split access unit of the layer, as FFmpeg's HEVC decoder takes it (dvbridge_mel.h), into
 * *rpu: none (size 0) when it has none of its own. False when it could not be copied. */
static bool layer_rpu(const struct dvbridge_fel *f, const AVPacket *packet, struct dvbridge_fel_rpu *rpu)
{
    struct dvbridge_rpu_find find = {0};
    dvbridge_rpu_units(packet->data, (size_t)packet->size, f->layer_length_size,
                       dvbridge_rpu_find_unit, &find);
    *rpu = (struct dvbridge_fel_rpu){0};
    if (!find.rpu)
        return true;
    const size_t size = rpu_length(find.rpu + 2, find.size - 2);
    rpu->data = av_memdup(find.rpu + 2, size);
    if (size && !rpu->data)
        return false;
    rpu->size = size;
    return true;
}

static void clear_queues(struct dvbridge_fel *f)
{
    for (unsigned i = 0; i < f->num_packets; ++i) {
        av_packet_free(&f->queue[i].packet);
        av_freep(&f->queue[i].rpu.data);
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
    f->surface_failed = f->surface_waiting = false;
}

/* Hades: the random-access picture of the layer whose place was being counted gives way: the access units queued
 * from it on go back to those that the layer passed over (their RPUs stay for a later start), and the layer waits
 * for a picture to start at as before. While it waits nothing else is queued. */
static void rank_cancel(struct dvbridge_fel *f)
{
    if (!f->rank.pending)
        return;
    for (unsigned i = 0; i < f->num_packets; ++i) {
        early_add(f, f->queue[i].order, f->queue[i].carrier, &f->queue[i].rpu);
        av_packet_free(&f->queue[i].packet);
    }
    f->preroll_packets += f->num_packets;
    f->num_packets = 0;
    f->packet_bytes = 0;
    f->rank.pending = false;
    ++f->wait.given_up;
    /* (the layer starts again at a random-access picture, decoded or not by its RPU) */
    dvbridge_layer_need_restart(&f->need);
}

/* Hades: nothing is counted from the last random-access picture of the base layer any more, until the next one */
static void rank_drop(struct dvbridge_fel *f)
{
    rank_cancel(f);
    f->rank.valid = false;
}

/* Hades: a base packet came while the layer waits for a picture to start at, by picture order. type: the unit type
 * of its picture; identity: its picture order (picture_identity()); pts: its time. */
static void rank_base(struct dvbridge_fel *f, int type, int64_t identity, int64_t pts)
{
    f->wait.base_keys += random_access_type(type);
    if (random_access_type(type) && !f->rank.pending) {
        memset(&f->rank, 0, sizeof(f->rank));
        f->rank.valid = true;
        f->rank.base_id = identity;
        f->rank.keys[0] = (struct layer_key){f->submitted, pts, identity,
                                             f->base_order.parser->output_picture_number, type};
        f->rank.seen[0] = 1;
        return;
    }
    if (!f->rank.valid)
        return;
    ++f->rank.since;
    if (!f->rank.base_leading_done && leading_type(type)) {
        ++f->rank.base_leading;
        return;
    }
    f->rank.base_leading_done = true;
    /* A picture that is presented before the random-access picture and is not one of its leading pictures: not
     * a stream that this count is made for. */
    if (type < 0 || identity < f->rank.base_id) {
        rank_drop(f);
        return;
    }
    if (identity - f->rank.base_id < RANK_SPAN) {
        const uint64_t i = (uint64_t)(identity - f->rank.base_id);
        f->rank.seen[i / 64] |= UINT64_C(1) << (i % 64);
        uint64_t a = f->rank.step, b = i; /* (Euclid's) */
        while (b) {
            const uint64_t r = a % b;
            a = b;
            b = r;
        }
        f->rank.step = a;
    }
    if (!f->rank.pending && f->rank.since >= RANK_SPAN)
        f->rank.valid = false;
}

/* Hades: the place of the random-access picture of the layer that waits for it (rank.pending), once it can be
 * known, and the layer starts there.
 *
 * (A layer that comes some packets late has that many pictures fewer before the packet of j: late_at().)
 *
 * Every picture that comes before a random-access picture in decoding order is presented before it, and so are
 * its leading pictures; every other picture after it is presented after it (ITU-T H.265, 7.4.3 and 8.1). So the
 * base pictures presented before the random-access picture b of the base layer are those of the packets before it
 * and its leading pictures, and the pictures of the layer presented before its random-access picture j are those of
 * the packets before it and its leading pictures. The two layers present the same pictures: with one picture of
 * each in every packet, the picture j is presented at the place
 *     (j - b) + leading(j) - leading(b)
 * among the base pictures presented from b on, counted from 0. Where the base layer does not reorder its pictures
 * and j is an IDR picture without leading pictures, that is the base picture of the packet of j (which the fork took
 * as such where the stream's parameters said that the base layer does not reorder: dvbridge_fel_submit()).
 *
 * The base pictures are known by their picture order, which is the order they are presented in. The place is
 * read as an identity only when every identity from the one of b to it has come, in the step that the identities
 * of the base pictures from b on have between them (their greatest common divisor; 1 for most streams): none can
 * come afterwards that would be presented before it, but in a stream that changes the step of its picture order. The pictures of the layer then take the identities of the base pictures by their
 * own picture order, as from any other picture the layer starts at (the two layers number their pictures alike).
 * The leading pictures of j are not decoded: they are presented before it, the pictures of the base layer before it
 * go out without the layer, and no other picture refers to them. */
static void rank_try(struct dvbridge_fel *f)
{
    if (!f->rank.pending)
        return;
    const bool waited = f->rank.since - f->rank.at > RANK_WAIT;
    if (!f->rank.layer_leading_done || !f->rank.base_leading_done) {
        if (waited)
            rank_cancel(f);
        return;
    }
    const int64_t place = (int64_t)f->rank.at + f->rank.layer_leading - f->rank.base_leading - f->rank.late;
    const int64_t step = (int64_t)f->rank.step;
    if (place < 0 || (place && !step && waited) || (step && place * step >= RANK_SPAN)) {
        rank_cancel(f);
        return;
    }
    for (int64_t i = 0; i <= place; ++i) {
        const int64_t bit = i * step;
        if (!step && i) {
            if (waited)
                rank_cancel(f);
            return;
        }
        if (!(f->rank.seen[bit / 64] >> (bit % 64) & 1)) {
            if (waited)
                rank_cancel(f);
            return;
        }
    }
    const int64_t identity = f->rank.base_id + place * step;
    unsigned m = 0;
    while (m < f->num_times && f->times[m].order != identity)
        ++m;
    /* (the queue holds the random-access picture first, then its leading pictures) */
    if (m == f->num_times || !f->num_packets || f->num_packets <= f->rank.layer_leading) {
        rank_cancel(f);
        return;
    }
    const int64_t delta = identity - f->rank.layer_id;
    for (unsigned i = 0; i < f->num_packets; ++i)
        f->queue[i].order += delta;
    for (unsigned i = 1; i <= f->rank.layer_leading; ++i) {
        own_identity(f, f->queue[i].order, f->queue[i].carrier, &f->queue[i].rpu);
        f->packet_bytes -= f->queue[i].packet->size;
        av_packet_free(&f->queue[i].packet);
    }
    const unsigned leading = f->rank.layer_leading;
    f->num_packets -= leading;
    memmove(f->queue + 1, f->queue + 1 + leading, (f->num_packets - 1) * sizeof(*f->queue));
    for (unsigned i = 0; i < f->num_early; ++i)
        own_identity(f, f->early[i].identity + delta, f->early[i].carrier, &f->early[i].rpu);
    early_forget(f);
    f->enhancement_order.offset += delta;
    f->enhancement_order.maximum += delta;
    f->anchor_pts = f->times[m].pts;
    prune_times(f, identity);
    f->synchronizing = false;
    f->rank.pending = f->rank.valid = false;
    ++f->ranked;
    /* (what the two pictures say of the place is one of LATE_KEYS: never enough to start again here) */
    f->rank.keys[1].identity = identity;
    keys_match(f, 0, f->rank.keys[0]);
    keys_match(f, 1, f->rank.keys[1]);
}

void dvbridge_fel_reset(struct dvbridge_fel *f)
{
    if (!f)
        return;
    clear_queues(f);
    /* Hades: what was counted for a start of the layer is of the layer before (the RPUs of the access units
     * whose time is known stay for the base pictures that are still to come) */
    memset(&f->rank, 0, sizeof(f->rank));
    early_forget(f);
    f->layer_sets = 0; /* (the parsers start again, below) */
    f->num_recent_order = 0;
    f->late_common = 0;
    keys_forget(f);
    f->synchronizing = true;
    f->anchor_pts = AV_NOPTS_VALUE;
    f->preroll_packets = 0;
    f->wait = (struct dvbridge_fel_wait){0};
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
    own_forget(f);
    early_forget(f);
    av_parser_close(f->base_order.parser);
    av_parser_close(f->enhancement_order.parser);
    avcodec_free_context(&f->base_order.context);
    avcodec_free_context(&f->enhancement_order.context);
    avcodec_free_context(&f->decoder);
    av_bsf_free(&f->split);
    /* (the pictures of the layer that are still held hold the count too) */
    av_buffer_unref(&f->surfaces);
    free(f);
}

/* The decoder context of the layer, as the module opens it (open_decoder()). Hades: its pictures take their surfaces
 * through the module, which counts them (counted_buffer()). */
static bool prepare_decoder(struct dvbridge_fel *f, AVCodecContext *decoder)
{
    if (!decoder || avcodec_parameters_to_context(decoder, f->split->par_out) < 0)
        return false;
    decoder->pkt_timebase = f->time_base;
    decoder->get_format = hardware_format;
    decoder->thread_count = 1;
    decoder->get_buffer2 = counted_buffer;
    decoder->opaque = f;
    return true;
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
    f->last_base = AV_NOPTS_VALUE;
    for (unsigned i = 0; i < BASE_TIMES_MAX; ++i)
        f->recent[i].pts = AV_NOPTS_VALUE;
    const AVPacketSideData *config =
        av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_HEVC_CONF);
    f->layer_config = config && config->size >= 23; /* (what dovi_split takes as the layer's) */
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
    f->surfaces = av_buffer_allocz(sizeof(struct surface_count));
    if (!f->surfaces)
        goto fail;
    atomic_init(&((struct surface_count *)f->surfaces->data)->live, 0);
    f->surface_limit = SURFACES_MAX;
    /* (Hades: Kodi opens a decoder context of its own on the device of the base decoder, open_decoder(), in place of
     * this one, which is never opened there; the host tests open this one, in software) */
    f->decoder = avcodec_alloc_context3(codec);
    if (!prepare_decoder(f, f->decoder))
        goto fail;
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
    /* Hades: a picture that found no free surface was not decoded, whatever the decoder answered for it (pump()
     * says why) */
    if (f->surface_failed)
        return false;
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
static void add_mark(struct dvbridge_fel *f, int64_t pts, int64_t carrier, uint8_t need,
                     struct dvbridge_fel_rpu *rpu)
{
    if (f->num_skipped == MAP_MAX) {
        av_freep(&f->skipped[0].rpu.data);
        --f->num_skipped;
        memmove(f->skipped, f->skipped + 1, f->num_skipped * sizeof(*f->skipped));
    }
    f->skipped[f->num_skipped].pts = pts;
    f->skipped[f->num_skipped].carrier = carrier;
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
    /* Hades: (while the place of a random-access picture of the layer is being counted, what is queued from it on
     * waits: it has no identities of base pictures yet; rank_try()) */
    while (f->num_packets && f->num_frames < QUEUE_MAX && !f->rank.pending) {
        AVPacket *packet = f->queue[0].packet;
        unsigned match = 0;
        /* Hades: an access unit that the stream gave its time has it; any other one takes the
         * time of the base picture of its picture order. */
        const bool timed = f->queue[0].time != AV_NOPTS_VALUE;
        while (!timed && match < f->num_times && f->times[match].order != f->queue[0].order)
            ++match;
        if (!timed && match == f->num_times) {
            /* Hades: while the layer is drained, the base packet of this access unit is not to come before the
             * end (the video thread drains both decoders when the stream runs dry, and a stream that goes on
             * after that starts both of them again: CDrainRestart). Its picture is not decoded, and the drain goes
             * on with the access units after it, whose base pictures have come: those that refer to it do not
             * come out of the decoder (FFmpeg's HEVC decoder makes no picture whose references are missing), and
             * their base pictures go out without the layer; the others are paired. Before, the layer failed
             * here, and the pictures it had decoded for the base pictures still to come out of their decoder were
             * thrown away: every one of them went out without the layer. */
            if (f->draining) {
                ++f->drain_dropped;
                f->packet_bytes -= packet->size;
                av_packet_free(&f->queue[0].packet);
                av_freep(&f->queue[0].rpu.data);
                --f->num_packets;
                memmove(f->queue, f->queue + 1, f->num_packets * sizeof(*f->queue));
                continue;
            }
            break; /* A reference EL picture can precede its corresponding BL. */
        }
        const int64_t pts = timed ? f->queue[0].time : f->times[match].pts;
        if (f->queue[0].need != DVBRIDGE_LAYER_DECODE) {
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
            add_mark(f, pts, f->queue[0].carrier, f->queue[0].need, &f->queue[0].rpu);
            f->resume = true;
            f->marked = true;
            ++f->not_decoded;
        } else {
            /* Hades: a picture of the layer needs a surface of its own, besides those its decoder holds (the new
             * picture takes one before the decoder lets go of the references it no longer needs). While the layer
             * holds as many as it may, the access unit waits, as when the queue is full, until a picture gives one
             * back: one that waits for its base picture is taken (it goes on with it, or is dropped), or the screen
             * is done with one. Its base pictures meanwhile wait for it as for any picture that is late, and go out
             * without it if it is too late (Kodi's GetPairedPicture()). So a fixed pool has a surface for every
             * picture, and one that grows never has more surfaces than the renderer keeps images of
             * (dvbridge_dmabuf.c). (A picture of the layer that the decoder makes up in place of a reference that is
             * missing takes one more: with a fixed pool, that one can find none free.) */
            if (surfaces_live(f) >= f->surface_limit) {
                if (!f->surface_waiting)
                    ++f->surface_waits;
                f->surface_waiting = true;
                break;
            }
            f->surface_waiting = false;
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
            } else if (f->marked && f->anchor_pts != AV_NOPTS_VALUE && pts < f->anchor_pts) {
                /* Hades: a leading picture of the random-access picture that the layer started
                 * again at: it refers to pictures that were not decoded, so its picture does not
                 * come (as after a seek) and it goes out without the layer; with the metadata of
                 * its own access unit (a mark, which answers before that). */
                if (f->queue[0].rpu.size) {
                    struct dvbridge_fel_rpu copy = {av_memdup(f->queue[0].rpu.data,
                                                              f->queue[0].rpu.size),
                                                    f->queue[0].rpu.size};
                    if (copy.data)
                        add_mark(f, pts, f->queue[0].carrier, DVBRIDGE_LAYER_WANTED, &copy);
                }
                /* Hades: when its RPU can carry a residual, that residual is lost, and it would be
                 * again at every random-access picture the layer starts again at: the layer is
                 * decoded for good in this stream from here on (dvbridge_mel.h), so that this
                 * happens once a stream at most. */
                if (f->queue[0].residual && !f->need.kept) {
                    f->need.kept = true;
                    f->need.kept_why = "a leading picture of a random-access picture that the layer "
                                       "started again at can carry a residual, and refers to pictures "
                                       "that were not decoded";
                }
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
            /* Hades: its RPU stays for its base picture, should that go out without its enhancement picture
             * (a picture that refers to one that was not decoded does not come, nor one that is late) */
            own_add(f, pts, f->queue[0].carrier, &f->queue[0].rpu);
        }
        if (!timed) {
            --f->num_times;
            memmove(f->times + match, f->times + match + 1,
                    (f->num_times - match) * sizeof(*f->times));
        }
        f->packet_bytes -= packet->size;
        av_packet_free(&packet);
        --f->num_packets;
        memmove(f->queue, f->queue + 1, f->num_packets * sizeof(*f->queue));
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
    /* Hades: a picture of the layer found no free surface: that is why */
    if (f->surface_failed)
        f->reason = surface_reason(f);
    else if (!f->reason)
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
    if (!prepare_decoder(f, f->decoder))
        return false;
    f->decoder->hw_device_ctx = av_buffer_ref(device);
    return f->decoder->hw_device_ctx && avcodec_open2(f->decoder, codec, NULL) >= 0;
}

/* Hades: whether two device contexts are of the same VAAPI display. Kodi makes a device context for every
 * VAAPI decoder it opens (VAAPI.cpp, CDecoder::Open()), and opens one each time the base decoder asks for a
 * format again (a new sequence of other parameters), always on the one display of its window system. The
 * enhancement decoder has its own surfaces on its own device context, which it keeps: on the same display
 * they are what they were, and the layer goes on. Another display is another device: the layer starts there
 * again, as before. */
static bool same_display(const AVBufferRef *a, const AVBufferRef *b)
{
    if (a->data == b->data)
        return true;
    const AVHWDeviceContext *x = (const AVHWDeviceContext *)a->data;
    const AVHWDeviceContext *y = (const AVHWDeviceContext *)b->data;
    if (x->type != AV_HWDEVICE_TYPE_VAAPI || y->type != AV_HWDEVICE_TYPE_VAAPI || !x->hwctx || !y->hwctx)
        return false;
    const AVVAAPIDeviceContext *u = x->hwctx, *v = y->hwctx;
    return u->display && u->display == v->display;
}

bool dvbridge_fel_device(struct dvbridge_fel *f, AVBufferRef *device, bool picture)
{
    if (!f || !device || ((AVHWDeviceContext *)device->data)->type != AV_HWDEVICE_TYPE_VAAPI)
        return false;
    if (f->opened && f->decoder->hw_device_ctx && same_display(f->decoder->hw_device_ctx, device))
        return pump(f);
    /* First use, or the base layer's decoder was set up again on another device (Hades: on another
     * display): the enhancement decoder follows it, from the next random-access point it can start
     * at. */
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
    /* Hades: and when it came, for a base picture that waits for the access unit that brings its RPU */
    ++f->submitted;
    f->recent[f->submitted % BASE_TIMES_MAX].pts = packet->pts;
    f->recent[f->submitted % BASE_TIMES_MAX].seq = f->submitted;
    f->recent[f->submitted % BASE_TIMES_MAX].rpu = rpu == DVBRIDGE_RPU_NO_RESIDUAL || rpu == DVBRIDGE_RPU_RESIDUAL;
    /* Hades: a base packet that comes while the layer is drained (the video thread squeezes the
     * pictures out of the decoders when the stream runs dry) ends the drain by starting the layer
     * again: said so, where the log said "unknown" */
    if (f->draining && !f->failed && !f->reason)
        f->reason = "a base packet came while the layer was drained (the stream had run dry)";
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
        rank_drop(f);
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
        /* A splice can reuse both the carrier PTS and the coded RPU. */
        forget_ring(f);
        own_forget(f);
        f->last_base = AV_NOPTS_VALUE;
        f->reason = "a base packet has the time of an earlier one";
        goto fail;
    }
    if (!f->timed) {
        /* Hades: while the layer waits for a picture to start at and counts from a random-access picture
         * of the base layer (rank_try()), the base pictures stay: the place it counts is one of them. The
         * oldest give way. */
        if (f->num_times == MAP_MAX && f->synchronizing && f->rank.valid) {
            --f->num_times;
            memmove(f->times, f->times + 1, f->num_times * sizeof(*f->times));
        }
        if (f->num_times == MAP_MAX) {
            f->reason = "too many base pictures wait for their enhancement pictures";
            goto fail;
        }
        if (!picture_identity(&f->base_order, packet, &base_identity)) {
            f->reason = "the base-layer picture order could not be parsed";
            goto fail;
        }
        bool twice = false;
        for (unsigned i = 0; i < f->num_times; ++i)
            twice |= f->times[i].order == base_identity;
        if (twice && f->synchronizing && f->rank.valid) {
            /* Hades: (kept for the count: of no use when two of them have the same identity) */
            f->num_times = 0;
            rank_drop(f);
        } else if (twice) {
            f->reason = "two base pictures have the same picture order";
            goto fail;
        }
        f->times[f->num_times].order = base_identity;
        f->times[f->num_times++].pts = packet->pts;
        if (f->synchronizing)
            rank_base(f, picture_type(packet->data, packet->size, f->base_length_size), base_identity, packet->pts);
        else if (f->base_order.parser->key_frame == 1 &&
                 !keys_match(f, 0, (struct layer_key){f->submitted, packet->pts, base_identity,
                                                      f->base_order.parser->output_picture_number,
                                                      picture_type(packet->data, packet->size, f->base_length_size)})) {
            f->reason = "the layer comes late in this stream, and was paired with neighbouring pictures";
            goto fail;
        }
    }
    /* Hades: by picture order, the enhancement pictures of this packet (rank_try() counts one in each) */
    unsigned layer_pictures = 0;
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
            if (result == AVERROR(EAGAIN)) {
                /* Hades: the place of a random-access picture of the layer, by picture order, is counted
                 * in packets that have one enhancement picture each */
                if (f->synchronizing && !f->timed && f->rank.valid) {
                    if (layer_pictures != 1)
                        rank_drop(f);
                    else
                        rank_try(f);
                }
                /* Hades: while the layer waits by picture order for a picture to start at and no place is being
                 * counted, the base pictures of the packets passed so far are of no further use: the layer starts
                 * at a random-access picture of both layers, and every picture before one in decoding order is
                 * presented before it (ITU-T H.265, 8.1). They were let go only for a packet with enhancement
                 * units (one that the layer passes over, or one that cannot be read, below); a run of packets
                 * without any, as in a stream whose layer starts after base pictures of its own (CB1 #208),
                 * filled the map and started the layer again ("too many base pictures wait") every 64 packets,
                 * and a random-access picture that came while it was full was lost for the start. */
                if (f->synchronizing && !f->timed && !f->rank.valid)
                    f->num_times = 0;
                return pump(f);
            }
            goto fail;
        }
        /* Hades: an access unit without enhancement units still gives its RPU now. That is
         * no enhancement picture: as when the filter gave nothing for it, its base picture goes
         * out without the layer. */
        if (!has_layer_unit(copy, f->layer_length_size)) {
            av_packet_free(&copy);
            continue;
        }
        const int layer_type = picture_type(copy->data, copy->size, f->layer_length_size);
        layer_pictures += layer_type >= 0;
        /* Hades: the parameter sets of the layer, when its access units bring them (the parser reads them before
         * the picture of the same access unit) */
        if (f->layer_sets != 3)
            dvbridge_rpu_units(copy->data, (size_t)copy->size, f->layer_length_size, parameter_set_unit,
                               &f->layer_sets);
        const bool own_sets = f->layer_config || f->layer_sets == 3;
        if (f->num_packets == QUEUE_MAX || copy->size <= 0 ||
            (size_t)copy->size > PACKET_BYTES_MAX - f->packet_bytes) {
            av_packet_free(&copy);
            f->reason = "the enhancement queue is full";
            goto fail;
        }
        if (!picture_identity(&f->enhancement_order, copy, &f->queue[f->num_packets].order)) {
            /* Hades: while the layer waits for a picture to start at, an access unit that cannot
             * be read is one that cannot start it, like any other. After a seek the parser may
             * have the parameter sets of the layer only from its next random-access picture on:
             * a stream of two tracks brings them with those pictures and nowhere else. */
            if (f->synchronizing) {
                /* Hades: by its time, its RPU stays for its base picture. By picture order such an
                 * access unit has no place: one whose place was being counted gives way. */
                struct dvbridge_fel_rpu own;
                if (f->timed && time != AV_NOPTS_VALUE && layer_rpu(f, copy, &own))
                    own_add(f, time, packet->pts, &own);
                av_packet_free(&copy);
                rank_cancel(f);
                if (!f->rank.valid)
                    f->num_times = 0;
                ++f->preroll_packets;
                ++f->wait.unreadable;
                continue;
            }
            av_packet_free(&copy);
            f->reason = "the picture order of an enhancement picture could not be parsed";
            goto fail;
        }
        /* Hades: an access unit that has the picture of one before it again, as where a file joined two clips and the
         * layer of the first one had a picture more. By its number it is no other picture, so no base picture is to
         * come for it: it would wait at the head of the queue, and nothing after it would be decoded, until the queue
         * was full and the layer started again at a place counted in packets, a picture apart from its own. It is
         * passed over, and the pictures after it go on being paired by their numbers.
         * (Not before the parameter sets of the layer: read with those of the base layer, the numbers are not its.) */
        if (!f->timed && own_sets &&
            repeats_picture(f, layer_type, f->enhancement_order.parser->output_picture_number)) {
            av_packet_free(&copy);
            ++f->repeated;
            /* (a place that waits for its count was counted without it) */
            if (f->rank.pending)
                rank_cancel(f);
            /* (counted once: a seek back can bring it again) */
            bool known = false;
            for (unsigned i = 0; i < f->num_places; ++i)
                known |= f->places[i].pts == packet->pts;
            if (!known)
                set_late(f, packet->pts, late_at(f, packet->pts) + 1);
            continue;
        }
        /* Hades: an IDR picture of the layer starts its picture order again: what the layer passed over
         * before it is not counted alike any more (rank_try()) */
        if (f->synchronizing && !f->timed && f->enhancement_order.parser->key_frame == 1 &&
            f->enhancement_order.parser->output_picture_number == 0)
            early_forget(f);
        f->wait.layer_keys += f->synchronizing && f->enhancement_order.parser->key_frame == 1;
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
                /* Hades: its RPU stays for the base picture of its time */
                struct dvbridge_fel_rpu own;
                if (layer_rpu(f, copy, &own))
                    own_add(f, time, packet->pts, &own);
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
            /* A random-access picture of both layers, with the same picture order count, in the same packet: the
             * same picture.
             * Hades: and nothing else starts the layer here. The fork also took an IDR picture of the layer alone
             * for the base picture of its packet where the base layer "does not reorder", which it knew from the
             * has_b_frames of the stream's parameters: a number read once, from the configuration the stream was
             * opened with (0 without one, where the parameter sets come in the packets) and never again, and that
             * placement is right only for an IDR picture of the layer without leading pictures. With a base layer
             * that reorders and that number read as 0, the layer started at the base picture of the packet, another
             * picture than its own, and every picture after it was paired with a neighbour's. That start is the place
             * that rank_try() counts, below: from the identities the base pictures have, whatever the stream says of
             * its reordering, with the leading pictures of both layers, and given up when it cannot be known. */
            bool common_key = bp->key_frame == 1 && ep->key_frame == 1 &&
                              bp->output_picture_number == ep->output_picture_number;
            /* Hades: where the layer is known to come late, two of the same number in one packet are two sequences
             * that start in a row, and the count says which one it is (rank_try()). A second one without a start in
             * between says that it does not come late there. */
            if (common_key && late_at(f, packet->pts)) {
                if (++f->late_common < 2)
                    common_key = false;
                else
                    set_late(f, packet->pts, 0);
            }
            if (common_key) {
                /* Hades: a random-access picture of the layer whose place was being counted gives way
                 * to this one; the access units passed over since the last IDR picture of the layer
                 * take the identities of their base pictures from here, for their RPUs. */
                const int64_t layer_identity = f->queue[f->num_packets].order;
                rank_cancel(f);
                const int64_t delta = base_identity - layer_identity;
                /* (an IDR picture: what came before it is of another picture order) */
                const bool idr = ep->key_frame == 1 && ep->output_picture_number == 0;
                f->enhancement_order.offset = base_identity - ep->output_picture_number;
                f->enhancement_order.maximum = base_identity;
                f->queue[f->num_packets].order = base_identity;
                f->anchor_pts = packet->pts;
                f->synchronizing = false;
                for (unsigned i = 0; !idr && i < f->num_early; ++i)
                    own_identity(f, f->early[i].identity + delta, f->early[i].carrier, &f->early[i].rpu);
                early_forget(f);
                prune_times(f, base_identity);
                memset(&f->rank, 0, sizeof(f->rank));
            } else if (f->rank.pending || (f->rank.valid && own_sets && ep->key_frame == 1 &&
                                           random_access_type(layer_type))) {
                /* Hades: a random-access picture of the layer that it does not share with the base layer,
                 * where the base layer may reorder its pictures: queued, and not decoded, until its place
                 * is known (rank_try()); and what comes after it, its leading pictures counted */
                if (!f->rank.pending) {
                    ++f->wait.counted;
                    f->rank.pending = true;
                    f->rank.at = f->rank.since;
                    f->rank.late = late_at(f, packet->pts);
                    f->rank.keys[1] = (struct layer_key){f->submitted, packet->pts, 0, ep->output_picture_number,
                                                         layer_type};
                    f->rank.layer_id = f->queue[f->num_packets].order;
                    f->rank.layer_leading = 0;
                    f->rank.layer_leading_done = false;
                } else if (!f->rank.layer_leading_done && leading_type(layer_type)) {
                    ++f->rank.layer_leading;
                } else {
                    f->rank.layer_leading_done = true;
                }
            } else {
                /* Hades: its RPU stays, for its base picture once the layer has started */
                struct dvbridge_fel_rpu own;
                if (f->rank.valid && own_sets && layer_rpu(f, copy, &own))
                    early_add(f, f->queue[f->num_packets].order, packet->pts, &own);
                av_packet_free(&copy);
                if (!f->rank.valid)
                    f->num_times = 0;
                /* Hades: no bound; the base pictures meanwhile go out without the layer. */
                ++f->preroll_packets;
                continue;
            }
        }
        else {
            if (f->timed ? !same_time(time, packet->pts, f->tolerance)
                         : f->queue[f->num_packets].order != base_identity) {
                /* evidence for the log: the layers are not coded in the same picture order */
                if (!f->order_mismatches++)
                    f->first_mismatch_pts = packet->pts;
            }
            if (!f->timed && f->enhancement_order.parser->key_frame == 1 &&
                !keys_match(f, 1, (struct layer_key){f->submitted, packet->pts, f->queue[f->num_packets].order,
                                                     f->enhancement_order.parser->output_picture_number, layer_type})) {
                av_packet_free(&copy);
                f->reason = "the layer comes late in this stream, and was paired with neighbouring pictures";
                goto fail;
            }
        }
        /* Hades: whether the access unit is decoded, by its RPU (dvbridge_mel.h); and the RPU that
         * the enhancement decoder takes from it, as FFmpeg's HEVC decoder takes one, for its
         * picture should it not be decoded */
        f->queue[f->num_packets].need = (uint8_t)dvbridge_layer_need_take(
            &f->need, rpu, f->enhancement_order.parser->key_frame == 1);
        f->queue[f->num_packets].residual =
            f->need.last == DVBRIDGE_RPU_RESIDUAL || f->need.last == DVBRIDGE_RPU_UNREAD;
        if (!layer_rpu(f, copy, &f->queue[f->num_packets].rpu)) {
            av_packet_free(&copy);
            goto fail;
        }
        f->queue[f->num_packets].time = time;
        f->queue[f->num_packets].carrier = packet->pts;
        f->packet_bytes += copy->size;
        f->queue[f->num_packets++].packet = copy;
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
    const int64_t carrier = f->skipped[i].carrier;
    const AVBufferRef *parsed = ring_find(f, rpu, carrier);
    if (rpu->size && !parsed && carrier != AV_NOPTS_VALUE &&
        (f->last_base == AV_NOPTS_VALUE || carrier > f->last_base))
        return 0;
    /* A missing or unreadable RPU cannot be supplied by a later, unrelated picture. */
    AVFrame *mark = parsed ? metadata_frame(pts, rpu, parsed) : av_frame_alloc();
    if (!mark)
        return -1;
    mark->pts = pts;
    ++*(wanted ? &f->wanted : &f->not_needed);
    *frame = mark;
    av_freep(&f->skipped[i].rpu.data);
    --f->num_skipped;
    memmove(f->skipped + i, f->skipped + i + 1, (f->num_skipped - i) * sizeof(*f->skipped));
    return wanted ? 4 : 3;
}

void dvbridge_fel_base_metadata(struct dvbridge_fel *f, int64_t carrier, const uint8_t *coded,
                                size_t coded_size, const uint8_t *parsed, size_t parsed_size)
{
    if (!f || carrier == AV_NOPTS_VALUE || !coded || !parsed || !parsed_size)
        return;
    const size_t size = rpu_length(coded, coded_size);
    if (!size || size > SIZE_MAX - sizeof(struct fel_reading))
        return;
    /* Equal bytes can refer to different earlier mappings. Share storage
     * only for an identical reading and keep each carrier's own entry. */
    struct fel_reading *r = NULL;
    for (unsigned i = 0; i < RING_MAX; ++i) {
        const unsigned j = (f->next_ring - i - 1) % RING_MAX;
        struct fel_reading *p = f->ring[j].reading;
        if (ring_coded(p, coded, size) && p->parsed->size == parsed_size &&
            !memcmp(p->parsed->data, parsed, parsed_size)) {
            r = p;
            ++r->users;
            break;
        }
    }
    if (!r) {
        r = av_malloc(sizeof(*r) + size);
        if (!r)
            return;
        r->parsed = av_buffer_alloc(parsed_size);
        if (!r->parsed) {
            av_free(r);
            return;
        }
        r->users = 1;
        r->size = size;
        memcpy(r->coded, coded, size);
        memcpy(r->parsed->data, parsed, parsed_size);
    }
    const unsigned k = f->next_ring++ % RING_MAX;
    ring_release(f, k);
    f->ring[k].carrier = carrier;
    f->ring[k].reading = r;
}
void dvbridge_fel_base_picture(struct dvbridge_fel *f, int64_t pts)
{
    if (f && pts != AV_NOPTS_VALUE && (f->last_base == AV_NOPTS_VALUE || pts > f->last_base))
        f->last_base = pts;
}

/* Hades: the answer for a base picture of time pts that goes out without its enhancement picture: 4, with a frame
 * that carries the RPU of its own enhancement access unit and the metadata that the base decoder made of it, when
 * the module knows them; 0 while one of them is still to come; 2 otherwise (the picture keeps the RPU carried with
 * it, as before). may_come: its access unit may come in a packet that is still to come (it is not known to have been
 * passed over): it is waited for, for a few base packets after the one of its time. */
static int without_layer(struct dvbridge_fel *f, int64_t pts, int64_t slack, bool may_come, AVFrame **frame)
{
    const int i = own_find(f, pts, slack);
    if (i < 0)
        return may_come && packets_after(f, pts, slack) < OWN_WAIT_PACKETS ? 0 : 2;
    const struct dvbridge_fel_rpu *rpu = &f->own[i].rpu;
    const AVBufferRef *parsed = rpu->size ? ring_find(f, rpu, f->own[i].carrier) : NULL;
    if (rpu->size && !parsed && f->own[i].carrier != AV_NOPTS_VALUE &&
        f->last_base != AV_NOPTS_VALUE && f->own[i].carrier > f->last_base)
        return 0; /* the base picture that brought it is still to come */
    AVFrame *made = parsed ? metadata_frame(pts, rpu, parsed) : NULL;
    own_remove(f, (unsigned)i);
    if (!made)
        return 2; /* no RPU of its own (it keeps the one before), or none that can be had */
    ++f->own_given;
    *frame = made;
    return 4;
}

/* Hades: an enhancement picture's own RPU is the one of its access unit, which its decoder reads. FFmpeg's decoder gives
 * a picture without the coded RPU when it could not read it, or when it did not see the earlier RPU whose mapping it
 * uses (the layer's decoder starts again after a seek or a failure, and does not see the access units it is not
 * given): it attaches the last mapping it read again, without the coded RPU, and the picture would keep the RPU
 * carried with its base picture, which is another picture's where the layers are coded in different picture order.
 * The base decoder reads every RPU of the stream, in order (dvbridge_fel_base_metadata()): such a picture waits for
 * the base picture that brought its RPU, if that is still to come, ... */
static bool own_rpu_pending(const struct dvbridge_fel *f, const AVFrame *picture, int own)
{
    const struct dvbridge_fel_rpu *rpu = &f->own[own].rpu;
    return rpu->size && !av_frame_get_side_data(picture, AV_FRAME_DATA_DOVI_RPU_BUFFER) &&
           !ring_find(f, rpu, f->own[own].carrier) &&
           f->own[own].carrier != AV_NOPTS_VALUE && f->last_base != AV_NOPTS_VALUE &&
           f->own[own].carrier > f->last_base;
}

/* ... and takes the base decoder's reading of it, as a picture whose access unit was not decoded does. A picture that
 * has its own coded RPU keeps its decoder's reading, which is compared with the base decoder's, for the log (the two
 * differ only where an RPU uses what an earlier one sent, which the layer's decoder may not have seen). */
static void own_metadata(struct dvbridge_fel *f, AVFrame *picture, int own)
{
    const struct dvbridge_fel_rpu *rpu = &f->own[own].rpu;
    if (!rpu->size)
        return; /* (an access unit without an RPU of its own: its picture keeps the one before) */
    const AVBufferRef *parsed = ring_find(f, rpu, f->own[own].carrier);
    const AVFrameSideData *coded = av_frame_get_side_data(picture, AV_FRAME_DATA_DOVI_RPU_BUFFER);
    const AVFrameSideData *read = av_frame_get_side_data(picture, AV_FRAME_DATA_DOVI_METADATA);
    if (coded && read) {
        f->layer_rpu_differ +=
            parsed && (parsed->size != read->size || memcmp(parsed->data, read->data, read->size) != 0);
        return;
    }
    if (!parsed) {
        ++f->layer_rpu_none;
        return;
    }
    AVBufferRef *metadata = av_buffer_ref(parsed);
    av_frame_remove_side_data(picture, AV_FRAME_DATA_DOVI_RPU_BUFFER);
    av_frame_remove_side_data(picture, AV_FRAME_DATA_DOVI_METADATA);
    AVFrameSideData *made = metadata ? av_frame_new_side_data(picture, AV_FRAME_DATA_DOVI_RPU_BUFFER, rpu->size)
                                     : NULL;
    if (!made || !av_frame_new_side_data_from_buf(picture, AV_FRAME_DATA_DOVI_METADATA, metadata)) {
        av_buffer_unref(&metadata);
        av_frame_remove_side_data(picture, AV_FRAME_DATA_DOVI_RPU_BUFFER);
        ++f->layer_rpu_none;
        return;
    }
    memcpy(made->data, rpu->data, rpu->size);
    ++f->layer_rpu_base;
}

void dvbridge_fel_base_picture_rpu(struct dvbridge_fel *f, int64_t pts, bool coded)
{
    dvbridge_fel_base_picture(f, pts);
    if (!f || coded || pts == AV_NOPTS_VALUE)
        return;
    /* Hades: the packet of this picture brought an RPU that the module read as far as its NLQ, and the base decoder
     * gave the picture without it: FFmpeg could not read the rest of it (ff_dovi_rpu_parse() fails after the NLQ on
     * the metadata, its extension blocks, the CRC or the terminator) and forgot every mapping it had
     * (ff_dovi_ctx_unref()). So does the module's reader. The RPUs it read after this one, in decoding order, may
     * have used a mapping that FFmpeg no longer has: the layer is decoded for good in this stream (more decoding,
     * never less: dvbridge_mel.h). */
    const int64_t slack = f->timed ? f->tolerance : 0;
    for (unsigned i = 0; i < BASE_TIMES_MAX; ++i) {
        if (!f->recent[i].rpu || f->recent[i].pts == AV_NOPTS_VALUE || !same_time(f->recent[i].pts, pts, slack))
            continue;
        f->recent[i].rpu = false;
        dvbridge_rpu_nlq_forget(&f->rpu);
        ++f->rpu_lost;
        if (!f->need.kept) {
            f->need.kept = true;
            f->need.kept_why = "the base decoder could not read an RPU that this module read as far as its NLQ, "
                               "and forgot the mappings that later RPUs may use";
        }
        return;
    }
}

void dvbridge_fel_rpu_counts(const struct dvbridge_fel *f, struct dvbridge_fel_rpus *out)
{
    if (!out)
        return;
    *out = (struct dvbridge_fel_rpus){0};
    if (!f)
        return;
    out->read = f->rpu.read;
    out->use_prev = f->rpu.use_prev;
    out->compressed = f->rpu.compressed;
    out->layer_from_base = f->layer_rpu_base;
    out->layer_none = f->layer_rpu_none;
    out->layer_differ = f->layer_rpu_differ;
    out->lost = f->rpu_lost;
}

int dvbridge_fel_layer_rpu(struct dvbridge_fel *f, int64_t pts, AVFrame **frame)
{
    if (!f || !frame || *frame || pts == AV_NOPTS_VALUE)
        return 0;
    const int64_t slack = f->timed ? f->tolerance : 0;
    if (no_one_time(f, pts))
        return 0;
    own_drop_before(f, pts, slack);
    const int i = own_find(f, pts, slack);
    const AVBufferRef *parsed = i >= 0 ? ring_find(f, &f->own[i].rpu, f->own[i].carrier) : NULL;
    AVFrame *made = parsed ? metadata_frame(pts, &f->own[i].rpu, parsed) : NULL;
    if (!made)
        return 0;
    own_remove(f, (unsigned)i);
    ++f->own_given;
    *frame = made;
    return 1;
}

void dvbridge_fel_wait_counts(const struct dvbridge_fel *f, struct dvbridge_fel_wait *out)
{
    if (out)
        *out = f ? f->wait : (struct dvbridge_fel_wait){0};
}

unsigned dvbridge_fel_own_rpus(const struct dvbridge_fel *f)
{
    return f ? f->own_given : 0;
}

unsigned dvbridge_fel_ranked(const struct dvbridge_fel *f)
{
    return f ? f->ranked : 0;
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
    const bool ambiguous = no_one_time(f, pts);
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
    /* Hades: (likewise what is kept of the RPUs of the access units of earlier times) */
    own_drop_before(f, pts, slack);
    /* Preroll before a recoverable EL picture, not a substitute.
     * Hades: with the RPU of its own access unit when the module knows it (not for a time that is
     * not of one picture alone). */
    if (f->synchronizing || (f->anchor_pts != AV_NOPTS_VALUE && pts < f->anchor_pts)) {
        /* (by picture order, while the layer waits, the time of an access unit is known only once it
         * starts: rank_try()) */
        const bool may_come = f->timed || !f->synchronizing || f->rank.pending;
        return ambiguous ? 2 : without_layer(f, pts, slack, may_come, frame);
    }
    for (unsigned i = 0; i < f->num_frames;) {
        AVFrame *candidate = f->frames[i];
        /* Hades: (the distance of two times as same_time() takes it: a difference of times of a
         * stream is no int64_t where they are far apart) */
        if (candidate->pts > pts && !same_time(candidate->pts, pts, slack)) {
            ++i;
            continue;
        }
        const bool pair = !ambiguous && (candidate->pts >= pts || same_time(candidate->pts, pts, slack));
        /* Hades: (its RPU comes with its enhancement picture: own_metadata()) */
        const int own = pair ? own_find(f, pts, slack) : -1;
        if (own >= 0 && own_rpu_pending(f, candidate, own))
            return 0;
        --f->num_frames;
        memmove(f->frames + i, f->frames + i + 1,
                (f->num_frames - i) * sizeof(*f->frames));
        if (pair) {
            candidate->pts = pts;
            if (own >= 0) {
                own_metadata(f, candidate, own);
                own_remove(f, (unsigned)own);
            }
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
        /* Hades: (its access unit came before the one of that later picture, if it came: with the RPU of its
         * own access unit when the module knows it) */
        const int answer = without_layer(f, pts, slack, false, frame);
        if (answer)
            ++f->passed_missing;
        return answer;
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
    /* Hades: (the places where the layer comes late are moved with the times) */
    for (unsigned i = 0; i < f->num_places; ++i)
        f->places[i].pts += zero - f->zero;
    /* Hades: what is known of the packets before stays: their times are all before the ones that come, and their
     * pictures are still to come out of the decoders. (After a flush nothing of them is left to keep:
     * dvbridge_fel_base_flushed().) */
    if (f->zero_twice)
        f->zero_before = f->zero;
    f->zero_twice = false;
    f->zero = zero;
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
    /* Hades: nor are the RPUs kept for the base pictures that were to come */
    own_forget(f);
    f->last_base = AV_NOPTS_VALUE;
    for (unsigned i = 0; i < BASE_TIMES_MAX; ++i)
        f->recent[i].pts = AV_NOPTS_VALUE;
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

int dvbridge_fel_late(const struct dvbridge_fel *f, struct dvbridge_fel_lateness *out)
{
    const int late = f && f->num_places ? f->places[f->num_places - 1].late : 0;
    if (out)
        *out = f && f->num_places ? (struct dvbridge_fel_lateness){f->num_places, f->repeated, f->places[0].pts,
                                                                    f->places[f->num_places - 1].pts}
                                  : (struct dvbridge_fel_lateness){0};
    return late;
}

unsigned dvbridge_fel_order_mismatches(const struct dvbridge_fel *f, int64_t *first_pts)
{
    if (!f)
        return 0;
    if (first_pts)
        *first_pts = f->first_mismatch_pts;
    return f->order_mismatches;
}
