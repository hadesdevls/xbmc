/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 *
 * The converter of a Dolby Vision extension block of the content mapping v4.0 part of an RPU (levels
 * 3, 8, 9, 10, 11 and 254), and of the level 4 block of the v2.9 part, from its form in the RPU to the
 * form in which it goes to the display in the payload of ETSI GS CCM 001 V1.1.1 (6.2.1, table 4: the
 * ext_block_length and ext_block_level bytes, then the payload). CCM 001 does not define these levels
 * (table 7 has them reserved). The grammar of their fields (names, widths, order, the lengths a block
 * may have) is that of dovi_tool (MIT licence), the public reference for them.
 *
 * In the RPU the fields of a block are bit-packed: each field most significant bit first, one after
 * the other with no padding between them, and zero bits after the last one up to the length of the
 * block in bytes. For the display every field is byte-aligned, as the fields of CCM 001 are: a field
 * of 8 bits is one byte, a field of 12 or 16 bits two bytes, the high byte first, its value in the low
 * bits.
 *
 * This makes no claim of conformance to any specification of Dolby.
 */
#ifndef MPV_DVBRIDGE_CM4_H
#define MPV_DVBRIDGE_CM4_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

/* A reader of bit-packed fields, most significant bit first. A read past the end of the bytes sets
 * past_end and gives 0. */
struct dvbridge_cm4_bits {
    const uint8_t *p;
    size_t bits;   /* the number of bits in p */
    size_t at;     /* the next bit to read, counted from the most significant bit of p[0] */
    bool past_end;
};

static inline unsigned dvbridge_cm4_read(struct dvbridge_cm4_bits *b, unsigned width)
{
    unsigned value = 0;
    for (unsigned k = 0; k < width; k++) {
        if (b->at >= b->bits) {
            b->past_end = true;
            return 0;
        }
        const unsigned bit = (unsigned)(b->p[b->at / 8] >> (7 - b->at % 8)) & 1u;
        value = value << 1 | bit;
        b->at++;
    }
    return value;
}

/* Converts the payload of an extension block of the given level, raw (length bytes, as in the RPU),
 * to its payload for the display in out. Returns the number of bytes written to out (at most 32), or
 * -1 for a level, a length or a value that is not taken (out is then not to be used). */
static int dvbridge_cm4_wire(unsigned level, const uint8_t *raw, size_t length, uint8_t out[32])
{
    /* The widths of the fields in bits, in the order in which dovi_tool's parsers read them. */
    /* level 3 (level3.rs, 5 bytes, 36 bits): min_pq_offset, max_pq_offset, avg_pq_offset */
    static const uint8_t l3[] = {12, 12, 12};
    /* level 4 (level4.rs, 3 bytes, 24 bits): anchor_pq, anchor_power */
    static const uint8_t l4[] = {12, 12};
    /* level 8 (level8.rs, 10, 12, 13, 19 or 25 bytes: 80, 92, 104, 152 or 200 bits) */
    static const uint8_t l8[] = {
        8,                      /* target_display_index */
        12, 12, 12, 12, 12, 12, /* trim_slope, trim_offset, trim_power, trim_chroma_weight,
                                 * trim_saturation_gain, ms_weight */
        12,                     /* target_mid_contrast (a length of 12 or more) */
        12,                     /* clip_trim (13 or more) */
        8, 8, 8, 8, 8, 8,       /* saturation_vector_field0 to 5 (19 or more) */
        8, 8, 8, 8, 8, 8,       /* hue_vector_field0 to 5 (25) */
    };
    /* level 9 (level9.rs, 1 or 17 bytes: 8 or 136 bits): source_primary_index, then (17 bytes)
     * source_primary_{red,green,blue,white}_{x,y} */
    static const uint8_t l9[] = {8, 16, 16, 16, 16, 16, 16, 16, 16};
    /* level 10 (level10.rs, 5 or 21 bytes: 40 or 168 bits): target_display_index, target_max_pq,
     * target_min_pq, target_primary_index, then (21 bytes) target_primary_{red,green,blue,white}_{x,y} */
    static const uint8_t l10[] = {8, 12, 12, 8, 16, 16, 16, 16, 16, 16, 16, 16};
    const uint8_t *widths = NULL;
    unsigned fields = 0;

    if (!raw || !out || length > 32)
        return -1;

    switch (level) {
    case 3:
        if (length != 5)
            return -1;
        widths = l3;
        fields = 3;
        break;
    case 4:
        if (length != 3)
            return -1;
        widths = l4;
        fields = 2;
        break;
    case 8:
        widths = l8;
        fields = length == 10 ? 7 : length == 12 ? 8 : length == 13 ? 9 : length == 19 ? 15
               : length == 25 ? 21 : 0;
        if (!fields)
            return -1;
        break;
    case 9:
        if (length != 1 && length != 17)
            return -1;
        widths = l9;
        fields = length == 17 ? 9 : 1;
        break;
    case 10:
        if (length != 5 && length != 21)
            return -1;
        widths = l10;
        fields = length == 21 ? 12 : 4;
        break;
    case 11:
        /* level 11 (level11.rs, 4 bytes): content_type, the whitepoint and reference mode byte, and
         * two reserved bytes, four fields of 8 bits.
         *
         * Both grammars transport four byte-aligned bytes. Preserve the raw packed
         * whitepoint/reference byte rather than reinterpreting the conflicting bitfield declarations
         * of old public parsers. Hades: checked as dovi_tool (main, 2026-10) checks a level 11 block:
         * the content type (byte 0) is at most 15 and byte 3 is 0. Byte 1 holds the whitepoint (bits
         * 0-3) and the reference mode flag (bit 4) there, and any value of it is taken: FFmpeg reads
         * the whitepoint from bits 4-7 and calls bits 0-2 reserved, and refusing those (as this did)
         * refused every frame of a title with a whitepoint of 1 to 7, which then lost native output.
         * Byte 2 is free in both. The bytes go to the display as they are. */
        if (length != 4 || raw[0] > 15 || raw[3] != 0)
            return -1;
        memcpy(out, raw, 4);
        return 4;
    case 254:
        /* level 254 (level254.rs, 2 bytes): dm_mode and dm_version_index, two fields of 8 bits:
         * the two bytes as they are */
        if (length != 2)
            return -1;
        memcpy(out, raw, 2);
        return 2;
    default:
        return -1;
    }

    struct dvbridge_cm4_bits b = {raw, length * 8, 0, false};
    int size = 0;
    for (unsigned k = 0; k < fields; k++) {
        const unsigned width = widths[k];
        const unsigned value = dvbridge_cm4_read(&b, width);
        if (b.past_end)
            return -1;
        /* levels 9 and 10: the primaries follow the index exactly when it is 255 (custom
         * primaries), as dovi_tool validates them */
        if (level == 9 && k == 0 && (value == 255) != (length == 17))
            return -1;
        if (level == 10 && k == 3 && (value == 255) != (length == 21))
            return -1;
        const int bytes = width > 8 ? 2 : 1;
        if (size + bytes > 32)
            return -1;
        if (bytes == 2)
            out[size++] = (uint8_t)(value >> 8 & 0xFF);
        out[size++] = (uint8_t)(value & 0xFF);
    }
    /* the bits after the last field, up to the length of the block in bytes, are zero (dovi_tool:
     * ext_dm_alignment_zero_bit) */
    while (b.at < b.bits)
        if (dvbridge_cm4_read(&b, 1))
            return -1;
    return size;
}

#endif /* MPV_DVBRIDGE_CM4_H */
