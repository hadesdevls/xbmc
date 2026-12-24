/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesScopesGL.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#ifndef GL_TIMESTAMP_EXT
#define GL_TIMESTAMP_EXT 0x8E28
#endif
#ifndef GL_QUERY_COUNTER_BITS_EXT
#define GL_QUERY_COUNTER_BITS_EXT 0x8864
#endif
#ifndef GL_COMPLETION_STATUS_KHR
#define GL_COMPLETION_STATUS_KHR 0x91B1
#endif

namespace HADES_SCOPES
{
namespace
{
std::atomic<int> s_objects{0};
std::atomic<size_t> s_bytes{0};

void Made(int objects, size_t bytes = 0)
{
  s_objects += objects;
  s_bytes += bytes;
}

void Gone(int objects, size_t bytes = 0)
{
  s_objects -= objects;
  s_bytes -= bytes;
}

bool HasExtension(const char* name)
{
  GLint count = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  for (GLint i = 0; i < count; ++i)
  {
    const auto* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
    if (ext && std::strcmp(ext, name) == 0)
      return true;
  }
  return false;
}

//! The bindings a pass changes, put back as they were
class CKeepState
{
public:
  CKeepState()
  {
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_draw);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &m_unit);
    for (int i = 0; i < 3; ++i)
    {
      glActiveTexture(GL_TEXTURE0 + i);
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_textures[i]);
      glGetIntegerv(GL_SAMPLER_BINDING, &m_samplers[i]);
    }
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &m_ssbo);
    glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &m_ubo);
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &m_copyRead);
    glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &m_copyWrite);
    m_scissor = glIsEnabled(GL_SCISSOR_TEST);
    m_rasterDiscard = glIsEnabled(GL_RASTERIZER_DISCARD);
  }
  ~CKeepState()
  {
    glUseProgram(static_cast<GLuint>(m_program));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_read));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_draw));
    for (int i = 0; i < 3; ++i)
    {
      glActiveTexture(GL_TEXTURE0 + i);
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_textures[i]));
      glBindSampler(static_cast<GLuint>(i), static_cast<GLuint>(m_samplers[i]));
    }
    glActiveTexture(static_cast<GLenum>(m_unit));
    // (the indexed bindings 0 and 1 a pass used are left to nothing: nothing of Kodi binds them)
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, 0);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<GLuint>(m_ssbo));
    glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(m_ubo));
    glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(m_copyRead));
    glBindBuffer(GL_COPY_WRITE_BUFFER, static_cast<GLuint>(m_copyWrite));
    if (m_scissor)
      glEnable(GL_SCISSOR_TEST);
    if (m_rasterDiscard)
      glEnable(GL_RASTERIZER_DISCARD);
  }

private:
  GLint m_program = 0, m_read = 0, m_draw = 0, m_unit = GL_TEXTURE0;
  GLint m_textures[3]{}, m_samplers[3]{};
  GLint m_ssbo = 0, m_ubo = 0, m_copyRead = 0, m_copyWrite = 0;
  GLboolean m_scissor = GL_FALSE, m_rasterDiscard = GL_FALSE;
};

std::string Constants()
{
  std::string s;
  const auto def = [&s](const char* name, uint32_t value)
  { s += "#define " + std::string(name) + " " + std::to_string(value) + "u\n"; };
  def("OFF_HIST_Y", OFF_HIST_Y);
  def("OFF_HIST_MAX", OFF_HIST_MAX);
  def("OFF_WAVE", OFF_WAVE);
  def("OFF_CIE", OFF_CIE);
  def("OFF_CLIP_HIGH", OFF_CLIP_HIGH);
  def("OFF_CLIP_LOW", OFF_CLIP_LOW);
  def("OFF_SPAN", OFF_SPAN);
  def("WORDS", WORDS);
  return s;
}

const char* CLEAR = R"(
layout(local_size_x = 256) in;
layout(std430, binding = 0) buffer Counters { uint acc[]; };
void main()
{
  uint i = gl_GlobalInvocationID.x;
  if (i < WORDS)
    acc[i] = 0u;
}
)";

// What goes out, read: a picture of RGB, or the signal of native Dolby Vision decoded as RgbCodesOfSent() in
// HadesScopesSent.h. p: a sample of the picture, the first row the top
const char* READ = R"(
uniform highp sampler2D uSource;
uniform highp usampler2D uRows;
uniform int uKind; // 0: a picture, 1: the signal packed, 2: its planes
uniform ivec2 uPlace; // of the first sample in uSource; (its planes) of their first texel on the raster
uniform ivec2 uAt; // (the signal) where on the raster its first sample is
uniform mat3 uSentRgb;
uniform mat3 uSentLms;
uniform vec3 uSentOffset;
uniform int uAffine;
uniform ivec3 uBlack;
uniform ivec4 uActive; // x0, y0, x1, y1 on the raster
uniform uvec4 uAfter; // the black lifted, more brightness: knee, from, to

uint lumaSent(uint y)
{
  if (uAfter.w > uAfter.z && uAfter.z > uAfter.y && y > uAfter.y)
  {
    if (y >= uAfter.z)
      y = max(y, uAfter.w);
    else
    {
      uint d = uAfter.z - uAfter.y;
      uint u = y - uAfter.y;
      uint q = 16u * u * (uAfter.w - uAfter.z) / d;
      y += (q * u + 8u * d) / (16u * d);
    }
  }
  uint black = uint(max(uBlack.x, 0));
  if (uAfter.x == 0u || y <= black)
    return y;
  uint d = y - black;
  uint span = 4u * uAfter.x;
  uint r = span - min(d, span);
  uint up = (r * r + 8u * uAfter.x) / (16u * uAfter.x);
  return y + (d < 4u ? (up * d + 2u) / 4u : up);
}

vec3 decodeSent(float y, vec2 c)
{
  vec3 v = uSentRgb * (vec3(float(lumaSent(uint(y))), c) / 4096.0 - uSentOffset);
  if (uAffine == 0)
  {
    const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0, c3 = 2392.0 / 4096.0 * 32.0;
    vec3 e = pow(clamp(v, 0.0, 1.0), vec3(1.0 / m2));
    v = uSentLms * pow(max(e - vec3(c1), 0.0) / max(vec3(c2) - vec3(c3) * e, vec3(1e-6)), vec3(1.0 / m1));
    vec3 t = pow(max(v, 0.0), vec3(m1));
    v = mix(vec3(0.0), pow((vec3(c1) + vec3(c2) * t) / (vec3(1.0) + vec3(c3) * t), vec3(m2)), vec3(greaterThan(v, vec3(0.0))));
  }
  return clamp(v, 0.0, 1.0);
}

