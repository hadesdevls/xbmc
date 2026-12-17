/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#ifndef DVBRIDGE_UPSCALE_H
#define DVBRIDGE_UPSCALE_H
/* Hades: the upscalers that an expert can choose instead of Kodi's own scaling (videoplayer.hadesupscaler*), off
 * by default. Each is a set of mpv user shaders (the hook format that libplacebo reads,
 * pl_mpv_user_shader_parse()) drawn by libplacebo's renderer in the bridge, with the picture
 * (dvbridge_render_set_upscaler()): they double the luma of the picture, and what is left to its size on the
 * screen, and its chroma, is scaled as the bridge scales any other picture (libplacebo's Lanczos 3).
 *
 * Which ones, and why (measured on the host with libplacebo's renderer, Mesa's software OpenGL ES 3.1: pictures
 * made smaller and drawn back at their size, PSNR and SSIM of the luma against the original, and Delta E ITP for
 * HDR10, when the upscalers were chosen for 1.1):
 * - RAVU lite, radius 4 (bjin/mpv-prescalers): nearer to the original than Lanczos 3 at its edges (+0.1 to
 *   +1.3 dB of PSNR), about the same elsewhere, at 2 to 3 times its cost; over the whole picture (2.0, below) a
 *   little further than Lanczos 3 on film, nearer on pictures with little fine detail;
 * - FSRCNNX x2 8-0-4-1 (igv/FSRCNN-TensorFlow): much nearer at the edges (+0.3 to +3.4 dB), at 5 to 13 times the
 *   cost of Lanczos 3, but it lifts flat areas (very smooth dark gradients by a fifth of a code: a synthetic test
 *   picture showed it): over the whole picture (2.0, below) nearer than Lanczos 3 on film in SDR, further on
 *   most film frames in HDR10 and on HDR10 pictures with little fine detail, where FSRCNNX 16 is not;
 * - FSRCNNX x2 16-0-4-1: the nearest of all, on film, on animation and on HDR10 (+0.4 to +4.7 dB, and the lowest
 *   Delta E ITP), at 14 to 38 times the cost of Lanczos 3 (a graphics card, not a small integrated one); over the
 *   whole picture (2.0, below) nearer than Lanczos 3 on film, as near on pictures with little fine detail.
 * - AiUpscale Fast 2x, Photo and LineArt (Alexkral/AviSynthAiUpscale), added in the next version after 1.1 (measured
 *   the same way on other pictures: three anime, six film in SDR and in PQ, and pictures of subtitles, lines and
 *   outlines): nearer than FSRCNNX 16 on animation (+1.1 dB against +0.9 over Lanczos 3) and on film in SDR (+3.9 to
 *   +4.1 dB against +3.75, and a higher SSIM), on film in PQ a little less near (+3.3 to +3.4 dB against +3.9) with a
 *   lower Delta E ITP on average (1.53 against 1.59); about 20 times the cost of Lanczos 3, FSRCNNX 16 about 28.
 *   More overshoot at hard edges than FSRCNNX 16, about that of FSRCNNX 8. LineArt is made for animation. Over
 *   the whole picture (2.0, below) both nearer than Lanczos 3 on film made smaller with a bicubic filter, about as
 *   near with blocks of 2x2 averaged, further on HDR10 pictures with little fine detail.
 * - ArtCNN C4F16 (Artoriuz/ArtCNN), added in 2.0 for animation alone (it is made for it): its compute passes
 *   redrawn as fragment passes (tools/dvbridge/artcnn), the same to less than a code of 10 bits. On animation
 *   +0.6 dB over Lanczos 3 where the picture was made smaller with a bicubic filter (AiUpscale LineArt +1.1), +0.5
 *   dB with a box filter (the nearest of all: FSRCNNX 16 +0.3, AiUpscale LineArt +0.0), with the least overshoot
 *   at hard edges of the three (a sixth of AiUpscale LineArt's on animation, half on subtitles and lines), at
 *   about the cost of AiUpscale.
 * - ACNet f8b8 (TianZerL/ACNetGLSL: a network of Anime4KCPP), added in 2.0 for animation alone (it is made for it):
 *   drawn as its author publishes it, fragment passes. Measured as ArtCNN, on the same pictures: on animation +1.2
 *   dB over Lanczos 3 where the picture was made smaller with a bicubic filter, the nearest of all (AiUpscale Photo
 *   +1.1, ArtCNN +0.6), +0.4 dB with a box filter (ArtCNN +0.5), +4.5 dB on subtitles and lines (FSRCNNX 16 +5.3);
 *   about three times ArtCNN's overshoot at hard edges on animation, less than AiUpscale's; at about two thirds of
 *   ArtCNN's cost. The larger models of ACNet and ARNet came no nearer on animation made smaller with a box filter,
 *   at twice the cost or more; the variants trained on boxes were further than Lanczos 3 on animation, and those
 *   that remove noise are not faithful.
 * Over the whole picture (2.0): Delta E ITP (ITU-R BT.2124) on average over every pixel, over the tenth of them
 * where the intensity I of the original changes most (the edges) and over the rest, on two sets of pictures made
 * half as large and drawn back. Six film frames with grain and fine detail, made smaller by a bicubic filter as an
 * encoder's: Lanczos 3 1.50 in SDR and 1.72 in PQ; RAVU 1.51 and 1.77; FSRCNNX 8 1.42 and 1.68 (in PQ further in
 * four frames of six); FSRCNNX 16 1.36 and 1.59; AiUpscale Photo 1.32 and 1.53; AiUpscale LineArt 1.35 and
 * 1.58. Away from the edges RAVU and FSRCNNX 8 were further than Lanczos 3 in every frame, FSRCNNX 8 lifting I.
 * The pictures of profiles 7 FEL, 8.1 and 5 of the Dolby Vision tests, drawn as plain HDR10, with little fine
 * detail and made smaller by averaging blocks of 2x2 (upscaledv_test.c; 8.1 in PQ): Lanczos 3 0.25, RAVU 0.23,
 * FSRCNNX 8 0.41, FSRCNNX 16 0.25, AiUpscale Photo 0.28, AiUpscale LineArt 0.30, ArtCNN 0.22. In the film frames
 * the average is made at edges and in texture, where the shaders gain; in those pictures it is made in flat areas,
 * where FSRCNNX 8 and AiUpscale lose. How a picture is made smaller counts as well: the film frames with blocks of
 * 2x2 averaged give AiUpscale Photo 1.69 in PQ, as Lanczos 3, and FSRCNNX 8 1.74, further in five frames of six.
 * FSRCNNX 16 was nearer than Lanczos 3 on average in every set, and further in single pictures by 0.015 at most.
 * Every difference over the whole picture is far below what can be seen.
 * Not taken, by the same measurements: FSR 1 with or without RCAS (farther than Lanczos 3 on animation, about the
 * same on film), Anime4K (farther than Lanczos 3 on animation at 2x, and it changes flat areas of film), NNEDI3
 * (its picture lands a pixel away at 2x), the EWA filters of libplacebo (no nearer than Lanczos 3 but at 2x on
 * film). AnimeJaNai is not taken for its licence (CC BY-NC-SA 4.0: no commercial use, which the GPL cannot
 * carry) and because it runs on ONNX runtimes, not as shaders.
 *
 * The shader files are third-party, kept byte for byte as their authors publish them (ArtCNN: made from the file
 * its author publishes, as above), with their licences (LGPL-3.0-or-later the three of 1.1, GPL-3.0 the two of
 * AiUpscale, MIT ArtCNN and ACNet), in Kodi's system folder (system/hades/upscalers, SOURCES.md there); this reads them
 * from the folder it is given. Nothing here holds GL state; the hooks are of the GPU they are loaded for and freed
 * with dvbridge_upscale_free() before it is destroyed. */
