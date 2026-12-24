#version 300 es
// Copyright (C) 2026 Hades. This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi
// publishes it.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Packer of a composed picture into the Dolby Vision transport.
//
// Input: pq_input, a 3840x2160 picture of PQ-coded BT.2020 R G B colours
// (RGBA float, its row 0 the top of the raster).
// Output: the same raster as 12-bit YCbCr 4:2:2 samples carried in an 8-bit
// RGB framebuffer (RGBA8, normalized), with the HDR DM metadata transmission
// packets embedded in the least significant bits of the chroma samples as
// ETSI GS CCM 001 V1.1.1 clause 6.4 describes.
//
// Where the GPU has quad operations, the first line of this file is replaced
// by version 310 es, the subgroup extensions and a definition of
// DVBRIDGE_PACK_QUAD.

precision highp float;
precision highp int;

// The composed picture.
uniform highp sampler2D pq_input;

// The metadata packets: packet P is the 32 words 32P .. 32P+31, word w is
// metadata_words[w / 4][w % 4], and the first byte of a packet is in bits
// 31..24 of its word 0, the next one in bits 23..16, and so on.
uniform uvec4 metadata_words[128];

// Number of packets in metadata_words (1 .. 16).
uniform uint packet_count;

// Non-zero: framebuffer row r is raster row 2159 - r.
uniform uint flip_y;

out vec4 color;

// ITU-R BT.2020, non-constant luminance: Y = Kr R + Kg G + Kb B with
// Kr = 0.2627, Kg = 0.6780, Kb = 0.0593 as tabulated there.
const vec3 BT2020_LUMA = vec3(.2627, .6780, .0593);

// Parity of a value: the XOR of all of its bits (bit 0 of the result).
uint parity(uint v)
{
    v ^= v >> 16u;
    v ^= v >> 8u;
    v ^= v >> 4u;
    v ^= v >> 2u;
    v ^= v >> 1u;
    return v & 1u;
}

void main()
{
    // The raster position of this fragment: the framebuffer position, its
    // row turned upside down when the framebuffer rows are the raster rows
    // in reverse order.
    ivec2 p = ivec2(gl_FragCoord.xy);
    if (flip_y != 0u)
        p.y = 2159 - p.y;

    // Step 1: the colour of the pixel, clamped to [0, 1].
    vec3 rgb = clamp(texelFetch(pq_input, p, 0).rgb, 0.0, 1.0);

    // The luma of each pixel is its own and the chroma of a pair is that of
    // its even pixel, because 4:2:2 over HDMI is co-sited: a receiver puts
    // the chroma of a pair on its even pixel. The picture has its chroma
    // samples where the stream has them (with the left or top-left siting of
    // HEVC, on the even pixels), so the mean of the two pixels would sit half
    // a pixel to the right of where the receiver puts it, and blur.
    //
    // E, the clamped colour of the even pixel of the pair: on an even column
    // the pixel itself, on an odd column the texel to its left.
    bool odd = (p.x & 1) != 0;
    ivec2 pe = ivec2(p.x & ~1, p.y);
    vec3 e = rgb;

#ifdef DVBRIDGE_PACK_QUAD
    // Every invocation of the quad sends its clamped colour together with a
    // tag naming its raster position (p.y * 4096 + p.x, below 2^24 and so
    // exact in a float). The swap is outside any branch, so that every
    // invocation takes part in it.
    vec4 got = subgroupQuadSwapHorizontal(vec4(rgb, float(p.y * 4096 + p.x)));
    if (odd) {
        // The value received is that of the even neighbour of the same row
        // only when its tag says so; otherwise (a quad not laid out as two
        // pairs of one row) the even pixel is fetched as without quads.
        if (got.w == float(p.y * 4096 + pe.x))
            e = got.rgb;
        else
            e = clamp(texelFetch(pq_input, pe, 0).rgb, 0.0, 1.0);
    }
#else
    if (odd)
        e = clamp(texelFetch(pq_input, pe, 0).rgb, 0.0, 1.0);
#endif

    // Step 2: the luma of the pixel (BT.2020 non-constant luminance).
    float y = dot(rgb, BT2020_LUMA);

    // Step 3: its luma code, ITU-R BT.2100 narrow range at n = 12 bits:
    // D = Round((219 Y + 16) * 2^(n - 8)) = Round(3504 Y + 256).
    uint luma = uint(floor(256.0 + 3504.0 * y + .5));

    // Step 4: the chroma of the pair, from E and its own luma YE.
    // BT.2020: Cb = (B - Y) / 1.8814 and Cr = (R - Y) / 1.4746, the divisors
    // being 2(1 - Kb) and 2(1 - Kr). BT.2100 narrow range at 12 bits:
    // D = Round((224 C + 128) * 2^(n - 8)) = Round(3584 C + 2048).
    // An even column carries Cb, an odd column Cr (ETSI GS CCM 001 6.4.1).
    // Each value is evaluated left to right: the product, then the division.
    float ye = dot(e, BT2020_LUMA);
    float cv = odd ? 2048.0 + 3584.0 * (e.r - ye) / 1.4746
                   : 2048.0 + 3584.0 * (e.b - ye) / 1.8814;
    uint chroma = uint(floor(cv + .5));

    // Step 5: the metadata bit of the pixel.
    // ETSI GS CCM 001 6.4.1: the i-th bit of a packet goes on the least
    // significant bit of the chroma sample of the i-th pixel in raster scan
    // order, i = W * y + x, and the bits of a packet are its bytes in order,
    // most significant bit first.
    // 6.4.3: each packet is sent three times in a row, copies at bits 0,
    // 1024 and 2048 of the packet span.
    // 6.4.4: packet P starts at pixel P * 3072.
    // Pixels from 3072 * packet_count on carry no bit and keep their codes.
    uint i = uint(p.y) * 3840u + uint(p.x);
    if (i < 3072u * packet_count) {
        // k = i / 3072 is the packet (6.4.4); b, the bit within it, is the
        // same for its three copies (6.4.3).
        uint b = i % 3072u % 1024u;
        // Bit b of packet k is bit 31 - b % 32 of word 32k + b / 32
        // (6.4.1: byte n = b / 8, bit 7 - b % 8 of that byte).
        uint w = i / 3072u * 32u + b / 32u;
        uint bit = (metadata_words[w / 4u][w % 4u] >> (31u - b % 32u)) & 1u;

        // 6.4.2, bit scrambling: the bit XOR the parity of bits 11..1 of the
        // chroma sample XOR the parity of bits 11..0 of the luma sample that
        // follows it in the stream, which table 14 shows to be the luma of
        // the same pixel.
        uint s = bit ^ parity((chroma >> 1u) & 0x7FFu) ^ parity(luma & 0xFFFu);
        chroma = (chroma & ~1u) | s;
    }

    // Step 6: the bytes of the pixel in the HDMI YCbCr 4:2:2 12-bit pixel
    // encoding, TMDS channels 0, 1 and 2 being the blue, green and red
    // components: red = chroma bits 11..4, green = luma bits 11..4,
    // blue = chroma bits 3..0 above luma bits 3..0.
    uint red = (chroma >> 4u) & 0xFFu;
    uint green = (luma >> 4u) & 0xFFu;
    uint blue = ((chroma & 0xFu) << 4u) | (luma & 0xFu);
    color = vec4(float(red), float(green), float(blue), 255.0) / 255.0;
}