// the luma and the chroma code of a pixel of the transport
ivec2 packedAt(int x, int y)
{
  ivec3 v = ivec3(texelFetch(uSource, ivec2(x, y), 0).rgb * 255.0 + 0.5);
  return ivec2(v.g << 4 | (v.b & 15), v.r << 4 | v.b >> 4);
}

vec2 pairAt(int x, int y)
{
  if (x < uActive.x || x >= uActive.z || y < uActive.y || y >= uActive.w)
    return vec2(uBlack.yz);
  int r = y - uPlace.y;
  uvec4 t = texelFetch(uRows, ivec2((x - uPlace.x) >> 1, r >> 1), 0);
  return vec2((r & 1) != 0 ? t.ba : t.rg);
}

vec3 pictureAt(ivec2 p)
{
  if (uKind == 0)
    return texelFetch(uSource, uPlace + p, 0).rgb;
  int x = uAt.x + p.x;
  int even = x & ~1;
  // (the chroma of 4:2:2 is that of the even pixels: at an odd one, halfway to the next)
  bool between = x != even && even + 2 < uActive.z;
  if (uKind == 1)
  {
    ivec2 q = uPlace + p;
    int e = q.x - (x - even);
    vec2 c = vec2(packedAt(e, q.y).y, packedAt(e + 1, q.y).y);
    if (between)
      c = (c + vec2(packedAt(e + 2, q.y).y, packedAt(e + 3, q.y).y)) * 0.5;
    return decodeSent(float(packedAt(q.x, q.y).x), c);
  }
  int y = uAt.y + p.y;
  if (x < uActive.x || x >= uActive.z || y < uActive.y || y >= uActive.w)
    return vec3(0.0);
  vec2 c = pairAt(even, y);
  if (between)
    c = (c + pairAt(even + 2, y)) * 0.5;
  return decodeSent(floor(texelFetch(uSource, ivec2(x, y) - uPlace, 0).r * 4096.0 + 0.5), c);
}
)";

// The pass: a work group a waveform column (gl_WorkGroupID.x, 0-255), its samples counted in shared
// memory, then added to the counters. Each step as AccumulateSample() in HadesScopes.h.
const char* COUNT = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer Counters { uint acc[]; };
layout(std140, binding = 1) uniform Table { vec4 lut[256]; };
uniform ivec3 uGrid; // width, height, density
uniform vec3 uWeights;
uniform mat3 uToXyz;
uniform float uChartMin;
uniform ivec4 uClip; // high, low, first row of the picture, end row
uniform ivec2 uBlackWhite; // the codes the luminance is coded between
#ifdef INPUT
uniform highp sampler2D uPlane0;
uniform highp sampler2D uPlane1;
uniform highp sampler2D uPlane2;
uniform int uPlanar;
uniform int uSubsampled;
uniform float uStorageMax;
uniform int uShift;
uniform vec4 uRect;
uniform ivec2 uLuma;
uniform vec4 uRange;
uniform mat3 uToRgb;
uniform int uRgb;
uniform int uCrAlpha;
#else
uniform ivec2 uSamples; // of the picture, that the grid is spread over
#endif

shared uint sHistY[1024];
shared uint sHistM[1024];
shared uint sWave[768]; // red, green, blue: the light is sHistY
shared uint sHigh[72];
shared uint sLow[72];
shared uint sLeast[144]; // 1023 less the least code of the luminance of a block
shared uint sMost[144];
shared uint sStat[7];

float lutAt(int c)
{
  return lut[c >> 2][c & 3];
}

int codeOf(float y)
{
  int lo = uBlackWhite.x;
  int hi = uBlackWhite.y;
  while (lo < hi)
  {
    int mid = (lo + hi + 1) >> 1;
    if (lutAt(mid) <= y)
      lo = mid;
    else
      hi = mid - 1;
  }
  if (lo < uBlackWhite.y && lutAt(lo + 1) - y < y - lutAt(lo))
    lo += 1;
  return lo;
}

#ifdef INPUT
float raw(float t)
{
  return float(uint(t * uStorageMax + 0.5) >> uint(uShift));
}

ivec3 sampleAt(int x, int y)
{
  float fx = uRect.x + (float(x) + 0.5) * (uRect.z - uRect.x) / float(uGrid.x);
  float fy = uRect.y + (float(y) + 0.5) * (uRect.w - uRect.y) / float(uGrid.y);
  int px = clamp(int(fx), 0, uLuma.x - 1);
  int py = clamp(int(fy), 0, uLuma.y - 1);
  // a picture of RGB drawn aside: its codes
  if (uRgb != 0)
  {
    vec3 v = texelFetch(uPlane0, ivec2(px, py), 0).rgb;
    return ivec3(clamp(floor(v * 1023.0 + 0.5), 0.0, 1023.0));
  }
  int cx = uSubsampled != 0 ? px >> 1 : px;
  int cy = uSubsampled != 0 ? py >> 1 : py;
  float l = raw(texelFetch(uPlane0, ivec2(px, py), 0).r);
  vec2 c;
  if (uPlanar != 0)
  {
    vec4 v = texelFetch(uPlane2, ivec2(cx, cy), 0);
    c = vec2(raw(texelFetch(uPlane1, ivec2(cx, cy), 0).r), raw(uCrAlpha != 0 ? v.a : v.r));
  }
  else
  {
    vec4 t = texelFetch(uPlane1, ivec2(cx, cy), 0);
    c = vec2(raw(t.x), raw(uCrAlpha != 0 ? t.a : t.y));
  }
  vec3 ycc = vec3((l - uRange.x) * uRange.y, (c.x - uRange.z) * uRange.w, (c.y - uRange.z) * uRange.w);
  vec3 rgb = clamp(uToRgb * ycc, 0.0, 1.0);
  return ivec3(floor(rgb * 1023.0 + 0.5));
}
#else
ivec3 sampleAt(int x, int y)
{
  vec3 v = pictureAt((2 * ivec2(x, y) + 1) * uSamples / (2 * uGrid.xy));
  return ivec3(clamp(floor(v * 1023.0 + 0.5), 0.0, 1023.0));
}
#endif