#include <stdbool.h>
#include <stddef.h>

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The values of the settings (stable: they are kept in guisettings.xml) */
enum dvbridge_upscale_method {
    DVBRIDGE_UPSCALE_OFF = 0,       /* Kodi's own scaling */
    DVBRIDGE_UPSCALE_RAVU = 1,      /* RAVU lite, radius 4 */
    DVBRIDGE_UPSCALE_FSRCNNX8 = 2,  /* FSRCNNX x2 8-0-4-1 */
    DVBRIDGE_UPSCALE_FSRCNNX16 = 3, /* FSRCNNX x2 16-0-4-1 */
    DVBRIDGE_UPSCALE_AIUPSCALE = 4, /* AiUpscale Fast 2x Photo */
    DVBRIDGE_UPSCALE_AIUPSCALE_LINEART = 5, /* AiUpscale Fast 2x LineArt */
    DVBRIDGE_UPSCALE_ARTCNN = 6, /* ArtCNN C4F16 (animation) */
    DVBRIDGE_UPSCALE_ACNET = 7, /* ACNet f8b8 (animation) */
    DVBRIDGE_UPSCALE_COUNT
};

#define DVBRIDGE_UPSCALE_HOOKS 2

struct dvbridge_upscaler {
    int method; /* enum dvbridge_upscale_method; OFF: nothing to draw with */
    const struct pl_hook *hooks[DVBRIDGE_UPSCALE_HOOKS];
    int num_hooks;
};

