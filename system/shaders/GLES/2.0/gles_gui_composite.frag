/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#version 100

// Hades: where fragment shaders have highp (every OpenGL ES 3 GPU), the GUI is converted exactly, as
// the OpenGL composite shader does (gl_gui_composite.frag): the GUI's tone curve (u_guiGamma: BT.1886 by
// default; the sRGB EOTF of IEC 61966-2-1 in Kodi's composite), BT.709 to BT.2020 in linear light, and
// the PQ or HLG signal of that light, all in highp. The LUTs of 256
// entries, linear in light and sampled off the centres of their texels, darkened the dark tones of the
// GUI by up to a third of the PQ range (a grey of sRGB code 13 at 12-bit luma 494 where it is 746,
// code 1 black), and the more the brighter the GUI white. Without highp the LUTs stay, as before, now
// sampled at the centres of their texels.
#if defined(GL_FRAGMENT_PRECISION_HIGH)
#define KODI_GUI_EXACT 1
precision highp float;
uniform highp sampler2D u_samp; // GUI FBO texture (sRGB, rendered by GUI shaders)
#else
precision mediump float;
uniform sampler2D u_samp;       // GUI FBO texture (sRGB, rendered by GUI shaders)
#endif
varying vec2 v_tex;
uniform sampler2D u_lutDegamma; // GUI -> linear LUT (Hades: by the GUI's tone curve, as u_guiGamma)
uniform sampler2D u_lutTF;      // linear -> PQ LUT (256 entries, sdrPeak baked in)
uniform float u_ootfGamma;      // HLG: OOTF gamma (1.2 for BT.2100 1000-nit ref)
                                // PQ: 0.0 (use LUT path instead)
#if defined(KODI_GUI_EXACT)
// Hades: PQ: the GUI white in units of 10000 cd/m2 (what the PQ LUT has baked in); HLG: the GUI white
// against the reference white (what the degamma LUT has baked in)
uniform float u_pqPeak;
uniform float u_hlgWhite;
// Hades: 1.0: the composite is into SDR of BT.2020 primaries, not into PQ or HLG (an SDR video of
// BT.2020 sent as it is: KODI::UTILS::SDRWIDE); 2.0: into SDR of DCI-P3 primaries with the white of D65 (an HDR
// picture mapped to SDR in that container); 0.0: into PQ or HLG
uniform float u_sdrWide;
// Hades: the tone curve that makes the GUI's light (what the degamma LUT has baked in): the exponent of a
// pure power, 2.4 (BT.1886 with its black at zero: how a TV shows the same GUI in SDR, and how ITU-R
// BT.2408 maps SDR into HDR) or 2.2; 0, the sRGB EOTF of IEC 61966-2-1, Kodi's own
uniform float u_guiGamma;
// Hades: an SDR video expanded to HDR under the GUI, not the most faithful (videoscreen.hadesdvsdrexpand): x the knee,
// y the GUI white and z the top it goes to, as PQ signals (12-bit codes over 4095: dvbridge_brighter_code() of
// tools/dvbridge/dvbridge_gl_pack.h, here in floats). The luma above the knee goes up by (z - y) u^2, u its place from
// the knee to the white, and from the white on to z; the colour differences are kept (the same step on R', G' and
// B'), never above z. z <= y: none, the GUI itself (the default)
uniform vec3 u_expand;
#endif

// BT.709 -> BT.2020 color space conversion matrix (applied in linear light)
#if defined(KODI_GUI_EXACT)
// Hades: as ITU-R BT.2087 gives it: rounded to 4 decimals, the green of a BT.709 blue was 0.33 % off, a code
// of 4095 in PQ at the reference white
const mat3 bt709_to_bt2020 = mat3(
  0.627403896, 0.069097289, 0.016391439,
  0.329283038, 0.919540395, 0.088013308,
  0.043313066, 0.011362316, 0.895595253
);
// Hades: BT.709 -> DCI-P3 (D65) in linear light, from the CIE xy of SMPTE EG 432-1 and BT.709 with the white of D65
// (KODI::UTILS::SDRWIDE::BT709_TO_P3_D65, by columns here)
const mat3 bt709_to_p3_d65 = mat3(
  0.822461969, 0.033194199, 0.017082631,
  0.177538031, 0.966805801, 0.072397441,
  0.0,         0.0,         0.910519929
);
#else
const mat3 bt709_to_bt2020 = mat3(
  0.6274,  0.0691,  0.0164,
  0.3293,  0.9195,  0.0880,
  0.0433,  0.0114,  0.8956
);
#endif