void main()
{
  uint t = gl_LocalInvocationIndex;
  for (uint i = t; i < 1024u; i += 64u)
  {
    sHistY[i] = 0u;
    sHistM[i] = 0u;
  }
  for (uint i = t; i < 768u; i += 64u)
    sWave[i] = 0u;
  for (uint i = t; i < 144u; i += 64u)
  {
    sLeast[i] = 0u;
    sMost[i] = 0u;
  }
  for (uint i = t; i < 72u; i += 64u)
  {
    sHigh[i] = 0u;
    sLow[i] = 0u;
  }
  if (t < 7u)
    sStat[t] = 0u;
  barrier();

  int column = int(gl_WorkGroupID.x);
  int k = uGrid.z;
  int height = uGrid.y;
  uint n = uint(k * height);
  uint total = 0u, maxM = 0u, minInv = 0u, maxY = 0u, chart = 0u, high = 0u, low = 0u;
  uint runCell = 0xffffffffu;
  uint run = 0u;
  for (uint i = t; i < n; i += 64u)
  {
    int x = column * k + int(i % uint(k));
    int y = int(i / uint(k));
    // the black bars are no part of the film: in no number and in no graph
    if (y < uClip.z || y >= uClip.w)
      continue;
    ivec3 c = sampleAt(x, y);
    float lr = lutAt(c.r);
    float lg = lutAt(c.g);
    float lb = lutAt(c.b);
    float lum = uWeights.x * lr + uWeights.y * lg + uWeights.z * lb;
    int yc = codeOf(lum);
    int mc = max(c.r, max(c.g, c.b));
    atomicAdd(sWave[c.r >> 2], 1u);
    atomicAdd(sWave[256 + (c.g >> 2)], 1u);
    atomicAdd(sWave[512 + (c.b >> 2)], 1u);
    if (k < 4 || ((x ^ y) & 1) == 0)
    {
      int block = (y - uClip.z) * 144 / (uClip.w - uClip.z);
      atomicMax(sLeast[block], uint(1023 - yc));
      atomicMax(sMost[block], uint(yc));
    }
    total += 1u;
    maxM = max(maxM, uint(mc));
    minInv = max(minInv, uint(1023 - mc));
    maxY = max(maxY, uint(yc));
    atomicAdd(sHistY[yc], 1u);
    atomicAdd(sHistM[mc], 1u);
    if (((x + 5 * y) & 7) == 0 && lum > uChartMin)
    {
      vec3 xyz = uToXyz * vec3(lr, lg, lb);
      float sum = xyz.x + xyz.y + xyz.z;
      if (sum > 0.0)
      {
        int bx = clamp(int(xyz.x / sum * CIE_X_SCALE), 0, 127);
        int by = clamp(int(xyz.y / sum * CIE_Y_SCALE), 0, 127);
        uint cell = uint(by * 128 + bx);
        if (cell != runCell)
        {
          if (run > 0u)
            atomicAdd(acc[OFF_CIE + runCell], run);
          runCell = cell;
          run = 0u;
        }
        run += 1u;
        chart += 1u;
      }
    }
    int row = (y - uClip.z) * 72 / (uClip.w - uClip.z);
    if (mc >= uClip.x)
    {
      atomicAdd(sHigh[row], 1u);
      high += 1u;
    }
    if (mc <= uClip.y)
    {
      atomicAdd(sLow[row], 1u);
      low += 1u;
    }
  }
  if (run > 0u)
    atomicAdd(acc[OFF_CIE + runCell], run);
  atomicAdd(sStat[0], total);
  atomicMax(sStat[1], maxM);
  atomicMax(sStat[2], minInv);
  atomicMax(sStat[3], maxY);
  atomicAdd(sStat[4], chart);
  atomicAdd(sStat[5], high);
  atomicAdd(sStat[6], low);
  barrier();

  for (uint i = t; i < 1024u; i += 64u)
  {
    if (sHistY[i] != 0u)
      atomicAdd(acc[OFF_HIST_Y + i], sHistY[i]);
    if (sHistM[i] != 0u)
      atomicAdd(acc[OFF_HIST_MAX + i], sHistM[i]);
  }
  // (this column is this group's alone: two levels a word)
  for (uint i = t; i < 512u; i += 64u)
  {
    uint level = (i & 127u) * 2u;
    uint plane = i >> 7;
    uint word;
    if (plane == 0u)
    {
      uint c = level * 4u;
      word = sHistY[c] + sHistY[c + 1u] + sHistY[c + 2u] + sHistY[c + 3u];
      word |= (sHistY[c + 4u] + sHistY[c + 5u] + sHistY[c + 6u] + sHistY[c + 7u]) << 16;
    }
    else
    {
      uint c = (plane - 1u) * 256u + level;
      word = sWave[c] | sWave[c + 1u] << 16;
    }
    acc[OFF_WAVE + (plane * 256u + uint(column)) * 128u + (level >> 1)] = word;
  }
  for (uint i = t; i < 144u; i += 64u)
    acc[OFF_SPAN + i * 256u + uint(column)] = sLeast[i] << 16 | sMost[i];
  for (uint i = t; i < 72u; i += 64u)
  {
    uint cell = i * 128u + uint(column >> 1);
    if (sHigh[i] != 0u)
      atomicAdd(acc[OFF_CLIP_HIGH + cell], sHigh[i]);
    if (sLow[i] != 0u)
      atomicAdd(acc[OFF_CLIP_LOW + cell], sLow[i]);
  }
  if (t == 0u)
  {
    atomicAdd(acc[0], sStat[0]);
    atomicMax(acc[1], sStat[1]);
    atomicMax(acc[2], sStat[2]);
    atomicMax(acc[3], sStat[3]);
    atomicAdd(acc[4], sStat[4]);
    atomicAdd(acc[5], sStat[5]);
    atomicAdd(acc[6], sStat[6]);
  }
}
)";

// The picture small, in SDR: each pixel the light of uTaps x uTaps samples of its place, as SmallPixel() in
// HadesScopesNumbers.h
const char* SMALL = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, binding = 0) writeonly buffer Pixels { uint px[]; };
layout(std140, binding = 1) uniform Table { vec4 lut[256]; };
uniform ivec2 uSamples;
uniform ivec2 uSize;
uniform int uTaps;
uniform mat3 uTo709;
uniform vec2 uKnee; // the knee, the peak

