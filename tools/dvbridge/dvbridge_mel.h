/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_MEL_H
#define DVBRIDGE_MEL_H
/* Hades: whether the enhancement layer of a profile 7 stream is decoded.
 *
 * An enhancement picture adds to its picture only the residual of its NLQ (the linear dead zone of
 * ETSI GS CCM 001; FFmpeg's AVDOVINLQParams). For a sample e of the layer, in each component,
 *     residual = sign(e - offset) * (|e - offset| * slope + threshold)
 * (libplacebo's sh_dovi_compose_nlq(), which folds the half step of the slope into the threshold).
 * The bridge draws a residual where libplacebo's mapping of the metadata says nlq_active
 * (pl_map_dovi_metadata(), which dvbridge_map_color() calls) and leaves the layer out otherwise,
 * before it draws anything (pass_init() of libplacebo's renderer). An RPU says that its picture has
 * no residual, whatever the samples of its layer are, exactly when that mapping draws none:
 *   - its residual is disabled (disable_residual_flag), or
 *   - its NLQ is the linear dead zone with, in each of the three components, nlq_offset 0,
 *     vdr_in_max 1 (1 << coef_log2_denom), linear_deadzone_slope 0 and linear_deadzone_threshold 0
 *     (pl_avdovi_nlq_is_trivial(); the NLQ of a minimal enhancement layer, MEL, as dovi_tool
 *     writes it and as Kodi's strDVELType reads it for the usual denominator of 23).
 * A slope and a threshold of 0 make the residual 0 for every sample. Any other NLQ can carry a
 * residual (FEL), also in a picture whose layer happens to sit at the offset everywhere: such a
 * layer is decoded.
 *
 * dvbridge_rpu_nlq_packet() reads that from an access unit as it comes, before it is decoded: the
 * RPU that FFmpeg's HEVC decoder takes from it, read as ff_dovi_rpu_parse() reads it as far as the
 * NLQ, with the mappings that earlier RPUs sent and later ones use again. What it cannot read it
 * says so (DVBRIDGE_RPU_UNREAD), and the layer is then decoded.
 *
 * dvbridge_layer_need_take() decides, access unit by access unit in decoding order, whether the
 * enhancement access unit is decoded:
 *   - The layer stops only at one of its random-access pictures whose RPU says no residual: an
 *     enhancement picture refers only to pictures of its own group (from a random-access picture
 *     to the next), so no picture of a group that is being decoded loses a reference.
 *   - The metadata of a picture whose enhancement access unit is not decoded is the RPU of that
 *     access unit all the same (dvbridge_fel_layer_metadata()): the module keeps it, and finds what
 *     the base decoder made of it among the base pictures it gave (dvbridge_fel_base_metadata()),
 *     which is another one than the picture of its time when the layers are coded in different
 *     picture order. So every picture goes out with the metadata it has when the layer is decoded.
 *   - While the layer is not decoded, an RPU that can carry a residual (FEL) starts it again at
 *     its next random-access picture, the first it can start at. The pictures until then go
 *     without their residual (DVBRIDGE_LAYER_WANTED), and from then on the layer is decoded for
 *     good in that stream: its RPUs change between MEL and FEL within groups of pictures, where
 *     leaving the layer out loses residuals. So that loss is once a stream at most, and never
 *     longer than until the next random-access picture of the layer.
 *   - Where the RPU of the random-access picture itself can carry a residual, the layer starts
 *     again there, and its leading pictures (presented before it, decoded after it) refer to
 *     pictures that were not decoded: they go without the layer, as after a seek. When one of
 *     them can carry a residual, that residual is lost, and the layer is decoded for good in that
 *     stream from then on too (dvbridge_fel.c, pump()): it would be lost again at every such start.
 *     So that loss, too, is once a stream at most.
 *   - An access unit without an RPU of its own changes nothing (its picture keeps the RPU before).
 * A seek, or the layer starting again for any other reason, starts it at a random-access picture
 * again (dvbridge_layer_need_restart()); what a stream showed stays. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum dvbridge_rpu_residual {
    DVBRIDGE_RPU_NONE = 0,    /* no RPU that the base decoder takes, or one that changes nothing */
    DVBRIDGE_RPU_NO_RESIDUAL, /* MEL, or the residual disabled */
    DVBRIDGE_RPU_RESIDUAL,    /* can carry a residual (FEL) */
    DVBRIDGE_RPU_UNREAD,      /* could not be read here: as one that can */
};