/* A short name for the log ("FSRCNNX x2 (16-0-4-1)"), or NULL for an unknown method */
const char *dvbridge_upscale_name(int method);
/* The shader files the method reads, in the order they are drawn (NULL-terminated) */
const char *const *dvbridge_upscale_files(int method);
/* Loads the shaders of method for gpu from the folder dir (a local path). On failure nothing is kept, *u is OFF,
 * and why (why_len bytes) says what failed. OFF loads nothing and succeeds. */
bool dvbridge_upscale_load(struct dvbridge_upscaler *u, pl_gpu gpu, int method, const char *dir, char *why,
                           size_t why_len);
void dvbridge_upscale_free(struct dvbridge_upscaler *u);
/* Hades: the upscalers that draw Dolby Vision rebuilt as HDR10 or SDR (dvbridge_render_hdr10(), 2.0): those that,
 * measured, took its pictures no further from the picture made at the larger size than the bridge's own scaling
 * (Lanczos 3). Pictures of profiles 7 FEL, 8.1 and 5, their layers made half as large and drawn on a 3840x2160
 * target, rebuilt in PQ, mapped to an HDR10 display of 1000 cd/m2 and to SDR: Delta E ITP against the picture
 * drawn from the whole layers, with the rule written before the first measurement (no further on average by more
 * than 0.01, nearer at the edges). RAVU lite, FSRCNNX x2 16-0-4-1 and ArtCNN C4F16 met it in all nine; FSRCNNX x2
 * 8-0-4-1 was further on average in all nine (0.32 to 0.64 against 0.17 to 0.44), AiUpscale Photo in all nine and
 * AiUpscale LineArt in eight, as they were with the same pictures drawn as plain HDR10, and with the layers made
 * smaller by Lanczos 3 instead of by averaging. ACNet f8b8 (2.0), offered for animation alone, was not measured
 * so and is not taken. On animation, FSRCNNX x2 16-0-4-1 alone: dvbridge_upscale_for_dolby_vision_animation(). */
static inline bool dvbridge_upscale_for_dolby_vision(int method)
{
    return method == DVBRIDGE_UPSCALE_RAVU || method == DVBRIDGE_UPSCALE_FSRCNNX16 ||
           method == DVBRIDGE_UPSCALE_ARTCNN;
}
/* Hades: of those, the ones that draw Dolby Vision of a video that counts as animation (its genre or its folder:
 * KODI::UPSCALER::PlayingAnimation() in Kodi): FSRCNNX x2 16-0-4-1 alone, where it is chosen (the default, off, keeps
 * the bridge's own scaling). Measured the same way, with the same rule, on animation. First four frames of an anime
 * at 1920x1080 (its SDR made PQ, the white at 203 cd/m2, drawn as the base layer of a picture of profile 8.1), the
 * layers made half as large by averaging blocks of 2x2 and by Lanczos 3, not mapped, mapped to 1000 cd/m2 and to
 * SDR: 24 cases, where only FSRCNNX x2 16-0-4-1 met it in all. Then (2.0) eight frames of the master of Sol Levante
 * (Netflix Open Content, CC BY 4.0; 3840x2160, P3-D65 in PQ), each with the level 1 and level 2 values of its Dolby
 * Vision 2.9 metadata, drawn as profile 8.1: rebuilt as above (48 cases), and as it goes out natively, the source
 * transport of the layers made 3/2, 2 and 3 times smaller (24 cases). FSRCNNX x2 16-0-4-1 came nearer on average
 * (Delta E ITP 0.12 over the picture and 0.80 at the edges rebuilt, 0.15 and 1.00 native) and in seven frames of
 * the eight; in the eighth (2599) its mean stayed within the rule (-0.0019 to +0.0013) and its edges came 0.0009 to
 * 0.0057 further (8 of its 72 cases), far below 1, the difference that may just be seen (ITU-R BT.2124). RAVU lite
 * missed the rule in 22 cases and ArtCNN C4F16 in 16, their edges up to 0.16 and 0.22 further: they keep the
 * bridge's own scaling on Dolby Vision animation. */
static inline bool dvbridge_upscale_for_dolby_vision_animation(int method)
{
    return method == DVBRIDGE_UPSCALE_FSRCNNX16;
}

#ifdef __cplusplus
}
#endif
#endif