float light(float v)
{
  int c = int(clamp(floor(v * 1023.0 + 0.5), 0.0, 1023.0));
  return lut[c >> 2][c & 3];
}

float taken(float x)
{
  if (uKnee.y <= 1.0 || x <= uKnee.x)
    return min(x, 1.0);
  float t = min((x - uKnee.x) / (uKnee.y - uKnee.x), 1.0);
  float n = (uKnee.y - uKnee.x) / (1.0 - uKnee.x);
  return uKnee.x + (1.0 - uKnee.x) * (1.0 - pow(1.0 - t, n));
}

void main()
{
  ivec2 at = ivec2(gl_GlobalInvocationID.xy);
  if (at.x >= uSize.x || at.y >= uSize.y)
    return;
  vec3 sum = vec3(0.0);
  for (int y = 0; y < uTaps; ++y)
    for (int x = 0; x < uTaps; ++x)
    {
      vec2 part = (vec2(at) + (vec2(x, y) + 0.5) / float(uTaps)) / vec2(uSize);
      vec3 v = pictureAt(min(ivec2(part * vec2(uSamples)), uSamples - 1));
      sum += vec3(light(v.r), light(v.g), light(v.b));
    }
  vec3 rgb = max(uTo709 * (sum / float(uTaps * uTaps)), 0.0);
  float most = max(rgb.r, max(rgb.g, rgb.b));
  if (most > 0.0)
    rgb *= taken(most) / most;
  rgb = clamp(rgb, 0.0, 1.0);
  rgb = mix(1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055, rgb * 12.92, vec3(lessThanEqual(rgb, vec3(0.0031308))));
  uvec3 c = uvec3(rgb * 255.0 + 0.5);
  px[at.y * uSize.x + at.x] = c.r | c.g << 8 | c.b << 16 | 0xff000000u;
}
)";

GLuint Compile(const std::string& body, bool input)
{
  std::string source = "#version 310 es\nprecision highp float;\nprecision highp int;\n";
  if (input)
    source += "#define INPUT 1\n";
  source += Constants();
  source += "#define CIE_X_SCALE " + std::to_string(static_cast<float>(CIE_BINS / CIE_X_SPAN)) + "\n";
  source += "#define CIE_Y_SCALE " + std::to_string(static_cast<float>(CIE_BINS / CIE_Y_SPAN)) + "\n";
  if (!input)
    source += READ;
  source += body;
  const GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
  if (!shader)
    return 0;
  const char* text = source.c_str();
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  const GLuint program = glCreateProgram();
  glAttachShader(program, shader);
  glLinkProgram(program);
  glDetachShader(program, shader);
  glDeleteShader(shader);
  // (the status is asked for in Ready(): not here, where it would wait)
  Made(1);
  return program;
}

//! The programs, once made, are kept while the context lives: made again each time that somebody opens the analyser
//! they held up a picture of the film, as a driver may finish a program in the first frame that uses it
using Programs = std::array<GLuint, 4>;
struct KeptPrograms
{
  EGLContext context = EGL_NO_CONTEXT;
  Programs programs{};
};
KeptPrograms g_kept;

Programs& Kept()
{
  const EGLContext now = eglGetCurrentContext();
  if (now != g_kept.context || (g_kept.programs[0] && !glIsProgram(g_kept.programs[0])))
    g_kept = {now, {}}; // (those of another context went with it)
  return g_kept.programs;
}

void ForgetKept()
{
  for (GLuint& p : Kept())
    if (p)
    {
      glDeleteProgram(std::exchange(p, 0));
      Gone(1);
    }
}

bool Linked(GLuint program, std::string* log)
{
  GLint ok = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok && log)
  {
    char text[1024] = {};
    glGetProgramInfoLog(program, sizeof(text), nullptr, text);
    *log = text;
  }
  return ok != 0;
}
} // namespace

void CEngine::ForgetPrograms()
{
  ForgetKept();
}

bool CEngine::HasPrograms()
{
  return std::ranges::all_of(Kept(), [](GLuint p) { return p != 0; });
}

void CEngine::Room::Hold(unsigned int target, size_t size, unsigned int usage)
{
  if (bytes >= size)
    return;
  Release();
  glGenBuffers(1, &buffer);
  glBindBuffer(target, buffer);
  glBufferData(target, static_cast<GLsizeiptr>(size), nullptr, usage);
  bytes = size;
  Made(1, bytes);
}

void CEngine::Room::Release()
{
  if (!buffer)
    return;
  glDeleteBuffers(1, &buffer);
  Gone(1, bytes);
  *this = Room{};
}

CEngine::~CEngine()
{
  Release();
}

int CEngine::LiveObjects()
{
  return s_objects;
}

size_t CEngine::ReservedBytes()
{
  return s_bytes;
}

