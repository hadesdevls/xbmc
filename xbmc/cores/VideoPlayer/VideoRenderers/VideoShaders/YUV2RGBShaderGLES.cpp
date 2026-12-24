/*
 *  Copyright (c) 2007 d4rk
 *  Copyright (C) 2007-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "YUV2RGBShaderGLES.h"

#include "../RenderFlags.h"
#include "ConvolutionKernels.h"
#include "ServiceBroker.h"
#include "ToneMappers.h"
#include "settings/AdvancedSettings.h"
#include "utils/GLUtils.h"
#include "utils/LimitedRange.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include "utils/SdrWide.h"

#include <sstream>
#include <string>

using namespace Shaders::GLES;

//////////////////////////////////////////////////////////////////////
// BaseYUV2RGBGLSLShader - base class for GLSL YUV2RGB shaders
//////////////////////////////////////////////////////////////////////

BaseYUV2RGBGLSLShader::BaseYUV2RGBGLSLShader(EShaderFormat format,
                                             AVColorPrimaries dstPrimaries,
                                             AVColorPrimaries srcPrimaries,
                                             bool toneMap,
                                             ETONEMAPMETHOD toneMapMethod,
                                             bool dither,
                                             const CLut3dGLES* lut3d)
{
  m_width = 1;
  m_height = 1;
  m_field = 0;
  m_format = format;
  m_dither = dither;
  m_lut3d = lut3d;

  m_black = 0.0f;
  m_contrast = 1.0f;

  m_convertFullRange = false;

  if (m_format == SHADER_YV12)
    m_defines += "#define XBMC_YV12\n";
  else if (m_format == SHADER_YV12_9 || m_format == SHADER_YV12_10 || m_format == SHADER_YV12_12 ||
           m_format == SHADER_YV12_14 || m_format == SHADER_YV12_16)
    m_defines += "#define XBMC_YV12_HI\n";
  else if (m_format == SHADER_NV12)
    m_defines += "#define XBMC_NV12\n";
  else if (m_format == SHADER_NV12_RRG)
    m_defines += "#define XBMC_NV12_RRG\n";
  else if (m_format == SHADER_YUY2)
    m_defines += "#define XBMC_YUY2\n";
  else if (m_format == SHADER_UYVY)
    m_defines += "#define XBMC_UYVY\n";
  else if (m_format == SHADER_Y210)
    m_defines += "#define XBMC_Y210\n";
  else if (m_format == SHADER_AYUV)
    m_defines += "#define XBMC_AYUV\n";
  else if (m_format == SHADER_Y410)
    m_defines += "#define XBMC_Y410\n";
  else if (m_format == SHADER_Y412)
    m_defines += "#define XBMC_Y412\n";
  else
    CLog::Log(LOGERROR, "GLES: BaseYUV2RGBGLSLShader - unsupported format {}",
              fmt::formatter<EShaderFormat>::ToString(m_format));

  if (dstPrimaries != srcPrimaries)
  {
    m_colorConversion = true;
    m_defines += "#define XBMC_COL_CONVERSION\n";
    // Hades: without tone mapping, the conversion alone (ITU-R BT.2087 case #1, OnEnabled()). Kodi's
    // tone mapping is built on its own gammas of the conversion (2.4 for BT.2020, 2.2 for BT.709,
    // and the inverse PQ after them): it keeps them
    if (!toneMap)
    {
      m_conversionAlone = true;
      m_defines += "#define KODI_RANGE_AFTER_CONVERSION\n";
      // ... into BT.2020 or DCI-P3, the wide container of an SDR output, by BT.1886's EOTF (2.40), as the GUI
      // over it (KODI::UTILS::SDRWIDE::ConversionAloneGamma())
      m_dstPrimaries = dstPrimaries;
    }
  }

  if (toneMap)
  {
    // Hades: the method of a reference display is the bridge's mapping (with either knee); what
    // Kodi draws itself with that method (a picture the bridge does not take, or one it could not
    // draw), it draws with Hable, Kodi's default before it
    if (IsReferenceToneMapMethod(toneMapMethod))
      toneMapMethod = VS_TONEMAPMETHOD_HABLE;
    m_toneMapping = true;
    m_toneMappingMethod = toneMapMethod;
    if (toneMapMethod == VS_TONEMAPMETHOD_REINHARD)
      m_defines += "#define KODI_TONE_MAPPING_REINHARD\n";
    else if (toneMapMethod == VS_TONEMAPMETHOD_ACES)
      m_defines += "#define KODI_TONE_MAPPING_ACES\n";
    else if (toneMapMethod == VS_TONEMAPMETHOD_HABLE)
      m_defines += "#define KODI_TONE_MAPPING_HABLE\n";
  }

  if (m_dither)
    m_defines += "#define XBMC_DITHER\n";

  // A floating-point output keeps what a fixed-point one clamps away: values outside [0, 1], and
  // results that are no number (0/0 in the tone mapping of a black pixel, which the shaders then
  // leave out).
  if (const auto* winSystem = CServiceBroker::GetWinSystem();
      winSystem && winSystem->HasFloatOutput())
    m_defines += "#define KODI_CLAMP_OUTPUT\n";

  VertexShader()->LoadSource("gles_yuv2rgb.vert", m_defines);

  CLog::Log(LOGDEBUG, "GLES: using shader format: {}",
            fmt::formatter<EShaderFormat>::ToString(m_format));
  CLog::Log(LOGDEBUG, "GLES: using tonemap method: {}",
            fmt::formatter<ETONEMAPMETHOD>::ToString(m_toneMappingMethod));

  m_convMatrix.SetSourceColorPrimaries(srcPrimaries).SetDestinationColorPrimaries(dstPrimaries);
}

BaseYUV2RGBGLSLShader::~BaseYUV2RGBGLSLShader()
{
  Free();
}

void BaseYUV2RGBGLSLShader::OnCompiledAndLinked()
{
  m_hVertex = glGetAttribLocation(ProgramHandle(),  "m_attrpos");
  m_hYcoord = glGetAttribLocation(ProgramHandle(),  "m_attrcordY");
  m_hUcoord = glGetAttribLocation(ProgramHandle(),  "m_attrcordU");
  m_hVcoord = glGetAttribLocation(ProgramHandle(),  "m_attrcordV");
  m_hProj = glGetUniformLocation(ProgramHandle(), "m_proj");
  m_hModel = glGetUniformLocation(ProgramHandle(), "m_model");
  m_hAlpha = glGetUniformLocation(ProgramHandle(), "m_alpha");
  m_hYTex = glGetUniformLocation(ProgramHandle(), "m_sampY");
  m_hUTex = glGetUniformLocation(ProgramHandle(), "m_sampU");
  m_hVTex = glGetUniformLocation(ProgramHandle(), "m_sampV");
  m_hYuvMat = glGetUniformLocation(ProgramHandle(), "m_yuvmat");
  m_hStep = glGetUniformLocation(ProgramHandle(), "m_step");
  m_hPrimMat = glGetUniformLocation(ProgramHandle(), "m_primMat");
  m_hGammaSrc = glGetUniformLocation(ProgramHandle(), "m_gammaSrc");
  m_hGammaDstInv = glGetUniformLocation(ProgramHandle(), "m_gammaDstInv");
  m_hCoefsDst = glGetUniformLocation(ProgramHandle(), "m_coefsDst");
  m_hToneP1 = glGetUniformLocation(ProgramHandle(), "m_toneP1");
  m_hLuminance = glGetUniformLocation(ProgramHandle(), "m_luminance");
  m_hRangeAfter = glGetUniformLocation(ProgramHandle(), "m_rangeAfter");
  m_hChromaSize = glGetUniformLocation(ProgramHandle(), "m_chromaSize");
  m_hChromaShift = glGetUniformLocation(ProgramHandle(), "m_chromaShift");
  m_hChromaCodes = glGetUniformLocation(ProgramHandle(), "m_chromaCodes");

  if (m_dither)
  {
    m_hDitherEnabled = glGetUniformLocation(ProgramHandle(), "m_ditherEnabled");
    m_hDither = glGetUniformLocation(ProgramHandle(), "m_dither");
    m_hDitherQuant = glGetUniformLocation(ProgramHandle(), "m_ditherquant");
    m_hDitherSize = glGetUniformLocation(ProgramHandle(), "m_dithersize");
  }
  // Hades: the 3D LUT of the display, where this shader applies it
  if (m_lut3d)
    CLut3dGLES::Locate(ProgramHandle(), m_lut3dHandles);

  VerifyGLState();
}

int BaseYUV2RGBGLSLShader::CodeBits() const
{
  // (a dither with a scale of its own, LinkDither.h, leaves the top bits of the output's codes)
  if (m_dither && m_ditherTex && m_ditherEnabled && m_ditherQuant <= 0.0f)
    return static_cast<int>(m_ditherDepth);
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return winSystem ? winSystem->GetOutputCodeBits() : 8;
}

bool BaseYUV2RGBGLSLShader::OnEnabled()
{
  // set shader attributes once enabled
  glUniform1i(m_hYTex, 0);
  glUniform1i(m_hUTex, 1);
  glUniform1i(m_hVTex, 2);
  glUniform2f(m_hStep, 1.0 / m_width, 1.0 / m_height);
  // Hades: the chroma textures and the siting of the video, where this shader takes them
  if (m_hChromaSize >= 0)
    glUniform4f(m_hChromaSize, static_cast<float>(m_chromaWidth),
                static_cast<float>(m_chromaHeight), 1.0f / m_chromaWidth, 1.0f / m_chromaHeight);
  if (m_hChromaShift >= 0)
    glUniform2f(m_hChromaShift, m_chromaShift.x, m_chromaShift.y);
  if (m_hChromaCodes >= 0)
    glUniform1f(m_hChromaCodes, m_chromaCodes);

  // Hades: the conversion alone takes the signal in full range, and the limited range of the output
  // is applied after it (m_rangeAfter): applied before, as for the rest, its black of 16 went
  // through the gammas of the conversion and came out at 13, below black. Only where the program has
  // m_rangeAfter: a shader file without it (not the one of this build) keeps the range in the matrix
  const bool limitedAfter = m_conversionAlone && !m_convertFullRange && m_hRangeAfter >= 0;
  m_convMatrix.SetDestinationContrast(m_contrast)
      .SetDestinationBlack(m_black)
      .SetDestinationLimitedRange(!m_convertFullRange && !limitedAfter)
      .SetDestinationBitDepth(m_convertFullRange ? 8 : CodeBits());

  Matrix4 yuvMat = m_convMatrix.GetYuvMat();
  glUniformMatrix4fv(m_hYuvMat, 1, GL_FALSE, yuvMat.ToRaw());
  glUniformMatrix4fv(m_hProj,  1, GL_FALSE, m_proj);
  glUniformMatrix4fv(m_hModel, 1, GL_FALSE, m_model);
  glUniform1f(m_hAlpha, m_alpha);

  if (m_colorConversion)
  {
    Matrix3 primMat = m_convMatrix.GetPrimMat();
    glUniformMatrix3fv(m_hPrimMat, 1, GL_FALSE, primMat.ToRaw());
    // Hades: the conversion alone with the same EOTF on both sides (ITU-R BT.2087 case #1: 2.40 for
    // BT.2020, which the display applies to the signal either way): grey stays grey. Kodi's 2.2 out
    // of a BT.2020 source at 2.4 made a grey of 128 one of 122. Into a wide container of an SDR output,
    // BT.1886's 2.40 on both sides, whatever the source (ConversionAloneGamma())
    const float alone = static_cast<float>(KODI::UTILS::SDRWIDE::ConversionAloneGamma(
        m_dstPrimaries, m_convMatrix.GetGammaSrc()));
    glUniform1f(m_hGammaSrc, m_conversionAlone ? alone : m_convMatrix.GetGammaSrc());
    glUniform1f(m_hGammaDstInv, 1 / (m_conversionAlone ? alone : m_convMatrix.GetGammaDst()));
    // ... and the range of the output after it, as CConvertMatrix::GetYuvMat() applies it
    if (m_hRangeAfter >= 0)
    {
      const KODI::UTILS::LIMITED_RANGE::Range range =
          limitedAfter ? KODI::UTILS::LIMITED_RANGE::Of(CodeBits())
                       : KODI::UTILS::LIMITED_RANGE::Range{1.0f, 0.0f};
      glUniform2f(m_hRangeAfter, range.scale, range.black);
    }
  }

  if (m_toneMapping)
  {
    if (m_toneMappingMethod == VS_TONEMAPMETHOD_REINHARD)
    {
      float param = 0.7;

      if (m_hasLightMetadata)
      {
        param = log10(100) / log10(m_lightMetadata.MaxCLL);
      }
      // Hades: (a luminance of no denominator, which a container may give, is none: the
      // division by it stopped the process)
      else if (m_hasDisplayMetadata && m_displayMetadata.has_luminance &&
               m_displayMetadata.max_luminance.den > 0)
      {
        param = log10(100) /
                log10(m_displayMetadata.max_luminance.num / m_displayMetadata.max_luminance.den);
      }

      // Sanity check (Hades: also of a value that is no number)
      if (!(param >= 0.1f && param <= 5.0f))
      {
        param = 0.7f;
      }

      param *= m_toneMappingParam;

      Matrix3x1 coefs = m_convMatrix.GetRGBYuvCoefs(AVColorSpace::AVCOL_SPC_BT709);
      glUniform3f(m_hCoefsDst, coefs[0], coefs[1], coefs[2]);
      glUniform1f(m_hToneP1, param);
    }
    else if (m_toneMappingMethod == VS_TONEMAPMETHOD_ACES)
    {
      const float lumin = CToneMappers::GetLuminanceValue(m_hasDisplayMetadata, m_displayMetadata,
                                                          m_hasLightMetadata, m_lightMetadata);
      glUniform1f(m_hLuminance, lumin);
      glUniform1f(m_hToneP1, m_toneMappingParam);
    }
    else if (m_toneMappingMethod == VS_TONEMAPMETHOD_HABLE)
    {
      const float lumin = CToneMappers::GetLuminanceValue(m_hasDisplayMetadata, m_displayMetadata,
                                                          m_hasLightMetadata, m_lightMetadata);
      const float param = (10000.0f / lumin) * (2.0f / m_toneMappingParam);
      glUniform1f(m_hLuminance, lumin);
      glUniform1f(m_hToneP1, param);
    }
  }

  if (m_dither && m_ditherTex)
  {
    glUniform1f(m_hDitherEnabled, m_ditherEnabled ? 1.0f : 0.0f);
    glUniform1i(m_hDither, 4);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, m_ditherTex);
    glActiveTexture(GL_TEXTURE0);
    glUniform1f(m_hDitherQuant, m_ditherQuant > 0.0f ? m_ditherQuant : (1 << m_ditherDepth) - 1.0f);
    glUniform2f(m_hDitherSize, static_cast<float>(m_ditherSize), static_cast<float>(m_ditherSize));
  }
  // Hades: the 3D LUT of the display: its table and its values
  if (m_lut3d)
    m_lut3d->Bind(m_lut3dHandles);

  VerifyGLState();

  return true;
}

void BaseYUV2RGBGLSLShader::SetDitherUniforms(bool enabled,
                                              GLuint ditherTex,
                                              unsigned int ditherDepth,
                                              int ditherSize,
                                              float ditherQuant)
{
  m_ditherEnabled = enabled;
  m_ditherTex = ditherTex;
  m_ditherDepth = ditherDepth;
  m_ditherQuant = ditherQuant;
  m_ditherSize = ditherSize;
}

void BaseYUV2RGBGLSLShader::OnDisabled()
{
  if (m_dither && m_ditherTex)
  {
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (m_lut3d)
    CLut3dGLES::Unbind();
}

void BaseYUV2RGBGLSLShader::Free()
{
}

void BaseYUV2RGBGLSLShader::InsertLut3d(const std::string& marker)
{
  // (a shader whose files could not be put together has no LUT: HasLut3d() says so, and the renderer)
  if (m_lut3d && !m_lut3d->Insert(*PixelShader(), marker))
    m_lut3d = nullptr;
}

bool BaseYUV2RGBGLSLShader::AddChromaDefines(KODI::CHROMA::Drawn drawn)
{
  using KODI::CHROMA::Drawn;
  using KODI::CHROMA::Filter;
  // (the formats whose chroma planes are 4:2:0: in one texture, NV12 and NV12_RRG, or two)
  const bool planar420 = m_format == SHADER_YV12 || m_format == SHADER_NV12 ||
                         m_format == SHADER_NV12_RRG || m_format == SHADER_YV12_9 ||
                         m_format == SHADER_YV12_10 || m_format == SHADER_YV12_12 ||
                         m_format == SHADER_YV12_14 || m_format == SHADER_YV12_16;
  m_chroma = planar420 ? drawn : Drawn(Filter::KODI);
  if (m_chroma.filter == Filter::KODI)
    return false;
  m_defines += "#define KODI_CHROMA\n";
  if (m_chroma.filter == Filter::LANCZOS3)
    m_defines += "#define KODI_CHROMA_LANCZOS3\n";
  else if (m_chroma.filter == Filter::SPLINE16)
    m_defines += "#define KODI_CHROMA_SPLINE16\n";
  if (m_chroma.edges)
    m_defines += "#define KODI_CHROMA_EDGES\n";
  return true;
}

void BaseYUV2RGBGLSLShader::SetColParams(AVColorSpace colSpace, int bits, bool limited,
                                        int textureBits)
{
  if (colSpace == AVCOL_SPC_UNSPECIFIED)
  {
    if (m_width > 1024 || m_height >= 600)
      colSpace = AVCOL_SPC_BT709;
    else
      colSpace = AVCOL_SPC_BT470BG;
  }

  // P010/P012 and Y210/Y212/Y412 have padding at the bottom. S010/S012
  // and the planar formats use the low bits. Y410 is native RGB10_A2.
  using Packing = CConvertMatrix::Packing;
  const bool high = textureBits == 8 && (m_format == SHADER_NV12_RRG ||
                                         m_format == SHADER_Y210 || m_format == SHADER_Y412);
  m_convMatrix.SetSourceColorSpace(colSpace)
      .SetSourceBitDepth(bits)
      .SetSourceLimitedRange(limited)
      .SetSourceTextureBitDepth(textureBits, high ? Packing::HIGH_BITS : Packing::NORMALIZED);
  // Hades: samples of 10 or 12 bits in the low bits of 16 fill a part of the range of their texture
  // (as CConvertMatrix scales them: a texture of more than 8 bits holds codes up to 2^bits - 1)
  m_chromaCodes = 256.0f;
  if (textureBits > 8)
    m_chromaCodes *= 65535.0f / static_cast<float>((1 << textureBits) - 1);
}

void BaseYUV2RGBGLSLShader::SetDisplayMetadata(bool hasDisplayMetadata,
                                               const AVMasteringDisplayMetadata& displayMetadata,
                                               bool hasLightMetadata,
                                               AVContentLightMetadata lightMetadata)
{
  m_hasDisplayMetadata = hasDisplayMetadata;
  m_displayMetadata = displayMetadata;
  m_hasLightMetadata = hasLightMetadata;
  m_lightMetadata = lightMetadata;
}

//////////////////////////////////////////////////////////////////////
// YUV2RGBProgressiveShader - YUV2RGB with no deinterlacing
// Use for weave deinterlacing / progressive
//////////////////////////////////////////////////////////////////////

YUV2RGBProgressiveShader::YUV2RGBProgressiveShader(EShaderFormat format,
                                                   AVColorPrimaries dstPrimaries,
                                                   AVColorPrimaries srcPrimaries,
                                                   bool toneMap,
                                                   ETONEMAPMETHOD toneMapMethod,
                                                   bool dither,
                                                   KODI::CHROMA::Drawn chroma,
                                                   const CLut3dGLES* lut3d)
  : BaseYUV2RGBGLSLShader(format, dstPrimaries, srcPrimaries, toneMap, toneMapMethod, dither, lut3d)
{
  // Hades: the chroma of a 4:2:0 picture (gles_yuv2rgb_chroma.frag; it has none of the places the
  // inserts below look for)
  const bool chromaOwn = AddChromaDefines(chroma);
  PixelShader()->LoadSource("gles_yuv2rgb_basic.frag", m_defines);
  if (chromaOwn)
    PixelShader()->InsertSource("gles_yuv2rgb_chroma.frag", "void main()");
  PixelShader()->InsertSource("gles_tonemap.frag", "void main()");
  PixelShader()->InsertSource("gles_dither_uniforms.frag", "void main()");
  // Hades: the 3D LUT of the display, where it is given one (Lut3dGLES.h), before the dither
  InsertLut3d("gl_FragColor");
  PixelShader()->InsertSource("gles_dither_body.frag", "gl_FragColor");
}


//////////////////////////////////////////////////////////////////////
// YUV2RGBBobShader - YUV2RGB with Bob deinterlacing
//////////////////////////////////////////////////////////////////////

YUV2RGBBobShader::YUV2RGBBobShader(EShaderFormat format,
                                   AVColorPrimaries dstPrimaries,
                                   AVColorPrimaries srcPrimaries,
                                   bool toneMap,
                                   ETONEMAPMETHOD toneMapMethod,
                                   bool dither,
                                   const CLut3dGLES* lut3d)
  : BaseYUV2RGBGLSLShader(format, dstPrimaries, srcPrimaries, toneMap, toneMapMethod, dither, lut3d)
{
  PixelShader()->LoadSource("gles_yuv2rgb_bob.frag", m_defines);
  PixelShader()->InsertSource("gles_tonemap.frag", "void main()");
  PixelShader()->InsertSource("gles_dither_uniforms.frag", "void main()");
  // Hades: the 3D LUT of the display, where it is given one (Lut3dGLES.h), before the dither
  InsertLut3d("gl_FragColor");
  PixelShader()->InsertSource("gles_dither_body.frag", "gl_FragColor");
}

void YUV2RGBBobShader::OnCompiledAndLinked()
{
  BaseYUV2RGBGLSLShader::OnCompiledAndLinked();
  m_hStepX = glGetUniformLocation(ProgramHandle(), "m_stepX");
  m_hStepY = glGetUniformLocation(ProgramHandle(), "m_stepY");
  m_hField = glGetUniformLocation(ProgramHandle(), "m_field");
  VerifyGLState();
}

bool YUV2RGBBobShader::OnEnabled()
{
  if(!BaseYUV2RGBGLSLShader::OnEnabled())
    return false;

  glUniform1i(m_hField, m_field);
  glUniform1f(m_hStepX, 1.0f / (float)m_width);
  glUniform1f(m_hStepY, 1.0f / (float)m_height);
  VerifyGLState();
  return true;
}

//------------------------------------------------------------------------------
// YUV2RGBFilterShader
//------------------------------------------------------------------------------

YUV2RGBFilterShader::YUV2RGBFilterShader(EShaderFormat format,
                                         AVColorPrimaries dstPrimaries,
                                         AVColorPrimaries srcPrimaries,
                                         bool toneMap,
                                         ETONEMAPMETHOD toneMapMethod,
                                         ESCALINGMETHOD method,
                                         bool dither,
                                         KODI::CHROMA::Drawn chroma,
                                         const CLut3dGLES* lut3d)
  : BaseYUV2RGBGLSLShader(format, dstPrimaries, srcPrimaries, toneMap, toneMapMethod, dither, lut3d)
{
  m_scaling = method;
  // Hades: the chroma of a 4:2:0 picture, as YUV2RGBProgressiveShader takes it
  const bool chromaOwn = AddChromaDefines(chroma);
  PixelShader()->LoadSource("gles310_yuv2rgb_filter.frag", m_defines);
  VertexShader()->LoadSource("gles310_yuv2rgb.vert");
  if (chromaOwn)
    PixelShader()->InsertSource("gles_yuv2rgb_chroma.frag", "void main()");
  PixelShader()->InsertSource("gles_tonemap.frag", "void main()");
  PixelShader()->InsertSource("gles_dither_uniforms.frag", "void main()");
  // Hades: the 3D LUT of the display, where it is given one (Lut3dGLES.h), before the dither
  InsertLut3d("fragColor = rgb");
  PixelShader()->InsertSource("gles_dither_body.frag", "fragColor = rgb");
}

YUV2RGBFilterShader::~YUV2RGBFilterShader()
{
  if (m_kernelTex)
    glDeleteTextures(1, &m_kernelTex);
  m_kernelTex = 0;
}

void YUV2RGBFilterShader::OnCompiledAndLinked()
{
  BaseYUV2RGBGLSLShader::OnCompiledAndLinked();
  m_hKernTex = glGetUniformLocation(ProgramHandle(), "m_kernelTex");

  if (m_scaling != VS_SCALINGMETHOD_LANCZOS3_FAST && m_scaling != VS_SCALINGMETHOD_SPLINE36_FAST)
    m_scaling = VS_SCALINGMETHOD_LANCZOS3_FAST;

  CConvolutionKernel kernel(m_scaling, 256);

  if (m_kernelTex)
  {
    glDeleteTextures(1, &m_kernelTex);
    m_kernelTex = 0;
  }
  glGenTextures(1, &m_kernelTex);

  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, m_kernelTex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);

  GLvoid* data = (GLvoid*)kernel.GetFloatPixels();
#if defined(GL_ES_VERSION_3_0)
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kernel.GetSize(), 1, 0, GL_RGBA, GL_FLOAT, data);
#endif
  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();
}

bool YUV2RGBFilterShader::OnEnabled()
{
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, m_kernelTex);
  glUniform1i(m_hKernTex, 3);
  glActiveTexture(GL_TEXTURE0);

  return BaseYUV2RGBGLSLShader::OnEnabled();
}
