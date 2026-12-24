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
//
// Hades: for Kodi's GUI over the picture, in Dolby Vision Low-Latency
// (dvbridge_gl_pack_no_metadata_gui()) and in standard Dolby Vision with its
// metadata (dvbridge_gl_pack_gui()), a definition of DVBRIDGE_PACK_GUI is
// put after that line as well: the GUI is then composited here, not into the
// picture first (picture_at()). The packer makes that program only in the
// form with quad operations (dvbridge_gl_pack.c says why); the text compiles,
// and gives the same bytes, in both.
//
// Hades: DVBRIDGE_RASTER_1080, defined after that line, makes the packer of a
// raster of 1920x1080 (dvbridge_gl_packer_create_1080()): the picture is then
// the first 1920 columns and 1080 rows of pq_input, and nothing else of it is
// read. Clause 6.4.1 numbers the pixels of a picture of any size, i = W y + x.

precision highp float;
precision highp int;

#ifdef DVBRIDGE_RASTER_1080
#define RASTER_W 1920u
#define RASTER_SIZE_X 1920.0
#define RASTER_SIZE_Y 1080.0
#define RASTER_LAST_ROW 1079
#else
#define RASTER_W 3840u
#define RASTER_SIZE_X 3840.0
#define RASTER_SIZE_Y 2160.0
#define RASTER_LAST_ROW 2159
#endif

// The composed picture.
uniform highp sampler2D pq_input;

// The metadata packets: packet P is the 32 words 32P .. 32P+31, word w is
// metadata_words[w / 4][w % 4], and the first byte of a packet is in bits
// 31..24 of its word 0, the next one in bits 23..16, and so on.
uniform uvec4 metadata_words[128];

// Number of packets in metadata_words (1 .. 16).
uniform uint packet_count;

// Non-zero: framebuffer row r is raster row 2159 - r (1079 - r at 1920x1080).
uniform uint flip_y;

// Hades: the black lifted, in luma codes at black (0: not; Low-Latency: 0).
// A choice that is not the most faithful (dvbridge_gl_packer_black_lift()).
uniform uint black_lift;

// Hades: more brightness, the curve of a scene that it takes up as luma codes: its knee,
// the scene's brightest and the code that goes to (0 0 0: none; Low-Latency: none). A
// choice that is not the most faithful (dvbridge_gl_packer_brighter()).
uniform uvec3 brighter;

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

#ifdef DVBRIDGE_PACK_GUI
// Hades: the colour of a pixel of the picture with Kodi's GUI over it, as
// Kodi's CompositeGui() leaves it in pq_input: its composite where fragment
// shaders have highp (gles_gui_composite.frag, KODI_GUI_EXACT: the GUI's tone
// curve, gui_gamma, the composite's u_guiGamma: a pure power, or 0 for the
// sRGB EOTF of IEC 61966-2-1; BT.709 to BT.2020 in linear light; the PQ signal
// of the GUI white, gui_peak, its u_pqPeak; the coverage squared) and then the
// blend of its factors (colour a + picture (1 - a)), from the GUI texture
// sampled where the composite samples it: the pixel centre of the raster, its
// last row on the first row of the raster, with the texture's own filter.
// Where the sample's alpha is 0, which the composite discards, the picture as
// it is: the same bytes wherever the GUI covers nothing. The same expressions
// as GUI_COMPOSITE of dvbridge_source.c (the packer of the source transport,
// which does this for frames in the source transport).
uniform highp sampler2D gui;
uniform float gui_peak;
uniform float gui_gamma;

const mat3 bt709_to_bt2020 = mat3(0.627403896, 0.069097289, 0.016391439,
                                  0.329283038, 0.919540395, 0.088013308,
                                  0.043313066, 0.011362316, 0.895595253);
// SMPTE ST 2084
const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;

vec3 srgb_to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

vec3 gui_to_linear(vec3 c)
{
    return gui_gamma > 0.0 ? pow(c, vec3(gui_gamma)) : srgb_to_linear(c);
}

vec3 gui_pq(vec3 l)
{
    vec3 t = pow(max(l, vec3(0.0)), vec3(m1));
    return pow((c1 + c2 * t) / (1.0 + c3 * t), vec3(m2));
}

// (level 0, without implicit derivatives: this runs in control flow that is
// not uniform within a quad; the GUI texture has no mipmaps, and the composite
// samples level 0 with the same filter)
vec4 gui_at(ivec2 p)
{
    return textureLod(gui, vec2((float(p.x) + 0.5) / RASTER_SIZE_X,
                                1.0 - (float(p.y) + 0.5) / RASTER_SIZE_Y), 0.0);
}

// the pixel by itself
vec3 picture_alone(ivec2 p)
{
    vec4 g = gui_at(p);
    if (g.a == 0.0)
        return texelFetch(pq_input, p, 0).rgb;
    // (a black texel is light 0, which the tone curve, the matrix and the GUI
    // white leave exactly +0: its PQ signal made once, from the texel's red)
    vec3 colour = all(equal(g.rgb, vec3(0.0)))
        ? vec3(gui_pq(vec3(g.r)).x)
        : gui_pq((bt709_to_bt2020 * gui_to_linear(clamp(g.rgb, 0.0, 1.0))) * gui_peak);
    float a = g.a * g.a;
    // (opaque, a = 1: the picture under it times 1 - a = 0 is nothing; not read)
    if (a == 1.0)
        return colour;
    return colour * a + texelFetch(pq_input, p, 0).rgb * (1.0 - a);
}

