/*
 *  Copyright (C) 2007-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "../ChromaStepDown.h"
#include "ConversionMatrix.h"
#include "Lut3dGLES.h"
#include "ShaderFormats.h"
#include "cores/VideoSettings.h"
#include "guilib/Shader.h"
#include "utils/TransformMatrix.h"

extern "C" {
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
}

namespace Shaders {
namespace GLES
{

class BaseYUV2RGBGLSLShader : public CGLSLShaderProgram
{
  public:
    BaseYUV2RGBGLSLShader(EShaderFormat format,
                          AVColorPrimaries dst,
                          AVColorPrimaries src,
                          bool toneMap,
                          ETONEMAPMETHOD toneMapMethod,
                          bool dither = false,
                          const CLut3dGLES* lut3d = nullptr);
    ~BaseYUV2RGBGLSLShader() override;
    void SetField(int field) { m_field = field; }
    void SetWidth(int w) { m_width = w; }
    void SetHeight(int h) { m_height = h; }

    void SetColParams(AVColorSpace colSpace, int bits, bool limited, int textureBits);
    void SetBlack(float black) { m_black = black; }
    void SetContrast(float contrast) { m_contrast = contrast; }
    void SetConvertFullColorRange(bool convertFullRange) { m_convertFullRange = convertFullRange; }
    //! Hades: the bits of the codes that this shader's picture is made for, for its limited range:
    //! those that its dither leaves, else those of the output
    int CodeBits() const;
    //! (Hades, 2.0: ditherQuant, where not 0, quantises in place of (1 << ditherDepth) - 1: the
    //! codes of 8 bits in the scale of a pipe that drops bits, windowing/gbm/LinkDither.h)
    void SetDitherUniforms(bool enabled,
                           GLuint ditherTex,
                           unsigned int ditherDepth,
                           int ditherSize,
                           float ditherQuant = 0.0f);
    void SetDisplayMetadata(bool hasDisplayMetadata,
                            const AVMasteringDisplayMetadata& displayMetadata,
                            bool hasLightMetadata,
                            AVContentLightMetadata lightMetadata);
    void SetToneMapParam(float param) { m_toneMappingParam = param; }
    //! Hades: the size of the chroma textures in texels and where the video places its chroma
    //! samples, for a shader that takes the chroma its own way (ChromaFilter())
    void SetChroma(int width, int height, KODI::CHROMA::Shift shift)
    {
      m_chromaWidth = width;
      m_chromaHeight = height;
      m_chromaShift = shift;
    }
    //! Hades: how this shader takes the chroma (KODI: Kodi's own way, for any format other than
    //! the 4:2:0 ones, or where it was asked for)
    KODI::CHROMA::Filter ChromaFilter() const { return m_chroma.filter; }
    //! Hades: ... and whether it takes out what Lanczos 3 leaves beside an edge
    KODI::CHROMA::Drawn Chroma() const { return m_chroma; }
    //! Hades: this shader applies the 3D LUT of the display it was made with (Lut3dGLES.h): the shader that
    //! writes the picture to the window
    bool HasLut3d() const { return m_lut3d != nullptr; }

    GLint GetVertexLoc() { return m_hVertex; }
    GLint GetYcoordLoc() { return m_hYcoord; }
    GLint GetUcoordLoc() { return m_hUcoord; }
    GLint GetVcoordLoc() { return m_hVcoord; }

    void SetMatrices(const GLfloat *p, const GLfloat *m) { m_proj = p; m_model = m; }
    void SetAlpha(GLfloat alpha) { m_alpha = alpha; }

  protected:
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;
    void OnDisabled() override;
    void Free();
    //! Hades: the defines of a chroma filter for a 4:2:0 format (none for any other, or for KODI);
    //! true where the shader then takes gles_yuv2rgb_chroma.frag, before main()
    bool AddChromaDefines(KODI::CHROMA::Drawn drawn);
    //! Hades: the files of the 3D LUT put into the pixel shader (before main(), and its call before marker),
    //! where the shader is made with one; before the dither is put in, so that the dither comes after it
    void InsertLut3d(const std::string& marker);

    EShaderFormat m_format;
    int m_width;
    int m_height;
    int m_field;
    bool m_hasDisplayMetadata{false};
    AVMasteringDisplayMetadata m_displayMetadata;
    bool m_hasLightMetadata{false};
    AVContentLightMetadata m_lightMetadata;
    bool m_toneMapping{false};
    ETONEMAPMETHOD m_toneMappingMethod{VS_TONEMAPMETHOD_OFF};
    float m_toneMappingParam{1.0};

    bool m_colorConversion{false};
    //! Hades: a conversion of primaries without tone mapping (an SDR or HLG picture of BT.2020 drawn
    //! in BT.709) made as ITU-R BT.2087 case #1 asks: the same EOTF on both sides, on the signal in
    //! full range, and the limited range of the output applied after it (KODI_RANGE_AFTER_CONVERSION)
    bool m_conversionAlone{false};
    //! Hades: ... its destination (KODI::UTILS::SDRWIDE::ConversionAloneGamma()); AVCOL_PRI_UNSPECIFIED: none
    int m_dstPrimaries{AVCOL_PRI_UNSPECIFIED};
    GLint m_hRangeAfter{-1};

    //! Hades: the chroma (AddChromaDefines(), SetChroma())
    KODI::CHROMA::Drawn m_chroma{KODI::CHROMA::Filter::KODI};
    int m_chromaWidth{1};
    int m_chromaHeight{1};
    KODI::CHROMA::Shift m_chromaShift;
    GLint m_hChromaSize{-1};
    GLint m_hChromaShift{-1};
    //! Hades: the codes of 8 bits that 1.0 of a chroma texture is (KODI_CHROMA_EDGES)
    GLint m_hChromaCodes{-1};
    float m_chromaCodes{256.0f};

    //! Hades: the 3D LUT of the display (the renderer's, kept while this shader is), nullptr: none
    const CLut3dGLES* m_lut3d{nullptr};
    CLut3dGLES::Handles m_lut3dHandles;

    float m_black;
    float m_contrast;

    std::string m_defines;

    CConvertMatrix m_convMatrix;

    // shader attribute handles
    GLint m_hYTex{-1};
    GLint m_hUTex{-1};
    GLint m_hVTex{-1};
    GLint m_hYuvMat{-1};
    GLint m_hStep{-1};
    GLint m_hGammaSrc{-1};
    GLint m_hGammaDstInv{-1};
    GLint m_hPrimMat{-1};
    GLint m_hToneP1{-1};
    GLint m_hCoefsDst{-1};
    GLint m_hLuminance = -1;

    GLint m_hVertex{-1};
    GLint m_hYcoord{-1};
    GLint m_hUcoord{-1};
    GLint m_hVcoord{-1};
    GLint m_hProj{-1};
    GLint m_hModel{-1};
    GLint m_hAlpha{-1};

    const GLfloat *m_proj{nullptr};
    const GLfloat *m_model{nullptr};
    GLfloat m_alpha{1.0f};

    bool m_convertFullRange;

    // dithering
    bool m_dither{false};
    bool m_ditherEnabled{false};
    GLint m_hDitherEnabled{-1};
    GLint m_hDither{-1};
    GLint m_hDitherQuant{-1};
    GLint m_hDitherSize{-1};
    GLuint m_ditherTex{0};
    unsigned int m_ditherDepth{0};
    float m_ditherQuant{0.0f};
    int m_ditherSize{0};
  };

  class YUV2RGBProgressiveShader : public BaseYUV2RGBGLSLShader
  {
  public:
    YUV2RGBProgressiveShader(EShaderFormat format,
                             AVColorPrimaries dstPrimaries,
                             AVColorPrimaries srcPrimaries,
                             bool toneMap,
                             ETONEMAPMETHOD toneMapMethod,
                             bool dither = false,
                             KODI::CHROMA::Drawn chroma = KODI::CHROMA::Filter::KODI,
                             const CLut3dGLES* lut3d = nullptr);
  };

  class YUV2RGBBobShader : public BaseYUV2RGBGLSLShader
  {
  public:
    YUV2RGBBobShader(EShaderFormat format,
                     AVColorPrimaries dstPrimaries,
                     AVColorPrimaries srcPrimaries,
                     bool toneMap,
                     ETONEMAPMETHOD toneMapMethod,
                     bool dither = false,
                     const CLut3dGLES* lut3d = nullptr);
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;

    GLint m_hStepX = -1;
    GLint m_hStepY = -1;
    GLint m_hField = -1;
  };

  class YUV2RGBFilterShader : public BaseYUV2RGBGLSLShader
  {
  public:
    YUV2RGBFilterShader(EShaderFormat format,
                        AVColorPrimaries dstPrimaries,
                        AVColorPrimaries srcPrimaries,
                        bool toneMap,
                        ETONEMAPMETHOD toneMapMethod,
                        ESCALINGMETHOD method,
                        bool dither = false,
                        KODI::CHROMA::Drawn chroma = KODI::CHROMA::Filter::KODI,
                        const CLut3dGLES* lut3d = nullptr);
    ~YUV2RGBFilterShader() override;

  protected:
    void OnCompiledAndLinked() override;
    bool OnEnabled() override;

    GLuint m_kernelTex = 0;
    GLint m_hKernTex = -1;
    ESCALINGMETHOD m_scaling = VS_SCALINGMETHOD_LANCZOS3_FAST;
  };

  } // namespace GLES
} // end namespace