bool CEngine::Init(std::string& why)
{
  if (m_init)
    return true;
  GLint major = 0, minor = 0;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  if (!version || std::strncmp(version, "OpenGL ES", 9) != 0 || major < 3 || (major == 3 && minor < 1))
  {
    why = std::string("no OpenGL ES 3.1 (") + (version ? version : "?") + ")";
    return false;
  }
  GLint shared = 0;
  glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &shared);
  if (shared < 13 * 1024)
  {
    why = "compute shared memory of " + std::to_string(shared) + " bytes";
    return false;
  }
  m_polls = HasExtension("GL_KHR_parallel_shader_compile");
  // the GPU's time of a pass: timestamps at its start and its end (EXT_disjoint_timer_query), as the
  // window system times its own passes; never a query of elapsed time, which cannot be nested with
  // those that libplacebo may begin inside the pass (native Dolby Vision's capture makes its picture
  // whole there)
  m_timer = false;
  if (HasExtension("GL_EXT_disjoint_timer_query"))
  {
    m_queryCounter = reinterpret_cast<QueryCounter>(eglGetProcAddress("glQueryCounterEXT"));
    m_queryResult = reinterpret_cast<QueryResult>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
    using QueryIv = void (*)(GLenum target, GLenum pname, GLint* params);
    const auto queryIv = reinterpret_cast<QueryIv>(eglGetProcAddress("glGetQueryivEXT"));
    GLint bits = 0;
    if (m_queryCounter && m_queryResult && queryIv)
    {
      // (a GPU may give the extension with timestamps of no bits: untimed, as the window system's)
      queryIv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
      if (glGetError() != GL_NO_ERROR)
        bits = 0;
    }
    m_timer = bits > 0;
  }
  m_init = true;
  CKeepState keep;
  glGenBuffers(1, &m_table);
  glBindBuffer(GL_UNIFORM_BUFFER, m_table);
  glBufferData(GL_UNIFORM_BUFFER, CODES * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
  Made(1, CODES * sizeof(float));
  glGenSamplers(1, &m_sampler);
  glSamplerParameteri(m_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glSamplerParameteri(m_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  Made(1);
  // (the comparison's made where a pass first needs it, as the input's readback: MeasureInput())
  glGenBuffers(2, m_counters);
  for (int i = 0; i < 2; ++i)
  {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_counters[i]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, BYTES, nullptr, GL_DYNAMIC_COPY);
  }
  Made(2, 2 * BYTES);
  for (Slot& s : m_slots)
  {
    glGenBuffers(1, &s.output);
    glBindBuffer(GL_COPY_WRITE_BUFFER, s.output);
    glBufferData(GL_COPY_WRITE_BUFFER, BYTES, nullptr, GL_STREAM_READ);
    Made(1, BYTES);
    if (m_timer)
    {
      glGenQueries(static_cast<GLsizei>(std::size(s.queries)), s.queries);
      Made(static_cast<int>(std::size(s.queries)));
    }
  }
  return true;
}

bool CEngine::Ready()
{
  if (!m_init)
    return false;
  if (m_linked && (!m_wantSmall || m_smallReady))
    return true;
  // One program for each frame that asks: a driver may take its time in the calls themselves, also where it says that it
  // makes them apart, and the three at once held a picture of the film up for 90 ms the first time after a start.
  struct Program
  {
    GLuint& id;
    const char* body;
    bool input;
  };
  Programs& kept = Kept();
  std::vector<Program> programs{{m_clear, CLEAR, false}, {m_rgb, COUNT, false}, {m_planes, COUNT, true}};
  if (m_wantSmall && !m_smallFailed)
    programs.push_back({m_small, SMALL, false});
  for (size_t i = 0; i < programs.size(); ++i)
    if (const Program& p = programs[i]; !p.id)
    {
      if (kept[i])
      {
        p.id = kept[i];
        continue;
      }
      p.id = kept[i] = Compile(p.body, p.input);
      if (!p.id)
        Release();
      return false;
    }
  for (const Program& p : programs)
  {
    GLint done = 1;
    if (m_polls)
      glGetProgramiv(p.id, GL_COMPLETION_STATUS_KHR, &done);
    if (!done)
      return false;
  }
  for (GLuint p : {m_clear, m_rgb, m_planes})
    if (!Linked(p, nullptr))
    {
      ForgetKept();
      Release();
      return false;
    }
  m_linked = true;
  // (without it there is no picture elsewhere, and the rest is measured all the same)
  if (m_wantSmall)
  {
    m_smallFailed = m_smallFailed || !Linked(m_small, nullptr);
    m_smallReady = true;
  }
  return true;
}

void CEngine::Release()
{
  if (!m_init)
    return;
  for (Slot& s : m_slots)
  {
    if (s.fence)
    {
      glDeleteSync(static_cast<GLsync>(s.fence));
      s.fence = nullptr;
    }
    if (s.output)
    {
      glDeleteBuffers(1, &s.output);
      Gone(1, BYTES);
    }
    if (s.input)
    {
      glDeleteBuffers(1, &s.input);
      Gone(1, BYTES);
    }
    if (s.compare)
    {
      glDeleteBuffers(1, &s.compare);
      Gone(1, BYTES);
    }
    for (Room& small : s.small)
      small.Release();
    if (s.queries[0])
    {
      glDeleteQueries(static_cast<GLsizei>(std::size(s.queries)), s.queries);
      Gone(static_cast<int>(std::size(s.queries)));
    }
    s = Slot{};
  }
  // (the programs are kept for the next time: Kept())
  m_clear = m_rgb = m_planes = m_small = 0;
  m_smallReady = false;
  if (m_table)
  {
    glDeleteBuffers(1, &m_table);
    m_table = 0;
    Gone(1, CODES * sizeof(float));
  }
  if (m_counters[0])
  {
    glDeleteBuffers(2, m_counters);
    m_counters[0] = m_counters[1] = 0;
    Gone(2, 2 * BYTES);
  }
  if (m_counters[2])
  {
    glDeleteBuffers(1, &m_counters[2]);
    m_counters[2] = 0;
    Gone(1, BYTES);
  }
  m_smallPixels.Release();
  m_smallFailed = false;
  m_ask[0].reset();
  m_ask[1].reset();
  if (m_sampler)
  {
    glDeleteSamplers(1, &m_sampler);
    m_sampler = 0;
    Gone(1);
  }
  DropCopy(m_picture);
  DropCopy(m_codes);
  m_taken.reset();
  m_building = -1;
  m_timing = false;
  m_timingWhich = -1;
  m_linked = false;
  m_init = false;
}

void CEngine::TimesLost()
{
  for (Slot& s : m_slots)
    if (s.pending)
      s.timesLost = true;
  if (m_building >= 0)
    m_slots[m_building].timesLost = true;
}

bool CEngine::Busy() const
{
  for (const Slot& s : m_slots)
    if (!s.pending)
      return false;
  return true;
}

CEngine::Slot* CEngine::Current()
{
  if (m_building >= 0)
    return &m_slots[m_building];
  for (size_t i = 0; i < m_slots.size(); ++i)
    if (!m_slots[i].pending)
    {
      m_building = static_cast<int>(i);
      Slot& s = m_slots[i];
      s.hasInput = false;
      s.hasCompare = false;
      s.smallWidth[0] = s.smallWidth[1] = 0;
      std::ranges::fill(s.queried, false);
      s.timesLost = false;
      s.id = m_nextId++;
      return &s;
    }
  return nullptr;
}

void CEngine::BeginTime(int which)
{
  Slot* s = Current();
  if (!m_timer || !s)
    return;
  m_queryCounter(s->queries[2 * which], GL_TIMESTAMP_EXT);
  m_timing = true;
  m_timingWhich = which;
}

void CEngine::TimeFrom(bool compare)
{
  BeginTime(compare ? 2 : 0);
}

void CEngine::EndTime(int which)
{
  if (!m_timing || m_building < 0)
    return;
  Slot& s = m_slots[m_building];
  m_queryCounter(s.queries[2 * which + 1], GL_TIMESTAMP_EXT);
  s.queried[which] = true;
  m_timing = false;
}

void CEngine::SetCommon(GLuint program, const Params& p)
{
  glUseProgram(program);
  glBindBufferBase(GL_UNIFORM_BUFFER, 1, m_table);
  glBindBuffer(GL_UNIFORM_BUFFER, m_table);
  glBufferSubData(GL_UNIFORM_BUFFER, 0, CODES * sizeof(float), p.table.data());
  glUniform3i(glGetUniformLocation(program, "uGrid"), p.width, p.height, p.density);
  glUniform3f(glGetUniformLocation(program, "uWeights"), p.weights[0], p.weights[1], p.weights[2]);
  glUniformMatrix3fv(glGetUniformLocation(program, "uToXyz"), 1, GL_TRUE, p.toXyz.data());
  glUniform1f(glGetUniformLocation(program, "uChartMin"), p.chartMin);
  glUniform4i(glGetUniformLocation(program, "uClip"), p.highCode, p.lowCode, p.clipFirst, p.clipEnd);
  glUniform2i(glGetUniformLocation(program, "uBlackWhite"), p.black, p.white);
}

bool CEngine::Accumulate(GLuint program, GLuint counters, GLuint readback, const Params& p)
{
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counters);
  glUseProgram(m_clear);
  glDispatchCompute((WORDS + 255) / 256, 1, 1);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  SetCommon(program, p);
  glDispatchCompute(WAVE_COLUMNS, 1, 1);
  glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
  glBindBuffer(GL_COPY_READ_BUFFER, counters);
  glBindBuffer(GL_COPY_WRITE_BUFFER, readback);
  glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, BYTES);
  return true;
}

