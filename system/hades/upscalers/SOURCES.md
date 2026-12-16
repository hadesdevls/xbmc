# The upscalers of LibreELEC Hades

These are the shaders that the expert settings *Upscaler for videos of 1080p and above*, *Upscaler for videos
below 1080p* and *Upscaler for animation* (Player > Videos) draw with: mpv user shaders, which libplacebo reads
(`pl_mpv_user_shader_parse()`) and the Dolby Vision bridge of LibreELEC Hades draws with a picture
(`tools/dvbridge/dvbridge_upscale.c`). They are off by default.

Each file is kept byte for byte as its author publishes it, with its notice, but for ArtCNN, made from the file its
author publishes (below). They are separate files, read when a video is drawn with them; nothing of them is
compiled into Kodi.

| File | What | Origin | Version | SHA256 | Licence |
| --- | --- | --- | --- | --- | --- |
| `ravu-lite-ar-r4.hook` | RAVU lite, radius 4, anti-ringing: a luma doubler | https://github.com/bjin/mpv-prescalers (Bin Jin) | commit `b3f0a59d68f33b7162051ea5970a5169558f0ea2` (2024-01-11) | `2e7c9beb79be10c57c85eede7a4b6ba1f031a97a26170d88450fc4330a5e8408` | LGPL-3.0-or-later (the file's notice, and the repository's `LICENSE`) |
| `FSRCNNX_x2_8-0-4-1.glsl` | FSRCNNX x2, 8 filters: a luma doubler | https://github.com/igv/FSRCNN-TensorFlow (igv), release `1.1` | the release asset `FSRCNNX_x2_8-0-4-1.glsl` (published 2017-11-09) | `e800dbc5c1c95185cc82216c597724533ff5f2880179f256eef600f03e8dc2ae` | LGPL-3.0-or-later (the file's notice; the repository's code, which makes such files, is MIT) |
| `FSRCNNX_x2_16-0-4-1.glsl` | FSRCNNX x2, 16 filters: a luma doubler | the same, release `1.1` | the release asset `FSRCNNX_x2_16-0-4-1.glsl` (published 2017-11-09) | `d5a24a271e5d9a3f7f7a053b150c460a44c25b3cf7f770857d57cc3a2e1c9965` | LGPL-3.0-or-later (the file's notice) |
| `AiUpscale_Fast_2x_Photo.glsl` | AiUpscale Fast 2x, Photo model: a luma doubler | https://github.com/Alexkral/AviSynthAiUpscale (Alexkral), `mpv user shaders/Photo/2x/` | commit `d04cf8154e4ba9914f3ead0dec9f7a4a7df7369f` (2021-03-28, the head of `master`, v1.2.0) | `0686ae7806d2d26170b06b0903a9e4fd485037235462e11cb9a744de8ffe9abe` | GPL-3.0 (the repository's `LICENSE`; the file has no notice of its own) |
| `AiUpscale_Fast_2x_LineArt.glsl` | AiUpscale Fast 2x, LineArt model (for animation): a luma doubler | the same, `mpv user shaders/LineArt/2x/` | the same commit | `ff05f44f00d775fab5a5007cb9205461e0e98cadf1970cd37a11d99659903fbe` | GPL-3.0 (as above) |
| `ArtCNN_C4F16.glsl` | ArtCNN C4F16: a luma doubler, for animation; made from the file of the next column (below) | https://github.com/Artoriuz/ArtCNN (João Chrisóstomo), `GLSL/ArtCNN_C4F16.glsl`, kept as it is in the source tree as `tools/dvbridge/artcnn/ArtCNN_C4F16.glsl` | tag `v1.6.2`, commit `f606e1f0ba7e6f0ab55049f33dac4d854819b00b` | this file `a9e73fb344fef94d0c4a1371a80f93f7dcde51b3b879b86ff650f051326eeae2`; the file it is made from `03d0b3d31cb82c898a94a46663021a3e8f02c5a21d69c5cfdf0208de4bfd453e` | MIT (the notice of the file, kept in this one, and the repository's `LICENSE`, beside them as `LICENSE-MIT-ArtCNN.txt`) |
| `acnet_f8b8.glsl` | ACNet f8b8: a luma doubler, for animation; one of the networks of Anime4KCPP (TianZerL), published for mpv | https://github.com/TianZerL/ACNetGLSL (TianZerL), `acnet_f8b8.glsl` | tag `v3.2.0`, commit `c7d2d8dbb5364c550e5bfb738860fc9bcc0ea424` | `619ec147e5d679d806567af1f783f77f22b60066ea866cbab731c94ff1a2c885` | MIT (the repository's `LICENSE`, beside it as `LICENSE-MIT-ACNetGLSL.txt`; the file has no notice of its own) |

The texts of the licence are beside them: `LICENSE-LGPL-3.0.txt`, and `LICENSE-GPL-3.0.txt`, as the LGPL is
version 3 of the GPL with additional permissions (in the source tree, `LICENSES/LGPL-3.0-or-later` and
`LICENSES/GPL-3.0-or-later`). `LICENSE-GPL-3.0.txt` is also the licence of the two AiUpscale files: the text of
the GNU GPL version 3 that their repository carries (the same text, laid out with other indentation). Their
repository names no later version, so they are taken as GPL-3.0 only. Kodi is GPL-2.0-or-later, and the Kodi of
LibreELEC Hades is distributed under GPL-3.0-or-later (`LICENSES/README.md`), with which all these files are
compatible; they are not compatible with GPL-2.0-only. `LICENSE-MIT-ACNetGLSL.txt` is the licence of ACNet, the MIT
licence of its repository.

## How they were chosen

Measured on the host with libplacebo's renderer (the libplacebo of the build, with its patches) on Mesa's
software OpenGL ES 3.1: frames of a film (two UHD Blu-ray samples) and of an anime episode, made smaller (bicubic,
and a box filter) and drawn back at their size, compared with the original (PSNR and SSIM of the luma, and Delta E
ITP for HDR10), against Kodi's Lanczos 3:

- RAVU lite: nearer to the original at the edges (+0.1 to +1.3 dB of PSNR), about the same elsewhere, at 2 to
  3 times the GPU work of Lanczos 3;
- FSRCNNX 8: much nearer at the edges (+0.3 to +3.4 dB), at 5 to 13 times;
- FSRCNNX 16: the nearest of all, on film, animation and HDR10 (+0.4 to +4.7 dB), at 14 to 38 times.

Their shaders run only where the picture is drawn larger than that (their own `//!WHEN` lines): RAVU above 1.41
times its size in width and height, FSRCNNX above 1.3 times, AiUpscale above 1.4 times. LibreELEC Hades asks for an
upscaler only there.

AiUpscale Fast was added in the next version after 1.1, measured the same way on other pictures (three anime, six
film in SDR and in PQ, and pictures of subtitles, lines and outlines), against Lanczos 3: on animation +1.1 dB
(FSRCNNX 16 +0.9), on film in SDR +3.9 to +4.1 dB (FSRCNNX 16 +3.75, with a lower SSIM), on film in PQ +3.3 to
+3.4 dB (FSRCNNX 16 +3.9) with a lower Delta E ITP on average (1.53, FSRCNNX 16 1.59); about 20 times the cost of
Lanczos 3 (FSRCNNX 16 about 28). It overshoots hard edges more than FSRCNNX 16, about as much as FSRCNNX 8. Its
Medium and HQ models cost 3 to 6 times more for little or nothing more, and were not taken. The anti-ringing
variant of RAVU stays: the one without it measured a little nearer on film and animation (+0.05 to +0.7 dB) but
with ten times the overshoot at the edges of film and two and a half times at subtitles, and further on them.

ArtCNN C4F16 was added in 2.0, for animation alone (it is made for it, and was not measured on film). ArtCNN
publishes its shaders as compute passes, which libplacebo's OpenGL ES backend does not give: `ArtCNN_C4F16.glsl`
here is made from the file it publishes by `tools/dvbridge/artcnn/artcnn_fragment.py` (in the source tree): the
same network, the same weights and biases and every sum in the same order, drawn as fragment passes of four
features each at the size of the luma, with zeros outside the picture. Drawn on Mesa's software OpenGL beside the
compute passes, the two pictures differ by at most 0.00057 (less than a code of 10 bits), 0.00002 on average.
Measured as the others, on four anime frames and three pictures of subtitles and lines, against Lanczos 3: made
smaller with a bicubic filter, on animation +0.61 dB (AiUpscale LineArt +1.06, FSRCNNX 16 +0.94) and on subtitles
and lines +4.0 dB (AiUpscale LineArt +5.2); with a box filter, on animation +0.47 dB, the nearest of all (FSRCNNX
16 +0.30, AiUpscale LineArt +0.00). It overshoots hard edges the least of the three: about a sixth as much as
AiUpscale LineArt on animation, half on subtitles and lines; at about the cost of AiUpscale (19 times Lanczos 3).
Its larger model, C4F32, about four times the work, did not draw on Mesa's software OpenGL ES (its shader was
refused) and was not taken.