/* the ids of the mappings (vdr_rpu_id), DOVI_MAX_DM_ID + 1 */
#define DVBRIDGE_RPU_IDS 16
/* of an RPU, without emulation prevention, the bytes that are read: the NLQ comes well before */
#define DVBRIDGE_RPU_BYTES 4096

struct dvbridge_rpu_nlq {
    /* the NLQ of the mapping of each id that an RPU sent, which a later one may use again
     * (use_prev_vdr_rpu), as FFmpeg's DOVIContext keeps it */
    struct dvbridge_rpu_mapping {
        bool known;
        bool linear; /* nlq_method_idc is the linear dead zone, else none */
        uint16_t offset[3];
        uint64_t vdr_in_max[3], slope[3], threshold[3];
    } mapping[DVBRIDGE_RPU_IDS];
    /* Hades, for the log: the RPUs read (as far as their compression), those of them that use a mapping an earlier
     * one sent (use_prev_vdr_rpu_flag) and those with compressed metadata: what makes the metadata of a picture
     * depend on RPUs before it, which a decoder that did not see them (the enhancement layer's, after it starts
     * again) parses otherwise. dvbridge_rpu_nlq_forget() leaves them. */
    unsigned read, use_prev, compressed;
};

/* For a test that rewrites an RPU: where, in bits of what dvbridge_rpu_nlq_read() was given, its
 * fields are. */
struct dvbridge_rpu_where {
    size_t disable_bit;        /* disable_residual_flag */
    size_t method_start;       /* nlq_method_idc, and the two NLQ pivots after it */
    size_t nlq_start, nlq_end; /* the NLQ of the three components; nlq_start == nlq_end: none */
    size_t end;                /* where the reading stopped (after the NLQ) */
    bool dm_present;           /* vdr_dm_metadata_present */
    bool fixed;                /* coefficients in fixed point */
    unsigned denom, el_bit_depth, bl_bit_depth, dm_compression;
};

struct dvbridge_rpu_bits {
    const uint8_t *data;
    size_t size, bit;
    bool over;
};

static inline uint64_t dvbridge_rpu_bits_get(struct dvbridge_rpu_bits *b, unsigned n)
{
    uint64_t value = 0;
    if (b->over || n > 64 || b->bit + n > b->size * 8) {
        b->over = true;
        return 0;
    }
    for (unsigned i = 0; i < n; ++i, ++b->bit)
        value = value << 1 | (b->data[b->bit >> 3] >> (7 - (b->bit & 7)) & 1);
    return value;
}

/* ue(v), as get_ue_golomb_long(): at most 31 zeros before the first one */
static inline uint64_t dvbridge_rpu_bits_ue(struct dvbridge_rpu_bits *b)
{
    unsigned zeros = 0;
    while (!b->over && !dvbridge_rpu_bits_get(b, 1)) {
        if (++zeros > 31) {
            b->over = true;
            return 0;
        }
    }
    return b->over ? 0 : ((uint64_t)1 << zeros) - 1 + dvbridge_rpu_bits_get(b, zeros);
}

/* An unsigned coefficient as FFmpeg's get_ue_coef() gives it, as far as what is read here asks:
 * 0, 1 << denom, or another value. In floating point that is the number times 2^32, made an
 * integer: 0 for less than one in magnitude, 2^32 for exactly 1.0. */
static inline uint64_t dvbridge_rpu_ue_coef(struct dvbridge_rpu_bits *b, bool fixed, unsigned denom)
{
    if (fixed) {
        const uint64_t whole = dvbridge_rpu_bits_ue(b);
        return whole << denom | dvbridge_rpu_bits_get(b, denom);
    }
    union { uint32_t u; float f; } v = {.u = (uint32_t)dvbridge_rpu_bits_get(b, 32)};
    const double times = (double)v.f * 4294967296.0;
    return times > -1.0 && times < 1.0 ? 0 : times == 4294967296.0 ? UINT64_C(1) << 32 : UINT64_MAX;
}

