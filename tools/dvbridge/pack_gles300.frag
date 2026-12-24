#version 300 es
// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from intel-dv-linux mpv_dvbridge_dv.h transport packing.
precision highp float;
precision highp int;
uniform highp sampler2D pq_input;
// Hades: up to 16 packets of 128 bytes, four bytes to a word with the first in the high bits
// (dvbridge_packets()): bit n of a packet is bit 31 - n % 32 of its word n / 32.
uniform uvec4 metadata_words[128];
uniform uint packet_count;
uniform uint flip_y;
out vec4 color;

uint parity(uint value)
{
    value ^= value >> 16u;
    value ^= value >> 8u;
    value ^= value >> 4u;
    value ^= value >> 2u;
    value ^= value >> 1u;
    return value & 1u;
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    if (flip_y != 0u) p.y = 2159 - p.y;
    // Hades: the luma of each pixel is its own; the chroma of a pair of pixels is that of its even
    // pixel. 4:2:2 over HDMI is co-sited: a receiver puts the chroma of a pair on its even pixel.
    // The picture has its chroma samples where the stream has them (dvbridge_gl_frame_import()):
    // with the left or top-left siting of HEVC, on the even pixels, where the scaler (Lanczos)
    // keeps each sample as it is. The mean of the two pixels was half a pixel to the right of
    // where the receiver puts it, and blurred. (A filter centred on the even pixel would reach
    // past the pair, which the direct way, dvbridge_render.c, cannot.)
    vec3 s = clamp(texelFetch(pq_input, p, 0).rgb, 0.0, 1.0);
#ifdef DVBRIDGE_PACK_QUAD
    // Hades: where fragment shaders have quad operations (dvbridge_gl_packer_create()), the odd
    // pixel takes the value of the even one from the invocation next to it in its 2x2 quad, which
    // fetched it, instead of fetching it again: the same bits. Each invocation passes its place
    // along, and a value that does not come from the even pixel of the same row (a quad that is
    // not laid out as two pairs of a row) is fetched after all.
    vec4 peer = subgroupQuadSwapHorizontal(vec4(s, float(p.y * 4096 + p.x)));
    vec3 a = s;
    if ((p.x & 1) != 0)
        a = peer.w == float(p.y * 4096 + (p.x & ~1)) ? peer.rgb
            : clamp(texelFetch(pq_input, ivec2(p.x & ~1, p.y), 0).rgb, 0.0, 1.0);
#else
    vec3 a = clamp(texelFetch(pq_input, ivec2(p.x & ~1, p.y), 0).rgb, 0.0, 1.0);
#endif
    float ys = dot(s, vec3(.2627, .6780, .0593));
    float ya = dot(a, vec3(.2627, .6780, .0593));
    uint y = uint(floor(256.0 + 3504.0 * ys + .5));
    float cb = 2048.0 + 3584.0 * (a.b - ya) / 1.8814;
    float cr = 2048.0 + 3584.0 * (a.r - ya) / 1.4746;
    uint c = uint(floor(((p.x & 1) == 0 ? cb : cr) + .5));
    uint index = uint(p.y * 3840 + p.x);
    uint packet = index / 3072u;
    if (packet < packet_count)
    {
        uint bit = index % 1024u;
        uint word = packet * 32u + bit / 32u;
        uint value = (metadata_words[word / 4u][int(word % 4u)] >> (31u - bit % 32u)) & 1u;
        c = (c & 4094u) | (value ^ parity(c >> 1u) ^ parity(y));
    }
    color = vec4(float(c >> 4u), float(y >> 4u), float((y & 15u) | ((c & 15u) << 4u)), 255.0) / 255.0;
}