void CEngine::DropCopy(Copy& copy)
{
  if (copy.framebuffer)
  {
    glDeleteFramebuffers(1, &copy.framebuffer);
    Gone(1);
  }
  if (copy.texture)
  {
    glDeleteTextures(1, &copy.texture);
    Gone(1, static_cast<size_t>(copy.width) * copy.height * 4);
  }
  copy = Copy{};
}

bool CEngine::EnsureCopy(Copy& copy, unsigned int format, int width, int height)
{
  if (copy.texture && copy.width == width && copy.height == height)
  {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy.framebuffer);
    return true;
  }
  DropCopy(copy);
  glGenFramebuffers(1, &copy.framebuffer);
  glGenTextures(1, &copy.texture);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, copy.texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, format, width, height);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  copy.width = width;
  copy.height = height;
  Made(2, static_cast<size_t>(width) * height * 4);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy.framebuffer);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy.texture, 0);
  return glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

void CEngine::SetReading(GLuint program, const Reading& r)
{
  glUseProgram(program);
  const auto at = [program](const char* name) { return glGetUniformLocation(program, name); };
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, r.rows);
  glBindSampler(1, m_sampler);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, r.texture);
  glBindSampler(0, m_sampler);
  glUniform1i(at("uSource"), 0);
  glUniform1i(at("uRows"), 1);
  glUniform1i(at("uKind"), static_cast<int>(r.kind));
  glUniform2i(at("uPlace"), r.place[0], r.place[1]);
  glUniform2i(at("uSamples"), r.samples[0], r.samples[1]);
  if (!r.sent)
    return;
  const SentFormat& f = *r.sent;
  glUniform2i(at("uAt"), r.at[0], r.at[1]);
  glUniformMatrix3fv(at("uSentRgb"), 1, GL_TRUE, f.toRgb.data());
  glUniformMatrix3fv(at("uSentLms"), 1, GL_TRUE, f.lms.data());
  glUniform3f(at("uSentOffset"), f.offset[0], f.offset[1], f.offset[2]);
  glUniform1i(at("uAffine"), f.affine ? 1 : 0);
  glUniform3i(at("uBlack"), f.black[0], f.black[1], f.black[2]);
  glUniform4i(at("uActive"), f.active[0], f.active[1], f.active[2], f.active[3]);
  glUniform4ui(at("uAfter"), f.lift, f.brighter[0], f.brighter[1], f.brighter[2]);
}