#ifdef DVBRIDGE_PACK_QUAD
// What the four invocations of a quad say together, from the quad operations
// (as QUAD_HELPERS of dvbridge_source.c): each swaps with its horizontal and
// its vertical neighbour, outside any branch of its own.
bool quad_any(bool b)
{
    uint v = b ? 1u : 0u;
    v |= subgroupQuadSwapHorizontal(v);
    v |= subgroupQuadSwapVertical(v);
    return v != 0u;
}

bool quad_all(bool b)
{
    uint v = b ? 1u : 0u;
    v &= subgroupQuadSwapHorizontal(v);
    v &= subgroupQuadSwapVertical(v);
    return v != 0u;
}

// With quad operations the odd pixel of a pair takes the colour of its even
// pixel from the invocation next to it, which may be a helper invocation (a
// quad on an edge of the triangles that a GPU draws the raster with): no
// invocation of a quad takes another way than the others before that swap,
// and what may be skipped (no GUI over it, a black or an opaque GUI texel) is
// skipped only where the whole quad can skip it (as composited_quad() of
// dvbridge_source.c): the same values as picture_alone(). Each pixel taking
// its own way, a helper invocation left the picture out of its value on the
// software bridge: 13 odd pixels of 3840x2160 then had the chroma of the GUI
// alone, up to 59 codes off.
vec3 picture_at(ivec2 p)
{
    vec4 g = gui_at(p);
    vec3 r;
    if (quad_any(g.a != 0.0)) {
        bool black = quad_all(all(equal(g.rgb, vec3(0.0))));
        vec3 colour;
        if (black)
            colour = vec3(gui_pq(vec3(g.r)).x);
        else
            colour = gui_pq((bt709_to_bt2020 * gui_to_linear(clamp(g.rgb, 0.0, 1.0))) * gui_peak);
        float a = g.a * g.a;
        if (quad_all(a == 1.0)) {
            r = colour;
        } else {
            vec3 under = texelFetch(pq_input, p, 0).rgb;
            vec3 mixed = colour * a + under * (1.0 - a);
            r = g.a == 0.0 ? under : mixed;
        }
    } else {
        r = texelFetch(pq_input, p, 0).rgb;
    }
    return r;
}
#else
vec3 picture_at(ivec2 p)
{
    return picture_alone(p);
}
#endif
#else
vec3 picture_alone(ivec2 p)
{
    return texelFetch(pq_input, p, 0).rgb;
}

vec3 picture_at(ivec2 p)
{
    return picture_alone(p);
}
#endif

void main()
{
    // The raster position of this fragment: the framebuffer position, its
    // row turned upside down when the framebuffer rows are the raster rows
    // in reverse order.
    ivec2 p = ivec2(gl_FragCoord.xy);
    if (flip_y != 0u)
        p.y = RASTER_LAST_ROW - p.y;

    // Step 1: the colour of the pixel, clamped to [0, 1].
    vec3 rgb = clamp(picture_at(p), 0.0, 1.0);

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
            e = clamp(picture_alone(pe), 0.0, 1.0);
    }
#else
    if (odd)
        e = clamp(picture_alone(pe), 0.0, 1.0);
#endif

    // Step 2: the luma of the pixel (BT.2020 non-constant luminance).
    float y = dot(rgb, BT2020_LUMA);

    // Step 3: its luma code, ITU-R BT.2100 narrow range at n = 12 bits:
    // D = Round((219 Y + 16) * 2^(n - 8)) = Round(3504 Y + 256).
    uint luma = uint(floor(256.0 + 3504.0 * y + .5));

    // Hades: before step 3a, more brightness (brighter, none by default), before
    // the black is lifted and before the metadata bit: the codes of
    // dvbridge_brighter_code() (dvbridge_gl_pack.h), the curve of the scene.
    if (brighter.z > brighter.y && brighter.y > brighter.x && luma > brighter.x) {
        if (luma >= brighter.y) {
            luma = max(luma, brighter.z);
        } else {
            uint d = brighter.y - brighter.x;
            uint u = luma - brighter.x;
            uint q = 16u * u * (brighter.z - brighter.y) / d;
            luma += (q * u + 8u * d) / (16u * d);
        }
    }

    // Hades: Step 3a: the black lifted (black_lift, 0 by default), before the
    // metadata bit, whose scrambling takes this luma: raised by about
    // black_lift just above black (256), which stays as it is, less and less
    // higher up, and not at all from 4 black_lift above black on. Integers:
    // the codes of dvbridge_black_lift_code() (dvbridge_gl_pack.h).
    if (black_lift != 0u && luma > 256u) {
        uint d = luma - 256u;
        uint span = 4u * black_lift;
        uint r = span - min(d, span);
        uint up = (r * r + 8u * black_lift) / (16u * black_lift);
        luma += d < 4u ? (up * d + 2u) / 4u : up;
    }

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
    uint i = uint(p.y) * RASTER_W + uint(p.x);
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