#if defined(KODI_GUI_EXACT)
// IEC 61966-2-1 sRGB EOTF (as GuiCompositeShaderGLES::SRGBToLinear() and gl_gui_composite.frag)
vec3 srgbToLinear(vec3 c)
{
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// Hades: the light of a GUI pixel by its tone curve (u_guiGamma)
vec3 guiToLinear(vec3 c)
{
  if (u_guiGamma > 0.0)
    return pow(c, vec3(u_guiGamma));
  return srgbToLinear(c);
}

// SMPTE ST 2084 inverse EOTF of linear light in units of 10000 cd/m2
vec3 forwardPQ(vec3 L)
{
  const float m1 = 0.1593017578125; // 2610/16384
  const float m2 = 78.84375;        // 2523/4096 * 128
  const float c1 = 0.8359375;       // 3424/4096
  const float c2 = 18.8515625;      // 2413/4096 * 32
  const float c3 = 18.6875;         // 2392/4096 * 32
  vec3 Lm1 = pow(max(L, vec3(0.0)), vec3(m1));
  return pow((c1 + c2 * Lm1) / (1.0 + c3 * Lm1), vec3(m2));
}
#endif

void main()
{
  vec4 gui = texture2D(u_samp, v_tex);

  // Skip pixels the GUI never wrote to. Blend unit would still preserve video
  // bit-exactly via DST*(1-0)+garbage*0=DST, but discard makes it structural
  // and avoids the tone-map math, BO read and BO write for those pixels.
  if (gui.a == 0.0)
    discard;

#if defined(KODI_GUI_EXACT)
  // Hades: SDR of BT.2020 primaries (ITU-R BT.2087 case #1): the colour of the GUI, which the FBO
  // holds premultiplied by its coverage, to linear light by the EOTF of ITU-R BT.1886 (2.40), to
  // BT.2020 (or to DCI-P3 (D65)), and back; mixed over the picture by its coverage, as Kodi mixes the GUI in SDR
  if (u_sdrWide > 0.5)
  {
    vec3 colour = clamp(gui.rgb / gui.a, 0.0, 1.0);
    vec3 light = pow(colour, vec3(2.4));
    if (u_sdrWide > 1.5)
      light = bt709_to_p3_d65 * light;
    else
      light = bt709_to_bt2020 * light;
    vec3 wide = pow(max(light, vec3(0.0)), vec3(1.0 / 2.4));
#ifdef KODI_LIMITED_RANGE
    wide = wide * ((235.0 - 16.0) / 255.0) + (16.0 / 255.0);
#endif
    gl_FragColor = vec4(wide, gui.a);
    return;
  }

  vec3 linear = guiToLinear(clamp(gui.rgb, 0.0, 1.0));
  if (u_ootfGamma > 0.0)
    linear *= u_hlgWhite;
#else
  // GUI -> linear via LUT (Hades: its tone curve, replaces inline pow)
  vec3 lutCoord = (clamp(gui.rgb, 0.0, 1.0) * 255.0 + 0.5) / 256.0;
  vec3 linear = vec3(
    texture2D(u_lutDegamma, vec2(lutCoord.r, 0.5)).r,
    texture2D(u_lutDegamma, vec2(lutCoord.g, 0.5)).r,
    texture2D(u_lutDegamma, vec2(lutCoord.b, 0.5)).r
  );
#endif

  // BT.709 -> BT.2020 gamut mapping
  linear = bt709_to_bt2020 * linear;

  vec3 result;

  if (u_ootfGamma > 0.0)
  {
    // HLG path: direct computation following libplacebo pl_color_delinearize.
    // BT.2100 reference display: 1000 nits. GUI white (linear 1.0) = 203 nits
    // (BT.2408 reference white) should map to 75% HLG signal.
    //
    // Step 1: normalize to display-peak-relative units
    // Step 2: inverse OOTF with 12x prescale for OETF input domain
    // Step 3: HLG OETF (ARIB STD-B67) piecewise: sqrt for <=1, log for >1
    const float csp_max = 1000.0 / 203.0; // display peak in ref-white units
    const float HLG_A = 0.17883277;
    const float HLG_B = 0.28466892;
    const float HLG_C = 0.55991073;

    vec3 scene = linear / csp_max;
    float Y = dot(scene, vec3(0.2627, 0.6780, 0.0593));
    scene *= 12.0 * pow(max(1e-6, Y), (1.0 - u_ootfGamma) / u_ootfGamma);

    // HLG OETF piecewise (threshold at scene-light 1.0)
    vec3 lo = vec3(0.5) * sqrt(max(scene, vec3(0.0)));
    vec3 hi = vec3(HLG_A) * log(max(scene - vec3(HLG_B), vec3(1e-6))) + vec3(HLG_C);
    result = mix(lo, hi, step(vec3(1.0), scene));
  }
  else
  {
#if defined(KODI_GUI_EXACT)
    result = forwardPQ(linear * u_pqPeak);
    if (u_expand.z > u_expand.y)
    {
      float y = dot(result, vec3(0.2627, 0.6780, 0.0593));
      if (y > u_expand.x)
      {
        float u = min((y - u_expand.x) / (u_expand.y - u_expand.x), 1.0);
        float up = y >= u_expand.y ? max(y, u_expand.z) - y : (u_expand.z - u_expand.y) * u * u;
        result = min(result + vec3(up), vec3(u_expand.z));
      }
    }
#else
    // PQ path: LUT lookup (sdrPeak baked into LUT range)
    lutCoord = (clamp(linear, 0.0, 1.0) * 255.0 + 0.5) / 256.0;
    result = vec3(
      texture2D(u_lutTF, vec2(lutCoord.r, 0.5)).r,
      texture2D(u_lutTF, vec2(lutCoord.g, 0.5)).r,
      texture2D(u_lutTF, vec2(lutCoord.b, 0.5)).r
    );
#endif
  }

  // Limited-range encoding at the BO write boundary. Canonical normalized
  // ratios (bit-depth-agnostic in float space; BO write quantizes to the
  // active surface bit depth).
#ifdef KODI_LIMITED_RANGE
  result = result * ((235.0 - 16.0) / 255.0) + (16.0 / 255.0);
#endif

  // The FBO holds coverage; squaring compensates for PQ/HLG blending and keeps opaque GUI opaque.
  gl_FragColor = vec4(result, gui.a * gui.a);
}