bool CEngine::MeasureInput(const InputSource& in, const Params& p, bool compare)
{
  const int which = compare ? 2 : 0;
  if (!m_init || p.width <= 0 || p.height <= 0 || in.width <= 0 || in.height <= 0 || !in.textures[0] ||
      (!in.rgb && (!in.textures[1] || (in.planar && !in.textures[2]))))
  {
    if (m_timing && m_timingWhich == which)
      m_timing = false;
    return false;
  }
  Slot* s = Current();
  if (!s)
    return false;
  CKeepState keep;
  unsigned int& readback = compare ? s->compare : s->input;
  if (!readback)
  {
    glGenBuffers(1, &readback);
    glBindBuffer(GL_COPY_WRITE_BUFFER, readback);
    glBufferData(GL_COPY_WRITE_BUFFER, BYTES, nullptr, GL_STREAM_READ);
    Made(1, BYTES);
  }
  if (compare && !m_counters[2])
  {
    glGenBuffers(1, &m_counters[2]);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_counters[2]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, BYTES, nullptr, GL_DYNAMIC_COPY);
    Made(1, BYTES);
  }
  // (begun already where its picture was drawn aside for it: TimeFrom())
  if (!m_timing || m_timingWhich != which)
    BeginTime(which);
  glUseProgram(m_planes);
  for (int i = 0; i < 3; ++i)
  {
    glActiveTexture(GL_TEXTURE0 + i);
    glBindTexture(GL_TEXTURE_2D, in.textures[i] ? in.textures[i] : in.textures[0]);
    glBindSampler(static_cast<GLuint>(i), m_sampler);
  }
  glUniform1i(glGetUniformLocation(m_planes, "uPlane0"), 0);
  glUniform1i(glGetUniformLocation(m_planes, "uPlane1"), 1);
  glUniform1i(glGetUniformLocation(m_planes, "uPlane2"), 2);
  glUniform1i(glGetUniformLocation(m_planes, "uRgb"), in.rgb ? 1 : 0);
  glUniform1i(glGetUniformLocation(m_planes, "uCrAlpha"), in.crAlpha ? 1 : 0);
  glUniform1i(glGetUniformLocation(m_planes, "uPlanar"), in.planar ? 1 : 0);
  glUniform1i(glGetUniformLocation(m_planes, "uSubsampled"), in.subsampled ? 1 : 0);
  glUniform1f(glGetUniformLocation(m_planes, "uStorageMax"), in.storage > 8 ? 65535.0f : 255.0f);
  glUniform1i(glGetUniformLocation(m_planes, "uShift"), in.shift);
  glUniform4f(glGetUniformLocation(m_planes, "uRect"), static_cast<float>(in.x0),
              static_cast<float>(in.y0), static_cast<float>(in.x1), static_cast<float>(in.y1));
  glUniform2i(glGetUniformLocation(m_planes, "uLuma"), in.width, in.height);
  const auto range = RangeOf(in.format);
  glUniform4f(glGetUniformLocation(m_planes, "uRange"), range[0], range[1], range[2], range[3]);
  const Mat3 m = YcbcrToRgb(in.format.matrix);
  std::array<float, 9> toRgb{};
  for (int i = 0; i < 9; ++i)
    toRgb[i] = static_cast<float>(m[i]);
  glUniformMatrix3fv(glGetUniformLocation(m_planes, "uToRgb"), 1, GL_TRUE, toRgb.data());
  Accumulate(m_planes, m_counters[compare ? 2 : 1], readback, p);
  if (compare && in.rgb)
  {
    Reading reading;
    reading.texture = in.textures[0];
    reading.samples = {static_cast<int>(in.x1 - in.x0), static_cast<int>(in.y1 - in.y0)};
    reading.place = {static_cast<int>(in.x0), static_cast<int>(in.y0)};
    MakeSmall(std::exchange(m_ask[1], std::nullopt), reading, true);
  }
  EndTime(which);
  if (compare)
  {
    s->hasCompare = true;
    s->compareParams = p;
  }
  else
  {
    s->hasInput = true;
    s->inputParams = p;
  }
  return true;
}

void CEngine::MakeSmall(const std::optional<Small>& small, const Reading& reading, bool compare)
{
  if (!small || m_smallFailed || m_building < 0 || !reading.texture)
    return;
  // (made with the others where somebody looks from elsewhere, never in the middle of a pass: Ready())
  if (!m_smallReady)
  {
    m_wantSmall = true;
    return;
  }
  const auto bytes = static_cast<size_t>(small->width) * static_cast<size_t>(small->height) * 4;
  m_smallPixels.Hold(GL_SHADER_STORAGE_BUFFER, bytes, GL_DYNAMIC_COPY);
  Slot& s = m_slots[m_building];
  s.small[compare].Hold(GL_COPY_WRITE_BUFFER, bytes, GL_STREAM_READ);
  SetReading(m_small, reading);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_smallPixels.buffer);
  glBindBufferBase(GL_UNIFORM_BUFFER, 1, m_table);
  glBindBuffer(GL_UNIFORM_BUFFER, m_table);
  glBufferSubData(GL_UNIFORM_BUFFER, 0, CODES * sizeof(float), small->light.data());
  glUniform2i(glGetUniformLocation(m_small, "uSize"), small->width, small->height);
  glUniform1i(glGetUniformLocation(m_small, "uTaps"), small->taps);
  glUniformMatrix3fv(glGetUniformLocation(m_small, "uTo709"), 1, GL_TRUE, small->to709.data());
  glUniform2f(glGetUniformLocation(m_small, "uKnee"), small->knee, small->peak);
  glDispatchCompute((small->width + 7) / 8, (small->height + 7) / 8, 1);
  glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
  glBindBuffer(GL_COPY_READ_BUFFER, m_smallPixels.buffer);
  glBindBuffer(GL_COPY_WRITE_BUFFER, s.small[compare].buffer);
  glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(bytes));
  s.smallWidth[compare] = small->width;
  s.smallHeight[compare] = small->height;
}

bool CEngine::Take(const OutputSource& out, const Params& p)
{
  return Take(
      [&out](OutputSource& source)
      {
        source = out;
        return true;
      },
      p);
}

bool CEngine::Take(const std::function<bool(OutputSource&)>& find, const Params& p)
{
  m_taken.reset();
  if (!m_init || p.width <= 0 || p.height <= 0 || !Current())
    return false;
  TakenOutput taken;
  taken.params = p;
  taken.small = std::exchange(m_ask[0], std::nullopt);
  OutputSource& out = taken.source;
  {
    CKeepState keep;
    if (!find(out) || out.x1 <= out.x0 || out.y1 <= out.y0)
    {
      Abandon(); // (nothing of this frame is kept: an input alone is no pass)
      return false;
    }
  }
  m_taken = std::move(taken);
  return out.kind != OutputSource::Kind::PICTURE || m_taken->source.texture || Keep(true);
}

bool CEngine::Keep(bool over)
{
  if (!m_taken || m_taken->width > 0 ||
      m_taken->source.kind != (over ? OutputSource::Kind::PICTURE : OutputSource::Kind::PACKED))
    return true;
  CKeepState keep;
  BeginTime(1);
  const bool ok = CopyTaken(*m_taken);
  EndTime(1);
  if (!ok)
    Abandon();
  return ok;
}