static inline void dvbridge_rpu_se_coef(struct dvbridge_rpu_bits *b, bool fixed, unsigned denom)
{
    if (fixed)
        dvbridge_rpu_bits_ue(b);
    dvbridge_rpu_bits_get(b, fixed ? denom : 32);
}

/* FFmpeg's ff_dovi_ctx_unref() and ff_dovi_ctx_flush(): the mappings are forgotten (a reading
 * that fails there, and a flush of the base decoder) */
static inline void dvbridge_rpu_nlq_forget(struct dvbridge_rpu_nlq *s)
{
    memset(s->mapping, 0, sizeof(s->mapping));
}

/* The reading failed where ff_dovi_rpu_parse() forgets the mappings (VALIDATE and the other
 * failures that call ff_dovi_ctx_unref()): so does this. */
static inline enum dvbridge_rpu_residual dvbridge_rpu_unread(struct dvbridge_rpu_nlq *s,
                                                             bool forget)
{
    if (forget)
        dvbridge_rpu_nlq_forget(s);
    return DVBRIDGE_RPU_UNREAD;
}

/* rpu: the RPU unit after its two header bytes, without emulation prevention (what FFmpeg's HEVC
 * decoder gives ff_dovi_rpu_parse()). where: NULL, or for a test. */
static inline enum dvbridge_rpu_residual dvbridge_rpu_nlq_read(struct dvbridge_rpu_nlq *s,
                                                               const uint8_t *rpu, size_t size,
                                                               struct dvbridge_rpu_where *where)
{
    struct dvbridge_rpu_where w = {0};
    if (size < 5)
        return DVBRIDGE_RPU_UNREAD;
    if (rpu[0] != 25) /* the prefix of an RPU in a NAL unit */
        return dvbridge_rpu_unread(s, true);
    ++rpu;
    --size;
    while (size && !rpu[size - 1])
        --size;
    struct dvbridge_rpu_bits b = {.data = rpu, .size = size};
/* (as FFmpeg's VALIDATE(): at most hi; every lower bound is 0 but the one of the denominator) */
#define DVBRIDGE_RPU_CHECK(v, hi)                                                                 \
    do {                                                                                          \
        if (b.over || (v) > (hi))                                                                 \
            return dvbridge_rpu_unread(s, true);                                                  \
    } while (0)
    /* (an RPU of another type FFmpeg passes over, and its picture keeps the RPU before) */
    if (dvbridge_rpu_bits_get(&b, 6) != 2)
        return b.over ? DVBRIDGE_RPU_UNREAD : DVBRIDGE_RPU_NONE;
    const unsigned format = (unsigned)dvbridge_rpu_bits_get(&b, 11);
    dvbridge_rpu_bits_get(&b, 8); /* vdr_rpu_profile, vdr_rpu_level */
    if (!dvbridge_rpu_bits_get(&b, 1)) /* vdr_seq_info_present_flag */
        return dvbridge_rpu_unread(s, true);
    dvbridge_rpu_bits_get(&b, 1); /* chroma_resampling_explicit_filter_flag */
    const uint64_t type = dvbridge_rpu_bits_get(&b, 2);
    DVBRIDGE_RPU_CHECK(type, 1);
    w.fixed = type == 0;
    uint64_t denom = 32;
    if (w.fixed) {
        denom = dvbridge_rpu_bits_ue(&b);
        if (denom < 13)
            return dvbridge_rpu_unread(s, true);
        DVBRIDGE_RPU_CHECK(denom, 32);
    }
    w.denom = (unsigned)denom;
    dvbridge_rpu_bits_get(&b, 3); /* vdr_rpu_normalized_idc, bl_video_full_range_flag */
    if (format & 0x700)
        return dvbridge_rpu_unread(s, true);
    const uint64_t bl = dvbridge_rpu_bits_ue(&b), el = dvbridge_rpu_bits_ue(&b);
    const uint64_t vdr = dvbridge_rpu_bits_ue(&b);
    DVBRIDGE_RPU_CHECK(bl, 8);
    DVBRIDGE_RPU_CHECK(el & 0xff, 8);
    DVBRIDGE_RPU_CHECK(el >> 8, 0xff);
    DVBRIDGE_RPU_CHECK(vdr, 8);
    w.bl_bit_depth = (unsigned)bl + 8;
    w.el_bit_depth = (unsigned)(el & 0xff) + 8;
    dvbridge_rpu_bits_get(&b, 1); /* spatial_resampling_filter_flag */
    const uint64_t dm_compression = dvbridge_rpu_bits_get(&b, 3);
    w.dm_compression = (unsigned)dm_compression;
    dvbridge_rpu_bits_get(&b, 1); /* el_spatial_resampling_filter_flag */
    w.disable_bit = b.bit;
    const bool disabled = dvbridge_rpu_bits_get(&b, 1);
    w.dm_present = dvbridge_rpu_bits_get(&b, 1);
    if (!b.over) {
        ++s->read;
        s->compressed += dm_compression != 0;
    }
    /* (FFmpeg gives up without forgetting the mappings) */
    if (b.over || dm_compression > 1 || (dm_compression && !w.dm_present))
        return DVBRIDGE_RPU_UNREAD;
    const bool use_prev = dvbridge_rpu_bits_get(&b, 1);
    s->use_prev += use_prev && !b.over;
    const struct dvbridge_rpu_mapping *mapping;
    if (use_prev) {
        uint64_t id = dvbridge_rpu_bits_ue(&b);
        DVBRIDGE_RPU_CHECK(id, DVBRIDGE_RPU_IDS - 1);
        if (!s->mapping[id].known)
            id = 0;
        if (!s->mapping[id].known)
            return dvbridge_rpu_unread(s, true);
        mapping = &s->mapping[id];
        w.nlq_start = w.nlq_end = b.bit;
    } else {
        const uint64_t id = dvbridge_rpu_bits_ue(&b);
        DVBRIDGE_RPU_CHECK(id, DVBRIDGE_RPU_IDS - 1);
        struct dvbridge_rpu_mapping *m = &s->mapping[id];
        m->known = true;
        dvbridge_rpu_bits_ue(&b); /* mapping_color_space */
        dvbridge_rpu_bits_ue(&b); /* mapping_chroma_format_idc */
        unsigned pivots[3];
        for (int c = 0; c < 3; ++c) {
            const uint64_t n = dvbridge_rpu_bits_ue(&b);
            DVBRIDGE_RPU_CHECK(n, 7);
            pivots[c] = (unsigned)n + 2;
            for (unsigned i = 0; i < pivots[c]; ++i)
                dvbridge_rpu_bits_get(&b, w.bl_bit_depth);
        }
        if (!disabled) {
            w.method_start = b.bit;
            const uint64_t method = dvbridge_rpu_bits_get(&b, 3);
            dvbridge_rpu_bits_get(&b, 2 * w.bl_bit_depth); /* nlq pivots */
            DVBRIDGE_RPU_CHECK(method, 0); /* linear dead zone, the only one FFmpeg takes */
        }
        m->linear = !disabled;
        const uint64_t x = dvbridge_rpu_bits_ue(&b), y = dvbridge_rpu_bits_ue(&b);
        DVBRIDGE_RPU_CHECK(x, 0xfffe);
        DVBRIDGE_RPU_CHECK(y, 0xfffe);
        for (int c = 0; c < 3; ++c) {
            for (unsigned i = 0; i + 1 < pivots[c]; ++i) {
                const uint64_t idc = dvbridge_rpu_bits_ue(&b);
                DVBRIDGE_RPU_CHECK(idc, 1);
                if (idc == 0) { /* polynomial */
                    const uint64_t order = dvbridge_rpu_bits_ue(&b);
                    DVBRIDGE_RPU_CHECK(order, 1);
                    if (order == 0 && dvbridge_rpu_bits_get(&b, 1)) /* linear interpolation */
                        return dvbridge_rpu_unread(s, true);
                    for (uint64_t k = 0; k <= order + 1; ++k)
                        dvbridge_rpu_se_coef(&b, w.fixed, w.denom);
                } else { /* MMR */
                    const uint64_t order = dvbridge_rpu_bits_get(&b, 2);
                    DVBRIDGE_RPU_CHECK(order, 2);
                    dvbridge_rpu_se_coef(&b, w.fixed, w.denom);
                    for (uint64_t k = 0; k < (order + 1) * 7; ++k)
                        dvbridge_rpu_se_coef(&b, w.fixed, w.denom);
                }
            }
        }
        w.nlq_start = b.bit;
        if (!disabled) {
            for (int c = 0; c < 3; ++c) {
                m->offset[c] = (uint16_t)dvbridge_rpu_bits_get(&b, w.el_bit_depth);
                m->vdr_in_max[c] = dvbridge_rpu_ue_coef(&b, w.fixed, w.denom);
                m->slope[c] = dvbridge_rpu_ue_coef(&b, w.fixed, w.denom);
                m->threshold[c] = dvbridge_rpu_ue_coef(&b, w.fixed, w.denom);
            }
        }
        w.nlq_end = b.bit;
        if (b.over)
            return dvbridge_rpu_unread(s, true);
        mapping = m;
    }
#undef DVBRIDGE_RPU_CHECK
    w.end = b.bit;
    if (where)
        *where = w;
    if (disabled)
        return DVBRIDGE_RPU_NO_RESIDUAL;
    /* (residual not disabled, and a mapping that has no NLQ: the bridge draws no such picture) */
    if (!mapping->linear)
        return DVBRIDGE_RPU_RESIDUAL;
    for (int c = 0; c < 3; ++c) {
        if (mapping->offset[c] || mapping->vdr_in_max[c] != UINT64_C(1) << w.denom ||
            mapping->slope[c] || mapping->threshold[c])
            return DVBRIDGE_RPU_RESIDUAL;
    }
    return DVBRIDGE_RPU_NO_RESIDUAL;
}

