/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the end of a Dolby Vision signal as ETSI GS CCM 001 V1.1.1 lets a source mark it (clause
 * 6.3.2, table 9): EOS, bit 0 of byte 2 of the header of each HDR DM metadata transmission packet,
 * "set to indicate that the immediate next picture contains non-HDR signal. When EOS is equal to 1,
 * HDR sink shall switch to SDR operation mode for the immediate next picture." Hades sends EOS 0 in
 * every packet (dvbridge_metadata.h). With the expert comparison video/dveos
 * (advancedsettings.xml), native output is left with one more transport frame: the packets of the
 * last frame with EOS set, over black.
 *
 * Here, without GL: the packets of a frame (as dvbridge_packets() gives them: count of them, 32
 * words each, four bytes to a word, the first in the high bits) with EOS set and their CRC made
 * again (CRC-32 of ISO/IEC 13818-1 annex A, as the serializer makes it), and the codes of black of
 * the picture that their DM header describes: the YCCtoRGB offsets of its first packet (bytes 20
 * to 31 of the metadata structure, in units of 2^28 of the signal's range), T' = 0, as the source
 * transport takes them (dvbridge_source_setup()): 256, 2048, 2048 for the converted transport. */
#ifndef DVBRIDGE_EOS_H
#define DVBRIDGE_EOS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * CRC32 of an HDR DM metadata transmission packet.
 *
 * ETSI GS CCM 001 V1.1.1, clause 6.3.4: the tail of each 128-byte packet holds
 * CRC32[31:0], high byte first (tail bytes 0..3 = CRC32[31:24] .. CRC32[7:0]),
 * computed over the first 992 bits (124 bytes) of the packet with the model of
 * annex A of ISO/IEC 13818-1 (the CRC_32 of MPEG-2 systems):
 *   - generator polynomial x^32 + x^26 + x^23 + x^22 + x^16 + x^12 + x^11 +
 *     x^10 + x^8 + x^7 + x^5 + x^4 + x^2 + x + 1, i.e. 0x04C11DB7 without the
 *     implicit x^32 term;
 *   - every cell of the shift register set to 1 before the first bit;
 *   - bits shifted in most significant bit of each byte first (the same bit
 *     order clause 6.4.1 uses on the wire);
 *   - neither input nor output reflected, no final XOR.
 *
 * Over a packet's first 124 bytes this returns the value to store in its tail.
 * Over all 128 bytes of a packet with a correct tail it returns 0, which is the
 * test a sink applies in clause 6.4.3.
 * Check value: the 9 ASCII bytes "123456789" give 0x0376E6E7.
 */

static inline uint32_t dvbridge_eos_crc(const uint8_t *p, size_t n)
{
    const uint32_t poly = 0x04C11DB7u; /* clause 6.3.4 polynomial, x^32 implicit */
    uint32_t crc = 0xFFFFFFFFu;        /* annex A: register preset to all ones */

    for (size_t k = 0; k < n; k++) {
        /*
         * Feeding the 8 bits of a byte one at a time, most significant first,
         * is the same as adding the whole byte into the top 8 bits of the
         * register and then shifting 8 times (the CRC is linear over GF(2)).
         */
        crc ^= (uint32_t)p[k] << 24;
        for (int bit = 0; bit < 8; bit++) {
            /* One shift of the register: when the bit leaving at x^31 is 1,
             * subtract (XOR) the generator polynomial. */
            if (crc & 0x80000000u)
                crc = (crc << 1) ^ poly;
            else
                crc <<= 1;
        }
    }

    /* No output reflection and no final XOR: the register is the CRC. */
    return crc;
}

/* False, with nothing written, where the packets are not those of a frame: none or more than 16,
 * a CRC that does not check, a first packet that is not the first of a structure (packet_type 0b00
 * or 0b01), a header of another metadata type or version, or an offset beyond the codes of the
 * signal. */
static inline bool dvbridge_eos_packets(const uint32_t *in, unsigned count, uint32_t *out,
                                        unsigned black[3])
{
    if (!in || !out || !black || count == 0 || count > 16)
        return false;
    uint8_t packets[16][128];
    for (unsigned i = 0; i < count; i++) {
        uint8_t *p = packets[i];
        for (unsigned j = 0; j < 32; j++) {
            const uint32_t w = in[i * 32 + j];
            p[4 * j] = (uint8_t)(w >> 24);
            p[4 * j + 1] = (uint8_t)(w >> 16);
            p[4 * j + 2] = (uint8_t)(w >> 8);
            p[4 * j + 3] = (uint8_t)w;
        }
        if (dvbridge_eos_crc(p, 128) != 0 || (p[0] & 0x3f) != 0)
            return false;
    }
    if ((packets[0][0] >> 6) > 1)
        return false;
    unsigned codes[3];
    for (unsigned k = 0; k < 3; k++) {
        const uint8_t *o = packets[0] + 5 + 20 + 4 * k;
        const uint64_t offset =
            (uint64_t)o[0] << 24 | (uint64_t)o[1] << 16 | (uint64_t)o[2] << 8 | o[3];
        codes[k] = (unsigned)(((offset << 12) + (1u << 27)) >> 28);
        if (codes[k] > 4095)
            return false;
    }
    for (unsigned i = 0; i < count; i++) {
        uint8_t *p = packets[i];
        p[2] |= 1;
        const uint32_t crc = dvbridge_eos_crc(p, 124);
        for (int j = 0; j < 4; j++)
            p[124 + j] = (uint8_t)(crc >> (24 - j * 8));
        for (unsigned j = 0; j < 32; j++)
            out[i * 32 + j] = (uint32_t)p[4 * j] << 24 | (uint32_t)p[4 * j + 1] << 16 |
                              (uint32_t)p[4 * j + 2] << 8 | p[4 * j + 3];
    }
    for (unsigned k = 0; k < 3; k++)
        black[k] = codes[k];
    return true;
}
#endif
