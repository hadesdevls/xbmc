/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#version 310 es

precision highp float;
#if defined(KODI_CHROMA)
// Hades: the samples that the chroma filter weighs, at full precision (a lowp sample may be a 16-bit
// float, and the filter adds up to 36 of them, some with negative weights)
precision highp sampler2D;
#endif

uniform sampler2D m_sampY;
uniform sampler2D m_sampU;
uniform sampler2D m_sampV;
uniform vec2 m_step;
uniform mat4 m_yuvmat;
uniform float m_stretch;
uniform float m_alpha;
uniform sampler2D m_kernelTex;
uniform mat3 m_primMat;
uniform float m_gammaDstInv;
uniform float m_gammaSrc;
#if defined(KODI_RANGE_AFTER_CONVERSION)
// Hades: the scale and the offset of the range of the output, applied after the conversion
uniform vec2 m_rangeAfter;
#endif
uniform float m_toneP1;
uniform float m_luminance;
uniform vec3 m_coefsDst;
in vec2 m_cordY;
in vec2 m_cordU;
in vec2 m_cordV;
out vec4 fragColor;
#if defined(KODI_CHROMA)
// Hades: the chroma where the video places it, and resampled (gles_yuv2rgb_chroma.frag)
#define KODI_CHROMA_TEXTURE texture
#endif

vec4[4] load4x4_0(sampler2D sampler, vec2 pos)
{
  vec4[4] tex4x4;
  vec4 tex2x2 = textureGather(sampler, pos, 0);
  tex4x4[0].xy = tex2x2.wz;
  tex4x4[1].xy = tex2x2.xy;
  tex2x2 = textureGatherOffset(sampler, pos, ivec2(2,0), 0);
  tex4x4[0].zw = tex2x2.wz;
  tex4x4[1].zw = tex2x2.xy;
  tex2x2 = textureGatherOffset(sampler, pos, ivec2(0,2), 0);
  tex4x4[2].xy = tex2x2.wz;
  tex4x4[3].xy = tex2x2.xy;
  tex2x2 = textureGatherOffset(sampler, pos, ivec2(2,2), 0);
  tex4x4[2].zw = tex2x2.wz;
  tex4x4[3].zw = tex2x2.xy;
  return tex4x4;
}

float filter_0(sampler2D sampler, vec2 coord)
{
  vec2 pos = coord + m_step * 0.5;
  vec2 f = fract(pos / m_step);

  vec4 linetaps = texture(m_kernelTex, vec2(1.0 - f.x, 0.));
  vec4 coltaps = texture(m_kernelTex, vec2(1.0 - f.y, 0.));
  linetaps /= linetaps.r + linetaps.g + linetaps.b + linetaps.a;
  coltaps /= coltaps.r + coltaps.g + coltaps.b + coltaps.a;
  mat4 conv;
  conv[0] = linetaps * coltaps.x;
  conv[1] = linetaps * coltaps.y;
  conv[2] = linetaps * coltaps.z;
  conv[3] = linetaps * coltaps.w;

  vec2 startPos = (-1.0 - f) * m_step + pos;
  vec4[4] tex4x4 = load4x4_0(sampler, startPos);
  vec4 imageLine0 = tex4x4[0];
  vec4 imageLine1 = tex4x4[1];
  vec4 imageLine2 = tex4x4[2];
  vec4 imageLine3 = tex4x4[3];

  return dot(imageLine0, conv[0]) +
         dot(imageLine1, conv[1]) +
         dot(imageLine2, conv[2]) +
         dot(imageLine3, conv[3]);
}

void main()
{
  vec4 rgb;
  vec4 yuv;

#if defined(KODI_CHROMA)

  // (BaseYUV2RGBGLSLShader defines it for the 4:2:0 formats only: YV12, NV12, YV12_HI, NV12_RRG)
  yuv = vec4(filter_0(m_sampY, m_cordY), KodiChroma(m_cordU), 1.0);

#elif defined(XBMC_YV12) || defined(XBMC_NV12)

  yuv = vec4(filter_0(m_sampY, m_cordY),
             texture2D(m_sampU, m_cordU).g,
             texture2D(m_sampV, m_cordV).a,
             1.0);

#elif defined(XBMC_NV12_RRG)

  yuv = vec4(filter_0(m_sampY, m_cordY),
             texture2D(m_sampU, m_cordU).r,
             texture2D(m_sampV, m_cordV).g,
             1.0);

#endif

  rgb = m_yuvmat * yuv;
  rgb.a = m_alpha;

#if defined(XBMC_COL_CONVERSION)
  rgb.rgb = pow(max(vec3(0), rgb.rgb), vec3(m_gammaSrc));
  rgb.rgb = max(vec3(0), m_primMat * rgb.rgb);
  rgb.rgb = pow(rgb.rgb, vec3(m_gammaDstInv));
#if defined(KODI_RANGE_AFTER_CONVERSION)
  // Hades: the conversion alone (no tone mapping) is made on the signal in full range, and the
  // limited range of the output, where it is, is applied after it
  rgb.rgb = rgb.rgb * m_rangeAfter.x + m_rangeAfter.y;
#endif

#if defined(KODI_TONE_MAPPING_REINHARD)
  float luma = dot(rgb.rgb, m_coefsDst);
#if defined(KODI_CLAMP_OUTPUT)
  // 0/0 for a black pixel is no number. A fixed-point output stores it as 0; a floating-point
  // one keeps it, and what clamp() makes of it is not defined. A black pixel stays black.
  if (luma > 0.0)
    rgb.rgb *= reinhard(luma) / luma;
#else
  rgb.rgb *= reinhard(luma) / luma;
#endif

#elif defined(KODI_TONE_MAPPING_ACES)
  rgb.rgb = inversePQ(rgb.rgb);
  rgb.rgb *= (10000.0 / m_luminance) * (2.0 / m_toneP1);
  rgb.rgb = aces(rgb.rgb);
  rgb.rgb *= (1.24 / m_toneP1);
  rgb.rgb = pow(rgb.rgb, vec3(0.27));

#elif defined(KODI_TONE_MAPPING_HABLE)
  rgb.rgb = inversePQ(rgb.rgb);
  rgb.rgb *= m_toneP1;
  float wp = m_luminance / 100.0;
  rgb.rgb = hable(rgb.rgb * wp) / hable(vec3(wp));
  rgb.rgb = pow(rgb.rgb, vec3(1.0 / 2.2));
#endif

#endif

#if defined(KODI_CLAMP_OUTPUT)
  rgb = clamp(rgb, 0.0, 1.0);
#endif
  fragColor = rgb;
}