/* The units of an access unit, framed with a length of length_size bytes before each (hvcC) or
 * with start codes (0). Calls take(unit, size, context) for each, in order, until it returns
 * false. */
static inline void dvbridge_rpu_units(const uint8_t *data, size_t size, int length_size,
                                      bool (*take)(const uint8_t *, size_t, void *), void *context)
{
    const uint8_t *end = data + size;
    if (length_size) {
        while ((size_t)(end - data) > (size_t)length_size) {
            size_t length = 0;
            for (int i = 0; i < length_size; ++i)
                length = length << 8 | *data++;
            if (length > (size_t)(end - data))
                return;
            if (length && !take(data, length, context))
                return;
            data += length;
        }
        return;
    }
    /* a unit runs from after a start code to the next one; the zero bytes before that are not
     * its own (trailing_zero_8bits, and the first byte of a start code of four). Hades: the
     * start codes are found by their last byte (memchr(), which looks at many bytes at a time),
     * the same ones and in the same order as a look at every byte would find them: no start code
     * ends before the first 1 from p + 2 on. */
    const uint8_t *unit = NULL;
    for (const uint8_t *p = data; p + 3 <= end;) {
        const uint8_t *one = memchr(p + 2, 1, (size_t)(end - (p + 2)));
        if (!one)
            break;
        p = one - 2;
        if (p[0] || p[1]) {
            ++p;
            continue;
        }
        if (unit) {
            const uint8_t *last = p;
            while (last > unit && !last[-1])
                --last;
            if (last > unit && !take(unit, (size_t)(last - unit), context))
                return;
        }
        p += 3;
        unit = p;
    }
    if (unit) {
        const uint8_t *last = end;
        while (last > unit && !last[-1])
            --last;
        if (last > unit)
            take(unit, (size_t)(last - unit), context);
    }
}