bool CEngine::CopyTaken(TakenOutput& taken)
{
  const OutputSource& out = taken.source;
  const Params& p = taken.params;
  const int width = out.x1 - out.x0, height = out.y1 - out.y0;
  // (two samples each way of a pixel of the small picture, where the grid has fewer)
  const int columns = std::min(std::max(p.width, taken.small ? 2 * taken.small->width : 0), std::max(width, p.width));
  const int rows = std::min(std::max(p.height, taken.small ? 2 * taken.small->height : 0), std::max(height, p.height));
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_RASTERIZER_DISCARD);
  // the copy's first row is the top of the picture
  if (out.kind == OutputSource::Kind::PACKED)
  {
    // every column: a pixel has half of the chroma of its pair, and one between two pairs takes both. The rows that are
    // read, and no other
    const int even = (out.x1 + 1) & ~1;
    const int from = out.x0 & ~1;
    const int to = std::max(even, std::min(even + 2, out.sent.active[2]));
    taken.width = to - from;
    taken.height = std::min(rows, height);
    if (!EnsureCopy(m_codes, GL_RGBA8, taken.width, taken.height))
      return false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, out.framebuffer);
    glBlitFramebuffer(from, out.height - out.y0, to, out.height - out.y1, 0, 0, taken.width, taken.height,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return true;
  }
  taken.width = columns;
  taken.height = rows;
  if (!EnsureCopy(m_picture, GL_RGB10_A2, taken.width, taken.height))
    return false;
  glBindFramebuffer(GL_READ_FRAMEBUFFER, out.framebuffer);
  glBlitFramebuffer(out.x0, out.topFirst ? out.y0 : out.y1, out.x1, out.topFirst ? out.y1 : out.y0, 0, 0, taken.width,
                    taken.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  return true;
}

bool CEngine::Count(double cpuUs)
{
  const auto taken = std::exchange(m_taken, std::nullopt);
  if (!taken || !m_init || m_building < 0 || (taken->source.kind == OutputSource::Kind::PACKED && taken->width <= 0))
  {
    Abandon();
    return false;
  }
  Slot& s = m_slots[m_building];
  const OutputSource& out = taken->source;
  {
    CKeepState keep;
    BeginTime(3);
    Reading reading;
    reading.kind = out.kind;
    switch (out.kind)
    {
      case OutputSource::Kind::PICTURE:
        reading.texture = taken->width > 0 ? m_picture.texture : out.texture;
        reading.samples = {out.x1 - out.x0, out.y1 - out.y0};
        reading.place = {out.x0, out.y0};
        if (taken->width > 0)
        {
          reading.samples = {taken->width, taken->height};
          reading.place = {};
        }
        break;
      case OutputSource::Kind::PACKED:
        reading.texture = m_codes.texture;
        reading.samples = {out.x1 - out.x0, taken->height};
        reading.place = {out.x0 & 1, 0};
        break;
      case OutputSource::Kind::PLANES:
        reading.texture = out.luma;
        reading.rows = out.rows;
        reading.samples = {out.x1 - out.x0, out.y1 - out.y0};
        reading.place = {out.planeX, out.planeY};
        break;
    }
    if (out.kind != OutputSource::Kind::PICTURE)
    {
      reading.at = {out.x0, out.y0};
      reading.sent = &out.sent;
    }
    SetReading(m_rgb, reading);
    Accumulate(m_rgb, m_counters[0], s.output, taken->params);
    MakeSmall(taken->small, reading, false);
    EndTime(3);
  }
  m_building = -1;
  s.outputParams = taken->params;
  s.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  s.cpuUs = cpuUs;
  s.pending = s.fence != nullptr;
  glFlush();
  return s.pending;
}

bool CEngine::Collect(Pass& pass)
{
  if (!m_init)
    return false;
  // the oldest pass in flight whose fence has passed
  Slot* ready = nullptr;
  for (Slot& s : m_slots)
  {
    if (!s.pending || (ready && ready->id < s.id))
      continue;
    if (glClientWaitSync(static_cast<GLsync>(s.fence), 0, 0) == GL_TIMEOUT_EXPIRED)
      continue;
    ready = &s;
  }
  if (!ready)
    return false;
  Slot& s = *ready;
  glDeleteSync(static_cast<GLsync>(s.fence));
  s.fence = nullptr;
  pass.id = s.id;
  pass.output = s.outputParams;
  pass.hasInput = s.hasInput;
  pass.input = s.inputParams;
  pass.hasCompare = s.hasCompare;
  pass.compare = s.compareParams;
  pass.cpuUs = s.cpuUs;
  pass.gpuUs = pass.withFrameUs = -1.0;
  // (a disjoint period in flight: TimesLost(); GL_GPU_DISJOINT_EXT is read by the window system alone,
  // since reading it clears it for every other reader)
  if (m_timer && !s.timesLost && std::ranges::count(s.queried, true) > 0)
  {
    double total = 0.0, after = 0.0;
    bool all = true;
    for (int i = 0; i < static_cast<int>(std::size(s.queried)) && all; ++i)
    {
      if (!s.queried[i])
        continue;
      // (the end's timestamp comes after its start's)
      GLuint available = 0;
      glGetQueryObjectuiv(s.queries[2 * i + 1], GL_QUERY_RESULT_AVAILABLE, &available);
      if (!available)
      {
        all = false;
        break;
      }
      uint64_t start = 0;
      uint64_t end = 0;
      m_queryResult(s.queries[2 * i], GL_QUERY_RESULT, &start);
      m_queryResult(s.queries[2 * i + 1], GL_QUERY_RESULT, &end);
      const double us = end > start ? static_cast<double>(end - start) / 1000.0 : 0.0;
      total += us;
      if (i == 3)
        after = us;
    }
    if (all)
    {
      pass.gpuUs = total;
      pass.withFrameUs = total - after;
    }
  }
  GLint previous = 0;
  glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &previous);
  bool ok = true;
  const auto read = [&ok](GLuint buffer, std::vector<uint32_t>& to, size_t words = WORDS)
  {
    to.resize(words);
    const size_t bytes = words * sizeof(uint32_t);
    glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    const void* data = glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT);
    if (!data)
    {
      ok = false;
      return;
    }
    std::memcpy(to.data(), data, bytes);
    glUnmapBuffer(GL_COPY_READ_BUFFER);
  };
  read(s.output, pass.outputCounts);
  if (s.hasInput)
    read(s.input, pass.inputCounts);
  else
    pass.inputCounts.clear();
  if (s.hasCompare)
    read(s.compare, pass.compareCounts);
  else
    pass.compareCounts.clear();
  for (int i = 0; i < 2; ++i)
  {
    pass.small[i].width = s.smallWidth[i];
    pass.small[i].height = s.smallHeight[i];
    pass.small[i].pixels.clear();
    if (s.smallWidth[i])
      read(s.small[i].buffer, pass.small[i].pixels, static_cast<size_t>(s.smallWidth[i]) * s.smallHeight[i]);
  }
  glBindBuffer(GL_COPY_READ_BUFFER, static_cast<GLuint>(previous));
  s.pending = false;
  return ok;
}

} // namespace HADES_SCOPES