ACNet f8b8 was added in 2.0, for animation alone: a network of Anime4KCPP (TianZerL), published as mpv shaders by
ACNetGLSL, fragment passes that libplacebo draws as they are. Before anything of it was loaded, it was read as text by
a reader of its form alone: every line a directive of mpv or a line of a convolution with plain numbers, every
texture bound in its pass and saved by an earlier one, the last pass the pixel shuffle that doubles the picture
(5116 parameters, as its README says). Measured as ArtCNN, on the same pictures, against Lanczos 3: made smaller with
a bicubic filter, on animation +1.19 dB, the nearest of all (AiUpscale Photo +1.09, ArtCNN +0.61), and on subtitles
and lines +4.54 dB (FSRCNNX 16 +5.33, ArtCNN +3.98); with a box filter, on animation +0.42 dB (ArtCNN +0.47). It
overshoots hard edges on animation about three times as much as ArtCNN and less than AiUpscale, at about two thirds of
the cost of ArtCNN (11 times Lanczos 3 where ArtCNN took 16.5, in the same session). The larger models of ACNet and
ARNet came at most 0.07 dB nearer on animation made smaller with a bicubic filter and no nearer with a box filter,
at twice the cost or more; the variants trained on boxes were further than Lanczos 3 on animation; and the variants
that remove noise change the picture, and were not taken.

Not taken, by the same measurements: FSR 1 with or without RCAS (AMD, MIT), Anime4K (bloc97, MIT), NNEDI3 (Bin
Jin, LGPL-3.0-or-later), the EWA filters of libplacebo. Nor AnimeJaNai, for its licence (CC BY-NC-SA 4.0: no
commercial use, which the GPL cannot carry) and because it runs on ONNX runtimes, not as shaders.