struct dvbridge_rpu_find {
    unsigned index;
    const uint8_t *rpu;
    size_t size;
};

/* As FFmpeg's HEVC decoder takes the RPU of an access unit (decode_nal_units()): the last unit of
 * type 62 that is not the first unit, of layer 0 and temporal id 0, with more than its header.
 * A unit that FFmpeg's splitting leaves out (forbidden bit, temporal id 0 coded as -1) does not
 * count. */
static inline bool dvbridge_rpu_find_unit(const uint8_t *unit, size_t size, void *context)
{
    struct dvbridge_rpu_find *f = context;
    if (size < 2 || unit[0] & 0x80 || !(unit[1] & 7))
        return true;
    const unsigned type = unit[0] >> 1 & 0x3f, layer = (unit[0] & 1) << 5 | unit[1] >> 3;
    if (f->index++ && type == 62 && !layer && (unit[1] & 7) == 1 && size > 2) {
        f->rpu = unit;
        f->size = size;
    }
    return true;
}

/* The RPU of a unit after its two header bytes, without emulation prevention (00 00 03 is 00 00),
 * into out; at most DVBRIDGE_RPU_BYTES. */
static inline size_t dvbridge_rpu_unescape(const uint8_t *unit, size_t size, uint8_t *out)
{
    size_t n = 0;
    unsigned zeros = 0;
    for (size_t i = 2; i < size && n < DVBRIDGE_RPU_BYTES; ++i) {
        if (zeros >= 2 && unit[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = unit[i] ? 0 : zeros + 1;
        out[n++] = unit[i];
    }
    return n;
}

/* What the RPU of the access unit of a base packet (the units of both layers and the RPU) says. */
static inline enum dvbridge_rpu_residual dvbridge_rpu_nlq_packet(struct dvbridge_rpu_nlq *s,
                                                                 const uint8_t *data, size_t size,
                                                                 int length_size)
{
    struct dvbridge_rpu_find find = {0};
    if (!s || !data)
        return DVBRIDGE_RPU_UNREAD;
    dvbridge_rpu_units(data, size, length_size, dvbridge_rpu_find_unit, &find);
    if (!find.rpu)
        return DVBRIDGE_RPU_NONE;
    uint8_t rpu[DVBRIDGE_RPU_BYTES];
    const size_t n = dvbridge_rpu_unescape(find.rpu, find.size, rpu);
    return dvbridge_rpu_nlq_read(s, rpu, n, NULL);
}

enum dvbridge_layer_verdict {
    DVBRIDGE_LAYER_DECODE = 0,
    DVBRIDGE_LAYER_NOT_NEEDED, /* not decoded: its picture has no residual (MEL) */
    DVBRIDGE_LAYER_WANTED,     /* not decoded, though its picture needs it: until the next random-
                                  access picture of the layer */
};

struct dvbridge_layer_need {
    bool off;      /* every access unit is decoded */
    bool kept;     /* decoded for good in this stream; kept_why says why */
    bool skipping; /* not decoded, from a random-access picture whose RPU says no residual on */
    bool wanted;   /* while not decoded, a picture came that needs it */
    enum dvbridge_rpu_residual last; /* of the last RPU since the layer started */
    const char *kept_why;
    unsigned stops, resumes;
};

static inline void dvbridge_layer_need_restart(struct dvbridge_layer_need *n)
{
    n->skipping = n->wanted = false;
    n->last = DVBRIDGE_RPU_NONE;
}

/* rpu: what the RPU of the access unit says (dvbridge_rpu_nlq_packet()). random_access: the
 * enhancement access unit is a random-access picture. */
static inline enum dvbridge_layer_verdict dvbridge_layer_need_take(struct dvbridge_layer_need *n,
                                                                    enum dvbridge_rpu_residual rpu,
                                                                    bool random_access)
{
    if (n->off)
        return DVBRIDGE_LAYER_DECODE;
    if (rpu != DVBRIDGE_RPU_NONE)
        n->last = rpu;
    /* (an access unit without an RPU of its own has the one before) */
    const bool residual = n->last == DVBRIDGE_RPU_RESIDUAL || n->last == DVBRIDGE_RPU_UNREAD;
    if (random_access) {
        if (n->skipping) {
            if (!n->kept && !residual)
                return DVBRIDGE_LAYER_NOT_NEEDED;
            n->skipping = n->wanted = false;
            ++n->resumes;
            return DVBRIDGE_LAYER_DECODE;
        }
        if (!n->kept && rpu == DVBRIDGE_RPU_NO_RESIDUAL) {
            n->skipping = true;
            ++n->stops;
            return DVBRIDGE_LAYER_NOT_NEEDED;
        }
        return DVBRIDGE_LAYER_DECODE;
    }
    if (!n->skipping)
        return DVBRIDGE_LAYER_DECODE;
    if (residual && !n->wanted) {
        n->wanted = true;
        if (!n->kept) {
            n->kept = true;
            n->kept_why = "an RPU that can carry a residual came in a group of pictures whose "
                          "layer was not decoded";
        }
    }
    return residual ? DVBRIDGE_LAYER_WANTED : DVBRIDGE_LAYER_NOT_NEEDED;
}
#endif
